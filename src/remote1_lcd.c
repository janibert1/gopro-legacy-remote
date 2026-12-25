/*
 * remote1_lcd.c - Live 60x75 1-bit monochrome LCD renderer + Video Preset Cycler
 *                 for GoPro Smart Remote 1 (ARMTE-001/002) on GoPro HERO10 Black.
 *
 * Features:
 *  - Polls http://127.0.0.1/gopro/camera/state & /gopro/camera/presets/get
 *  - Pushes 600-byte 1-bit LCD framebuffers directly to gpUdp via POSIX mqueue "/to_udp"
 *  - Recording screen leaves rows ly=22..51 clear so Remote 1's own native MM:SS timer
 *    renders cleanly with zero overlap!
 *  - Shows active Video Preset name + preset indicator dots (● ○ ○ ○)
 *  - Quick Video Preset Switcher (for 2-button Remote 1):
 *      Press Mode 3x quickly (VIDEO -> PHOTO -> TIMELAPSE -> VIDEO within 6s, idle)
 *      to automatically cycle to the next Video Preset on the HERO10!
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define LCD_W       60
#define LCD_H       75
#define LCD_STRIDE   8
#define LCD_BYTES  600
#define MAX_PRESETS 16

static volatile sig_atomic_t g_running = 1;
static int g_flipx = 0;
static int g_flipy = 0;
static int g_verbose = 0;

static void on_sig(int s) { (void)s; g_running = 0; }

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

/* ---------------- 1-bit 60x75 drawing primitives ---------------- */
static void fb_clear(uint8_t fb[LCD_BYTES]) {
    memset(fb, 0, LCD_BYTES);
}

static void fb_pset(uint8_t fb[LCD_BYTES], int lx, int ly, int on) {
    if (lx < 0 || lx >= LCD_W || ly < 0 || ly >= LCD_H) return;
    int px = g_flipx ? (LCD_W - 1 - lx) : lx;
    int py = g_flipy ? ly : (LCD_H - 1 - ly);
    int idx = py * LCD_STRIDE + (px >> 3);
    uint8_t mask = (uint8_t)(0x80u >> (px & 7));
    if (on) fb[idx] |= mask;
    else    fb[idx] &= (uint8_t)(~mask);
}

static void fb_rect(uint8_t fb[LCD_BYTES], int x, int y, int w, int h, int on) {
    for (int dy = 0; dy < h; dy++)
        for (int dx = 0; dx < w; dx++)
            fb_pset(fb, x + dx, y + dy, on);
}

static void fb_box(uint8_t fb[LCD_BYTES], int x, int y, int w, int h, int on) {
    for (int dx = 0; dx < w; dx++) {
        fb_pset(fb, x + dx, y, on);
        fb_pset(fb, x + dx, y + h - 1, on);
    }
    for (int dy = 0; dy < h; dy++) {
        fb_pset(fb, x, y + dy, on);
        fb_pset(fb, x + w - 1, y + dy, on);
    }
}

static void fb_hline(uint8_t fb[LCD_BYTES], int x, int y, int w, int on) {
    for (int dx = 0; dx < w; dx++) fb_pset(fb, x + dx, y, on);
}

typedef struct { char ch; uint8_t r[7]; } Glyph5x7;

static const Glyph5x7 FONT5X7[] = {
    {' ', {0x00,0x00,0x00,0x00,0x00,0x00,0x00}},
    {'0', {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}},
    {'1', {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}},
    {'2', {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}},
    {'3', {0x1F,0x02,0x04,0x06,0x01,0x11,0x0E}},
    {'4', {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}},
    {'5', {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}},
    {'6', {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}},
    {'7', {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}},
    {'8', {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}},
    {'9', {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}},
    {'A', {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}},
    {'B', {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
    {'C', {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}},
    {'D', {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}},
    {'E', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}},
    {'F', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}},
    {'G', {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}},
    {'H', {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}},
    {'I', {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}},
    {'J', {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}},
    {'K', {0x11,0x12,0x14,0x18,0x14,0x12,0x11}},
    {'L', {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
    {'M', {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}},
    {'N', {0x11,0x19,0x15,0x13,0x11,0x11,0x11}},
    {'O', {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}},
    {'P', {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}},
    {'Q', {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}},
    {'R', {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
    {'S', {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}},
    {'T', {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
    {'U', {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}},
    {'V', {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}},
    {'W', {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}},
    {'X', {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}},
    {'Y', {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}},
    {'Z', {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}},
    {':', {0x00,0x04,0x04,0x00,0x04,0x04,0x00}},
    {'.', {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}},
    {'-', {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}},
    {'+', {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}},
    {'/', {0x01,0x02,0x02,0x04,0x08,0x08,0x10}},
    {'%', {0x19,0x19,0x02,0x04,0x08,0x13,0x13}},
    {'!', {0x04,0x04,0x04,0x04,0x04,0x00,0x04}},
    {'?', {0x0E,0x11,0x02,0x04,0x04,0x00,0x04}},
    {'*', {0x00,0x0E,0x1F,0x1F,0x1F,0x0E,0x00}},
};

static const uint8_t *find_glyph(char c) {
    char u = (char)toupper((unsigned char)c);
    for (size_t i = 0; i < sizeof(FONT5X7)/sizeof(FONT5X7[0]); i++) {
        if (FONT5X7[i].ch == u) return FONT5X7[i].r;
    }
    return FONT5X7[0].r;
}

static int char_width(char c, int scale) {
    if (c == '.' || c == ':') return 3 * scale;
    return 5 * scale;
}

static int text_width(const char *s, int scale) {
    int w = 0;
    for (int i = 0; s[i]; i++) {
        w += char_width(s[i], scale);
        if (s[i+1]) w += scale;
    }
    return w;
}

static void fb_char(uint8_t fb[LCD_BYTES], int x, int y, char c, int scale, int on) {
    const uint8_t *g = find_glyph(c);
    int col_start = (c == '.' || c == ':') ? 1 : 0;
    int col_end   = (c == '.' || c == ':') ? 4 : 5;
    for (int row = 0; row < 7; row++) {
        uint8_t bits = g[row];
        for (int col = col_start; col < col_end; col++) {
            if (bits & (1u << (4 - col))) {
                fb_rect(fb, x + (col - col_start) * scale, y + row * scale, scale, scale, on);
            }
        }
    }
}

static void fb_text(uint8_t fb[LCD_BYTES], int x, int y, const char *s, int scale, int on) {
    int cx = x;
    for (int i = 0; s[i]; i++) {
        fb_char(fb, cx, y, s[i], scale, on);
        cx += char_width(s[i], scale) + scale;
    }
}

static void fb_text_center(uint8_t fb[LCD_BYTES], int y, const char *s, int scale, int on) {
    int w = text_width(s, scale);
    int x = (LCD_W - w) / 2;
    if (x < 0) x = 0;
    fb_text(fb, x, y, s, scale, on);
}

static void fb_icon_video(uint8_t fb[LCD_BYTES], int x, int y, int on) {
    fb_rect(fb, x, y + 1, 6, 5, on);
    fb_pset(fb, x + 6, y + 3, on);
    fb_rect(fb, x + 7, y + 2, 1, 3, on);
    fb_rect(fb, x + 8, y + 1, 1, 5, on);
}

static void fb_icon_photo(uint8_t fb[LCD_BYTES], int x, int y, int on) {
    fb_rect(fb, x + 2, y, 4, 1, on);
    fb_box(fb, x, y + 1, 9, 6, on);
    fb_rect(fb, x + 3, y + 3, 3, 2, on);
}

static void fb_icon_clock(uint8_t fb[LCD_BYTES], int x, int y, int on) {
    fb_box(fb, x + 1, y, 7, 7, on);
    fb_pset(fb, x + 4, y + 2, on);
    fb_pset(fb, x + 4, y + 3, on);
    fb_pset(fb, x + 5, y + 3, on);
    fb_pset(fb, x + 6, y + 3, on);
}

static void fb_battery(uint8_t fb[LCD_BYTES], int x, int y, int pct, int bars) {
    fb_box(fb, x, y, 16, 8, 1);
    fb_rect(fb, x + 16, y + 2, 2, 4, 1);
    int fill_bars = bars;
    if (pct >= 0 && pct <= 100) {
        if (pct >= 80) fill_bars = 4;
        else if (pct >= 55) fill_bars = 3;
        else if (pct >= 30) fill_bars = 2;
        else if (pct >= 10) fill_bars = 1;
        else fill_bars = 0;
    }
    if (fill_bars > 4) fill_bars = 4;
    for (int b = 0; b < fill_bars; b++) {
        fb_rect(fb, x + 2 + b * 3, y + 2, 2, 4, 1);
    }
}

/* Draw small preset pagination dots centered at y (total <= 10) */
static void fb_preset_dots(uint8_t fb[LCD_BYTES], int y, int idx, int count) {
    if (count < 2) return;
    if (count > 9) count = 9;
    int step = 6;
    int total_w = (count - 1) * step + 3;
    int x0 = (LCD_W - total_w) / 2;
    for (int i = 0; i < count; i++) {
        int x = x0 + i * step;
        if (i == idx) {
            fb_rect(fb, x, y, 3, 3, 1);
        } else {
            fb_pset(fb, x + 1, y + 1, 1);
        }
    }
}

/* ---------------- HTTP helper ---------------- */
static int http_get_local(int port, const char *path, char *out, size_t out_sz) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct timeval tv = { .tv_sec = 1, .tv_usec = 500000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }

    char req[256];
    int rlen = snprintf(req, sizeof(req),
        "GET %s HTTP/1.0\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n", path);
    if (send(fd, req, (size_t)rlen, 0) != rlen) {
        close(fd);
        return -1;
    }

    size_t total = 0;
    while (total + 1 < out_sz) {
        ssize_t n = recv(fd, out + total, out_sz - 1 - total, 0);
        if (n <= 0) break;
        total += (size_t)n;
    }
    close(fd);
    out[total] = '\0';

    char *body = strstr(out, "\r\n\r\n");
    if (!body) return -1;
    body += 4;
    size_t blen = strlen(body);
    memmove(out, body, blen + 1);
    return (blen >= 2 && out[0] == '{') ? 0 : -1;
}

/* ---------------- Video Preset Discovery & Switching ---------------- */
typedef struct {
    int id;
    char label[10];
} VideoPreset;

typedef struct {
    VideoPreset items[MAX_PRESETS];
    int count;
    long long last_fetch_ms;
} PresetList;

static const char *preset_title_from_id(int tid) {
    switch (tid) {
        case 0:  return "ACTIV";
        case 1:  return "STAND";
        case 2:  return "CINEM";
        case 10: return "VIDEO";
        case 11: return "SLOMO";
        case 18: return "CUSTM";
        case 19: return "AIR";
        case 20: return "BIKE";
        case 21: return "EPIC";
        case 22: return "INDR";
        case 23: return "MOTOR";
        case 24: return "MOUNT";
        case 25: return "OUTDR";
        case 26: return "POV";
        case 27: return "SELFI";
        case 28: return "SKATE";
        case 29: return "SNOW";
        case 30: return "TRAIL";
        case 31: return "TRAVL";
        case 32: return "WATER";
        case 33: return "LOOP";
        case 45: return "USLO";
        default: return "VIDEO";
    }
}

static const char *preset_title_from_str(const char *s) {
    if (strstr(s, "STANDARD"))   return "STAND";
    if (strstr(s, "ACTIVITY"))   return "ACTIV";
    if (strstr(s, "CINEMATIC"))  return "CINEM";
    if (strstr(s, "ULTRA_SLO"))  return "USLO";
    if (strstr(s, "SLOMO"))      return "SLOMO";
    if (strstr(s, "INDOOR"))     return "INDR";
    if (strstr(s, "OUTDOOR"))    return "OUTDR";
    if (strstr(s, "BIKE"))       return "BIKE";
    if (strstr(s, "POV"))        return "POV";
    if (strstr(s, "WATER"))      return "WATER";
    if (strstr(s, "SNOW"))       return "SNOW";
    if (strstr(s, "TRAIL"))      return "TRAIL";
    if (strstr(s, "TRAVEL"))     return "TRAVL";
    if (strstr(s, "MOTOR"))      return "MOTOR";
    if (strstr(s, "SKATE"))      return "SKATE";
    if (strstr(s, "MOUNTED"))    return "MOUNT";
    if (strstr(s, "SELFIE"))     return "SELFI";
    if (strstr(s, "AIR"))        return "AIR";
    if (strstr(s, "EPIC"))       return "EPIC";
    if (strstr(s, "LOOPING"))    return "LOOP";
    if (strstr(s, "CUSTOM"))     return "CUSTM";
    if (strstr(s, "BASIC"))      return "BASIC";
    return "VIDEO";
}

/* Parse Video preset group (id == 1000 or "PRESET_GROUP_ID_VIDEO") from /gopro/camera/presets/get */
static int fetch_video_presets(int port, PresetList *pl) {
    static char buf[65536];
    if (port <= 0) port = 80;
    if (http_get_local(port, "/gopro/camera/presets/get", buf, sizeof(buf)) != 0) {
        return -1;
    }

    /* Locate the VIDEO preset group */
    const char *grp = strstr(buf, "PRESET_GROUP_ID_VIDEO");
    if (!grp) {
        /* Try numeric "id":1000 or "id": 1000 */
        const char *p = buf;
        while ((p = strstr(p, "\"id\"")) != NULL) {
            const char *q = p + 4;
            while (*q == ' ' || *q == ':' || *q == '\t') q++;
            if (strncmp(q, "1000", 4) == 0 && !isdigit((unsigned char)q[4])) {
                grp = p;
                break;
            }
            p += 4;
        }
    }
    if (!grp) return -1;

    const char *arr = strstr(grp, "\"presetArray\"");
    if (!arr) return -1;
    const char *ab = strchr(arr, '[');
    if (!ab) return -1;

    /* Find matching ']' for presetArray */
    int depth = 0;
    const char *ae = NULL;
    for (const char *p = ab; *p; p++) {
        if (*p == '[') depth++;
        else if (*p == ']') {
            depth--;
            if (depth == 0) { ae = p; break; }
        }
    }
    if (!ae) return -1;

    /* Walk top-level objects {...} inside presetArray */
    PresetList tmp;
    memset(&tmp, 0, sizeof(tmp));
    const char *p = ab + 1;
    while (p < ae && tmp.count < MAX_PRESETS) {
        while (p < ae && *p != '{') p++;
        if (p >= ae) break;
        const char *ob = p;
        int od = 0;
        const char *oe = NULL;
        for (const char *q = ob; q < ae; q++) {
            if (*q == '{') od++;
            else if (*q == '}') {
                od--;
                if (od == 0) { oe = q; break; }
            }
        }
        if (!oe) break;

        /* Extract "id" (first "id" in preset object, outside settingArray) */
        const char *sa = strstr(ob, "\"settingArray\"");
        const char *limit = (sa && sa < oe) ? sa : oe;
        int pid = -1;
        const char *idp = strstr(ob, "\"id\"");
        if (idp && idp < limit) {
            const char *v = idp + 4;
            while (v < limit && (*v == ' ' || *v == ':' || *v == '\t')) v++;
            if (v < limit && isdigit((unsigned char)*v)) pid = (int)strtol(v, NULL, 10);
        }

        char lbl[10] = "VIDEO";
        const char *tp = strstr(ob, "\"titleId\"");
        if (tp && tp < oe) {
            const char *v = tp + 9;
            while (v < oe && (*v == ' ' || *v == ':' || *v == '\t')) v++;
            if (v < oe && *v == '"') {
                const char *ve = strchr(v + 1, '"');
                if (ve && ve < oe) {
                    char tname[64];
                    size_t tl = (size_t)(ve - (v + 1));
                    if (tl >= sizeof(tname)) tl = sizeof(tname) - 1;
                    memcpy(tname, v + 1, tl);
                    tname[tl] = '\0';
                    snprintf(lbl, sizeof(lbl), "%s", preset_title_from_str(tname));
                }
            } else if (v < oe && isdigit((unsigned char)*v)) {
                int tid = (int)strtol(v, NULL, 10);
                snprintf(lbl, sizeof(lbl), "%s", preset_title_from_id(tid));
            }
        }

        if (pid >= 0) {
            tmp.items[tmp.count].id = pid;
            snprintf(tmp.items[tmp.count].label, sizeof(tmp.items[tmp.count].label), "%s", lbl);
            tmp.count++;
        }
        p = oe + 1;
    }

    if (tmp.count > 0) {
        *pl = tmp;
        pl->last_fetch_ms = now_ms();
        return 0;
    }
    return -1;
}

static int find_preset_index(const PresetList *pl, int preset_id) {
    for (int i = 0; i < pl->count; i++) {
        if (pl->items[i].id == preset_id) return i;
    }
    return -1;
}

static int load_preset_id(int port, int preset_id) {
    char path[96];
    char resp[512];
    snprintf(path, sizeof(path), "/gopro/camera/presets/load?id=%d", preset_id);
    if (port <= 0) port = 80;
    return http_get_local(port, path, resp, sizeof(resp));
}

/* ---------------- GoPro state parsing ---------------- */
typedef struct {
    int ok;
    int recording;      /* status 8 */
    int busy;           /* status 10: system busy */
    int rec_sec;        /* status 13 */
    int batt_bars;      /* status 2 */
    int batt_pct;       /* status 70 */
    int sd_status;      /* status 33 */
    int rem_photos;     /* status 34 */
    int rem_vid_sec;    /* status 35 */
    int flat_mode;      /* status 89 (or 43) */
    int preset_group;   /* status 96: 1000=video, 1001=photo, 1002=timelapse */
    int active_preset;  /* status 97 */
    int vid_res;        /* settings 2 */
    int vid_fps;        /* settings 3 */
    int vid_lens;       /* settings 121 */
    int pho_lens;       /* settings 122 */
    int tl_lens;        /* settings 123 */
} CamState;

static int parse_json_section_int(const char *json, const char *section, const char *key, int defval) {
    char sec_pat[64];
    snprintf(sec_pat, sizeof(sec_pat), "\"%s\"", section);
    const char *s = strstr(json, sec_pat);
    if (!s) return defval;
    const char *brace = strchr(s, '{');
    if (!brace) return defval;
    const char *end = strchr(brace, '}');
    if (!end) return defval;

    char key_pat[32];
    snprintf(key_pat, sizeof(key_pat), "\"%s\"", key);
    const char *p = brace;
    size_t klen = strlen(key_pat);
    while ((p = strstr(p, key_pat)) != NULL && p < end) {
        const char *q = p + klen;
        while (q < end && (*q == ' ' || *q == '\t')) q++;
        if (q < end && *q == ':') {
            q++;
            while (q < end && (*q == ' ' || *q == '\t')) q++;
            if (q < end && (*q == '-' || isdigit((unsigned char)*q))) {
                return (int)strtol(q, NULL, 10);
            }
        }
        p += klen;
    }
    return defval;
}

static int fetch_cam_state(CamState *st, int *cached_port) {
    static char buf[32768];
    int ports[3];
    if (*cached_port > 0) {
        ports[0] = *cached_port;
        ports[1] = (*cached_port == 80) ? 8000 : 80;
        ports[2] = 8080;
    } else {
        ports[0] = 80;
        ports[1] = 8000;
        ports[2] = 8080;
    }

    int got = -1;
    for (int i = 0; i < 3; i++) {
        if (http_get_local(ports[i], "/gopro/camera/state", buf, sizeof(buf)) == 0 ||
            http_get_local(ports[i], "/gp/gpControl/status", buf, sizeof(buf)) == 0) {
            *cached_port = ports[i];
            got = 0;
            break;
        }
    }
    if (got != 0) {
        st->ok = 0;
        return -1;
    }

    st->ok            = 1;
    st->batt_bars     = parse_json_section_int(buf, "status", "2",  3);
    st->recording     = parse_json_section_int(buf, "status", "8",  0);
    st->busy          = parse_json_section_int(buf, "status", "10", 0);
    st->rec_sec       = parse_json_section_int(buf, "status", "13", 0);
    st->sd_status     = parse_json_section_int(buf, "status", "33", 0);
    st->rem_photos    = parse_json_section_int(buf, "status", "34", -1);
    st->rem_vid_sec   = parse_json_section_int(buf, "status", "35", -1);
    st->flat_mode     = parse_json_section_int(buf, "status", "89",
                        parse_json_section_int(buf, "status", "43", 12));
    st->batt_pct      = parse_json_section_int(buf, "status", "70", -1);
    st->preset_group  = parse_json_section_int(buf, "status", "96", -1);
    st->active_preset = parse_json_section_int(buf, "status", "97", -1);

    st->vid_res       = parse_json_section_int(buf, "settings", "2",   1);
    st->vid_fps       = parse_json_section_int(buf, "settings", "3",   5);
    st->vid_lens      = parse_json_section_int(buf, "settings", "121", 0);
    st->pho_lens      = parse_json_section_int(buf, "settings", "122", 101);
    st->tl_lens       = parse_json_section_int(buf, "settings", "123", 0);
    return 0;
}

static const char *res_str(int r) {
    switch (r) {
        case 100: return "5.3K";
        case 24:  return "5K";
        case 25:  return "5K43";
        case 26:  return "5.3K";
        case 1:   return "4K";
        case 18:  return "4K43";
        case 4:   return "2.7K";
        case 6:   return "2.7";
        case 9:   return "1080";
        default:  return "VID";
    }
}

static const char *fps_str(int f) {
    switch (f) {
        case 0:  return "240";
        case 1:  return "120";
        case 2:  return "100";
        case 5:  return "60";
        case 6:  return "50";
        case 8:  return "30";
        case 9:  return "25";
        case 10: return "24";
        case 13: return "200";
        default: return "";
    }
}

static const char *vid_lens_str(int l) {
    switch (l) {
        case 0: return "WIDE";
        case 2: return "NARR";
        case 3: return "SUPV";
        case 4: return "LIN";
        case 8: return "LIN+";
        default: return "";
    }
}

static const char *pho_lens_str(int l) {
    switch (l) {
        case 101: return "WIDE";
        case 102: return "LIN";
        case 100: return "NARR";
        case 19:  return "SUPV";
        case 0:   return "WIDE";
        case 4:   return "LIN";
        case 3:   return "SUPV";
        default:  return "WIDE";
    }
}

static int classify_mode(const CamState *st, const char **label_out) {
    switch (st->flat_mode) {
        case 12: *label_out = "VIDEO"; return 0;
        case 15: *label_out = "LOOP";  return 0;
        case 16: *label_out = "PHOTO"; return 1;
        case 17: *label_out = "PHOTO"; return 1;
        case 18: *label_out = "NIGHT"; return 1;
        case 19: *label_out = "BURST"; return 1;
        case 24: *label_out = "TWARP"; return 2;
        case 13: *label_out = "TLAPS"; return 2;
        case 20: *label_out = "TLPHO"; return 2;
        case 21: *label_out = "NLPHO"; return 2;
        case 26: *label_out = "NLVID"; return 2;
        default: break;
    }
    if (st->preset_group == 1001) { *label_out = "PHOTO"; return 1; }
    if (st->preset_group == 1002) { *label_out = "TLAPS"; return 2; }
    *label_out = "VIDEO";
    return 0;
}

static void render_lcd(const CamState *st, const PresetList *pl,
                       const char *banner_msg, uint8_t fb[LCD_BYTES]) {
    fb_clear(fb);

    if (!st->ok) {
        fb_rect(fb, 0, 0, LCD_W, 11, 1);
        fb_text_center(fb, 2, "GOPRO", 1, 0);
        fb_text_center(fb, 30, "SYNC..", 1, 1);
        return;
    }

    const char *mode_lbl = "VIDEO";
    int mtype = classify_mode(st, &mode_lbl);
    int pidx = (mtype == 0) ? find_preset_index(pl, st->active_preset) : -1;
    const char *hdr_lbl = (mtype == 0 && pidx >= 0) ? pl->items[pidx].label : mode_lbl;

    /* ---- TOP HEADER (ly = 0..11) ---- */
    if (st->recording) {
        fb_rect(fb, 0, 0, LCD_W, 11, 1);
        fb_text_center(fb, 2, "* REC", 1, 0);
    } else if (banner_msg && banner_msg[0]) {
        fb_rect(fb, 0, 0, LCD_W, 11, 1);
        fb_text_center(fb, 2, banner_msg, 1, 0);
    } else {
        if (mtype == 0)      fb_icon_video(fb, 2, 2, 1);
        else if (mtype == 1) fb_icon_photo(fb, 2, 2, 1);
        else                 fb_icon_clock(fb, 2, 2, 1);
        fb_text(fb, 14, 2, hdr_lbl, 1, 1);
        fb_hline(fb, 0, 11, LCD_W, 1);
    }

    /* ---- CENTER CONTENT (ly = 13..51) ---- */
    char line2[24] = "";

    if (st->recording) {
        /*
         * Remote 1's own firmware draws its large native MM:SS timer across ly=24..50
         * while recording. Keep ly=22..51 completely clear so there is ZERO overlap!
         */
        snprintf(line2, sizeof(line2), "%s %s", res_str(st->vid_res), fps_str(st->vid_fps));
        fb_text_center(fb, 14, line2, 1, 1);
    } else if (mtype == 0) {
        const char *r = res_str(st->vid_res);
        int sc = (strlen(r) <= 4) ? 2 : 1;
        fb_text_center(fb, (sc == 2) ? 16 : 20, r, sc, 1);
        snprintf(line2, sizeof(line2), "%s %s", fps_str(st->vid_fps), vid_lens_str(st->vid_lens));
        fb_text_center(fb, 34, line2, 1, 1);
        if (pidx >= 0 && pl->count >= 2) {
            fb_preset_dots(fb, 45, pidx, pl->count);
        }
    } else if (mtype == 1) {
        const char *big = (st->flat_mode == 18 || st->flat_mode == 19)
                              ? mode_lbl : pho_lens_str(st->pho_lens);
        int sc = (strlen(big) <= 4) ? 2 : 1;
        fb_text_center(fb, (sc == 2) ? 18 : 22, big, sc, 1);
        fb_text_center(fb, 38, "PHOTO", 1, 1);
    } else {
        const char *r = res_str(st->vid_res);
        int sc = (strlen(r) <= 4) ? 2 : 1;
        fb_text_center(fb, (sc == 2) ? 18 : 22, r, sc, 1);
        const char *l = vid_lens_str(st->tl_lens);
        fb_text_center(fb, 38, l[0] ? l : "AUTO", 1, 1);
    }

    /* ---- BOTTOM STATUS BAR (ly = 52..74) ---- */
    fb_hline(fb, 0, 52, LCD_W, 1);

    char sd_txt[20] = "";
    if (st->sd_status == 2) {
        snprintf(sd_txt, sizeof(sd_txt), "NO SD!");
    } else if (st->sd_status == 3) {
        snprintf(sd_txt, sizeof(sd_txt), "SD FULL!");
    } else if (mtype == 1 && st->rem_photos >= 0) {
        if (st->rem_photos > 9999) snprintf(sd_txt, sizeof(sd_txt), "9999+ P");
        else                       snprintf(sd_txt, sizeof(sd_txt), "%d P", st->rem_photos);
    } else if (st->rem_vid_sec >= 0) {
        int rm = st->rem_vid_sec / 60;
        if (rm >= 60) snprintf(sd_txt, sizeof(sd_txt), "%dH%02dM", rm / 60, rm % 60);
        else          snprintf(sd_txt, sizeof(sd_txt), "%dM", rm);
    }
    if (sd_txt[0]) fb_text(fb, 2, 55, sd_txt, 1, 1);

    char bat_txt[12] = "";
    if (st->batt_pct >= 0 && st->batt_pct <= 100) {
        snprintf(bat_txt, sizeof(bat_txt), "%d%%", st->batt_pct);
        fb_text(fb, 2, 65, bat_txt, 1, 1);
    }
    fb_battery(fb, 40, 65, st->batt_pct, st->batt_bars);
}

/* ---------------- Send 600-byte "LC" TLV to /to_udp ---------------- */
static int send_lc_to_udp(const uint8_t fb[LCD_BYTES]) {
    uint8_t msg[700];
    size_t pos = 4;

    msg[2] = 0x00;
    msg[3] = 0x06;

    msg[pos++] = 0x00; msg[pos++] = 0x00; msg[pos++] = 0x02; msg[pos++] = 0x41;
    msg[pos++] = 'L';  msg[pos++] = 'C';

    msg[pos++] = 0x00;
    msg[pos++] = (uint8_t)((LCD_BYTES >> 8) & 0xff);
    msg[pos++] = (uint8_t)(LCD_BYTES & 0xff);
    msg[pos++] = 0x42;
    memcpy(msg + pos, fb, LCD_BYTES);
    pos += LCD_BYTES;

    const char *src = "/to_gpnet";
    size_t slen = strlen(src);
    msg[pos++] = 0x00; msg[pos++] = 0x00; msg[pos++] = (uint8_t)slen; msg[pos++] = 0x44;
    memcpy(msg + pos, src, slen);
    pos += slen;

    const char *dst = "/to_udp";
    size_t dlen = strlen(dst);
    msg[pos++] = 0x00; msg[pos++] = 0x00; msg[pos++] = (uint8_t)dlen; msg[pos++] = 0x43;
    memcpy(msg + pos, dst, dlen);
    pos += dlen;

    msg[pos++] = 0x00; msg[pos++] = 0x00; msg[pos++] = 0x00; msg[pos++] = 0xee;

    msg[0] = (uint8_t)((pos >> 8) & 0xff);
    msg[1] = (uint8_t)(pos & 0xff);

    mqd_t mq = mq_open("/to_udp", O_WRONLY | O_NONBLOCK);
    if (mq == (mqd_t)-1) {
        if (g_verbose) fprintf(stderr, "mq_open(/to_udp) failed: %s\n", strerror(errno));
        return -1;
    }
    int rc = mq_send(mq, (const char *)msg, pos, 0);
    if (rc < 0 && g_verbose) {
        fprintf(stderr, "mq_send(/to_udp) failed: %s\n", strerror(errno));
    }
    mq_close(mq);
    return rc;
}

static void print_ascii_preview(const uint8_t fb[LCD_BYTES], const char *title) {
    printf("=== %s (60x75) ===\n", title);
    for (int py = LCD_H - 1; py >= 0; py -= 2) {
        putchar('|');
        for (int px = 0; px < LCD_W; px++) {
            int top = (fb[py * LCD_STRIDE + (px >> 3)] & (0x80u >> (px & 7))) ? 1 : 0;
            int bot = (py > 0 && (fb[(py - 1) * LCD_STRIDE + (px >> 3)] & (0x80u >> (px & 7)))) ? 1 : 0;
            if (top && bot)      printf("\xe2\x96\x88");
            else if (top)        printf("\xe2\x96\x80");
            else if (bot)        printf("\xe2\x96\x84");
            else                 putchar(' ');
        }
        printf("|\n");
    }
}

int main(int argc, char **argv) {
    int preview = 0;
    int once = 0;
    int dump_presets = 0;
    int interval_ms = 180;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--flipx") == 0) g_flipx = 1;
        else if (strcmp(argv[i], "--flipy") == 0) g_flipy = 1;
        else if (strcmp(argv[i], "--preview") == 0) preview = 1;
        else if (strcmp(argv[i], "--once") == 0) once = 1;
        else if (strcmp(argv[i], "--presets") == 0) dump_presets = 1;
        else if (strcmp(argv[i], "-v") == 0) g_verbose = 1;
        else if (strcmp(argv[i], "--ms") == 0 && i + 1 < argc) {
            interval_ms = atoi(argv[++i]);
            if (interval_ms < 100) interval_ms = 100;
        }
    }

    if (preview) {
        uint8_t fb[LCD_BYTES];
        PresetList pl = { .count = 4, .items = {
            {0, "STAND"}, {1, "ACTIV"}, {2, "CINEM"}, {6, "INDR"}
        }};
        CamState s1 = { .ok=1, .recording=0, .batt_pct=96, .batt_bars=4, .rem_vid_sec=3670,
                        .flat_mode=12, .preset_group=1000, .active_preset=6,
                        .vid_res=9, .vid_fps=8, .vid_lens=0 };
        render_lcd(&s1, &pl, NULL, fb);
        print_ascii_preview(fb, "VIDEO INDOOR 1080 30 (PRESET 4/4)");

        CamState s2 = s1; s2.recording = 1; s2.rec_sec = 7;
        render_lcd(&s2, &pl, NULL, fb);
        print_ascii_preview(fb, "VIDEO RECORDING (CLEAR MIDDLE FOR NATIVE TIMER)");

        CamState s3 = s1; s3.active_preset = 0; s3.vid_res = 1; s3.vid_fps = 5;
        render_lcd(&s3, &pl, "PRST 1/4", fb);
        print_ascii_preview(fb, "PRESET SWITCHED BANNER");
        return 0;
    }

    if (dump_presets) {
        PresetList pl;
        memset(&pl, 0, sizeof(pl));
        int port = 80;
        if (fetch_video_presets(port, &pl) != 0) port = 8000, fetch_video_presets(port, &pl);
        printf("Found %d video presets (port=%d):\n", pl.count, port);
        for (int i = 0; i < pl.count; i++) {
            printf("  [%d] id=%d label=%s\n", i, pl.items[i].id, pl.items[i].label);
        }
        return 0;
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);

    uint8_t fb[LCD_BYTES], prev_fb[LCD_BYTES];
    memset(prev_fb, 0xaa, sizeof(prev_fb));
    PresetList pl;
    memset(&pl, 0, sizeof(pl));
    int cached_port = 0;
    int ticks_since_send = 0;
    int resend_ticks = 3000 / interval_ms;
    if (resend_ticks < 2) resend_ticks = 2;

    /* Quick 3x Mode-loop preset cycler:
     *   Triggers when:
     *     (A) mtype transitions VIDEO (0) -> non-VIDEO (1/2) -> VIDEO (0) within 8000ms (idle), OR
     *     (B) /tmp/messages sees >= 3 "PW%02" Remote Mode presses within 6000ms and camera lands in VIDEO.
     *   When triggered: waits for status["10"] (busy) == 0, then loads next Video preset with retries!
     */
    int left_video = 0;
    int prev_mtype = -1;
    long long left_video_ms = 0;
    long long last_switch_ms = 0;
    char banner_msg[16] = "";
    long long banner_until_ms = 0;

    /* Tail /tmp/messages for PW%02 button presses */
    long msg_offset = -1;
    long long pw_times[4] = {0, 0, 0, 0};
    int pw_count = 0;
    {
        FILE *mf = fopen("/tmp/messages", "r");
        if (mf) {
            fseek(mf, 0, SEEK_END);
            msg_offset = ftell(mf);
            fclose(mf);
        }
    }

    while (g_running) {
        CamState st;
        memset(&st, 0, sizeof(st));
        fetch_cam_state(&st, &cached_port);

        long long t = now_ms();
        if (st.ok && (pl.count == 0 || (t - pl.last_fetch_ms) > 60000LL)) {
            fetch_video_presets(cached_port, &pl);
        }

        /* Check /tmp/messages for new PW%02 presses from Remote 1 */
        {
            FILE *mf = fopen("/tmp/messages", "r");
            if (mf) {
                fseek(mf, 0, SEEK_END);
                long sz = ftell(mf);
                if (msg_offset < 0 || sz < msg_offset) msg_offset = sz;
                if (sz > msg_offset) {
                    fseek(mf, msg_offset, SEEK_SET);
                    char line[256];
                    while (fgets(line, sizeof(line), mf)) {
                        if (strstr(line, ":PW%02") != NULL) {
                            if (pw_count < 4) {
                                pw_times[pw_count++] = t;
                            } else {
                                pw_times[0] = pw_times[1];
                                pw_times[1] = pw_times[2];
                                pw_times[2] = pw_times[3];
                                pw_times[3] = t;
                            }
                        }
                    }
                    msg_offset = ftell(mf);
                }
                fclose(mf);
            }
        }

        /* Detect 3x Mode tap / full VIDEO -> non-VIDEO -> VIDEO loop */
        int want_next_preset = 0;
        if (st.ok && !st.recording && pl.count >= 2) {
            const char *dummy_lbl = NULL;
            int mtype = classify_mode(&st, &dummy_lbl);

            /* Detector A: mtype 0 -> non-0 -> 0 within 8s */
            if (prev_mtype != -1 && mtype != prev_mtype) {
                if (prev_mtype == 0 && mtype != 0) {
                    left_video = 1;
                    left_video_ms = t;
                } else if (left_video && mtype == 0) {
                    if ((t - left_video_ms) <= 8000LL && (t - last_switch_ms) > 1500LL) {
                        want_next_preset = 1;
                    }
                    left_video = 0;
                }
            }
            if (left_video && (t - left_video_ms) > 8500LL) {
                left_video = 0;
            }
            prev_mtype = mtype;

            /* Detector B: 3x PW%02 in /tmp/messages within 6s while now in VIDEO */
            if (!want_next_preset && mtype == 0 && pw_count >= 3 && (t - last_switch_ms) > 1500LL) {
                long long oldest = pw_times[pw_count - 3];
                if ((t - oldest) <= 6000LL) {
                    want_next_preset = 1;
                }
            }

            if (want_next_preset) {
                pw_count = 0;
                left_video = 0;
                last_switch_ms = t;

                /* Wait for HERO10 to finish switching back to VIDEO (busy == 0) */
                for (int w = 0; w < 15; w++) {
                    if (!st.busy && st.preset_group == 1000) break;
                    usleep(150000);
                    fetch_cam_state(&st, &cached_port);
                }

                int cur = find_preset_index(&pl, st.active_preset);
                int nxt = (cur >= 0) ? ((cur + 1) % pl.count) : 0;
                int nxt_id = pl.items[nxt].id;

                /* Retry presets/load up to 5 times until active_preset changes */
                int switched = 0;
                for (int attempt = 0; attempt < 5; attempt++) {
                    load_preset_id(cached_port, nxt_id);
                    usleep(250000);
                    fetch_cam_state(&st, &cached_port);
                    if (st.active_preset == nxt_id) {
                        switched = 1;
                        break;
                    }
                }
                if (switched) {
                    snprintf(banner_msg, sizeof(banner_msg), "PRST %d/%d", nxt + 1, pl.count);
                    banner_until_ms = now_ms() + 2500LL;
                }
                if (g_verbose) {
                    fprintf(stderr, "preset cycle -> id=%d (%s) switched=%d\n",
                            nxt_id, pl.items[nxt].label, switched);
                }
            }
        } else if (st.recording) {
            left_video = 0;
            pw_count = 0;
        }

        const char *active_banner = (t < banner_until_ms) ? banner_msg : NULL;
        render_lcd(&st, &pl, active_banner, fb);

        if (memcmp(fb, prev_fb, LCD_BYTES) != 0 || ticks_since_send >= resend_ticks) {
            if (send_lc_to_udp(fb) == 0) {
                memcpy(prev_fb, fb, LCD_BYTES);
                ticks_since_send = 0;
                if (g_verbose) {
                    fprintf(stderr, "sent LC ok=%d rec=%d grp=%d prst=%d mode=%d res=%d fps=%d bat=%d%%\n",
                            st.ok, st.recording, st.preset_group, st.active_preset,
                            st.flat_mode, st.vid_res, st.vid_fps, st.batt_pct);
                }
            }
        } else {
            ticks_since_send++;
        }

        if (once) break;
        usleep((useconds_t)interval_ms * 1000u);
    }

    return 0;
}
