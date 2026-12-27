/*
 * present_d3d.c - the presenter's GPU half (Windows). The picture goes into a
 * Direct3D 11 texture and a pixel shader scales it into the rect present_fit
 * chose:
 *
 *   sharp    sharp-bilinear: whole texels stay crisp, only their edges blend,
 *            so a 4.5x upscale neither blurs nor shimmers
 *   smooth   bilinear
 *   crt      scanlines and an aperture-grille mask
 *   nearest  plain pixels;  integer: nearest at whole multiples (the rect)
 *   fsr      AMD FidelityFX Super Resolution 1, in two passes: EASU finds the
 *            edges and draws them smooth at the new size (into d.mid), RCAS
 *            sharpens that into the window. The same filter as the Mac's
 *            (win32hle/screen_fsr.m); a picture drawn smaller is sharp instead
 *
 * and a vivid look. 16-bit pictures are sampled as 5-6-5 where the GPU has
 * the format (GTA's), 8-bit ones go through their palette first. The device
 * and shader are Gunman Chronicles' present_d3d.c by way of Theme Park's
 * (same author, MIT). The device is made without a window, so present_test
 * draws offscreen with it (Epic Pinball's); a window gets a swap chain.
 * Without a GPU it is WARP, still Direct3D; PRESENT_DRIVER=warp asks for it.
 * Any failure returns 0, and present_win.c draws with GDI.
 *
 * easu and rcas in k_hlsl follow AMD's ffx_fsr1.h (FSR 1, v1.20210629):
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
#define COBJMACROS
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "present_int.h"

typedef HRESULT (WINAPI *compile_fn)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR,
                                     UINT, UINT, ID3DBlob**, ID3DBlob**);

/* Theme Park's shader, to the character: present_test's BMPs were made with it. */
static const char k_hlsl[] =
"Texture2D t0 : register(t0);\n"
"SamplerState s_lin : register(s0);\n"
"SamplerState s_pt : register(s1);\n"
"cbuffer C : register(b0) { float2 src; float2 dst; int mode; int look; float2 org; };\n"
"struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
"V vs(uint id : SV_VertexID) {\n"
"  V o; float2 p = float2((id << 1) & 2, id & 2);\n"
"  o.pos = float4(p * float2(2, -2) + float2(-1, 1), 0, 1); o.uv = p; return o;\n"
"}\n"
"float3 sharp(float2 uv) {\n"
"  float2 scale = max(dst / src, 1.0);\n"
"  float2 texel = uv * src, fl = floor(texel), c = frac(texel) - 0.5;\n"
"  float2 range = 0.5 - 0.5 / scale;\n"
"  float2 f = (c - clamp(c, -range, range)) * scale + 0.5;\n"
"  return t0.Sample(s_lin, (fl + f) / src).rgb;\n"
"}\n"
"float3 crt(float2 uv, float2 px) {\n"
"  /* Scanlines need a few screen rows per source row: below ~3x they beat\n"
"   * against the pixel grid (moire), so the effect fades in from 1.5x to 3x. */\n"
"  float k = saturate((dst.y / src.y - 1.5) / 1.5);\n"
"  float3 col = sharp(uv);\n"
"  float d = frac(uv.y * src.y) - 0.5;\n"
"  float beam = lerp(1.0, exp(-d * d * 8.0) * 1.6, k);\n"
"  uint m = (uint)px.x % 3u;\n"
"  float3 mask = m == 0u ? float3(1.25, 0.87, 0.87) : m == 1u ? float3(0.87, 1.25, 0.87)\n"
"                                                  : float3(0.87, 0.87, 1.25);\n"
"  return col * beam * lerp(float3(1, 1, 1), mask, k);\n"
"}\n"
"float3 looked(float3 c) {\n"                          /* vivid: saturation, a little contrast */
"  if (look != 1) return saturate(c);\n"
"  float l = dot(c, float3(0.299, 0.587, 0.114));\n"
"  c = lerp(float3(l, l, l), c, 1.3);\n"
"  return saturate((c - 0.5) * 1.08 + 0.5);\n"
"}\n"
"float4 ps(V i) : SV_Target {\n"
"  float3 c;\n"
"  if (mode == 0) c = sharp(i.uv);\n"
"  else if (mode == 1) c = t0.Sample(s_lin, i.uv).rgb;\n"
"  else if (mode == 2) c = crt(i.uv, i.pos.xy);\n"
"  else c = t0.Sample(s_pt, i.uv).rgb;\n"
"  return float4(looked(c), 1);\n"
"}\n"
/* One of the four pixels around p: which way the light changes there, and how much of an edge it is. */
"void edge(inout float2 dir, inout float len, float w, float a, float b, float c, float d, float e) {\n"
"  float2 along = float2(d - b, e - a), most = max(abs(float2(d - c, e - c)), abs(float2(c - b, c - a)));\n"
"  dir += along * w;\n"
"  float2 l = saturate(abs(along) / max(most, 1e-5));\n"
"  len += dot(l * l, float2(w, w));\n"
"}\n"
"static const int2 at[12] = { int2(0,-1),int2(1,-1), int2(-1,0),int2(0,0),int2(1,0),int2(2,0),\n"
"                             int2(-1,1),int2(0,1),int2(1,1),int2(2,1), int2(0,2),int2(1,2) };\n"
"float4 easu(V v) : SV_Target {\n"
"  float2 p = v.pos.xy * src / dst - 0.5, fp = floor(p); p -= fp;\n"
"  int2 o = int2(fp), hi = int2(src) - 1; int i;\n"
"  float3 c[12]; float l[12];\n"
"  [unroll] for (i = 0; i < 12; i++) { c[i] = t0.Load(int3(clamp(o + at[i], 0, hi), 0)).rgb; l[i] = dot(c[i], float3(0.5, 1, 0.5)); }\n"
"  float2 dir = 0; float len = 0;\n"
"  edge(dir, len, (1 - p.x) * (1 - p.y), l[0], l[2], l[3], l[4], l[7]);\n"
"  edge(dir, len, p.x * (1 - p.y), l[1], l[3], l[4], l[5], l[8]);\n"
"  edge(dir, len, (1 - p.x) * p.y, l[3], l[6], l[7], l[8], l[10]);\n"
"  edge(dir, len, p.x * p.y, l[4], l[7], l[8], l[9], l[11]);\n"
"  float r = dot(dir, dir);\n"
"  if (r < 1.0 / 32768) dir = float2(1, 0); else dir *= rsqrt(r);\n"
"  len *= 0.5; len *= len;\n"
/* The kernel: longer along an edge than across it, and with sharper sides the more of an edge it is. */
"  float2 len2 = float2(1 + (1 / max(abs(dir.x), abs(dir.y)) - 1) * len, 1 - 0.5 * len);\n"
"  float lob = 0.5 - 0.29 * len, clp = 1 / lob, sw = 0; float3 sc = 0;\n"
"  [unroll] for (i = 0; i < 12; i++) {\n"
"    float2 q = float2(at[i]) - p, k = float2(dot(q, dir), dot(q, float2(-dir.y, dir.x))) * len2;\n"
"    float d2 = min(dot(k, k), clp), wb = 0.4 * d2 - 1, wa = lob * d2 - 1;\n"
"    float w = (25.0 / 16 * wb * wb - 9.0 / 16) * wa * wa;\n"
"    sc += c[i] * w; sw += w;\n"
"  }\n"
/* No lighter and no darker than the four pixels around it: no halos. */
"  float3 lo = min(min(c[3], c[4]), min(c[7], c[8])), up = max(max(c[3], c[4]), max(c[7], c[8]));\n"
"  return float4(clamp(sc / sw, lo, up), 1);\n"
"}\n"
"float3 px(int2 p) { return t0.Load(int3(clamp(p, 0, int2(dst) - 1), 0)).rgb; }\n"
"float4 rcas(V v) : SV_Target {\n"
"  int2 p = int2(v.pos.xy - org);\n"
"  float3 e = px(p), b = px(p + int2(0, -1)), d = px(p + int2(-1, 0)), f = px(p + int2(1, 0)), h = px(p + int2(0, 1));\n"
"  float3 mn = min(min(b, d), min(f, h)), mx = max(max(b, d), max(f, h));\n"
"  float3 most = max(-mn / max(4 * mx, 1e-5), (1 - mx) / min(4 * mn - 4, -1e-5));\n"   /* as far as nothing clips */
"  float lobe = max(-0.1875, min(max(max(most.r, most.g), most.b), 0.0)) * 0.87;\n"   /* exp2(-0.2): AMD's own strength */
"  return float4(looked((lobe * (b + d + f + h) + e) / (4 * lobe + 1)), 1);\n"
"}\n";

static struct {
    int failed;
    ID3D11Device* dev;
    ID3D11DeviceContext* ctx;
    ID3D11VertexShader* vs;
    ID3D11PixelShader *ps, *easu, *rcas;
    ID3D11SamplerState* samp[2];
    ID3D11Buffer* cb;
    ID3D11Texture2D* tex;              /* the picture */
    ID3D11ShaderResourceView* srv;
    int tw, th, no565;
    DXGI_FORMAT tfmt;
    HWND hwnd;                         /* the window, and its swap chain */
    IDXGISwapChain* sc;
    ID3D11RenderTargetView* rtv;
    int cw, ch;
    ID3D11Texture2D *off, *stage;      /* present_test's target, and its copy for the CPU */
    ID3D11RenderTargetView* off_rtv;
    int ow, oh;
    ID3D11Texture2D* mid;              /* fsr: the picture scaled, not yet sharpened */
    ID3D11RenderTargetView* mid_rtv;
    ID3D11ShaderResourceView* mid_srv;
    int mw, mh;
    char shot[MAX_PATH];               /* PRESENT_SHOT: the next frame drawn into the window */
} d;

#define RELEASE(p, kind) do { if (p) { kind##_Release(p); (p) = NULL; } } while (0)

static int fail(const char* what, HRESULT hr) {
    fprintf(stderr, "[present] Direct3D 11 unavailable (%s, 0x%08lX): using GDI\n", what, (unsigned long)hr);
    d.failed = 1;
    return 0;
}

static void release_mid(void) {
    RELEASE(d.mid_srv, ID3D11ShaderResourceView); RELEASE(d.mid_rtv, ID3D11RenderTargetView);
    RELEASE(d.mid, ID3D11Texture2D);
    d.mw = d.mh = 0;
}

static void release_all(void) {
    release_mid();
    RELEASE(d.easu, ID3D11PixelShader); RELEASE(d.rcas, ID3D11PixelShader);
    RELEASE(d.off_rtv, ID3D11RenderTargetView); RELEASE(d.off, ID3D11Texture2D); RELEASE(d.stage, ID3D11Texture2D);
    RELEASE(d.rtv, ID3D11RenderTargetView); RELEASE(d.sc, IDXGISwapChain);
    RELEASE(d.srv, ID3D11ShaderResourceView); RELEASE(d.tex, ID3D11Texture2D);
    RELEASE(d.cb, ID3D11Buffer); RELEASE(d.samp[0], ID3D11SamplerState); RELEASE(d.samp[1], ID3D11SamplerState);
    RELEASE(d.ps, ID3D11PixelShader); RELEASE(d.vs, ID3D11VertexShader);
    RELEASE(d.ctx, ID3D11DeviceContext); RELEASE(d.dev, ID3D11Device);
    d.tw = d.th = d.cw = d.ch = d.ow = d.oh = 0;
    d.hwnd = NULL;
}

static ID3D11PixelShader* pixel_shader(compile_fn compile, const char* entry) {
    ID3DBlob *b = NULL, *err = NULL;
    ID3D11PixelShader* p = NULL;
    if (SUCCEEDED(compile(k_hlsl, sizeof k_hlsl - 1, "present", NULL, NULL, entry, "ps_4_0", 0, 0, &b, &err)))
        ID3D11Device_CreatePixelShader(d.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &p);
    else if (err) fprintf(stderr, "[present] %s: %s\n", entry, (const char*)ID3D10Blob_GetBufferPointer(err));
    if (b) ID3D10Blob_Release(b);
    if (err) ID3D10Blob_Release(err);
    return p;
}

/* The device, its shaders, samplers and constants: no window needed. */
static int init(int warp) {
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_10_0;
    HRESULT hr = D3D11CreateDevice(NULL, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &fl, 1,
                                   D3D11_SDK_VERSION, &d.dev, NULL, &d.ctx);
    if (FAILED(hr)) return 0;
    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
    compile_fn compile = dc ? (compile_fn)GetProcAddress(dc, "D3DCompile") : NULL;
    if (!compile) return fail("d3dcompiler_47.dll", 0);
    ID3DBlob *vb = NULL, *pb = NULL, *err = NULL;
    hr = compile(k_hlsl, sizeof k_hlsl - 1, "present", NULL, NULL, "vs", "vs_4_0", 0, 0, &vb, &err);
    if (SUCCEEDED(hr))
        hr = compile(k_hlsl, sizeof k_hlsl - 1, "present", NULL, NULL, "ps", "ps_4_0", 0, 0, &pb, &err);
    if (FAILED(hr)) {
        if (err) fprintf(stderr, "[present] %s\n", (const char*)ID3D10Blob_GetBufferPointer(err));
        return fail("shader", hr);
    }
    ID3D11Device_CreateVertexShader(d.dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &d.vs);
    ID3D11Device_CreatePixelShader(d.dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &d.ps);
    ID3D10Blob_Release(vb); ID3D10Blob_Release(pb);
    d.easu = pixel_shader(compile, "easu");       /* without them fsr is drawn as sharp */
    d.rcas = pixel_shader(compile, "rcas");

    D3D11_SAMPLER_DESC s = {0};
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    ID3D11Device_CreateSamplerState(d.dev, &s, &d.samp[0]);
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    ID3D11Device_CreateSamplerState(d.dev, &s, &d.samp[1]);

    D3D11_BUFFER_DESC b = {0};
    b.ByteWidth = 32;
    b.Usage = D3D11_USAGE_DEFAULT;
    b.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ID3D11Device_CreateBuffer(d.dev, &b, NULL, &d.cb);
    {   /* which GPU: a VM's display adapter renders with WARP, a passed-through card does not */
        IDXGIDevice* xd = NULL;
        IDXGIAdapter* ad = NULL;
        DXGI_ADAPTER_DESC desc = { 0 };
        if (SUCCEEDED(ID3D11Device_QueryInterface(d.dev, &IID_IDXGIDevice, (void**)&xd)) &&
            SUCCEEDED(IDXGIDevice_GetAdapter(xd, &ad)))
            IDXGIAdapter_GetDesc(ad, &desc);
        if (ad) IDXGIAdapter_Release(ad);
        if (xd) IDXGIDevice_Release(xd);
        fprintf(stderr, "[present] Direct3D 11%s: %ls\n", warp ? " (WARP)" : "", desc.Description);
    }
    return 1;
}

static int want_warp(void) {
    char v[16];
    return GetEnvironmentVariableA("PRESENT_DRIVER", v, sizeof v) && !_stricmp(v, "warp");
}

static int ready(void) {
    if (d.failed) return 0;
    if (d.dev) return 1;
    if (init(want_warp()) || (!d.failed && init(1))) return 1;   /* no GPU: WARP */
    return d.failed ? 0 : fail("device", 0);
}

static int make_swap_chain(HWND hw) {
    IDXGIDevice* xd = NULL;
    IDXGIAdapter* ad = NULL;
    IDXGIFactory* fa = NULL;
    DXGI_SWAP_CHAIN_DESC sd = {0};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hw;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    HRESULT hr = ID3D11Device_QueryInterface(d.dev, &IID_IDXGIDevice, (void**)&xd);
    if (SUCCEEDED(hr)) hr = IDXGIDevice_GetAdapter(xd, &ad);
    if (SUCCEEDED(hr)) hr = IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory, (void**)&fa);
    if (SUCCEEDED(hr)) hr = IDXGIFactory_CreateSwapChain(fa, (IUnknown*)d.dev, &sd, &d.sc);
    if (SUCCEEDED(hr))   /* Alt+Enter is ours (borderless), not DXGI's exclusive fullscreen */
        IDXGIFactory_MakeWindowAssociation(fa, hw, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    if (fa) IDXGIFactory_Release(fa);
    if (ad) IDXGIAdapter_Release(ad);
    if (xd) IDXGIDevice_Release(xd);
    if (FAILED(hr)) return 0;
    d.hwnd = hw;
    return 1;
}

/* The picture into the texture: 5-6-5 as it is where the GPU has the format,
 * anything else as 32-bit. */
static int upload(const present_frame* f) {
    DXGI_FORMAT fmt = f->bpp == 16 && !d.no565 ? DXGI_FORMAT_B5G6R5_UNORM : DXGI_FORMAT_B8G8R8X8_UNORM;
    if (!d.tex || d.tw != f->w || d.th != f->h || d.tfmt != fmt) {
        RELEASE(d.srv, ID3D11ShaderResourceView);
        RELEASE(d.tex, ID3D11Texture2D);
        D3D11_TEXTURE2D_DESC td = {0};
        td.Width = f->w; td.Height = f->h; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = fmt; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(d.dev, &td, NULL, &d.tex))) {
            if (fmt != DXGI_FORMAT_B5G6R5_UNORM) return 0;
            d.no565 = 1;                   /* not every GPU samples 5-6-5: convert instead */
            return upload(f);
        }
        ID3D11Device_CreateShaderResourceView(d.dev, (ID3D11Resource*)d.tex, NULL, &d.srv);
        d.tw = f->w; d.th = f->h; d.tfmt = fmt;
    }
    const void* px = f->px;
    UINT pitch = f->pitch ? (UINT)f->pitch : (UINT)(f->w * f->bpp / 8);
    if (fmt == DXGI_FORMAT_B8G8R8X8_UNORM && f->bpp != 32) {
        if (!(px = present_xrgb(f))) return 0;
        pitch = (UINT)f->w * 4;
    }
    ID3D11DeviceContext_UpdateSubresource(d.ctx, (ID3D11Resource*)d.tex, 0, NULL, px, pitch, 0);
    return 1;
}

static int window_target(HWND hw, int cw, int ch) {
    if (d.sc && hw != d.hwnd) {
        /* The game threw its window away and made another (Jagged Alliance 2 does
         * at start): the swap chain is the old one's. Refusing the new window left
         * the rest of the run to GDI, without any of the scalings. */
        ID3D11DeviceContext_OMSetRenderTargets(d.ctx, 0, NULL, NULL);
        RELEASE(d.rtv, ID3D11RenderTargetView); RELEASE(d.sc, IDXGISwapChain);
        ID3D11DeviceContext_ClearState(d.ctx);
        ID3D11DeviceContext_Flush(d.ctx);      /* a flip-model chain goes only when nothing holds it */
        d.hwnd = NULL; d.cw = d.ch = 0;
    }
    if (!d.sc && !make_swap_chain(hw)) {
        /* A GPU that will not present to this window (a remote session): WARP will. */
        int was_warp = want_warp();
        release_all();
        if (was_warp || !init(1) || !make_swap_chain(hw)) return fail("swap chain", 0);
    }
    if (!d.rtv || cw != d.cw || ch != d.ch) {
        RELEASE(d.rtv, ID3D11RenderTargetView);
        ID3D11DeviceContext_OMSetRenderTargets(d.ctx, 0, NULL, NULL);
        if (FAILED(IDXGISwapChain_ResizeBuffers(d.sc, 0, cw, ch, DXGI_FORMAT_UNKNOWN, 0))) return 0;
        ID3D11Texture2D* back = NULL;
        IDXGISwapChain_GetBuffer(d.sc, 0, &IID_ID3D11Texture2D, (void**)&back);
        ID3D11Device_CreateRenderTargetView(d.dev, (ID3D11Resource*)back, NULL, &d.rtv);
        ID3D11Texture2D_Release(back);
        d.cw = cw; d.ch = ch;
    }
    return 1;
}

/* fsr's texture between its two passes, w x h. */
static int mid_target(int w, int h) {
    if (d.mid && d.mw == w && d.mh == h) return 1;
    release_mid();
    D3D11_TEXTURE2D_DESC td = {0};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(d.dev, &td, NULL, &d.mid)) ||
        FAILED(ID3D11Device_CreateRenderTargetView(d.dev, (ID3D11Resource*)d.mid, NULL, &d.mid_rtv)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(d.dev, (ID3D11Resource*)d.mid, NULL, &d.mid_srv))) {
        release_mid();
        return 0;
    }
    d.mw = w; d.mh = h;
    return 1;
}

/* One pass: a triangle over the viewport. */
static void pass(ID3D11RenderTargetView* to, const D3D11_VIEWPORT* vp, ID3D11PixelShader* ps, ID3D11ShaderResourceView* from) {
    ID3D11ShaderResourceView* none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(d.ctx, 0, 1, &none);   /* d.mid is read by one pass, drawn by the other */
    ID3D11DeviceContext_OMSetRenderTargets(d.ctx, 1, &to, NULL);
    ID3D11DeviceContext_RSSetViewports(d.ctx, 1, vp);
    ID3D11DeviceContext_PSSetShader(d.ctx, ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(d.ctx, 0, 1, &from);
    ID3D11DeviceContext_Draw(d.ctx, 3, 0);
}

static int offscreen_target(int w, int h) {
    if (d.off && d.ow == w && d.oh == h) return 1;
    RELEASE(d.off_rtv, ID3D11RenderTargetView); RELEASE(d.off, ID3D11Texture2D); RELEASE(d.stage, ID3D11Texture2D);
    D3D11_TEXTURE2D_DESC td = {0};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;   /* the swap chain's format */
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(ID3D11Device_CreateTexture2D(d.dev, &td, NULL, &d.off))) return 0;
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(ID3D11Device_CreateTexture2D(d.dev, &td, NULL, &d.stage))) return 0;
    ID3D11Device_CreateRenderTargetView(d.dev, (ID3D11Resource*)d.off, NULL, &d.off_rtv);
    d.ow = w; d.oh = h;
    return 1;
}

/* A texture's pixels to the CPU, rows of w * 4 bytes. */
static int read_back(ID3D11Texture2D* src, ID3D11Texture2D* stage, int w, int h, uint32_t* out) {
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11DeviceContext_CopyResource(d.ctx, (ID3D11Resource*)stage, (ID3D11Resource*)src);
    if (FAILED(ID3D11DeviceContext_Map(d.ctx, (ID3D11Resource*)stage, 0, D3D11_MAP_READ, 0, &m))) return 0;
    for (int y = 0; y < h; y++) memcpy(out + (size_t)y * w, (uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4);
    ID3D11DeviceContext_Unmap(d.ctx, (ID3D11Resource*)stage, 0);
    return 1;
}

static void write_shot(void) {
    ID3D11Texture2D *back = NULL, *st = NULL;
    D3D11_TEXTURE2D_DESC td;
    uint32_t* px = NULL;
    IDXGISwapChain_GetBuffer(d.sc, 0, &IID_ID3D11Texture2D, (void**)&back);
    if (!back) return;
    ID3D11Texture2D_GetDesc(back, &td);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(d.dev, &td, NULL, &st)) && (px = malloc((size_t)td.Width * td.Height * 4)) &&
        read_back(back, st, td.Width, td.Height, px) && !present_write_bmp(d.shot, px, td.Width, td.Height, td.Width * 4))
        fprintf(stderr, "[present] wrote %s (%ux%u)\n", d.shot, td.Width, td.Height);
    free(px);
    if (st) ID3D11Texture2D_Release(st);
    ID3D11Texture2D_Release(back);
    d.shot[0] = 0;
}

void present_d3d_shot(const char* path) { snprintf(d.shot, sizeof d.shot, "%s", path); }

int present_d3d_draw(HWND hw, const present_frame* f, const present_rect* r, int cw, int ch,
                     int scale, int look, int vsync, uint32_t* out) {
    if (!ready()) return 0;
    if (cw <= 0 || ch <= 0) return 1;      /* minimized */
    if (hw ? !window_target(hw, cw, ch) : !offscreen_target(cw, ch)) return 0;
    if (!upload(f)) return fail("texture", 0);

    int dw = r->right - r->left, dh = r->bottom - r->top;
    int fsr = scale == PRESENT_FSR && d.easu && d.rcas && dw >= f->w && dh >= f->h && mid_target(dw, dh);
    struct { float src[2], dst[2]; int mode, look; float org[2]; } c = {
        { (float)f->w, (float)f->h }, { (float)dw, (float)dh },
        scale == PRESENT_INTEGER ? PRESENT_NEAREST : scale == PRESENT_FSR ? PRESENT_SHARP : scale, look,
        { (float)r->left, (float)r->top } };
    ID3D11DeviceContext_UpdateSubresource(d.ctx, (ID3D11Resource*)d.cb, 0, NULL, &c, 0, 0);

    ID3D11RenderTargetView* rtv = hw ? d.rtv : d.off_rtv;
    static const float black[4] = { 0, 0, 0, 1 };
    ID3D11DeviceContext_ClearRenderTargetView(d.ctx, rtv, black);
    D3D11_VIEWPORT vp = { (float)r->left, (float)r->top, (float)dw, (float)dh, 0, 1 };
    ID3D11DeviceContext_IASetPrimitiveTopology(d.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(d.ctx, d.vs, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(d.ctx, 0, 2, d.samp);
    ID3D11DeviceContext_PSSetConstantBuffers(d.ctx, 0, 1, &d.cb);
    if (fsr) {
        D3D11_VIEWPORT whole = { 0, 0, (float)dw, (float)dh, 0, 1 };
        pass(d.mid_rtv, &whole, d.easu, d.srv);
        pass(rtv, &vp, d.rcas, d.mid_srv);
    } else pass(rtv, &vp, d.ps, d.srv);
    if (!hw) return read_back(d.off, d.stage, cw, ch, out);
    if (d.shot[0]) write_shot();
    IDXGISwapChain_Present(d.sc, vsync ? 1 : 0, 0);
    return 1;
}
