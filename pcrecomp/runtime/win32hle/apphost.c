/*
 * apphost.c - a lifted Win32 game's whole host on win32hle. See apphost.h.
 *
 * What it does, in order: read the options; map C:\ (the game), D:\ (the CD)
 * and the writes overlay; seed the registry; open the window; register the
 * port's shims and then win32hle's; map and bind the rebased exe; run its
 * entry on this thread. Beside it: a crash report on any fault (the guest
 * address when the fault is in guest memory, the lifted function, the last
 * import, the last indirect calls, a native backtrace), a watchdog, and
 * screenshots, keys, clicks and a quit, for a script to drive a run with: at
 * set times, or as lines come into a file (--control).
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <execinfo.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>
#include "apphost.h"
#include "host.h"

int hle_cdrom_mount(char letter, const char *disc_dir);   /* cdrom.c */

const apphost_game *apphost;
char apphost_game_dir[1024], apphost_cd_dir[1024], apphost_own_dir[1024];
static char g_rebased[1024] = "work/rebased";
static char g_data_dir[1024];
static char g_crash_log[1200];
static int  g_lenient_bind = 1, g_dry, g_unanswered;

/* ---------------------------------------------------------------- the picture */

static int frame_rgb(uint8_t **out, int *w, int *h) {
    const uint8_t *px;
    const uint32_t *pal = NULL;
    int pitch, bpp;
    unsigned seq;
    if (!hle_dd_frame(&px, w, h, &pitch, &bpp, &pal, &seq) && !hle_gdi_window_frame(&px, w, h, &pitch, &bpp, &seq))
        return 0;
    if (*w <= 0 || *h <= 0) return 0;
    uint8_t *rgb = malloc((size_t)*w * *h * 3);
    if (!rgb) return 0;
    for (int y = 0; y < *h; y++)
        for (int x = 0; x < *w; x++) {
            const uint8_t *row = px + (size_t)y * pitch;
            uint32_t r, g, b;
            if (bpp == 16) {
                uint16_t v = ((const uint16_t *)row)[x];                     /* RGB 565 */
                r = v >> 11 & 31, g = v >> 5 & 63, b = v & 31;
                r = r << 3 | r >> 2, g = g << 2 | g >> 4, b = b << 3 | b >> 2;
            } else if (bpp == 8) {
                uint32_t e = pal ? pal[row[x]] : 0;                          /* PALETTEENTRY r, g, b */
                r = e & 0xFF, g = e >> 8 & 0xFF, b = e >> 16 & 0xFF;
            } else if (bpp == 24) {
                r = row[x * 3 + 2], g = row[x * 3 + 1], b = row[x * 3];
            } else {
                uint32_t v = ((const uint32_t *)row)[x];
                r = v >> 16 & 0xFF, g = v >> 8 & 0xFF, b = v & 0xFF;
            }
            uint8_t *o = rgb + ((size_t)y * *w + x) * 3;
            o[0] = (uint8_t)r, o[1] = (uint8_t)g, o[2] = (uint8_t)b;
        }
    *out = rgb;
    return 1;
}

static void put32be(uint8_t *p, uint32_t v) { p[0] = v >> 24, p[1] = v >> 16, p[2] = v >> 8, p[3] = (uint8_t)v; }
static void png_chunk(FILE *f, const char *type, const uint8_t *data, uint32_t n) {
    uint8_t hdr[8];
    put32be(hdr, n);
    memcpy(hdr + 4, type, 4);
    fwrite(hdr, 1, 8, f);
    if (n) fwrite(data, 1, n, f);
    uLong crc = crc32(0, (const Bytef *)type, 4);
    if (n) crc = crc32(crc, data, n);
    uint8_t c[4];
    put32be(c, (uint32_t)crc);
    fwrite(c, 1, 4, f);
}

/* The picture now, as a .png (or a .bmp, by the file's name). */
int apphost_frame_bmp(const char *file) {
    uint8_t *rgb;
    int w, h;
    if (!frame_rgb(&rgb, &w, &h)) return 0;
    FILE *f = fopen(file, "wb");
    if (!f) { free(rgb); return 0; }
    const char *dot = strrchr(file, '.');
    if (dot && !strcasecmp(dot, ".png")) {
        size_t raw_n = (size_t)h * (1 + (size_t)w * 3);
        uint8_t *raw = malloc(raw_n);
        uLongf z_n = compressBound((uLong)raw_n);
        uint8_t *z = malloc(z_n);
        for (int y = 0; y < h; y++) {
            raw[(size_t)y * (1 + (size_t)w * 3)] = 0;                       /* filter: none */
            memcpy(raw + (size_t)y * (1 + (size_t)w * 3) + 1, rgb + (size_t)y * w * 3, (size_t)w * 3);
        }
        compress2(z, &z_n, raw, (uLong)raw_n, 6);
        static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
        uint8_t ihdr[13];
        put32be(ihdr, (uint32_t)w), put32be(ihdr + 4, (uint32_t)h);
        ihdr[8] = 8, ihdr[9] = 2, ihdr[10] = ihdr[11] = ihdr[12] = 0;       /* 8-bit RGB */
        fwrite(sig, 1, 8, f);
        png_chunk(f, "IHDR", ihdr, 13);
        png_chunk(f, "IDAT", z, (uint32_t)z_n);
        png_chunk(f, "IEND", NULL, 0);
        free(raw), free(z);
    } else {
        uint32_t stride = ((uint32_t)w * 3 + 3) & ~3u, size = stride * (uint32_t)h;
        uint8_t hdr[54] = { 'B', 'M' };
        #define LE32(p, v) ((p)[0] = (uint8_t)(v), (p)[1] = (uint8_t)((v) >> 8), (p)[2] = (uint8_t)((v) >> 16), (p)[3] = (uint8_t)((v) >> 24))
        LE32(hdr + 2, 54 + size); LE32(hdr + 10, 54); LE32(hdr + 14, 40); LE32(hdr + 18, (uint32_t)w); LE32(hdr + 22, (uint32_t)h);
        hdr[26] = 1, hdr[28] = 24;
        LE32(hdr + 34, size);
        fwrite(hdr, 1, 54, f);
        uint8_t *row = calloc(1, stride);
        for (int y = h - 1; y >= 0; y--) {
            for (int x = 0; x < w; x++) {
                const uint8_t *p = rgb + ((size_t)y * w + x) * 3;
                row[x * 3] = p[2], row[x * 3 + 1] = p[1], row[x * 3 + 2] = p[0];
            }
            fwrite(row, 1, stride, f);
        }
        free(row);
    }
    fclose(f);
    free(rgb);
    return 1;
}

/* ------------------------------------------------------- timed test events */

enum { EV_SHOT = 1, EV_KEY, EV_CLICK, EV_QUIT };
typedef struct { double at; int kind; int a, b; char file[1024]; } event_t;
static event_t g_ev[64];
static int g_nev;
static double g_t0;
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void sleep_until(double at) {
    double d = g_t0 + at - now_s();
    if (d > 0) { struct timespec t = { (time_t)d, (long)((d - (time_t)d) * 1e9) }; nanosleep(&t, NULL); }
}
static void sleep_ms(int ms) { struct timespec t = { ms / 1000, (ms % 1000) * 1000000L }; nanosleep(&t, NULL); }

/* A Windows virtual key's scan code (set 1), for the keys a test presses. */
static uint32_t vk_scan(uint32_t vk) {
    static const struct { uint8_t vk, sc; } t[] = {
        { 0x08, 0x0E }, { 0x09, 0x0F }, { 0x0D, 0x1C }, { 0x10, 0x2A }, { 0x11, 0x1D }, { 0x12, 0x38 }, { 0x1B, 0x01 },
        { 0x20, 0x39 }, { 0x25, 0x4B }, { 0x26, 0x48 }, { 0x27, 0x4D }, { 0x28, 0x50 },
        { 0x70, 0x3B }, { 0x71, 0x3C }, { 0x72, 0x3D }, { 0x73, 0x3E }, { 0x74, 0x3F }, { 0x75, 0x40 }, { 0x76, 0x41 },
        { 0x77, 0x42 }, { 0x78, 0x43 }, { 0x79, 0x44 }, { 0x7A, 0x57 }, { 0x7B, 0x58 },
        { 0xBC, 0x33 }, { 0xBD, 0x0C }, { 0xBE, 0x34 }, { 0xBF, 0x35 },      /* , - . / */
    };
    static const char *row1 = "QWERTYUIOP", *row2 = "ASDFGHJKL", *row3 = "ZXCVBNM";
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) if (t[i].vk == vk) return t[i].sc;
    if (vk >= '1' && vk <= '9') return 0x02 + (vk - '1');
    if (vk == '0') return 0x0B;
    const char *p;
    if (vk >= 'A' && vk <= 'Z') {
        if ((p = strchr(row1, (int)vk))) return 0x10 + (uint32_t)(p - row1);
        if ((p = strchr(row2, (int)vk))) return 0x1E + (uint32_t)(p - row2);
        if ((p = strchr(row3, (int)vk))) return 0x2C + (uint32_t)(p - row3);
    }
    return 0;
}
static uint32_t parse_vk(const char *s) {
    static const struct { const char *n; uint32_t vk; } t[] = {
        { "enter", 0x0D }, { "return", 0x0D }, { "esc", 0x1B }, { "escape", 0x1B }, { "space", 0x20 }, { "tab", 0x09 },
        { "left", 0x25 }, { "up", 0x26 }, { "right", 0x27 }, { "down", 0x28 }, { "backspace", 0x08 },
        { "shift", 0x10 }, { "ctrl", 0x11 }, { "alt", 0x12 },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) if (!strcasecmp(s, t[i].n)) return t[i].vk;
    if ((s[0] == 'F' || s[0] == 'f') && s[1] >= '1' && s[1] <= '9') return 0x70 + (uint32_t)atoi(s + 1) - 1;
    if (strlen(s) == 1 && ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= '0' && s[0] <= '9'))) return (uint32_t)s[0];
    if (strlen(s) == 1 && s[0] >= 'a' && s[0] <= 'z') return (uint32_t)(s[0] - 32);
    return (uint32_t)strtoul(s, NULL, 0);
}

/* What a test does to the game. The waits are the Windows host's
 * (commandos-recomp/src/runtime/host.c): a game that looks at its input once
 * a frame, 20 times a second, sees each step. */
static void test_key(uint32_t vk) {
    uint32_t sc = vk_scan(vk);
    mach_enter(); hle_input_key(1, vk, sc); mach_leave();
    sleep_ms(80);
    mach_enter(); hle_input_key(0, vk, sc); mach_leave();
}
static void test_type(const char *s) {                   /* each letter as its key, unshifted */
    for (; *s; s++) {
        static const char chars[] = " ,-./";
        static const uint8_t vks[] = { 0x20, 0xBC, 0xBD, 0xBE, 0xBF };
        const char one[2] = { *s, 0 }, *p = strchr(chars, *s);
        uint32_t vk = p ? vks[p - chars] : (*s >= '0' && *s <= '9') || ((*s | 32) >= 'a' && (*s | 32) <= 'z') ? parse_vk(one) : 0;
        if (!vk) continue;
        test_key(vk);
        sleep_ms(80);
    }
}
static void test_mouse(uint32_t message, int x, int y) { mach_enter(); hle_input_mouse(message, x, y); mach_leave(); }
static void test_press(uint32_t down, int x, int y) {
    test_mouse(0x0200, x, y);                                                              /* WM_MOUSEMOVE */
    sleep_ms(200);
    test_mouse(down, x, y);
    sleep_ms(120);
    test_mouse(down + 1, x, y);
}
/* The left button held from the first point to the last, twelve small steps between two of them. */
static void test_drag(const char *points) {
    int x, y, nx, ny, n;
    if (sscanf(points, "%d %d%n", &x, &y, &n) != 2) return;
    test_mouse(0x0200, x, y);
    sleep_ms(200);
    test_mouse(0x0201, x, y);
    for (points += n; sscanf(points, "%d %d%n", &nx, &ny, &n) == 2; points += n, x = nx, y = ny)
        for (int i = 1; i <= 12; i++) sleep_ms(16), test_mouse(0x0200, x + (nx - x) * i / 12, y + (ny - y) * i / 12);
    sleep_ms(60);
    test_mouse(0x0202, x, y);
}
static void test_click(int x, int y) { test_press(0x0201, x, y); }                        /* WM_LBUTTONDOWN, UP */
static void test_shot(double at, const char *file) {
    mach_enter();
    int ok = apphost_frame_bmp(file);
    mach_leave();
    fprintf(stderr, "[apphost] %.1f s: %s %s\n", at, ok ? "picture ->" : "no picture yet for", file);
}

/* --control FILE: a test drives the running game by adding lines to FILE:
 * "move X Y", "click X Y", "rclick X Y" (the right button), "drag X Y X Y ..." (the
 * left button held along the way; "hold X Y" and "drop X Y": its two ends), "key KEY",
 * "down KEY", "up KEY", "type TEXT", "shot FILE", "shown FILE" (the window as it is, scaled: a .bmp),
 * "quit". Those go straight to the game. "point X Y" is as if the desktop's pointer
 * were there, counted from the window's corner in its points, and "tap" the left
 * button there: through the window, so what is outside the picture can be tried and the
 * real mouse stays free. On a Mac "press KEYS" is a key as the window gets it
 * (F12, Cmd+,) and "bar MENU/ITEM" a click in the top bar. */
static char g_control[1024];
static void *control_thread(void *arg) {
    (void)arg;
    static char line[1100];
    long pos = 0;
    for (;; sleep_ms(50)) {
        struct stat st;
        int x, y;
        FILE *f = stat(g_control, &st) == 0 && st.st_size > pos ? fopen(g_control, "rb") : NULL;
        if (!f) continue;
        fseek(f, pos, SEEK_SET);
        while (fgets(line, sizeof line, f) && strchr(line, '\n')) {
            pos = ftell(f);
            line[strcspn(line, "\r\n")] = 0;
            double at = now_s() - g_t0;
            if (!strncmp(line, "shot ", 5)) { test_shot(at, line + 5); continue; }
            if (!strncmp(line, "shown ", 6)) { hle_screen_shown(line + 6); continue; }
            fprintf(stderr, "[apphost] %.1f s: %s\n", at, line);
            if (sscanf(line, "click %d %d", &x, &y) == 2) test_click(x, y);
            else if (sscanf(line, "rclick %d %d", &x, &y) == 2) test_press(0x0204, x, y);
            else if (sscanf(line, "move %d %d", &x, &y) == 2) test_mouse(0x0200, x, y);
            else if (sscanf(line, "hold %d %d", &x, &y) == 2) test_mouse(0x0200, x, y), sleep_ms(200), test_mouse(0x0201, x, y);
            else if (sscanf(line, "drop %d %d", &x, &y) == 2) test_mouse(0x0200, x, y), sleep_ms(60), test_mouse(0x0202, x, y);
            else if (!strncmp(line, "drag ", 5)) test_drag(line + 5);
            else if (sscanf(line, "point %d %d", &x, &y) == 2) hle_screen_point(x, y);
            else if (!strcmp(line, "tap")) hle_screen_tap(1), sleep_ms(120), hle_screen_tap(0);
            else if (!strncmp(line, "key ", 4)) test_key(parse_vk(line + 4));
            else if (!strncmp(line, "down ", 5) || !strncmp(line, "up ", 3)) {
                uint32_t vk = parse_vk(strchr(line, ' ') + 1);
                mach_enter(); hle_input_key(line[0] == 'd', vk, vk_scan(vk)); mach_leave();
            }
            else if (!strncmp(line, "type ", 5)) test_type(line + 5);
            else if (!strcmp(line, "quit")) hle_exit(0);
#ifdef __APPLE__
            else if (!strncmp(line, "press ", 6)) hle_menubar_press(line + 6);
            else if (!strncmp(line, "bar ", 4)) hle_menubar_click(line + 4);
#endif
        }
        fclose(f);
    }
    return NULL;
}

static int ev_cmp(const void *a, const void *b) {
    double d = ((const event_t *)a)->at - ((const event_t *)b)->at;
    return d < 0 ? -1 : d > 0;
}
static void *events_thread(void *arg) {
    (void)arg;
    qsort(g_ev, (size_t)g_nev, sizeof g_ev[0], ev_cmp);
    for (int i = 0; i < g_nev; i++) {
        event_t *e = &g_ev[i];
        sleep_until(e->at);
        switch (e->kind) {
        case EV_SHOT:
            test_shot(e->at, e->file);
            break;
        case EV_KEY:
            test_key((uint32_t)e->a);
            fprintf(stderr, "[apphost] %.1f s: key vk 0x%02X\n", e->at, e->a);
            break;
        case EV_CLICK:
            test_click(e->a, e->b);
            fprintf(stderr, "[apphost] %.1f s: click %d,%d\n", e->at, e->a, e->b);
            break;
        case EV_QUIT:
            fprintf(stderr, "[apphost] %.1f s: quit (--quit)\n", e->at);
            hle_exit(0);
        }
    }
    return NULL;
}

/* --------------------------------------------------------------- reports */

static void report_where(FILE *f) {
    const char *imp = g_cur_import ? g_cur_import : "(none)";
    fprintf(f, "  in lifted sub_%08X, last import %s\n", g_cur_func, imp);
    fprintf(f, "  eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X ebp=%08X esp=%08X\n",
            g_eax, g_ebx, g_ecx, g_edx, g_esi, g_edi, g_ebp, g_esp);
    fprintf(f, "  last indirect calls (newest first):\n");
    for (uint32_t i = 1; i <= 12 && i <= g_icall_trace_idx; i++) {
        uint32_t k = (g_icall_trace_idx - i) & (ICALL_TRACE_SIZE - 1);
        const char *nm = hle_name(g_icall_trace[k]);
        fprintf(f, "    0x%08X from sub_%08X %s\n", g_icall_trace[k], g_icall_from[k], nm ? nm : "");
    }
}

static unsigned g_watchdog_s;
static void *watchdog_thread(void *arg) {
    (void)arg;
    sleep_until(g_watchdog_s);
    fprintf(stderr, "\n[watchdog] %u s:\n", g_watchdog_s);
    report_where(stderr);
    fflush(stderr);
    _exit(4);
    return NULL;
}

static void crash(int sig, siginfo_t *si, void *uc) {
    (void)uc;
    static volatile sig_atomic_t once;
    if (once++) _exit(3);
    uintptr_t at = (uintptr_t)si->si_addr, base = (uintptr_t)g_mem_base;
    FILE *outs[2] = { stderr, g_crash_log[0] ? fopen(g_crash_log, "w") : NULL };
    for (int k = 0; k < 2; k++) {
        FILE *f = outs[k];
        if (!f) continue;
        fprintf(f, "\n=== %s at %p ===\n", strsignal(sig), (void *)at);
        if (at - base < 0x100000000ull) fprintf(f, "  that is guest address 0x%08X\n", (uint32_t)(at - base));
        report_where(f);
        fprintf(f, "  native stack:\n");
        fflush(f);
        void *bt[32];
        int n = backtrace(bt, 32);
        backtrace_symbols_fd(bt, n, fileno(f));
        fflush(f);
    }
    if (outs[1]) { fclose(outs[1]); fprintf(stderr, "  (written to %s)\n", g_crash_log); }
    _exit(3);
}

static void crash_handlers(void) {
    static uint8_t alt[256 << 10];
    stack_t ss = { .ss_sp = alt, .ss_size = sizeof alt, .ss_flags = 0 };
    sigaltstack(&ss, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = crash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP };
    for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++) sigaction(sigs[i], &sa, NULL);
}

/* The resolver: an import win32hle (or the port) answers, or a stub that
 * stops the run naming it when the game first calls it. Each is listed. */
static uint32_t resolve(const char *name) {
    uint32_t va = hle_resolve(name);
    if (va) return va;
    g_unanswered++;
    fprintf(stderr, "[bind] not answered: %s\n", name);
    return g_lenient_bind ? hle_resolve_or_stub(name) : 0;
}

/* ------------------------------------------------------------------ main */

static void usage(const char *prog) {
    fprintf(stderr,
            "usage: %s [options]\n"
            "  --game DIR        the game's folder, C:\\ (default: game)\n"
            "  --cd DIR          a disc folder (tools/macport/disc.py) as the CD, D:\\\n"
            "  --data DIR        everything the game writes goes here; its folder stays as it was\n"
            "  --rebased DIR     where tools/rebase.py put the exe (default: work/rebased)\n"
            "  --fullscreen | --headless | --scale sharp|smooth|crt|nearest|integer|fsr | --look natural|vivid\n"
            "  --strict          stop at the bind if an import is not answered\n"
            "  --dry             map and bind, list what is not answered, and stop\n"
            "  --trace           log every import called\n"
            "  --watchdog S      after S seconds, say where the game is and stop\n"
            "  --shot S FILE     the picture at S seconds, .png or .bmp (repeatable)\n"
            "  --key S KEY       press KEY at S seconds: enter, esc, space, f1, a, 0x0D ... (repeatable)\n"
            "  --click S X Y     click the game's screen at X,Y at S seconds (repeatable)\n"
            "  --quit S          end the run at S seconds\n"
            "  --control FILE    do what is added to FILE, a line each: move X Y, click X Y, drag X Y X Y ..., key KEY,\n"
            "                    type TEXT, shot FILE, shown FILE (the window, scaled), press KEYS (on a Mac, a key as the\n"
            "                    window gets it: F12, Cmd+,), bar MENU/ITEM (its top bar), quit\n%s%s",
            prog, apphost->usage ? apphost->usage : "", apphost->usage ? "\n" : "");
}

/* ------------------------------------------------ the picture's settings */

/* A word in the window's title, for a while. */
static uint32_t g_note_until;
static void title_note(const char *note, uint32_t ms) {
    char t[256];
    snprintf(t, sizeof t, "%s - %s", apphost->title, note);
    hle_screen_title(t);
    g_note_until = hle_ticks_ms() + ms;
}

/* How the player left the window, for the next start: <id>.window, beside the
 * registry. The options come first, then this, then the port's own choice of
 * scaling. A port's own settings (apphost_set) are lines of the same file. */
static char g_window_file[1200];
static struct { char name[16], value[48]; } g_own[8];
static int g_own_n;
static void window_write(const char *scale, int fullscreen) {
    FILE *f = fopen(g_window_file, "w");
    if (!f) return;
    fprintf(f, "scale=%s\nfullscreen=%d\nvivid=%d\n", scale, fullscreen, hle_screen_is_vivid());
    for (int i = 0; i < g_own_n; i++) fprintf(f, "%s=%s\n", g_own[i].name, g_own[i].value);
    fclose(f);
}
static void window_changed(const char *scale, int bars, int fullscreen) {
    (void)bars;
    char now[64];
    snprintf(now, sizeof now, "%s%s", scale, hle_screen_is_vivid() ? ", vivid" : "");
    title_note(now, 2000);
    fprintf(stderr, "[apphost] the picture: %s%s\n", now, fullscreen ? ", full screen" : "");
    window_write(scale, fullscreen);
}
const char *apphost_setting(const char *name) {
    for (int i = 0; i < g_own_n; i++) if (!strcmp(g_own[i].name, name)) return g_own[i].value;
    return NULL;
}
static void own_set(const char *name, const char *value) {
    int i = 0;
    while (i < g_own_n && strcmp(g_own[i].name, name)) i++;
    if (i == (int)(sizeof g_own / sizeof *g_own)) return;
    if (i == g_own_n) snprintf(g_own[g_own_n++].name, sizeof g_own->name, "%s", name);
    snprintf(g_own[i].value, sizeof g_own->value, "%s", value);
}
void apphost_set(const char *name, const char *value) {
    int full;
    const char *scale = hle_screen_settings(NULL, &full);
    own_set(name, value);
    window_write(scale, full);
}
void apphost_note(const char *note) { title_note(note, 4000); }
static void window_as_left(const char *scale, const char *look, int *fullscreen) {
    char line[80], left[32] = "";
    FILE *f = fopen(g_window_file, "r");
    while (f && fgets(line, sizeof line, f)) {
        char *value = strchr(line, '=');
        if (!value) continue;
        line[strcspn(line, "\r\n")] = 0, *value++ = 0;
        if (!strcmp(line, "scale")) snprintf(left, sizeof left, "%s", value);
        else if (!strcmp(line, "fullscreen")) *fullscreen |= atoi(value) == 1;
        else if (!strcmp(line, "vivid")) hle_screen_vivid(atoi(value) == 1);
        else own_set(line, value);
    }
    if (f) fclose(f);
    if (look) hle_screen_vivid(!strcmp(look, "vivid"));
    if (scale && !hle_screen_scale(scale)) fprintf(stderr, "[apphost] --scale %s: unknown\n", scale);
    if (!scale && !hle_screen_scale(left) && apphost->scale) hle_screen_scale(apphost->scale);
    hle_screen_settings_hook = window_changed;
}

/* The menu the Windows presenter opens on F10, with its names (present.c). On a
 * Mac F10 is the mute key, F11 shows the desktop and both want fn, so there it
 * is on Cmd+comma too, and in the top bar (menubar.m). */
enum { PIC_MENU = 1, PIC_VIVID, PIC_FULL, PIC_LET_GO, PIC_SCALE };   /* PIC_SCALE + i: k_scales[i] */
static const char *const k_scales[] = { "sharp", "smooth", "crt", "nearest", "integer", "fsr" };
static hle_menu_item_t g_scales[] = {
    { "Sharp (crisp pixels, smooth edges)", NULL, PIC_SCALE }, { "Smooth", NULL, PIC_SCALE + 1 }, { "CRT", NULL, PIC_SCALE + 2 },
    { "Nearest", NULL, PIC_SCALE + 3 }, { "Integer (whole multiples)", NULL, PIC_SCALE + 4 },
#ifdef __APPLE__
    { "FSR (smart upscaling)", NULL, PIC_SCALE + 5 },
#endif
};
#define N_SCALES ((int)(sizeof g_scales / sizeof *g_scales))
#ifdef __APPLE__
#define KEYS_MENU "Cmd+comma"
#define KEYS_FULL "Ctrl+Cmd+F"
#define KEYS_LET_GO "Ctrl+Cmd"
#else
#define KEYS_MENU "F10"
#define KEYS_FULL "F11"
#define KEYS_LET_GO "Ctrl+Super"
#endif
static hle_menu_item_t g_picture[3 + 8 + 2] = {          /* the port's own lines follow (picture_ready) */
    { "Scaling", "F12", 0, 0, g_scales, N_SCALES }, { "Vivid color", "F9", PIC_VIVID }, { "Full screen", KEYS_FULL, PIC_FULL },
};
static int g_picture_n = 3;
static void picture_checks(void) {
    const char *scale = hle_screen_settings(NULL, &g_picture[2].checked);
    for (int i = 0; i < N_SCALES; i++) g_scales[i].checked = !strcmp(scale, k_scales[i]);
    g_picture[1].checked = hle_screen_is_vivid();
}
static void picture_chosen(int id) {
    int bars, full;
    const char *scale = hle_screen_settings(&bars, &full);
    if (id == PIC_MENU) {                                /* again: closed */
        picture_checks();
        hle_screen_menu(g_picture, hle_screen_menu_open() ? 0 : g_picture_n, picture_chosen);
    }
    else if (id >= APPHOST_MENU) { if (apphost->menu_chosen) apphost->menu_chosen(id); }
    else if (id == PIC_LET_GO) hle_screen_let_go();
    else if (id == PIC_FULL) hle_screen_fullscreen(!full);
    else {
        if (id == PIC_VIVID) hle_screen_vivid(!hle_screen_is_vivid());
        else hle_screen_scale(scale = k_scales[id - PIC_SCALE]);
        window_changed(scale, bars, full);
    }
}
static int picture_key(int scancode, int down) {         /* SDL's F9 and F10 */
    int id = scancode == 66 ? PIC_VIVID : scancode == 67 ? PIC_MENU : 0;
    if (id && down) picture_chosen(id);
    return id != 0;
}
static void picture_poll(void) {
#ifdef __APPLE__
    int id = hle_menubar_picked();
    if (id) picture_chosen(id);
#endif
    if (g_note_until && (int32_t)(hle_ticks_ms() - g_note_until) >= 0) g_note_until = 0, hle_screen_title(apphost->title);
}
static void picture_ready(void) {
    for (int i = 0; i < apphost->menu_n && i < 8; i++) g_picture[g_picture_n++] = apphost->menu[i];
#ifdef __APPLE__
    hle_menubar("Picture", g_picture, g_picture_n, PIC_MENU, picture_checks);
#endif
    /* the popup's alone: whoever gets to the top bar has the mouse free already */
    if (hle_screen_confines()) {
        g_picture_n++;                                   /* a line between */
        g_picture[g_picture_n++] = (hle_menu_item_t){ "Let go of the mouse", KEYS_LET_GO, PIC_LET_GO };
    }
    title_note(KEYS_MENU ": settings", 8000);
}

static void absolute(const char *in, char *out, size_t n) {
    if (!realpath(in, out)) snprintf(out, n, "%s", in);
}

/* Started from a .app (this program in X.app/Contents/MacOS), the game's folder,
 * its CD and the rebased exe are in X.app/Contents/Resources, as
 * tools/macport/macport.py app put them there (game/, disc/, rebased/), and
 * what the game writes goes to ~/Library/Application Support/X. Started from
 * the Finder (launchd its parent, no terminal) the log goes there too, as
 * <id>.log. The options still say otherwise. 1 if it is a .app. */
static char g_bundle_game[1024], g_bundle_cd[1024], g_bundle_data[1024];
static int bundle_defaults(const apphost_game *g, const char **game, const char **cd, const char **data) {
    char own[1024], res[1100], p[1200];
    struct stat st;
    if (!hle_exe_path(own, sizeof own)) return 0;
    char *m = strstr(own, ".app/Contents/MacOS/");
    if (!m) return 0;
    m[4] = 0;                                      /* own: .../X.app */
    snprintf(res, sizeof res, "%s/Contents/Resources", own);
    snprintf(g_bundle_game, sizeof g_bundle_game, "%s/game", res);
    if (stat(g_bundle_game, &st) == 0) *game = g_bundle_game;
    snprintf(g_bundle_cd, sizeof g_bundle_cd, "%s/disc", res);
    snprintf(p, sizeof p, "%s/disc.json", g_bundle_cd);
    if (stat(p, &st) == 0) *cd = g_bundle_cd;
    snprintf(p, sizeof p, "%s/rebased", res);
    if (stat(p, &st) == 0) snprintf(g_rebased, sizeof g_rebased, "%s", p);
    const char *home = getenv("HOME"), *name = strrchr(own, '/');
    if (home && name) {
        int k = snprintf(g_bundle_data, sizeof g_bundle_data, "%s/Library/Application Support/%.*s", home,
                         (int)strlen(name + 1) - 4, name + 1);
        if (k > 0 && (size_t)k < sizeof g_bundle_data) {
            mkdir(g_bundle_data, 0755);
            *data = g_bundle_data;
            if (!isatty(2) && getppid() == 1) {
                snprintf(p, sizeof p, "%s/%s.log", g_bundle_data, g->id ? g->id : "game");
                if (freopen(p, "w", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
            }
        }
    }
    return 1;
}

/* A double-click on the bare program starts it in the user's home folder, where
 * there is no game/. Then the game is in the folder beside the program, or in
 * the .app beside it: that one has its own data folder too, so become it. */
static const char *game_beside(const apphost_game *g, char **argv) {
    char own[1024], p[2400];
    struct stat st;
    if (!hle_exe_path(own, sizeof own)) return NULL;
    char *name = strrchr(own, '/');
    if (!name) return NULL;
    *name++ = 0;
    snprintf(p, sizeof p, "%s/game/%s", own, g->exe);
    if (stat(p, &st) == 0) {
        snprintf(g_bundle_game, sizeof g_bundle_game, "%s/game", own);
        snprintf(p, sizeof p, "%s/rebased", own);
        if (stat(p, &st) == 0) snprintf(g_rebased, sizeof g_rebased, "%s", p);
        return g_bundle_game;
    }
    DIR *d = opendir(own);
    for (struct dirent *e; d && (e = readdir(d)); ) {
        size_t n = strlen(e->d_name);
        if (n < 5 || strcmp(e->d_name + n - 4, ".app")) continue;
        snprintf(p, sizeof p, "%s/%s/Contents/MacOS/%s", own, e->d_name, name);
        if (access(p, X_OK) != 0) continue;
        fprintf(stderr, "[apphost] no game/ here: opening %s, which has it\n", e->d_name);
        execv(p, argv);
    }
    if (d) closedir(d);
    return NULL;
}

int apphost_main(const apphost_game *g, int argc, char **argv) {
    apphost = g;
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    g_t0 = now_s();
    const char *game = "game", *cd = NULL, *data = NULL, *scale = NULL, *look = NULL;
    int fullscreen = 0, headless = g->console, strict = 0;
    int in_app = bundle_defaults(g, &game, &cd, &data);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strncmp(a, "-psn_", 5)) continue;       /* the Finder's process serial number, on old systems */
        int more = argc - i - 1, took = g->option ? g->option(argc, argv, i) : 0;
        if (took > 0) { i += took - 1; continue; }
        if (!strcmp(a, "--game") && more >= 1) game = argv[++i];
        else if (!strcmp(a, "--cd") && more >= 1) cd = argv[++i];
        else if (!strcmp(a, "--data") && more >= 1) data = argv[++i];
        else if (!strcmp(a, "--rebased") && more >= 1) snprintf(g_rebased, sizeof g_rebased, "%s", argv[++i]);
        else if (!strcmp(a, "--fullscreen")) fullscreen = 1;
        else if (!strcmp(a, "--headless")) headless = 1;
        else if (!strcmp(a, "--scale") && more >= 1) scale = argv[++i];
        else if (!strcmp(a, "--look") && more >= 1) look = argv[++i];
        else if (!strcmp(a, "--strict")) strict = 1;
        else if (!strcmp(a, "--dry")) g_dry = 1;
        else if (!strcmp(a, "--trace")) win32hle_trace = 1;
        else if (!strcmp(a, "--control") && more >= 1) absolute(argv[++i], g_control, sizeof g_control);
        else if (!strcmp(a, "--watchdog") && more >= 1) g_watchdog_s = (unsigned)strtoul(argv[++i], NULL, 0);
        else if ((!strcmp(a, "--shot") && more >= 2) || (!strcmp(a, "--key") && more >= 2) ||
                 (!strcmp(a, "--click") && more >= 3) || (!strcmp(a, "--quit") && more >= 1)) {
            if (g_nev >= (int)(sizeof g_ev / sizeof g_ev[0])) continue;
            event_t *e = &g_ev[g_nev++];
            e->at = atof(argv[++i]);
            if (!strcmp(a, "--shot")) {                  /* relative to where the run started, not the game's folder */
                const char *f = argv[++i];
                char cwd[1024] = ".";
                if (f[0] != '/' && !getcwd(cwd, sizeof cwd)) snprintf(cwd, sizeof cwd, ".");
                e->kind = EV_SHOT;
                snprintf(e->file, sizeof e->file, f[0] == '/' ? "%.0s%s" : "%s/%s", cwd, f);
            }
            else if (!strcmp(a, "--key")) e->kind = EV_KEY, e->a = (int)parse_vk(argv[++i]);
            else if (!strcmp(a, "--click")) e->kind = EV_CLICK, e->a = atoi(argv[i + 1]), e->b = atoi(argv[i + 2]), i += 2;
            else e->kind = EV_QUIT;
        } else {
            usage(argv[0]);
            return !strcmp(a, "-h") || !strcmp(a, "--help") ? 0 : 64;
        }
    }
    g_lenient_bind = !strict;

    /* The drives. */
    absolute(game, apphost_game_dir, sizeof apphost_game_dir);
    struct stat st;
    char exe_path[1200];
    snprintf(exe_path, sizeof exe_path, "%s/%s", apphost_game_dir, g->exe);
    if (stat(exe_path, &st) != 0 && !in_app && !strcmp(game, "game")) {
        const char *beside = game_beside(g, argv);
        if (beside) {
            absolute(beside, apphost_game_dir, sizeof apphost_game_dir);
            snprintf(exe_path, sizeof exe_path, "%s/%s", apphost_game_dir, g->exe);
        }
    }
    if (stat(exe_path, &st) != 0) {
        fprintf(stderr, "%s: not there. --game names the game's folder (the one with %s)\n", exe_path, g->exe);
        return 66;
    }
    char image[1200], rebased[1024];
    absolute(g_rebased, rebased, sizeof rebased);  /* before the chdir below: relative to where it started */
    snprintf(image, sizeof image, "%s/%s", rebased, g->exe);
    hle_mem_init();
    hle_set_drive('C', apphost_game_dir);
    if (cd) {
        absolute(cd, apphost_cd_dir, sizeof apphost_cd_dir);
        if (!hle_cdrom_mount('D', apphost_cd_dir)) return 66;
    }
    if (data) {
        absolute(data, g_data_dir, sizeof g_data_dir);
        mkdir(g_data_dir, 0755);
        hle_set_overlay(apphost_game_dir, g_data_dir);
    }
    if (chdir(apphost_game_dir) != 0) { perror(apphost_game_dir); return 66; }

    /* Where the host keeps its own files: the data folder, or beside the program. */
    char *own = apphost_own_dir;
    if (g_data_dir[0]) snprintf(own, sizeof apphost_own_dir, "%s", g_data_dir);
    else if (hle_exe_path(own, sizeof apphost_own_dir)) { char *s = strrchr(own, '/'); if (s) *s = 0; }
    if (!own[0]) snprintf(own, sizeof apphost_own_dir, ".");
    snprintf(g_crash_log, sizeof g_crash_log, "%s/%s_crash.log", own, g->id ? g->id : "game");
    /* My Documents and the other user folders, as drive U:, beside the rest it writes. */
    char profile[1100];
    snprintf(profile, sizeof profile, "%s/User", own);
    hle_set_profile(profile);

    /* The registry: what the game wrote before, then what its installer would have. */
    static char reg_file[1200];
    snprintf(reg_file, sizeof reg_file, "%s/%s.registry", own, g->id ? g->id : "game");
    hle_reg_load(reg_file);
    snprintf(g_window_file, sizeof g_window_file, "%s/%s.window", own, g->id ? g->id : "game");
    for (const apphost_reg *r = g->registry; r && r->path; r++) {
        char v[1024];
        const char *s = r->value ? r->value : "";
        size_t k = 0;
        while (*s && k + 4 < sizeof v) {
            if (!strncmp(s, "$GAME", 5)) { k += (size_t)snprintf(v + k, sizeof v - k, "C:\\"); s += 5; }
            else if (!strncmp(s, "$CD", 3)) { k += (size_t)snprintf(v + k, sizeof v - k, cd ? "D:\\" : "C:\\"); s += 3; }
            else v[k++] = *s++;
        }
        v[k] = 0;
        if (!strncmp(v, "dword:", 6)) hle_reg_set_dword(r->root, r->path, r->name, (uint32_t)strtoul(v + 6, NULL, 0));
        else hle_reg_set_string(r->root, r->path, r->name, v);
    }
    static char cmdline[1200];
    snprintf(cmdline, sizeof cmdline, "\"C:\\%s\"", g->exe);
    hle_set_command_line(cmdline);

    crash_handlers();
    hle_mark_main_thread();
    if (g->shims) win32hle_register(g->shims);   /* first registered wins: the port's own come first */
    recomp_host_init();

    fprintf(stderr, "[apphost] %s: C: %s%s%s%s%s\n", g->title, apphost_game_dir, cd ? ", D: " : "", cd ? apphost_cd_dir : "",
            data ? ", writes to " : "", data ? g_data_dir : "");
    if (recomp_host_boot_with(image, resolve) != 0) {
        fprintf(stderr, "[apphost] cannot map %s (run tools/rebase.py; --rebased names its folder)\n", image);
        return 66;
    }
    hle_set_module_path(exe_path);                 /* GetModuleFileNameA: C:\<exe>, not the rebased copy */
    fprintf(stderr, "[apphost] %d imports not answered%s\n", g_unanswered,
            g_unanswered && !strict ? " (a stub names each one if the game calls it)" : "");
    if (g_dry) return g_unanswered ? 1 : 0;
    if (strict && g_unanswered) return 1;

    window_as_left(scale, look, &fullscreen);      /* with no window too: a port's own settings are in it */
    if (hle_screen_open(g->title, fullscreen, headless) != 0) return 69;
    if (!headless) hle_screen_key_hook = picture_key, hle_screen_poll_hook = picture_poll;   /* a port's own, set in its setup, come instead */
    if (g->setup) g->setup(argc, argv);
    if (!headless) picture_ready();                /* the menu, with the lines the setup settled on */

    pthread_t t;
    if (g_watchdog_s) pthread_create(&t, NULL, watchdog_thread, NULL), pthread_detach(t);
    if (g_nev) pthread_create(&t, NULL, events_thread, NULL), pthread_detach(t);
    if (g_control[0]) pthread_create(&t, NULL, control_thread, NULL), pthread_detach(t);
    fprintf(stderr, "[apphost] entering 0x%08X\n", recomp_host_entry());
    uint32_t code = recomp_host_run();
    fprintf(stderr, "[apphost] the game's entry returned %u\n", code);
    hle_exit((int)code);
    return (int)code;
}
