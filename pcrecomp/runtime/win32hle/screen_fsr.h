/* screen_fsr.m, the "fsr" scaling of screen.c: macOS only. */
#ifndef WIN32HLE_SCREEN_FSR_H
#define WIN32HLE_SCREEN_FSR_H
#include <stdint.h>
#include <SDL2/SDL.h>

/* 1 if ren draws with Metal and the filter compiled: asked once, then known. */
int hle_fsr_ready(SDL_Renderer *ren);
/* The picture, w x h, RGB565 or else XRGB8888, scaled into dst of a window of
 * out_w x out_h pixels, over what ren has drawn so far. */
int hle_fsr_draw(SDL_Renderer *ren, const uint8_t *px, int w, int h, int pitch, int rgb565,
                 const SDL_Rect *dst, int out_w, int out_h);
/* Before the SDL_RenderPresent that shows it. */
void hle_fsr_wait(void);
/* The same with no window, for the selftest: out has ow x oh XRGB. 0: no Metal here. */
int hle_fsr_picture(const uint8_t *px, int w, int h, int pitch, int rgb565, int ow, int oh, uint32_t *out);

#endif
