/*
 * present_selftest.c - exercises the SDL2 present/input layer headless, under
 * the SDL "dummy" video driver (no screen needed, works over RDP / in CI). It
 * opens a window, presents a framebuffer, pushes SDL input events, pumps them,
 * and checks each turned into the right WM_* message in the user32 queue.
 *
 * Forces SDL_VIDEODRIVER=dummy itself so the
 * check is deterministic without a display.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <SDL2/SDL.h>
#include "win32hle.h"
#ifdef __APPLE__
#include "screen_fsr.h"
#endif

/* host_lite's recomp_lookup wants the dispatch table the lifted program would
 * define; no guest runs here, so an empty one satisfies the link. */
const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

#define WM_QUIT      0x0012u
#define WM_KEYDOWN   0x0100u
#define WM_MOUSEMOVE 0x0200u

static int fails;
static void ok(const char *w, int c) { if (!c) { printf("FAIL %s\n", w); fails++; } }

int main(void) {
    setenv("SDL_VIDEODRIVER", "dummy", 1);     /* headless: no screen required */

    ok("present opens", hle_present_open("win32hle test", 8, 8) == 0);

    /* present a known frame — under dummy this still exercises the blit path */
    static uint32_t fb[8 * 8];
    for (int i = 0; i < 64; i++) fb[i] = 0xFF000000u | (uint32_t)i;
    hle_present_frame(fb);                      /* must not crash */

    /* push input and pump: a key, a mouse move, then quit */
    SDL_Event e;
    SDL_zero(e); e.type = SDL_KEYDOWN; e.key.keysym.sym = SDLK_a;              SDL_PushEvent(&e);
    SDL_zero(e); e.type = SDL_MOUSEMOTION; e.motion.x = 3; e.motion.y = 5;     SDL_PushEvent(&e);
    SDL_zero(e); e.type = SDL_QUIT;                                           SDL_PushEvent(&e);
    hle_present_pump();

    uint32_t msg, wp, lp;
    ok("key -> WM_KEYDOWN(a)", hle_msg_pop(&msg, &wp, &lp) && msg == WM_KEYDOWN && wp == (uint32_t)SDLK_a);
    ok("motion -> WM_MOUSEMOVE(3,5)", hle_msg_pop(&msg, &wp, &lp) && msg == WM_MOUSEMOVE && lp == ((5u << 16) | 3u));
    ok("quit -> WM_QUIT", hle_msg_pop(&msg, &wp, &lp) && msg == WM_QUIT);
    ok("queue now empty", hle_msg_pop(&msg, &wp, &lp) == 0);

    /* screen.c's vivid look: greys stay, a color gets stronger */
    ok("vivid grey", hle_screen_vivid_pixel(0xFF808080u) == 0xFF808080u);
    ok("vivid black and white", hle_screen_vivid_pixel(0xFF000000u) == 0xFF000000u && hle_screen_vivid_pixel(0xFFFFFFFFu) == 0xFFFFFFFFu);
    ok("vivid red", hle_screen_vivid_pixel(0xFFC02020u) == 0xFFEA0909u);

#ifdef __APPLE__
    /* The fsr scaling, with no window: grey stays grey, an edge stays where it
     * is, a changed picture is drawn anew, and RGB565 is read as what it is. */
    enum { W = 40, H = 30, OW = 90, OH = 67 };
    static uint32_t a[W * H], out[OW * OH], out16[OW * OH];
    static uint16_t b[W * H];
    for (int i = 0; i < W * H; i++) a[i] = 0xFF848484u;
    if (hle_fsr_picture((const uint8_t *)a, W, H, W * 4, 0, OW, OH, out)) {
        int off = 0;
        for (int i = 0; i < OW * OH; i++) for (int s = 0; s < 24; s += 8) off += abs((int)(out[i] >> s & 255) - 0x84) > 1;
        ok("fsr: grey stays grey", off == 0);
        for (int i = 0; i < W * H; i++) a[i] = i % W < W / 2 ? 0xFFFF0000u : 0xFF0000FFu, b[i] = i % W < W / 2 ? 0xF800u : 0x001Fu;
        ok("fsr: a new picture", hle_fsr_picture((const uint8_t *)a, W, H, W * 4, 0, OW, OH, out));
        ok("fsr: red left, blue right", (out[33 * OW + 40] & 0xFFFFFF) == 0xFF0000 && (out[33 * OW + 50] & 0xFFFFFF) == 0x0000FF);
        ok("fsr: rgb565", hle_fsr_picture((const uint8_t *)b, W, H, W * 2, 1, OW, OH, out16));
        off = 0;
        for (int i = 0; i < OW * OH; i++) for (int s = 0; s < 24; s += 8) off += abs((int)(out[i] >> s & 255) - (int)(out16[i] >> s & 255)) > 2;
        ok("fsr: rgb565 as xrgb", off == 0);
    } else {
        printf("present_selftest: no Metal here, fsr not tested\n");
    }
#endif

    hle_present_close();
    if (fails == 0) printf("present_selftest: all checks passed\n");
    return fails != 0;
}
