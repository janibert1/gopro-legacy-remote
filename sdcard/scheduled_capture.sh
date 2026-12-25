#!/bin/sh
# Boot helper for legacy GoPro Wi-Fi Smart Remote (ARMTE-001 / ARMTE-002)
# on modern GoPro cameras (verified on HERO10 Black, stock firmware).
#
# Triggered automatically on boot via /tmp/fuse_d/gpauto ("SC%02").
# 100% SD-card based: zero firmware flashing, zero rootfs changes.

PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
export PATH

CARD=/tmp/fuse_d
CONF=$CARD/remote1.conf
LOG=/tmp/remote1.log
LOCK=/tmp/remote1_boot.lock

log() { echo "$(date +%H:%M:%S 2>/dev/null) $*" >> "$LOG"; }

# Prevent duplicate concurrent runs
if [ -f "$LOCK" ]; then
    OLD_PID=$(cat "$LOCK" 2>/dev/null)
    if [ -n "$OLD_PID" ] && kill -0 "$OLD_PID" 2>/dev/null; then
        exit 0
    fi
fi
echo $$ > "$LOCK"

log "=== gopro-legacy-remote boot helper starting ==="

# Load saved remote SSID/BSSID if configured
RC_SSID=""
RC_BSSID=""
if [ -f "$CONF" ]; then
    # shellcheck disable=SC1090
    . "$CONF"
fi

# Open DHCP replies on wlan0 (udp/8484 is already open in factory WLAN chain)
iptables -C WLAN -p udp --dport 67:68 -j ACCEPT 2>/dev/null || \
    iptables -I WLAN 1 -p udp --dport 67:68 -j ACCEPT

# Open loopback HTTP port 80 so remote1_lcd can poll /gopro/camera/state
iptables -C INTERNAL_PROCESS -p tcp --dport 80 -j ACCEPT 2>/dev/null || \
    iptables -I INTERNAL_PROCESS 1 -p tcp --dport 80 -j ACCEPT

# Copy remote1_lcd into tmpfs RAM (no open handles on SD card) and run it
ensure_lcd() {
    if ! pidof remote1_lcd >/dev/null 2>&1; then
        if [ ! -x /tmp/remote1_lcd ] && [ -f "$CARD/remote1_lcd" ]; then
            cp "$CARD/remote1_lcd" /tmp/remote1_lcd 2>/dev/null
            chmod +x /tmp/remote1_lcd 2>/dev/null
        fi
        if [ -x /tmp/remote1_lcd ]; then
            /tmp/remote1_lcd </dev/null >/dev/null 2>&1 &
            log "started remote1_lcd"
        fi
    fi
}

# Wait up to 30s for wlan0 wpa_supplicant control socket
i=0
while [ "$i" -lt 30 ]; do
    if [ -S /var/run/wpa_supplicant/wlan0 ] && wpa_cli -i wlan0 ping 2>/dev/null | grep -q PONG; then
        break
    fi
    sleep 1
    i=$((i + 1))
done
log "wpa_supplicant ready after ${i}s"

# Auto-discover a nearby GoPro Wi-Fi Smart Remote (hidden OPEN AP on GoPro OUI)
discover_remote() {
    wpa_cli -i wlan0 scan >/dev/null 2>&1
    sleep 3
    # Match GoPro Smart Remote OUIs with open network (no WPA/WEP flags)
    LINE=$(wpa_cli -i wlan0 scan_results 2>/dev/null | awk '
        BEGIN { IGNORECASE=1 }
        $1 ~ /^(d4:d9:19|d8:96:85|f4:dd:9e|04:41:69|06:41:69):/ && $4 !~ /WPA|WEP|RSN/ {
            print $1, $3;
        }' | sort -k2 -nr | head -n 1)
    BSSID=$(echo "$LINE" | awk '{print $1}' | tr 'A-F' 'a-f')
    if [ -n "$BSSID" ]; then
        SUFFIX=$(echo "$BSSID" | awk -F: '{print toupper($4 $5 $6)}')
        RC_BSSID="$BSSID"
        RC_SSID="HERO-RC-$SUFFIX"
        log "auto-discovered remote: ssid=$RC_SSID bssid=$RC_BSSID"
        return 0
    fi
    return 1
}

ensure_rc_network() {
    [ -n "$RC_SSID" ] || return 1
    if wpa_cli -i wlan0 list_networks 2>/dev/null | grep -q "$RC_SSID"; then
        NETID=$(wpa_cli -i wlan0 list_networks 2>/dev/null | grep "$RC_SSID" | head -n 1 | awk '{print $1}')
    else
        NETID=$(wpa_cli -i wlan0 add_network 2>/dev/null | tail -n 1)
        wpa_cli -i wlan0 set_network "$NETID" ssid "\"$RC_SSID\"" >/dev/null 2>&1
        [ -n "$RC_BSSID" ] && wpa_cli -i wlan0 set_network "$NETID" bssid "$RC_BSSID" >/dev/null 2>&1
        wpa_cli -i wlan0 set_network "$NETID" scan_ssid 1 >/dev/null 2>&1
        wpa_cli -i wlan0 set_network "$NETID" key_mgmt NONE >/dev/null 2>&1
        log "added wpa network id=$NETID for $RC_SSID ($RC_BSSID)"
    fi
    wpa_cli -i wlan0 enable_network "$NETID" >/dev/null 2>&1
}

ensure_udhcpc() {
    if ! ps | grep -v grep | grep -q "udhcpc.*wlan0"; then
        udhcpc -i wlan0 -A 4 -S -b -x hostname:GOPRO >/dev/null 2>&1
        log "started udhcpc on wlan0"
    fi
}

ensure_lcd
if [ -n "$RC_SSID" ]; then
    ensure_rc_network
    ensure_udhcpc
fi
tail -n 30 "$LOG" > "$CARD/REMOTE1_LOG.txt" 2>/dev/null

# Background monitor: auto-discover on first setup, reconnect & refresh DHCP
PREV_STATE=""
SAVED_CONF=0
[ -f "$CONF" ] && SAVED_CONF=1

while true; do
    ensure_lcd
    if [ -S /var/run/wpa_supplicant/wlan0 ]; then
        if [ -z "$RC_SSID" ]; then
            if discover_remote; then
                ensure_rc_network
                ensure_udhcpc
                tail -n 30 "$LOG" > "$CARD/REMOTE1_LOG.txt" 2>/dev/null
            fi
        else
            ST=$(wpa_cli -i wlan0 status 2>/dev/null)
            WPA_ST=$(echo "$ST" | sed -n 's/^wpa_state=//p')
            IP_ADDR=$(echo "$ST" | sed -n 's/^ip_address=//p')

            # Persist discovered remote once we successfully obtain a DHCP lease
            if [ "$SAVED_CONF" -eq 0 ] && [ "$WPA_ST" = "COMPLETED" ] && [ -n "$IP_ADDR" ]; then
                printf 'RC_SSID="%s"\nRC_BSSID="%s"\n' "$RC_SSID" "$RC_BSSID" > "$CONF"
                sync
                SAVED_CONF=1
                log "saved $CONF (ip=$IP_ADDR)"
                tail -n 30 "$LOG" > "$CARD/REMOTE1_LOG.txt" 2>/dev/null
            fi

            if [ "$WPA_ST" = "COMPLETED" ] && [ "$PREV_STATE" != "COMPLETED" ]; then
                log "wlan0 connected to $RC_SSID (ip=$IP_ADDR)"
                ensure_udhcpc
                PID=$(ps | grep -v grep | grep "udhcpc.*wlan0" | awk '{print $1}' | head -n 1)
                [ -n "$PID" ] && kill -SIGUSR1 "$PID" 2>/dev/null
                tail -n 30 "$LOG" > "$CARD/REMOTE1_LOG.txt" 2>/dev/null
            elif [ "$WPA_ST" = "COMPLETED" ] && [ -z "$IP_ADDR" ]; then
                ensure_udhcpc
                PID=$(ps | grep -v grep | grep "udhcpc.*wlan0" | awk '{print $1}' | head -n 1)
                [ -n "$PID" ] && kill -SIGUSR1 "$PID" 2>/dev/null
            elif [ "$WPA_ST" = "INACTIVE" ] || [ "$WPA_ST" = "DISCONNECTED" ]; then
                ensure_rc_network
            fi
            PREV_STATE="$WPA_ST"
        fi
    fi
    sleep 4
done
