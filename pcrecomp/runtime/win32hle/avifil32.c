/*
 * avifil32.c - AVIFIL32 (Video for Windows' AVI files): a game that can write a
 * movie of itself is told that the file cannot be made, and goes on without.
 */
#include <stdint.h>
#include "win32hle.h"

#define AVIERR_UNSUPPORTED 0x80044065u
#define AVIERR_FILEOPEN    0x8004406Fu

static void v_AVIFileInit(void) { RETV(0); }
static void v_AVIFileExit(void) { RETV(0); }
static void v_AVIFileOpenA(void) { if (A32(0)) MEM32(A32(0)) = 0; RET(AVIERR_FILEOPEN, 4); }          /* (&file, name, mode, handler) */
static void v_AVIFileCreateStreamA(void) { if (A32(1)) MEM32(A32(1)) = 0; RET(AVIERR_UNSUPPORTED, 3); }   /* (file, &stream, info) */
static void v_AVIMakeCompressedStream(void) { if (A32(0)) MEM32(A32(0)) = 0; RET(AVIERR_UNSUPPORTED, 4); }   /* (&compressed, stream, options, handler) */
static void v_AVIStreamSetFormat(void) { RET(AVIERR_UNSUPPORTED, 4); }
static void v_AVIStreamWrite(void) { RET(AVIERR_UNSUPPORTED, 8); }
static void v_release(void) { RET(0, 1); }

const win32hle_shim win32hle_avifil32[] = {
    { "AVIFileInit", v_AVIFileInit }, { "AVIFileExit", v_AVIFileExit },
    { "AVIFileOpenA", v_AVIFileOpenA }, { "AVIFileCreateStreamA", v_AVIFileCreateStreamA },
    { "AVIMakeCompressedStream", v_AVIMakeCompressedStream },
    { "AVIStreamSetFormat", v_AVIStreamSetFormat }, { "AVIStreamWrite", v_AVIStreamWrite },
    { "AVIStreamRelease", v_release }, { "AVIFileRelease", v_release },
    { 0, 0 }
};
