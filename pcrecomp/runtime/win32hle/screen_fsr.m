/*
 * screen_fsr.m -- the "fsr" scaling on a Mac: AMD's FidelityFX Super Resolution
 * 1 on the graphics chip. It finds the edges in the game's picture and draws
 * them smooth at the window's size, then sharpens the result: outlines and small
 * letters lose their steps without a blur. It shows no more of the game than
 * before, and the processor only hands the picture over.
 *
 * SDL's renderer takes no shaders, so this draws with Metal beside it. The first
 * pass (EASU, the scaling) is on a queue of this file's own, into a texture of
 * its own. The second (RCAS, the sharpening) goes into the window through SDL's
 * encoder, over what SDL drew before it (the bars) and under what comes after
 * (the menu). Metal keeps no order between two queues, so hle_fsr_wait waits for
 * the first pass before SDL_RenderPresent hands in the second; the pause that
 * paces the game comes in between, so it is long done by then.
 *
 * No ARC: what a static holds is owned, the rest goes with the @autoreleasepool.
 *
 * The filter in k_shaders follows AMD's ffx_fsr1.h (FSR 1, v1.20210629):
 *
 * Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files(the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and / or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions :
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
#ifdef __APPLE__
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "screen_fsr.h"

static const char k_shaders[] =
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"struct V { float4 pos [[position]]; };\n"
/* xy: where the picture starts in the target; zw: easu's step in the game's pixels, or z: rcas's strength */
"typedef constant float4 &K;\n"
"vertex V whole(uint i [[vertex_id]]) { return { float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, 0, 1) }; }\n"
/* One of the four pixels around p: which way the light changes there, and how much of an edge it is. */
"static inline void edge(thread float2 &dir, thread float &len, float w, float a, float b, float c, float d, float e) {\n"
"    float2 along = float2(d - b, e - a), most = max(abs(float2(d - c, e - c)), abs(float2(c - b, c - a)));\n"
"    dir += along * w;\n"
"    float2 l = saturate(abs(along) / max(most, 1e-5));\n"
"    len += dot(l * l, float2(w));\n"
"}\n"
"fragment float4 easu(V in [[stage_in]], texture2d<float, access::read> t [[texture(0)]], K k [[buffer(0)]]) {\n"
"    float2 p = (in.pos.xy - k.xy) * k.zw - 0.5, fp = floor(p); p -= fp;\n"
"    int2 o = int2(fp), hi = int2(t.get_width(), t.get_height()) - 1;\n"
"    const int2 at[12] = { {0,-1},{1,-1}, {-1,0},{0,0},{1,0},{2,0}, {-1,1},{0,1},{1,1},{2,1}, {0,2},{1,2} };\n"
"    float3 c[12]; float l[12];\n"
"    for (int i = 0; i < 12; i++) c[i] = t.read(uint2(clamp(o + at[i], 0, hi))).rgb, l[i] = dot(c[i], float3(0.5, 1, 0.5));\n"
"    float2 dir = 0; float len = 0;\n"
"    edge(dir, len, (1 - p.x) * (1 - p.y), l[0], l[2], l[3], l[4], l[7]);\n"
"    edge(dir, len, p.x * (1 - p.y), l[1], l[3], l[4], l[5], l[8]);\n"
"    edge(dir, len, (1 - p.x) * p.y, l[3], l[6], l[7], l[8], l[10]);\n"
"    edge(dir, len, p.x * p.y, l[4], l[7], l[8], l[9], l[11]);\n"
"    float r = dot(dir, dir);\n"
"    dir = r < 1.0 / 32768 ? float2(1, 0) : dir * rsqrt(r);\n"
"    len *= 0.5; len *= len;\n"
/* The kernel: longer along an edge than across it, and with sharper sides the more of an edge it is. */
"    float2 len2 = float2(1 + (1 / max(abs(dir.x), abs(dir.y)) - 1) * len, 1 - 0.5 * len);\n"
"    float lob = 0.5 - 0.29 * len, clp = 1 / lob, sw = 0; float3 sc = 0;\n"
"    for (int i = 0; i < 12; i++) {\n"
"        float2 d = float2(at[i]) - p, v = float2(dot(d, dir), dot(d, float2(-dir.y, dir.x))) * len2;\n"
"        float d2 = min(dot(v, v), clp), wb = 0.4 * d2 - 1, wa = lob * d2 - 1;\n"
"        float w = (25.0 / 16 * wb * wb - 9.0 / 16) * wa * wa;\n"
"        sc += c[i] * w; sw += w;\n"
"    }\n"
/* No lighter and no darker than the four pixels around it: no halos. */
"    float3 lo = min(min(c[3], c[4]), min(c[7], c[8])), up = max(max(c[3], c[4]), max(c[7], c[8]));\n"
"    return float4(clamp(sc / sw, lo, up), 1);\n"
"}\n"
"fragment float4 rcas(V in [[stage_in]], texture2d<float, access::read> t [[texture(0)]], K k [[buffer(0)]]) {\n"
"    int2 p = int2(in.pos.xy - k.xy), hi = int2(t.get_width(), t.get_height()) - 1;\n"
"    float3 e = t.read(uint2(clamp(p, 0, hi))).rgb;\n"
"    float3 b = t.read(uint2(clamp(p + int2(0, -1), 0, hi))).rgb, d = t.read(uint2(clamp(p + int2(-1, 0), 0, hi))).rgb;\n"
"    float3 f = t.read(uint2(clamp(p + int2(1, 0), 0, hi))).rgb, h = t.read(uint2(clamp(p + int2(0, 1), 0, hi))).rgb;\n"
"    float3 mn = min(min(b, d), min(f, h)), mx = max(max(b, d), max(f, h));\n"
"    float3 most = max(-mn / max(4 * mx, 1e-5), (1 - mx) / min(4 * mn - 4, -1e-5));\n"   /* as far as nothing clips */
"    float lobe = max(-0.1875, min(max(max(most.r, most.g), most.b), 0.0)) * k.z;\n"
"    return float4((lobe * (b + d + f + h) + e) / (4 * lobe + 1), 1);\n"
"}\n";

#define SHARPNESS 0.87f      /* RCAS's strength, exp2(-0.2): AMD's own choice; 1 is the most */
#define ROUND 3              /* textures in turn: the graphics chip may still be reading the last ones */

static id<MTLDevice> g_dev;
static id<MTLCommandQueue> g_queue;
static id<MTLRenderPipelineState> g_easu, g_rcas;
static id<MTLTexture> g_src[ROUND], g_mid[ROUND];
static id<MTLCommandBuffer> g_pass;      /* the scaling handed in and not waited for */
static int g_turn, g_w, g_h, g_565, g_ow, g_oh;
static uint8_t *g_last;                  /* the picture in g_src[g_turn], to know a still one */
static int g_have;

static id<MTLRenderPipelineState> pipeline(id<MTLLibrary> lib, NSString *name, MTLPixelFormat fmt) {
    MTLRenderPipelineDescriptor *d = [[MTLRenderPipelineDescriptor new] autorelease];
    d.vertexFunction = [[lib newFunctionWithName:@"whole"] autorelease];
    d.fragmentFunction = [[lib newFunctionWithName:name] autorelease];
    d.colorAttachments[0].pixelFormat = fmt;
    NSError *err = nil;
    id<MTLRenderPipelineState> p = [g_dev newRenderPipelineStateWithDescriptor:d error:&err];
    if (!p) fprintf(stderr, "[screen] fsr: %s\n", err.localizedDescription.UTF8String);
    return p;
}

static int start(id<MTLDevice> dev, MTLPixelFormat target) {
    if (!dev) return 0;
    g_dev = [dev retain];
    NSError *err = nil;
    id<MTLLibrary> lib = [[dev newLibraryWithSource:@(k_shaders) options:nil error:&err] autorelease];
    if (!lib) { fprintf(stderr, "[screen] fsr: %s\n", err.localizedDescription.UTF8String); return 0; }
    g_easu = pipeline(lib, @"easu", MTLPixelFormatBGRA8Unorm);
    g_rcas = pipeline(lib, @"rcas", target);
    g_queue = [dev newCommandQueue];
    return g_easu && g_rcas && g_queue;
}

static id<MTLTexture> texture(MTLPixelFormat fmt, int w, int h, int drawn) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt width:(NSUInteger)w height:(NSUInteger)h mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead | (drawn ? MTLTextureUsageRenderTarget : 0);
    if (drawn) d.storageMode = MTLStorageModePrivate;
    return [g_dev newTextureWithDescriptor:d];
}

static void draw(id<MTLRenderCommandEncoder> e, id<MTLRenderPipelineState> p, id<MTLTexture> from, const float k[4]) {
    [e setRenderPipelineState:p];
    [e setFragmentTexture:from atIndex:0];
    [e setFragmentBytes:k length:4 * sizeof *k atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
}

void hle_fsr_wait(void) {
    if (!g_pass) return;
    [g_pass waitUntilCompleted];
    [g_pass release];
    g_pass = nil;
}

/* The first pass, handed in: the picture at its new size, in g_mid[g_turn]. A
 * still picture (a menu, a turn being thought over) keeps the last one. */
static int scale(const uint8_t *px, int w, int h, int pitch, int rgb565, int ow, int oh) {
    static uint32_t *conv;
    int native = rgb565 && [g_dev supportsFamily:MTLGPUFamilyApple1];   /* an Intel Mac's chip has no 16-bit textures */
    size_t row = (size_t)w * (rgb565 ? 2 : 4);
    int fresh = !g_have;
    if (w != g_w || h != g_h || rgb565 != g_565 || ow != g_ow || oh != g_oh) {
        for (int i = 0; i < ROUND; i++) {
            [g_src[i] release], [g_mid[i] release];          /* a pass still under way holds its own */
            g_src[i] = texture(native ? MTLPixelFormatB5G6R5Unorm : MTLPixelFormatBGRA8Unorm, w, h, 0);
            g_mid[i] = texture(MTLPixelFormatBGRA8Unorm, ow, oh, 1);
            if (!g_src[i] || !g_mid[i]) { g_w = 0; return 0; }
        }
        g_w = w, g_h = h, g_565 = rgb565, g_ow = ow, g_oh = oh, fresh = 1;
        free(g_last), free(conv);
        g_last = malloc(row * (size_t)h), conv = rgb565 && !native ? malloc((size_t)w * (size_t)h * 4) : NULL;
        if (!g_last || (rgb565 && !native && !conv)) { g_w = 0; return 0; }
    }
    for (int y = 0; y < h && !fresh; y++) fresh = memcmp(g_last + row * (size_t)y, px + (size_t)pitch * (size_t)y, row) != 0;
    if (!fresh) return 1;
    for (int y = 0; y < h; y++) memcpy(g_last + row * (size_t)y, px + (size_t)pitch * (size_t)y, row);
    g_have = 1;
    g_turn = (g_turn + 1) % ROUND;
    const void *up = g_last;
    if (conv) {
        const uint16_t *s = (const uint16_t *)(const void *)g_last;
        for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
            uint32_t v = s[i], r = v >> 11, g = v >> 5 & 63, b = v & 31;
            conv[i] = 0xFF000000u | (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
        }
        up = conv;
    }
    [g_src[g_turn] replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)w, (NSUInteger)h) mipmapLevel:0 withBytes:up
                     bytesPerRow:(NSUInteger)w * (native ? 2 : 4)];
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = g_mid[g_turn];
    rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    hle_fsr_wait();
    g_pass = [[g_queue commandBuffer] retain];
    id<MTLRenderCommandEncoder> e = [g_pass renderCommandEncoderWithDescriptor:rp];
    draw(e, g_easu, g_src[g_turn], (float[4]){ 0, 0, (float)w / (float)ow, (float)h / (float)oh });
    [e endEncoding];
    [g_pass commit];
    return 1;
}

int hle_fsr_ready(SDL_Renderer *ren) {
    static int known = -1;
    if (known < 0) @autoreleasepool {
        CAMetalLayer *layer = (CAMetalLayer *)SDL_RenderGetMetalLayer(ren);
        known = layer && start(layer.device, layer.pixelFormat);
        if (!known) fprintf(stderr, "[screen] fsr: not on this renderer, so sharp instead\n");
    }
    return known;
}

int hle_fsr_draw(SDL_Renderer *ren, const uint8_t *px, int w, int h, int pitch, int rgb565,
                 const SDL_Rect *dst, int out_w, int out_h) {
    @autoreleasepool {
        if (!scale(px, w, h, pitch, rgb565, dst->w, dst->h)) return 0;
        id<MTLRenderCommandEncoder> e = (id<MTLRenderCommandEncoder>)SDL_RenderGetMetalCommandEncoder(ren);
        if (!e) return 0;
        [e setViewport:(MTLViewport){ dst->x, dst->y, dst->w, dst->h, 0, 1 }];
        [e setScissorRect:(MTLScissorRect){ (NSUInteger)dst->x, (NSUInteger)dst->y, (NSUInteger)SDL_min(dst->w, out_w - dst->x),
                                            (NSUInteger)SDL_min(dst->h, out_h - dst->y) }];
        draw(e, g_rcas, g_mid[g_turn], (float[4]){ (float)dst->x, (float)dst->y, SHARPNESS, 0 });
    }
    return 1;
}

int hle_fsr_picture(const uint8_t *px, int w, int h, int pitch, int rgb565, int ow, int oh, uint32_t *out) {
    int ok = 0;
    @autoreleasepool {
        if (!g_dev && !start([MTLCreateSystemDefaultDevice() autorelease], MTLPixelFormatBGRA8Unorm)) return 0;
        if (!scale(px, w, h, pitch, rgb565, ow, oh)) return 0;
        id<MTLTexture> t = [texture(MTLPixelFormatBGRA8Unorm, ow, oh, 1) autorelease];
        id<MTLBuffer> b = [[g_dev newBufferWithLength:(NSUInteger)ow * (NSUInteger)oh * 4 options:MTLResourceStorageModeShared] autorelease];
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = t;
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLCommandBuffer> cb = [g_queue commandBuffer];
        id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:rp];
        draw(e, g_rcas, g_mid[g_turn], (float[4]){ 0, 0, SHARPNESS, 0 });
        [e endEncoding];
        id<MTLBlitCommandEncoder> bl = [cb blitCommandEncoder];
        [bl copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                 sourceSize:MTLSizeMake((NSUInteger)ow, (NSUInteger)oh, 1) toBuffer:b destinationOffset:0
     destinationBytesPerRow:(NSUInteger)ow * 4 destinationBytesPerImage:(NSUInteger)ow * (NSUInteger)oh * 4];
        [bl endEncoding];
        hle_fsr_wait();
        [cb commit];
        [cb waitUntilCompleted];
        ok = cb.status == MTLCommandBufferStatusCompleted;
        if (ok) memcpy(out, b.contents, (size_t)ow * (size_t)oh * 4);
    }
    return ok;
}
#endif /* __APPLE__ */
