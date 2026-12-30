# gopro-legacy-remote

Use your legacy **Wi-Fi-only GoPro Smart Remote** (`ARMTE-001` / `ARMTE-002`, zero Bluetooth) natively with modern GoPro cameras (**verified on stock GoPro HERO10 Black**) — **completely standalone on every boot**, with:

- **Zero firmware flashing & zero rootfs modification** (100% SD-card based, completely reversible)
- **Zero external hardware** (no ESP32 / Raspberry Pi / phone bridge)
- **Full native button control** (Shutter start/stop, Mode cycling, Long-press Power Off)
- **Live custom 60×75 monochrome LCD** showing active mode/preset name, resolution, FPS, lens, preset indicator dots (`■ · · · · ·`), remaining SD time/photos, battery `%` + bar icon, and an inverted **`● REC`** banner positioned cleanly above the remote's native `MM:SS` recording timer
- **Streamlined 2-Menu + Double-Press Video Preset Switcher** right from the 2-button remote: TimeWarp/TimeLapse is automatically skipped so Mode toggles cleanly between **Video ↔ Photo**, and a quick **`2× Mode` double-press** from Video cycles through all of your camera's Video presets!

---

## Compatibility

| Hardware | Status |
|---|---|
| **GoPro HERO10 Black** (`H21.01.01.62.00`) + **GoPro Wi-Fi Remote (`ARMTE-001`, fw `2.3.0`)** | **Verified end-to-end** (cold-boot auto-connect, recording, live LCD, preset cycling) |
| **GoPro HERO11 Black** + **Wi-Fi Remote (`ARMTE-001`, the one bundled with HERO3)** | **Verified working** (auto-connect, shutter/mode, live LCD) — **read the two HERO11 caveats in Troubleshooting below** before you start: the camera's date can get reset on first pairing, and the remote cannot wake the camera from fully powered-off |
| **GoPro HERO8 / HERO9 / HERO12 / HERO13** + **Smart Remote (`ARMTE-002`)** | Expected to work if firmware still includes `gpauto` + `SC%02` + `gpUdp` + `/gopro/camera/state` (untested — PRs & test reports welcome!) |

---

## Quick Start (SD Card Only — No SSH or Laptop Needed!)

### 1. Get your GoPro's Wi-Fi password
On your GoPro touchscreen:
**Swipe down → Preferences → Connections → Camera Info** → note the **Password** (e.g. `abc-def-123`).

### 2. Copy 3 files to the root of your GoPro SD card

**If you have a Linux PC and your SD card is plugged into it, skip straight to the one-liner at the bottom of this step — it does all of the below for you.** Otherwise, download these exact 3 files and copy them to the **root** of your SD card (not inside any folder):

| # | File to put on the SD card | Where to get it |
|---|---|---|
| 1 | `remote1_lcd` | Download from the [Releases page](../../releases/latest) (the only file listed there) — or build it yourself with `make arm64` if you have the repo cloned. |
| 2 | `scheduled_capture.sh` | Right-click → "Save Link As" on [this raw link](https://raw.githubusercontent.com/janibert1/gopro-legacy-remote/main/sdcard/scheduled_capture.sh), keeping the filename exactly `scheduled_capture.sh`. |
| 3 | `gpauto` | Right-click → "Save Link As" on [this raw link](https://raw.githubusercontent.com/janibert1/gopro-legacy-remote/main/sdcard/gpauto.example), **saving/renaming it to `gpauto` (drop the `.example`)**. Then open it in a plain-text editor (Notepad/TextEdit — not Word) and replace the first line with your camera's own Wi-Fi password from step 1. Leave the second line exactly as `SC%02`. The finished file must have **exactly these 2 lines, nothing else**: |
   ```text
   YOUR-CAMERA-WIFI-PASSWORD
   SC%02
   ```

**One-liner (Linux, SD card already mounted):**
```bash
git clone https://github.com/janibert1/gopro-legacy-remote && cd gopro-legacy-remote
./scripts/install-sd.sh /media/$USER/<SDCARD> YOUR-CAMERA-WIFI-PASSWORD
```
This clones the repo, builds `remote1_lcd` if needed, and writes all 3 files to the SD card correctly named — no manual renaming or text-editing required.

> **Important:** `gpNet`'s `gpauto` parser rejects any line containing `#` or spaces as an illegal character and deletes `gpauto`. Keep `gpauto` strictly to those two lines — don't leave the `.example` filename, don't add comments, and make sure your text editor didn't add a trailing blank line or BOM.

### 3. Pair once with your Remote
1. Insert the SD card into your GoPro and power the camera **ON**.
2. Put your legacy Wi-Fi Remote into **Pairing Mode**:
   - Power the remote **OFF** (hold Power/Mode ~2s).
   - **Hold the red Shutter button**, press **Power/Mode** once, and keep holding Shutter until the **two pairing arrows** appear.
3. Wait ~10–15 seconds. The GoPro automatically discovers your remote (`HERO-RC-XXXXXX`), connects over Wi-Fi, receives a DHCP lease (permanently saving the GoPro's MAC in the remote's flash pair table), and saves `remote1.conf` to your SD card.
4. Once the remote's LCD shows **`1`** camera paired, press the **red Shutter button** to exit pairing mode.

From now on, just turn on your GoPro and your Remote — they auto-connect within ~10 seconds on every cold boot!

---

## Controls Cheat Sheet

| Remote Button | Action |
|---|---|
| **Shutter (short press)** | Start / stop recording, or take a photo |
| **Mode (short press)** | Toggle **`Video ↔ Photo`** (TimeWarp/TimeLapse auto-skipped) |
| **Mode (`2×` quick double-press from Video)** | Cycle to the **next Video preset** on your camera (flashes `PRST X/N` on the remote's LCD) |
| **Mode (long press ~2s)** | Power the GoPro OFF |

---

## Building From Source

Requires an `aarch64` Linux cross-compiler (`sudo apt install gcc-aarch64-linux-gnu` on Debian/Ubuntu):

```bash
# Build static aarch64 binary -> build/remote1_lcd
make arm64

# Render ASCII previews of the 60x75 monochrome LCD on your host machine
make preview
```

---

## How It Works (Technical Deep Dive)

GoPro officially dropped legacy Wi-Fi Smart Remote support after HERO8, claiming modern cameras only support Bluetooth remotes. Reverse-engineering the HERO10 rootfs (`H21.01.01.62.00`) revealed that almost the **entire legacy Remote 1 stack is still alive inside the camera**:

1. **What GoPro actually removed:**
   - `gpWifi` removed the `WP` (pairing scan) and `IFMODES_ON_RC` (`WI`) handlers, so the camera UI can no longer scan for or associate `wlan0` to a `HERO-RC-XXXXXX` AP.
   - Because HERO9+ replaced the monochrome front segment LCD with a color TFT, the RTOS no longer generates 600-byte monochrome `lc` LCD bitmaps — instead, `gpNet::UDsendLC()` sends `Camera_Off_Icon_Framebuffer()` (a static `⏻` power icon) into `gpUdp`.

2. **What is STILL 100% intact on stock HERO10:**
   - `gpUdp` is still running and listening on `0.0.0.0:8484` (with `iptables` allowing `udp/8484` on `wlan0` from factory!).
   - `gpNet` still natively handles the full RC1.0 protocol (`cv`, `OO` One-to-One mode, `se`, `st`, `wt`, `SH%02`, `PW%02`, `PW%00`).
   - `wlan0` still runs `wpa_supplicant` and can associate directly to the remote's hidden open AP (`HERO-RC-XXXXXX`, `scan_ssid=1`, `key_mgmt=NONE`).
   - The legacy remote firmware (`2.3.0`) has **no MAC OUI filter** — it accepts any camera MAC that requests DHCP while the remote is in Pairing Mode.

3. **Zero-flash boot persistence (`gpauto` + `SC%02`):**
   - On every boot after `/tmp/fuse_d` (SD card) mounts, `gpNet::parseSendScript()` reads `/tmp/fuse_d/gpauto`, validates line 1 against the camera's Wi-Fi passphrase, and runs each subsequent line via `/usr/local/gopro/scripts/gpsend <line> &`. Crucially, when all lines pass the `[A-Za-z0-9%]` check, **`gpNet` does NOT delete `gpauto`**.
   - `SC%02` invokes `gpNet::RTsetSC`, which executes `/tmp/fuse_d/scheduled_capture.sh` as root (the same `SC` mechanism documented by [`ADCDS/gopro-root`](https://github.com/ADCDS/gopro-root)).
   - `scheduled_capture.sh` opens `udp/67:68` on the `WLAN` chain, opens `127.0.0.1:80` on `INTERNAL_PROCESS`, associates `wlan0` to the remote, runs `udhcpc`, copies `remote1_lcd` into tmpfs RAM (`/tmp/remote1_lcd`, avoiding open file handles on the SD card), and starts it.

4. **Custom live 60×75 LCD via `/to_udp` (`LC` TLV):**
   - `gpUdp` accepts a 642-byte TLV message (`cmd="LC"`, 600-byte payload, `src="/to_gpnet"`, `dst="/to_udp"`) on POSIX message queue `/to_udp` and caches those 600 bytes in RAM. Whenever Remote 1 polls `lc` over UDP 8484, `gpUdp` responds directly from that cache.
   - Framebuffer layout (verified from `gpNet::Camera_Off_Icon_Framebuffer`): `75` rows × `8` bytes/row (`600` bytes), visible `60×75` pixels, MSB-first.
   - While recording, Remote 1 overlays its own native `MM:SS` timer across rows `ly=22..51`, so `remote1_lcd` leaves that region blank and draws an inverted `● REC` banner + resolution/FPS cleanly above it.

---

## Troubleshooting

- **HERO11: camera asks you to set the date/time again after first pairing.** The first Wi-Fi association to the remote's AP can reset the camera's clock on HERO11; the camera will prompt to update it manually or via the GoPro app. It's safe to skip this prompt — it doesn't affect remote control, LCD, or recording, only the timestamp on your footage. Set the date afterwards (camera menu or app) if you care about correct file timestamps.
- **The remote can't power the GoPro back ON.** This setup only runs once the camera is already booted (the SD card auto-mounts and the script starts `wlan0`/`gpNet` *after* boot) — it has no way to intercept a "power on" signal from a camera that's fully off, unlike GoPro's own Bluetooth "Remote 2," which can BLE-wake HERO9+. So: the remote's **long-press Mode → power off** works fine, but once the camera is off, you must press the GoPro's **own power button** on the camera body to turn it back on — the remote will then auto-reconnect within ~10 seconds, same as a normal cold boot. This is a hardware/firmware ceiling of the legacy Wi-Fi-only remote, not a bug in this project.
- **Check the boot log:** Look at `REMOTE1_LOG.txt` on your SD card after booting the camera.
- **Auto-discovery didn't find your remote:** Create `remote1.conf` on the SD card root manually (see [`sdcard/remote1.conf.example`](sdcard/remote1.conf.example)). You can find your remote's BSSID with any Wi-Fi scanner (look for a hidden open 2.4 GHz AP on a GoPro OUI like `d4:d9:19:...` or `d8:96:85:...`).
- **Formatted SD card in camera:** Formatting erases `gpauto`, `scheduled_capture.sh`, `remote1_lcd`, and `remote1.conf` — just copy them back to the SD card root. You won't need to re-pair the remote because the remote remembers your camera's MAC in its own flash.
- **Want to revert completely?** Simply delete `gpauto`, `scheduled_capture.sh`, `remote1_lcd`, and `remote1.conf` from your SD card and reboot the camera.

---

## Credits

- [`ADCDS/gopro-root`](https://github.com/ADCDS/gopro-root) for documenting the GoPro `SC%02` → `/tmp/fuse_d/scheduled_capture.sh` root execution mechanism.

## License

MIT — see [LICENSE](LICENSE). Use only on hardware you own.
