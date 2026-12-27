/*
 * Robin Hood: The Legend of Sherwood - static recompilation host.
 * Derived from the Jagged Alliance 2 host
 * (Jagged-Alliance-2-recompile-win11-mac, ja2-recomp/src/runtime/host.c).
 *
 * A 32-bit host on pcrecomp's runtime/native32 (the native bridge, callbacks
 * and machine lock; see its header). One guest module, lifted: Game.exe
 * (Spellbound / Wanadoo, v1.1, the GOG release, linked 2003-01-15, MSVC 6 with
 * a static CRT), at its linked base 0x00400000. Its other DLLs load natively
 * from the game folder: Fmod.dll (FMOD 3.6) and binkw32.dll (Bink video).
 * DirectDraw goes through native32's own wrapper (the system's ddraw.dll, kept
 * in a window), so the game folder's ddraw.dll, a wrapper of GOG's, stays out
 * (the system copy is loaded first, by path).
 *
 * What this file stands in for:
 *   - HKLM\Software\Spellbound Software\Robin Hood 1.0 (0x006A6DB4), which the
 *     game writes at every start (its reason to want administrator rights):
 *     served from robin.reg beside the host, never the real registry;
 *   - the picture: DirectDraw kept in the window (native32_dd_windowed) and
 *     each frame shown by pcrecomp's presenter;
 *   - the screen saver, which the game turns off for all of Windows.
 *
 * Two ways to run:
 *   - installed: this program IS the game's Game.exe. It finds game.recomp.img
 *     (the rebased image) beside itself, takes its own folder as the game's, and
 *     passes every argument it does not know to the game.
 *   - development: build\robin.exe --run [--game game] [--rebased work\rebased]
 *
 * It is linked for the Windows subsystem (no console window when GOG or
 * Explorer starts it). Its log goes to the standard handles when they were
 * redirected or a console is there to attach to, otherwise to
 * robin_recomp.log beside it; a crash report to robin_crash.log.
 *
 * Linked at /BASE:0x60000000 (CMakeLists.txt) so 0x00400000 is free.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dbghelp.h>
#include <mmsystem.h>
#include <share.h>
#pragma comment(lib, "winmm.lib")

#include "native32.h"
#include "recomp_trace.h"
#include "present/present.h"

/* ---- the guest module: same base as tools/rebase.py ---------------------- */
#define EXE_NAME "Game.exe"
#define EXE_BASE 0x00400000u
#define IMAGE_NAME "game.recomp.img"  /* the installed image, beside the host */

static char g_game_dir[MAX_PATH];
static char g_host_dir[MAX_PATH];
static char g_image[MAX_PATH];
static char g_guest_cmdline[4096];
static DWORD g_watchdog_s;
static int g_installed;
static int g_classic;                 /* --classic: the game's own blits, no presenter */
/* Bisecting a lift bug (pcrecomp docs/HYBRID.md): --native runs the original
 * exe's own machine code, --lift-range LO HI runs the lifted body of every
 * function in [LO, HI) inside it (more than one range allowed). */
static int g_native;
static uint32_t g_lift_lo[16], g_lift_hi[16];
static int g_lift_n;

#define ARG(n) MEM32(g_esp + 4 + 4 * (n))

static IMAGE_NT_HEADERS32* nt_of(uint32_t base) {
    uint8_t* b = (uint8_t*)(uintptr_t)base;
    return (IMAGE_NT_HEADERS32*)(b + ((IMAGE_DOS_HEADER*)b)->e_lfanew);
}

static int is_exe_name(const char* path) {
    const char* p = path;
    for (const char* s = path; *s; s++)
        if (*s == '\\' || *s == '/' || *s == ':') p = s + 1;
    return !_stricmp(p, EXE_NAME);
}

static int file_exists(const char* p) {
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

/* ---- the loader's shims (stdcall, arguments from g_esp) ----------------- */

static void shim_GetModuleHandleA(void) {
    const char* name = (const char*)(uintptr_t)ARG(0);
    g_eax = (!name || is_exe_name(name)) ? EXE_BASE : (uint32_t)(uintptr_t)GetModuleHandleA(name);
    g_esp += 4 + 1 * 4;
}

static void shim_GetModuleFileNameA(void) {
    char* out = (char*)(uintptr_t)ARG(1);
    uint32_t size = ARG(2);
    if (!ARG(0) || ARG(0) == EXE_BASE) {
        char path[MAX_PATH];
        _snprintf(path, sizeof path - 1, "%s\\%s", g_game_dir, EXE_NAME);
        path[MAX_PATH - 1] = 0;
        uint32_t len = (uint32_t)strlen(path);
        if (size) {
            uint32_t k = len < size ? len : size - 1;
            memcpy(out, path, k);
            out[k] = 0;
            len = k;
        }
        g_eax = len;
    } else {
        g_eax = GetModuleFileNameA((HMODULE)(uintptr_t)ARG(0), out, size);
    }
    g_esp += 4 + 3 * 4;
}

/* A message box is logged as well as shown: the game's errors (no sound device,
 * an old DirectX) are what a test run needs to see. Nobody could answer one on
 * the hidden desktop of --headless. */
static int g_headless;                /* --headless */
static void shim_MessageBoxA(void) {
    fprintf(stderr, "[messagebox] %s: %s\n", (char*)(uintptr_t)ARG(2), (char*)(uintptr_t)ARG(1));
    if (g_headless) g_eax = IDOK;
    else {
        int n = mach_release();          /* it pumps messages, for the game's window too */
        int r = MessageBoxA((HWND)(uintptr_t)ARG(0), (char*)(uintptr_t)ARG(1), (char*)(uintptr_t)ARG(2), ARG(3));
        mach_reacquire(n);
        g_eax = (uint32_t)r;
    }
    g_esp += 4 + 4 * 4;
}

/* The game's message function, (fatal, file, line, format, ...), written here and not
 * lifted (HOST_BODIES in run_lift.py): in this release build it put every message
 * together and then dropped it unless it was fatal, when it wrote a crash*.dat and
 * ended. They say what is wrong better than anything else, so they are logged: each
 * place in the game's code a few times, not every frame. */
void sub_005F8030(void) {
    static struct { uint32_t line; const char* file; int n; } seen[256];
    int fatal = ARG(0) & 0xFF;
    const char* file = (const char*)(uintptr_t)ARG(1);
    uint32_t line = ARG(2);
    char msg[1024];
    int k = 0;
    while (k < 255 && seen[k].n && (seen[k].line != line || seen[k].file != file)) k++;
    seen[k].line = line, seen[k].file = file;
    if (seen[k].n++ < 5 || fatal) {
        _vsnprintf(msg, sizeof msg - 1, (const char*)(uintptr_t)ARG(3), (va_list)(uintptr_t)(g_esp + 4 + 4 * 4));
        msg[sizeof msg - 1] = 0;
        const char* f = file ? strrchr(file, '\\') : NULL;
        fprintf(stderr, "[game] %s%s:%u in sub_%08X: %s%s", fatal ? "FATAL " : "", f ? f + 1 : file ? file : "?", line,
                g_cur_func, msg, *msg && msg[strlen(msg) - 1] == '\n' ? "" : "\n");
        if (fatal) {
            fflush(stderr);
            if (!g_headless) MessageBoxA(NULL, msg, "Robin Hood (recompiled)", MB_OK | MB_ICONERROR);
            TerminateProcess(GetCurrentProcess(), 3);
        }
    }
    g_esp += 4;                          /* cdecl: the caller takes its arguments back */
}

/* The game's own exit: logged with where it came from, then the real call. */
static void shim_ExitProcess(void) {
    fprintf(stderr, "[exit] ExitProcess(%u) in sub_%08X, last native call %s\n", ARG(0), g_cur_func, g_cur_import);
    fflush(stderr);
    fflush(stdout);
    ExitProcess(ARG(0));
}

/* The guest CRT installs its own unhandled-exception filter: a lifted
 * address native code cannot call, and it would replace the host's report. */
static void shim_SetUnhandledExceptionFilter(void) { g_eax = 0; g_esp += 4 + 4; }

/* The log names every file opened for writing (the saves, the settings) and every
 * open that fails. */
static void shim_CreateFileA(void) {
    const char* p = (const char*)(uintptr_t)ARG(0);
    g_eax = (uint32_t)(uintptr_t)CreateFileA(p, ARG(1), ARG(2), (LPSECURITY_ATTRIBUTES)(uintptr_t)ARG(3), ARG(4),
                                             ARG(5), (HANDLE)(uintptr_t)ARG(6));
    DWORD err = GetLastError();
    if ((ARG(1) & GENERIC_WRITE) || g_eax == (uint32_t)-1)
        fprintf(stderr, "[file] %s %s (disposition %u): %s %lu\n", (ARG(1) & GENERIC_WRITE) ? "write" : "read", p, ARG(4),
                g_eax == (uint32_t)-1 ? "failed, error" : "ok", g_eax == (uint32_t)-1 ? err : 0ul);
    SetLastError(err);
    g_esp += 4 + 7 * 4;
}

/* The game turns the screen saver off for the whole of Windows
 * (SPI_SETSCREENSAVEACTIVE, 0x0040A2D3). That setting is the user's. */
static void shim_SystemParametersInfoA(void) {
    g_eax = ARG(0) == SPI_SETSCREENSAVEACTIVE ? 1 :
            (uint32_t)SystemParametersInfoA(ARG(0), ARG(1), (void*)(uintptr_t)ARG(2), ARG(3));
    g_esp += 4 + 4 * 4;
}

/* ---- the registry --------------------------------------------------------
 * HKLM\Software\Spellbound Software\Robin Hood 1.0: the version and path the game
 * writes at every start (sub_0040A0D0), its Language (a folder's name, read at
 * 0x004091D8) and its sound settings. Served from robin.reg beside the host
 * (native32_registry), made on the first run; nothing is written to the real
 * registry, and no administrator rights are needed. */
static int registry_setup(void) {
    char file[MAX_PATH];
    _snprintf(file, sizeof file - 1, "%s\\robin.reg", g_host_dir);
    file[sizeof file - 1] = 0;
    if (GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES) {
        FILE* f = fopen(file, "w");
        if (!f) { fprintf(stderr, "cannot write %s\n", file); return 0; }
        fprintf(f, "REGEDIT4\n\n[HKEY_LOCAL_MACHINE\\Software\\Spellbound Software\\Robin Hood 1.0]\n");
        fclose(f);
        printf("  made %s\n", file);
    }
    return native32_registry(file);
}

/* ---- the picture: pcrecomp's presenter ----------------------------------- */
present_hooks present_title = {
    .name = "Robin Hood: The Legend of Sherwood", .ini = "robin_recomp.ini", .section = "display",
    .shape_w = 4, .shape_h = 3,
    /* Painted and rendered art, not pixel by pixel: AMD's FSR draws its edges
     * smooth. F10 or F12 for the others. */
    .scale = PRESENT_FSR,
};

static uint32_t* g_frame;            /* the last picture, 0x00RRGGBB */
static int g_frame_w, g_frame_h;
static HWND g_game_hwnd;
static unsigned g_frames;

/* By its class (0x006A7300): Windows puts windows of its own into the process,
 * and on the hidden desktop of --headless one of them ("UAC Input Indicator")
 * can come first. */
static BOOL CALLBACK find_game_window(HWND w, LPARAM out) {
    DWORD pid;
    char cls[64] = "";
    GetWindowThreadProcessId(w, &pid);
    GetClassNameA(w, cls, sizeof cls);
    if (pid == GetCurrentProcessId() && IsWindowVisible(w) && !strcmp(cls, "SBDRAW")) { *(HWND*)out = w; return FALSE; }
    return TRUE;
}

static int mask_shift(uint32_t m) { int s = 0; while (m && !(m & 1)) m >>= 1, s++; return s; }
static int mask_bits(uint32_t m) { int b = 0; m >>= mask_shift(m); while (m & 1) m >>= 1, b++; return b; }
static uint32_t expand(uint32_t v, uint32_t m) {
    int b = mask_bits(m);
    v = (v & m) >> mask_shift(m);
    return b >= 8 ? v >> (b - 8) : (v << (8 - b)) | (v >> (2 * b - 8 > 0 ? 2 * b - 8 : 0));
}

/* --fps N, 0 for no limit. In 2002 the display held the game back: it flips with
 * a wait for the picture to change. */
static int g_fps = 60;

/* The game stops while another program is in front (WM_ACTIVATEAPP, 0x0040959F:
 * it lets its input go, and takes it back when it is in front again). That is
 * kept. Only the hidden desktop of --headless is never in front: there the game
 * is told once that it is, and never that it is not. */
static WNDPROC g_active_proc;
#define TEST_ACTIVE 0x7E57              /* the control file's "active 0", let through */
static LRESULT CALLBACK active_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_ACTIVATEAPP && !wp && lp != TEST_ACTIVE) return 0;
    return CallWindowProcA(g_active_proc, h, m, wp, lp);
}
static void keep_active(HWND w) {
    g_active_proc = (WNDPROC)SetWindowLongPtrA(w, GWLP_WNDPROC, (LONG_PTR)active_proc);
    PostMessageA(w, WM_ACTIVATEAPP, TRUE, 0);   /* through the game's loop, on its thread */
    SetActiveWindow(w), SetFocus(w);
}

/* The presenter's thread. Showing a frame (Direct3D's Present) waits for the
 * display when frames come faster than it takes them, and on the game's
 * thread that held the game to the display's rate or worse. So the game's
 * thread only copies the frame (g_frame, under g_pcs) and wakes this thread,
 * which shows the newest. */
static CRITICAL_SECTION g_pcs;
static HANDLE g_pev, g_pthread;
static DWORD WINAPI presenter_thread(void* arg) {
    (void)arg;
    uint32_t* buf = NULL;
    int bw = 0, bh = 0;
    for (;;) {
        WaitForSingleObject(g_pev, INFINITE);
        EnterCriticalSection(&g_pcs);
        HWND hw = g_game_hwnd;
        int w = g_frame_w, h = g_frame_h;
        if (w != bw || h != bh) { free(buf); buf = (uint32_t*)malloc((size_t)w * h * 4); bw = w, bh = h; }
        if (buf && g_frame) memcpy(buf, g_frame, (size_t)w * h * 4);
        LeaveCriticalSection(&g_pcs);
        if (!hw || !buf) continue;
        present_frame f = { buf, w, h, 32, w * 4, NULL, 0, 0 };
        present_show(hw, &f);
    }
    return 0;
}

/* The blit of the back buffer to the primary: copy what it covers into the
 * frame, convert, and show the whole frame. 8-, 16- and 32-bit surfaces; the
 * 8-bit palette comes from the surface's own (IDirectDrawSurface::GetPalette). */
static int take_present(void* surface, int version, const void* src_rect) {
    typedef HRESULT (WINAPI *lock_t)(void*, RECT*, void*, DWORD, HANDLE);
    typedef HRESULT (WINAPI *unlock_t)(void*, RECT*);
    typedef HRESULT (WINAPI *getpal_t)(void*, void**);
    typedef HRESULT (WINAPI *getentries_t)(void*, DWORD, DWORD, DWORD, void*);
    void** vt = *(void***)surface;
    if (!vt) return 0;   /* released while a frame was pending (the game quitting) */
    uint8_t d[0x7C] = { 0 };
    *(DWORD*)d = version >= 4 ? 0x7C : 0x6C;
    /* No DDLOCK_WAIT: the game may hold its own lock on this surface while it
     * pumps messages, and a waiting lock on the same thread never returns. */
    if (((lock_t)vt[25])(surface, NULL, d, 0x10 /* READONLY */ | 0x800 /* NOSYSLOCK */, NULL) < 0) return 0;
    int h = *(int*)(d + 0x08), w = *(int*)(d + 0x0C), pitch = *(int*)(d + 0x10);
    const uint8_t* px = *(const uint8_t**)(d + 0x24);
    uint32_t bits = *(uint32_t*)(d + 0x54), rm = *(uint32_t*)(d + 0x58), gm = *(uint32_t*)(d + 0x5C),
             bm = *(uint32_t*)(d + 0x60);
    if (g_frames++ == 0)
        fprintf(stderr, "[present] %dx%d %ubpp masks %08X %08X %08X\n", w, h, bits, rm, gm, bm);
    if (g_frames <= 3 || (g_frames % 600) == 0) {
        unsigned sum = 0;
        for (int i = 0; i < 256 && i < w; i++) sum += *(const uint16_t*)(px + (size_t)(h / 2) * pitch + 2 * i);
        fprintf(stderr, "[present] frame %u surface %p px %p pitch %d rowsum %08X\n",
                g_frames, surface, (const void*)px, pitch, sum);
    }
    if (bits != 8 && bits != 16 && bits != 32) {
        ((unlock_t)vt[32])(surface, NULL);
        return 0;
    }
    if (!g_pev) { InitializeCriticalSection(&g_pcs); g_pev = CreateEventA(NULL, FALSE, FALSE, NULL); }
    EnterCriticalSection(&g_pcs);
    if (w != g_frame_w || h != g_frame_h) {
        free(g_frame);
        g_frame = (uint32_t*)calloc((size_t)w * h, 4);
        g_frame_w = w, g_frame_h = h;
    }
    RECT r = { 0, 0, w, h };
    if (src_rect) {
        r = *(const RECT*)src_rect;
        if (r.left < 0) r.left = 0;
        if (r.top < 0) r.top = 0;
        if (r.right > w) r.right = w;
        if (r.bottom > h) r.bottom = h;
    }
    if (bits == 8) {
        /* the surface's own palette (IDirectDrawPalette::GetEntries) */
        static uint32_t pal[256];
        void* p = NULL;
        uint8_t e[1024];
        if (((getpal_t)vt[20])(surface, &p) >= 0 && p) {
            void** pv = *(void***)p;
            if (((getentries_t)pv[4])(p, 0, 0, 256, e) >= 0)
                for (int i = 0; i < 256; i++)
                    pal[i] = ((uint32_t)e[4 * i] << 16) | ((uint32_t)e[4 * i + 1] << 8) | e[4 * i + 2];
        }
        for (int y = r.top; y < r.bottom; y++) {
            const uint8_t* row = px + (size_t)y * pitch;
            uint32_t* o = g_frame + (size_t)y * w;
            for (int x = r.left; x < r.right; x++) o[x] = pal[row[x]];
        }
    } else if (bits == 16) {
        /* through a table of all 65536 pixels, made once per format (the
         * masks worked out per pixel cost some 7 ms a frame). */
        static uint32_t* lut;
        static uint32_t lut_rm, lut_gm, lut_bm;
        if (!lut || lut_rm != rm || lut_gm != gm || lut_bm != bm) {
            if (!lut) lut = (uint32_t*)malloc(65536 * 4);
            for (uint32_t v = 0; v < 65536; v++) lut[v] = (expand(v, rm) << 16) | (expand(v, gm) << 8) | expand(v, bm);
            lut_rm = rm, lut_gm = gm, lut_bm = bm;
        }
        for (int y = r.top; y < r.bottom; y++) {
            const uint16_t* s = (const uint16_t*)(px + (size_t)y * pitch);
            uint32_t* o = g_frame + (size_t)y * w;
            for (int x = r.left; x < r.right; x++) o[x] = lut[s[x]];
        }
    } else {
        for (int y = r.top; y < r.bottom; y++) {
            const uint32_t* s = (const uint32_t*)(px + (size_t)y * pitch);
            uint32_t* o = g_frame + (size_t)y * w;
            for (int x = r.left; x < r.right; x++) o[x] = s[x] & 0xFFFFFFu;
        }
    }
    LeaveCriticalSection(&g_pcs);
    ((unlock_t)vt[32])(surface, NULL);
    /* The game may make a new window (its own one per display mode): the
     * presenter follows whichever is the game's now. */
    if (g_game_hwnd && !IsWindow(g_game_hwnd)) g_game_hwnd = NULL, g_active_proc = NULL;
    if (!g_game_hwnd) {
        EnumWindows(find_game_window, (LPARAM)&g_game_hwnd);
        if (g_game_hwnd) fprintf(stderr, "[host] the game's window: %p\n", (void*)g_game_hwnd);
    }
    if (!g_game_hwnd) return 0;
    if (!g_pthread) {
        /* The first frame here: the presenter takes the window over on the
         * window's own thread; from then on its thread shows the frames. */
        present_frame f = { g_frame, w, h, 32, w * 4, NULL, 0, 0 };   /* square pixels */
        present_show(g_game_hwnd, &f);
        g_pthread = CreateThread(NULL, 0, presenter_thread, NULL, 0, NULL);
    } else
        SetEvent(g_pev);
    if (g_headless && g_present_owns_window && !g_active_proc) keep_active(g_game_hwnd);
    return 1;
}

/* The mouse and the keyboard are read through DirectInput only, as movements and
 * presses, never as a place in a window: nothing of the pointer has to be put
 * from the window's pixels into the picture's. While the presenter's own menu
 * (F10) is open the game gets none of it. */
static int input_blocked(void) { return present_menu_open; }

/* A mission puts Windows' pointer in the middle of the window (0x0050F98E). Not
 * when another program is in front, and not in a hidden test. */
static void shim_SetCursorPos(void) {
    g_eax = 1;
    if (!g_headless && GetForegroundWindow() == g_game_hwnd) g_eax = SetCursorPos((int)ARG(0), (int)ARG(1));
    g_esp += 4 + 2 * 4;
}

/* A frame drawn since the last present goes out once per pass of the game's loop. */
static volatile LONG g_peeks;
static void paused_title(int on);
/* The game takes the mouse and the keyboard once, as it is told that it is in front
 * (0x004095F0), and Windows gives them only to the window that is. When that failed the
 * game went on without either: no Esc in the movie, no pointer, and clicking the
 * window did not help, as it took itself for active already. So while it runs in
 * front without them it is told again: its flag (0x006A6D27) down, and the message. */
static void input_again(void) {
    static DWORD last;
    DWORD now = GetTickCount();
    if (now - last < 500) return;
    last = now;
    uint32_t in = MEM32(0x006C1838);     /* its input: +0x2A5 there is a keyboard, +0x2A9 taken */
    if (!in || !g_game_hwnd || MEM8(0x006A6D27) != 1 || MEM8(in + 0x2A5) != 1 || MEM8(in + 0x2A9)) return;
    if (!g_headless && GetForegroundWindow() != g_game_hwnd) return;
    fprintf(stderr, "[input] in front without mouse and keyboard: taking them again\n");
    MEM8(0x006A6D27) = 0;
    PostMessageA(g_game_hwnd, WM_ACTIVATEAPP, TRUE, 0);
}
static void shim_PeekMessageA(void) {
    InterlockedIncrement(&g_peeks);
    paused_title(0);
    input_again();
    if (!g_classic) native32_dd_flush();
    void* msg = (void*)(uintptr_t)ARG(0);
    void* w = (void*)(uintptr_t)ARG(1);
    unsigned lo = ARG(2), hi = ARG(3), rm = ARG(4);
    g_eax = (uint32_t)native32_peek_message(msg, w, lo, hi, rm);   /* other guest threads may run meanwhile */
    g_esp += 4 + 5 * 4;
}

/* Paused: with another program in front the game only waits here (0x005E1418, its one
 * GetMessage). Frames go out in PeekMessage, which it does not call then, so the last
 * one drawn never did: started behind another window, it stayed black until a
 * click. It goes out before the wait, and the title says what to do. */
static char g_title[128];               /* the title while it is replaced, or "" */
static void paused_title(int on) {
    if (g_headless || !g_game_hwnd || on == !!*g_title) return;
    char t[192];
    int n = mach_release();
    if (on) {
        GetWindowTextA(g_game_hwnd, g_title, sizeof g_title);
        if (!*g_title) strcpy(g_title, "Robin Hood");
        snprintf(t, sizeof t, "%s - paused, click here to go on", g_title);
        SetWindowTextA(g_game_hwnd, t);
    } else {
        SetWindowTextA(g_game_hwnd, g_title);
        *g_title = 0;
    }
    mach_reacquire(n);
}
static void shim_GetMessageA(void) {
    MSG* msg = (MSG*)(uintptr_t)ARG(0);
    HWND w = (HWND)(uintptr_t)ARG(1);
    unsigned lo = ARG(2), hi = ARG(3);
    int r = -1;
    paused_title(1);
    while (!w || IsWindow(w)) {
        if (!g_classic) native32_dd_flush();
        if (native32_peek_message(msg, w, lo, hi, PM_REMOVE)) {
            r = msg->message != WM_QUIT;
            break;
        }
        int n = mach_release();
        MsgWaitForMultipleObjects(0, NULL, FALSE, 50, QS_ALLINPUT);
        mach_reacquire(n);
    }
    g_eax = (uint32_t)r;
    g_esp += 4 + 4 * 4;
}

/* A movie's next picture is waited for by asking Bink again and again (0x004012FD),
 * a whole core for nothing, and the game's input thread hardly got a turn: Esc did
 * not end the movie. So "not yet" is answered a millisecond later, with the
 * machine given up. */
static void shim_BinkWait(void) {
    static int (WINAPI *real)(void*);
    if (!real) {
        real = (int (WINAPI*)(void*))GetProcAddress(GetModuleHandleA("binkw32.dll"), "_BinkWait@4");
    }
    void* bink = (void*)(uintptr_t)ARG(0);
    int n = mach_release();
    int wait = real(bink);
    if (wait) Sleep(1);
    mach_reacquire(n);
    g_eax = (uint32_t)wait;
    g_esp += 4 + 1 * 4;
}

/* A mission's step lasts until 40 ms have passed (400 in the one other case), asked for
 * again and again (0x0051011D): a whole core for nothing. And Windows' count moves
 * 15.6 ms at a time, so 40 came out as 47: 21 pictures a second and not the 25 the
 * game wants. It gets a count by the millisecond; who asks many times within one
 * is waiting, and sleeps until the next with the machine given up. */
static void shim_GetTickCount(void) {
    static DWORD last;
    static int same;
    DWORD t = timeGetTime();
    if (t != last) same = 0;
    else if (++same >= 8) {
        int n = mach_release();
        Sleep(1);
        mach_reacquire(n);
        same = 0;
        t = timeGetTime();
    }
    last = t;
    g_eax = t;
    g_esp += 4;
}

/* The window's X, or Alt+F4. Full screen in 2002 had no X: the game only notes a
 * destroyed window (0x006C06AC), a mission looks at the note but the menus and the
 * movies never do, so the window went and the game ran on unseen. Its files are
 * open only while it saves or loads, on this same thread, so nothing is half
 * written here: the program ends. */
static void shim_DefWindowProcA(void) {
    HWND h = (HWND)(uintptr_t)ARG(0);
    UINT m = ARG(1);
    WPARAM w = ARG(2);
    LPARAM l = (LPARAM)ARG(3);
    if (m == WM_CLOSE && h == g_game_hwnd) {
        fprintf(stderr, "[exit] the window was closed\n");
        fflush(stderr), fflush(stdout);
        TerminateProcess(GetCurrentProcess(), 0);
    }
    int n = mach_release();
    LRESULT res = DefWindowProcA(h, m, w, l);
    mach_reacquire(n);
    g_eax = (uint32_t)res;
    g_esp += 4 + 4 * 4;
}

static native32_shim_t g_shims[] = {
    { "DefWindowProcA", shim_DefWindowProcA },
    { "_BinkWait@4", shim_BinkWait },
    { "GetTickCount", shim_GetTickCount },
    { "ExitProcess", shim_ExitProcess },
    { "GetModuleHandleA", shim_GetModuleHandleA },
    { "GetModuleFileNameA", shim_GetModuleFileNameA },
    { "MessageBoxA", shim_MessageBoxA },
    { "SetUnhandledExceptionFilter", shim_SetUnhandledExceptionFilter },
    { "CreateFileA", shim_CreateFileA },
    { "SystemParametersInfoA", shim_SystemParametersInfoA },
    { "PeekMessageA", shim_PeekMessageA },
    { "GetMessageA", shim_GetMessageA },
    { "SetCursorPos", shim_SetCursorPos },
};

/* ---- diagnostics ---------------------------------------------------------- */

void recomp_not_lifted(uint32_t va) {
    fprintf(stderr, "\n[not-lifted] sub_%08X  (called from 0x%08X)\n", va, g_cur_func);
    recomp_dump_trace("not-lifted");
    native32_dump_icalls(8);
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 2);
}

static const char* module_of(uint32_t va) {
    if (va >= EXE_BASE && native32_in_guest(EXE_BASE) && va < EXE_BASE + nt_of(EXE_BASE)->OptionalHeader.SizeOfImage)
        return EXE_NAME;
    return "";
}

static char g_crash_buf[8192];
static int g_crash_len;
static void crash_emit(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf(g_crash_buf + g_crash_len, sizeof g_crash_buf - 1 - g_crash_len, fmt, ap);
    va_end(ap);
    if (n > 0) g_crash_len += n;
}

/* The report and the end of the process: a fault in lifted code (the host
 * image), an execute fault anywhere, or whatever no handler took. */
static LONG crash_report(EXCEPTION_POINTERS* ep) {
    static volatile LONG once;
    EXCEPTION_RECORD* r = ep->ExceptionRecord;
    if (InterlockedExchange(&once, 1)) {
        char buf[160];
        int n = _snprintf(buf, sizeof buf, "\n[crash] SECOND fault 0x%08lX at %p while reporting; terminating\n",
                          r->ExceptionCode, r->ExceptionAddress);
        DWORD w;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), buf, n > 0 ? (DWORD)n : 0, &w, NULL);
        TerminateProcess(GetCurrentProcess(), 3);
    }
    crash_emit("\n=== fault 0x%08lX at 0x%p, thread %lu, t=%lu ===\n", r->ExceptionCode, r->ExceptionAddress,
               GetCurrentThreadId(), GetTickCount());
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2) {
        ULONG_PTR op = r->ExceptionInformation[0];
        uint32_t at = (uint32_t)r->ExceptionInformation[1];
        crash_emit("  %s of 0x%08X %s\n", op == 0 ? "read" : op == 1 ? "write" : "execute", at, module_of(at));
    }
    crash_emit("  in lifted sub_%08X (%s), last native call %s\n", g_cur_func, module_of(g_cur_func),
               g_cur_import);
    if (r->ExceptionCode == EXCEPTION_STACK_OVERFLOW) {
        crash_emit("  stack overflow: esp 0x%p\n", (void*)(uintptr_t)ep->ContextRecord->Esp);
    } else {
        HANDLE proc = GetCurrentProcess(), thr = GetCurrentThread();
        STACKFRAME64 sf;
        CONTEXT ctx = *ep->ContextRecord;
        memset(&sf, 0, sizeof sf);
        sf.AddrPC.Offset = ctx.Eip; sf.AddrPC.Mode = AddrModeFlat;
        sf.AddrFrame.Offset = ctx.Ebp; sf.AddrFrame.Mode = AddrModeFlat;
        sf.AddrStack.Offset = ctx.Esp; sf.AddrStack.Mode = AddrModeFlat;
        SymSetOptions(SymGetOptions() | SYMOPT_LOAD_LINES);
        SymInitialize(proc, NULL, TRUE);
        __try {
            char sym[256] = "";
            DWORD64 disp = 0;
            SYMBOL_INFO* si = (SYMBOL_INFO*)sym;
            si->SizeOfStruct = sizeof(SYMBOL_INFO);
            si->MaxNameLen = sizeof(sym) - sizeof(SYMBOL_INFO);
            if (SymFromAddr(proc, (DWORD64)(uintptr_t)r->ExceptionAddress, &disp, si))
                crash_emit("  faulting instruction in %s+0x%X\n", si->Name, (unsigned)disp);
            IMAGEHLP_LINE64 ln;
            DWORD ld = 0;
            memset(&ln, 0, sizeof ln);
            ln.SizeOfStruct = sizeof ln;
            if (SymGetLineFromAddr64(proc, (DWORD64)(uintptr_t)r->ExceptionAddress, &ld, &ln))
                crash_emit("  at %s:%lu\n", ln.FileName, ln.LineNumber);
            crash_emit("  native stack:\n");
            for (int i = 0; i < 16; i++) {
                if (!StackWalk64(IMAGE_FILE_MACHINE_I386, proc, thr, &sf, &ctx, NULL,
                                 SymFunctionTableAccess64, SymGetModuleBase64, NULL) || !sf.AddrPC.Offset)
                    break;
                char sname[160] = "";
                DWORD64 sd = 0;
                SYMBOL_INFO* si2 = (SYMBOL_INFO*)sname;
                si2->SizeOfStruct = sizeof(SYMBOL_INFO);
                si2->MaxNameLen = sizeof(sname) - sizeof(SYMBOL_INFO);
                if (SymFromAddr(proc, sf.AddrPC.Offset, &sd, si2))
                    crash_emit("    %p  %s+0x%X\n", (void*)(uintptr_t)sf.AddrPC.Offset, si2->Name, (unsigned)sd);
                else
                    crash_emit("    %p\n", (void*)(uintptr_t)sf.AddrPC.Offset);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            crash_emit("  (native stack walk faulted; the rest of the report stands)\n");
        }
    }
    crash_emit("  eax=%08X ecx=%08X edx=%08X ebx=%08X esp=%08X ebp=%08X esi=%08X edi=%08X\n",
               g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi);
    crash_emit("  native: eax=%08X ecx=%08X edx=%08X ebx=%08X esp=%08X ebp=%08X esi=%08X edi=%08X eip=%08X\n",
               (unsigned)ep->ContextRecord->Eax, (unsigned)ep->ContextRecord->Ecx, (unsigned)ep->ContextRecord->Edx,
               (unsigned)ep->ContextRecord->Ebx, (unsigned)ep->ContextRecord->Esp, (unsigned)ep->ContextRecord->Ebp,
               (unsigned)ep->ContextRecord->Esi, (unsigned)ep->ContextRecord->Edi, (unsigned)ep->ContextRecord->Eip);
    crash_emit("last indirect calls (newest first):\n");
    for (int i = 1; i <= 12 && i <= (int)g_icall_trace_idx; i++) {
        uint32_t k = (g_icall_trace_idx - i) & (ICALL_TRACE_SIZE - 1);
        const char* nm = native32_name(g_icall_trace[k]);
        if (!nm) nm = native32_shim_name_by_va(g_icall_trace[k]);
        crash_emit("  0x%08X  from 0x%08X  %s%s\n", g_icall_trace[k], g_icall_from[k], nm ? nm : "",
                   nm ? "" : module_of(g_icall_trace[k]));
    }
    fputs(g_crash_buf, stderr);
    fflush(stderr);
    char path[MAX_PATH];
    _snprintf(path, sizeof path - 1, "%s\\robin_crash.log", g_host_dir);
    path[sizeof path - 1] = 0;
    HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD w;
        WriteFile(f, g_crash_buf, (DWORD)g_crash_len, &w, NULL);
        CloseHandle(f);
    }
    recomp_trace_flush();
    if (g_installed) {
        char msg[MAX_PATH + 200];
        _snprintf(msg, sizeof msg - 1,
                  "The recompiled game stopped with a fault.\n\nThe report is in\n%s", path);
        msg[sizeof msg - 1] = 0;
        MessageBoxA(NULL, msg, "Robin Hood (recompiled)", MB_OK | MB_ICONERROR);
    }
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_CONTINUE_SEARCH;
}

static LONG CALLBACK crash(EXCEPTION_POINTERS* ep) {
    EXCEPTION_RECORD* r = ep->ExceptionRecord;
    if ((r->ExceptionCode & 0xF0000000u) != 0xC0000000u) return EXCEPTION_CONTINUE_SEARCH;
    /* A fault inside a native DLL that is not an execute fault is first-chance:
     * leave it to the DLL's own __try; one nobody handles reaches
     * crash_unhandled. */
    if (!(r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 &&
          r->ExceptionInformation[0] == 8)) {
        HMODULE fm = NULL;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)r->ExceptionAddress, &fm) && fm && fm != GetModuleHandleA(NULL))
            return EXCEPTION_CONTINUE_SEARCH;
    }
    return crash_report(ep);
}

static LONG WINAPI crash_unhandled(EXCEPTION_POINTERS* ep) { return crash_report(ep); }

/* ---- --shot S FILE: the presenter's last frame, as a .bmp ---------------- */
static DWORD g_shot_s[8];
static char g_shot_file[8][MAX_PATH];
static int g_shots;

static void shot(const char* file) {
    if (g_pev) EnterCriticalSection(&g_pcs);      /* the game's thread may be drawing the next one */
    int w = g_frame_w, h = g_frame_h;
    if (!g_frame || !w || !h) {
        if (g_pev) LeaveCriticalSection(&g_pcs);
        printf("[shot] no frame yet\n");
        return;
    }
    DWORD stride = (w * 3 + 3) & ~3u, size = stride * h;
    uint8_t* out = (uint8_t*)calloc(1, size);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t p = g_frame[(size_t)y * w + x];
            uint8_t* o = out + (size_t)(h - 1 - y) * stride + x * 3;
            o[0] = (uint8_t)p, o[1] = (uint8_t)(p >> 8), o[2] = (uint8_t)(p >> 16);
        }
    LeaveCriticalSection(&g_pcs);
    BITMAPINFOHEADER bh = { sizeof bh, w, h, 1, 24, BI_RGB };
    BITMAPFILEHEADER fh = { 0x4D42, sizeof fh + sizeof bh + size, 0, 0, sizeof fh + sizeof bh };
    FILE* f = fopen(file, "wb");
    if (f) {
        fwrite(&fh, sizeof fh, 1, f);
        fwrite(&bh, sizeof bh, 1, f);
        fwrite(out, size, 1, f);
        fclose(f);
        printf("[shot] frame %dx%d -> %s\n", w, h, file);
    }
    free(out);
}

static DWORD WINAPI shot_thread(LPVOID unused) {
    (void)unused;
    DWORD t0 = GetTickCount();
    for (int i = 0; i < g_shots; i++) {
        DWORD at = t0 + g_shot_s[i] * 1000, now = GetTickCount();
        if (at > now) Sleep(at - now);
        shot(g_shot_file[i]);
    }
    return 0;
}

/* ---- --control FILE: a test drives the running game by adding lines to it ---
 * "move X Y", "click X Y", "rclick X Y" in the game's pixels, "key DIK" (a
 * DirectInput code: 0x01 Esc, 0x1C Enter, 0x39 space), "hold DIK MS",
 * "noinput" (as if Windows had refused the mouse and the keyboard), "input" (logs whether the game has them),
 * "active 0" and "active 1" (another program comes in front, and goes), "wave MS" (small quick movements that end where they began), "wait MS", "shot FILE.bmp", "profile N" (N seconds, from now),
 * "post VK" (a key to the window, for the presenter's own keys and its menu),
 * "trace 1" (--native-trace, from now; "trace 0" ends it), "close" (the window's X), "quit".
 * The input goes to native32's stand-in for the DirectInput devices, not through
 * Windows: the real mouse and keyboard are left alone. */
static char g_control[MAX_PATH];
/* The game's pointer moves by what the mouse moves: first into the corner. */
static void test_move(int x, int y) {
    native32_input_mouse(-4000, -4000, 0), Sleep(80);
    native32_input_mouse(x, y, 0), Sleep(150);
}
/* The pointer waved about in small steps, as a hand does it, and back to where it was. */
static void test_wave(int ms) {
    static const int8_t d[8][2] = { {9, 4}, {7, -6}, {-5, 8}, {8, 5}, {-9, -4}, {-7, 6}, {5, -8}, {-8, -5} };
    for (int i = 0; i < ms / 8 / 64 * 64; i++) native32_input_mouse(d[i / 8 % 8][0], d[i / 8 % 8][1], 0), Sleep(8);
}
static DWORD WINAPI prof_thread(LPVOID unused);
static DWORD g_prof_s, g_prof_n;
static DWORD WINAPI control_thread(LPVOID unused) {
    (void)unused;
    static char line[1024];
    long pos = 0;
    for (;; Sleep(50)) {
        FILE* f = _fsopen(g_control, "rb", _SH_DENYNO);
        if (!f) continue;
        fseek(f, pos, SEEK_SET);
        while (fgets(line, sizeof line, f) && strchr(line, '\n')) {
            int x, y;
            pos = ftell(f);
            line[strcspn(line, "\r\n")] = 0;
            printf("[control] %s\n", line);
            if (sscanf(line, "move %d %d", &x, &y) == 2) test_move(x, y);
            else if (sscanf(line, "wave %d", &x) == 1) test_wave(x);
            else if (!strncmp(line, "noinput", 7)) MEM8(MEM32(0x006C1838) + 0x2A9) = 0;
            else if (!strncmp(line, "input", 5)) fprintf(stderr, "[input] active %d taken %d\n", MEM8(0x006A6D27), MEM8(MEM32(0x006C1838) + 0x2A9));
            else if (sscanf(line, "active %d", &x) == 1) PostMessageA(g_game_hwnd, WM_ACTIVATEAPP, x, TEST_ACTIVE);
            else if (sscanf(line, "click %d %d", &x, &y) == 2 || sscanf(line, "rclick %d %d", &x, &y) == 2) {
                int b = line[0] == 'r';
                test_move(x, y);
                native32_input_button(b, 1), Sleep(100), native32_input_button(b, 0);
            } else if (!strncmp(line, "key ", 4)) {
                x = (int)strtol(line + 4, NULL, 0);
                native32_input_key(x, 1), Sleep(80), native32_input_key(x, 0);
            } else if (sscanf(line, "hold %i %d", &x, &y) == 2) native32_input_key(x, 1), Sleep(y), native32_input_key(x, 0);
            else if (!strncmp(line, "wait ", 5)) Sleep(strtoul(line + 5, NULL, 0));
            else if (!strncmp(line, "shot ", 5)) shot(line + 5);
            else if (!strncmp(line, "profile ", 8)) g_prof_s = 0, g_prof_n = strtoul(line + 8, NULL, 0), prof_thread(NULL);
            else if (!strncmp(line, "post ", 5)) {
                CURSORINFO ci = { sizeof ci };
                x = (int)strtol(line + 5, NULL, 0);
                PostMessageA(g_game_hwnd, WM_KEYDOWN, x, 1), PostMessageA(g_game_hwnd, WM_KEYUP, x, 0xC0000001);
                Sleep(300);
                GetCursorInfo(&ci);
                printf("[post] vk %02X: menu %s, Windows' pointer %s\n", x, present_menu_open ? "open" : "closed", ci.flags & CURSOR_SHOWING ? "shown" : "hidden");
            } else if (sscanf(line, "trace %d", &x) == 1) native32_trace_native = x;
            else if (!strcmp(line, "close")) PostMessageA(g_game_hwnd, WM_CLOSE, 0, 0);
            else if (!strcmp(line, "quit")) ExitProcess(0);
        }
        fclose(f);
    }
}

/* --headless: the game's window goes to a desktop nobody sees, and its sound is
 * off. The program starts itself again there and waits; the job ends the game
 * when this process is ended. Returns -1 in the program itself. */
#define STARTED_ENV "ROBIN_STARTED"
static int starter(void) {
    char v[8], me[MAX_PATH], desk[64];
    if (!g_headless || GetEnvironmentVariableA(STARTED_ENV, v, sizeof v)) return -1;
    STARTUPINFOA si = { sizeof si };
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    _snprintf(desk, sizeof desk, "robin_%lu", GetCurrentProcessId());
    if (!CreateDesktopA(desk, NULL, NULL, 0, GENERIC_ALL, NULL)) {
        fprintf(stderr, "no hidden desktop (%lu)\n", GetLastError());
        return 1;
    }
    si.lpDesktop = desk;
    HANDLE job = CreateJobObjectA(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = { 0 };
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
    GetModuleFileNameA(NULL, me, MAX_PATH);
    SetEnvironmentVariableA(STARTED_ENV, "1");
    SetEnvironmentVariableA("PCRECOMP_MUTE", "1");   /* native32_init mutes, and unmutes in the next ordinary run */
    if (!CreateProcessA(me, GetCommandLineA(), NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, NULL, &si, &pi)) {
        fprintf(stderr, "cannot start the game (%lu)\n", GetLastError());
        return 1;
    }
    AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    return (int)code;
}

/* ---- --profile S N: where the game thread is, sampled each ms for N s ----- */
/* what the whole program has used of the processor, in ms */
static double cpu_ms(void) {
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    return (((uint64_t)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((uint64_t)u.dwHighDateTime << 32 | u.dwLowDateTime)) / 1e4;
}
typedef struct { uint32_t key; const char* imp; unsigned n; } prof_t;
static int prof_cmp(const void* a, const void* b) { return (int)((const prof_t*)b)->n - (int)((const prof_t*)a)->n; }
static DWORD WINAPI prof_thread(LPVOID unused) {
    (void)unused;
    enum { N = 4096 };
    static prof_t fn[N], im[256];
    int nf = 0, ni = 0;
    memset(fn, 0, sizeof fn), memset(im, 0, sizeof im);
    unsigned total = 0, frames0;
    LONG peeks0;
    timeBeginPeriod(1);
    Sleep(g_prof_s * 1000);
    frames0 = g_frames;
    peeks0 = g_peeks;
    double cpu0 = cpu_ms();
    DWORD end = GetTickCount() + g_prof_n * 1000;
    while (GetTickCount() < end) {
        uint32_t f = g_cur_func;
        const char* i = g_cur_import;
        int k;
        for (k = 0; k < nf && fn[k].key != f; k++) {}
        if (k == nf && nf < N) fn[nf++].key = f;
        if (k < N) fn[k].n++;
        for (k = 0; k < ni && im[k].imp != i; k++) {}
        if (k == ni && ni < 256) im[ni++].imp = i;
        if (k < 256) im[k].n++;
        total++;
        Sleep(1);
    }
    qsort(fn, nf, sizeof *fn, prof_cmp);
    qsort(im, ni, sizeof *im, prof_cmp);
    fprintf(stderr, "\n[profile] %lu s from %lu s: %u samples, %u frames presented (%.1f/s)\n", g_prof_n, g_prof_s,
            total, g_frames - frames0, (g_frames - frames0) / (double)g_prof_n);
    fprintf(stderr, "  processor: %.1f%% of one core\n", (cpu_ms() - cpu0) / (g_prof_n * 10.0));
    fprintf(stderr, "  PeekMessageA: %.1f/s\n", (g_peeks - peeks0) / (double)g_prof_n);
    for (int k = 0; k < nf && k < 20; k++)
        fprintf(stderr, "  %5.1f%%  sub_%08X\n", 100.0 * fn[k].n / total, fn[k].key);
    fprintf(stderr, "  last native call:\n");
    for (int k = 0; k < ni && k < 12; k++)
        fprintf(stderr, "  %5.1f%%  %s\n", 100.0 * im[k].n / total, im[k].imp ? im[k].imp : "?");
    return 0;
}

static DWORD WINAPI watchdog(LPVOID unused) {
    (void)unused;
    Sleep(g_watchdog_s * 1000);
    fprintf(stderr, "\n[watchdog] %lu s: in sub_%08X (%s), last native call %s, %u indirect calls, %u frames\n",
            g_watchdog_s, g_cur_func, module_of(g_cur_func), g_cur_import, g_icall_count, g_frames);
    native32_dump_icalls(8);
    recomp_trace_flush();
    fflush(stderr);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 4);
    return 0;
}

recomp_func_t recomp_lookup_manual(uint32_t va) {
    (void)va;
    return NULL;
}

/* ---- the log ---------------------------------------------------------------
 * A Windows-subsystem program has no console. Started from a terminal with
 * its output redirected it writes there; started from a console it attaches
 * to that one; otherwise (GOG, Explorer) to robin_recomp.log. */
static int std_ok(DWORD which) {
    HANDLE h = GetStdHandle(which);
    return h && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
}
static void log_setup(void) {
    if (std_ok(STD_ERROR_HANDLE) || std_ok(STD_OUTPUT_HANDLE)) {
        /* redirected: the CRT took the handles at start-up */
    } else if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
    } else {
        char path[MAX_PATH];
        _snprintf(path, sizeof path - 1, "%s\\robin_recomp.log", g_host_dir);
        path[sizeof path - 1] = 0;
        freopen(path, "w", stdout);
        _dup2(_fileno(stdout), _fileno(stderr));
    }
    setvbuf(stderr, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
}

/* The guest's command line: its exe, then each argument the host did not
 * take, quoted as it came. */
static void cmdline_add(const char* a) {
    size_t n = strlen(g_guest_cmdline);
    int q = !*a || strpbrk(a, " \t") != NULL;
    _snprintf(g_guest_cmdline + n, sizeof g_guest_cmdline - 1 - n, q ? " \"%s\"" : " %s", a);
}

static void usage(void) {
    printf("usage: robin [--run] [--game DIR] [--rebased DIR] [--watchdog S] [--shot S FILE.bmp]\n"
           "           [--profile S N] [--classic] [--fps N]\n"
           "           [--control FILE] [--headless]\n"
           "           [--native] [--lift-range LO HI]...   (bisecting a lift bug)\n"
           "           [--native-trace] [--callbacks] [-- GAME ARGS...]\n"
           "Installed (game.recomp.img beside it) it runs the game at once; options it does\n"
           "not know go to the game.\n");
    recomp_trace_help();
}

#define GAME_STACK (64u << 20)          /* the game thread's stack reserve */
static int g_run;
static DWORD WINAPI game_thread(LPVOID unused);

int main(int argc, char** argv) {
    const char* game = NULL;
    const char* rebased = NULL;
    GetModuleFileNameA(NULL, g_host_dir, MAX_PATH);
    { char* s = strrchr(g_host_dir, '\\'); if (s) *s = 0; }
    log_setup();
    present_load_settings();   /* the ini beside the program; the command line wins */

    /* Installed: the image beside the host, the host's folder is the game's. */
    char beside[MAX_PATH];
    _snprintf(beside, sizeof beside - 1, "%s\\%s", g_host_dir, IMAGE_NAME);
    beside[sizeof beside - 1] = 0;
    g_installed = file_exists(beside);
    g_run = g_installed;

    int passthrough = 0;
    char extra[16][MAX_PATH];
    int nextra = 0;
    for (int i = 1; i < argc; i++) {
        if (passthrough) { if (nextra < 16) strcpy_s(extra[nextra++], MAX_PATH, argv[i]); continue; }
        int n = recomp_trace_arg(argc, argv, i);
        if (n) { i += n - 1; continue; }
        if (present_arg(argc, argv, &i)) continue;   /* --fullscreen, --windowed, --vsync 0|1, ... */
        if (!strcmp(argv[i], "--")) passthrough = 1;
        else if (!strcmp(argv[i], "--run")) g_run = 1;
        else if (!strcmp(argv[i], "--dry-run")) g_run = 0;
        else if (!strcmp(argv[i], "--classic")) g_classic = 1;
        else if (!strcmp(argv[i], "--game") && i + 1 < argc) game = argv[++i];
        else if (!strcmp(argv[i], "--rebased") && i + 1 < argc) rebased = argv[++i];
        else if (!strcmp(argv[i], "--watchdog") && i + 1 < argc) g_watchdog_s = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--shot") && i + 2 < argc && g_shots < 8) {
            g_shot_s[g_shots] = strtoul(argv[++i], NULL, 0);
            GetFullPathNameA(argv[++i], MAX_PATH, g_shot_file[g_shots++], NULL);
        }
        else if (!strcmp(argv[i], "--profile") && i + 2 < argc) {
            g_prof_s = strtoul(argv[++i], NULL, 0);
            g_prof_n = strtoul(argv[++i], NULL, 0);
        }
        else if (!strcmp(argv[i], "--control") && i + 1 < argc) GetFullPathNameA(argv[++i], MAX_PATH, g_control, NULL);
        else if (!strcmp(argv[i], "--headless")) g_headless = 1;
        else if (!strcmp(argv[i], "--fps") && i + 1 < argc) g_fps = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--native")) g_native = 1;
        else if (!strcmp(argv[i], "--lift-range") && i + 2 < argc && g_lift_n < 16) {
            g_native = 1;
            g_lift_lo[g_lift_n] = strtoul(argv[++i], NULL, 16);
            g_lift_hi[g_lift_n++] = strtoul(argv[++i], NULL, 16);
        }
        else if (!strcmp(argv[i], "--native-trace")) native32_trace_native = 1;
        else if (!strcmp(argv[i], "--callbacks")) native32_trace_callbacks = 1;
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { usage(); return 0; }
        else if (g_installed || argv[i][0] != '-') {
            if (nextra < 16) strcpy_s(extra[nextra++], MAX_PATH, argv[i]);   /* the game's own option */
        }
        else { usage(); return 1; }
    }
    if (g_run) {
        int code = starter();
        if (code >= 0) return code;
    }
    if (g_installed) {
        strcpy_s(g_game_dir, sizeof g_game_dir, g_host_dir);
        strcpy_s(g_image, sizeof g_image, beside);
    } else {
        GetFullPathNameA(game ? game : "game", MAX_PATH, g_game_dir, NULL);
        char p[MAX_PATH];
        _snprintf(p, sizeof p - 1, "%s\\%s", rebased ? rebased : "work\\rebased", EXE_NAME);
        p[sizeof p - 1] = 0;
        GetFullPathNameA(p, MAX_PATH, g_image, NULL);
    }
    if (game && g_installed) GetFullPathNameA(game, MAX_PATH, g_game_dir, NULL);
    _snprintf(g_guest_cmdline, sizeof g_guest_cmdline - 1, "\"%s\\%s\"", g_game_dir, EXE_NAME);
    for (int i = 0; i < nextra; i++) cmdline_add(extra[i]);

    /* The game's span reserved before anything else is placed there. */
    if (!native32_hold_image(g_image, EXE_BASE))
        fprintf(stderr, "warning: could not reserve the game's address range; running without\n");
    /* The lifted code runs on a thread with a large stack (the host links a
     * small /STACK, so that its main stack fits below 0x00400000). */
    HANDLE t = CreateThread(NULL, GAME_STACK, game_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!t) { fprintf(stderr, "cannot start the game thread (%lu)\n", GetLastError()); return 1; }
    WaitForSingleObject(t, INFINITE);
    DWORD code = 1;
    GetExitCodeThread(t, &code);
    fprintf(stderr, "[host] pid %lu: the game thread ended, %lu\n", GetCurrentProcessId(), code);
    return (int)code;
}

static void fatal(const char* fmt, const char* arg) {
    char msg[1024];
    _snprintf(msg, sizeof msg - 1, fmt, arg);
    msg[sizeof msg - 1] = 0;
    fprintf(stderr, "%s\n", msg);
    if (g_installed) MessageBoxA(NULL, msg, "Robin Hood (recompiled)", MB_OK | MB_ICONERROR);
}

static DWORD WINAPI game_thread(LPVOID unused) {
    (void)unused;
    present_dpi_aware();
    timeBeginPeriod(1);                  /* the waits of shim_GetTickCount and shim_BinkWait */
    native32_init();
    if (!g_classic) {
        native32_on_present_take(take_present);
        native32_dd_fps(g_fps);
        native32_dd_windowed();   /* full-screen DirectDraw kept in the window */
    }
    native32_input_blocked(input_blocked);
    if (g_headless || g_control[0]) native32_input_synthetic(1);
    native32_set_command_line(g_guest_cmdline);
    AddVectoredExceptionHandler(0, crash);
    SetUnhandledExceptionFilter(crash_unhandled);
    printf("Robin Hood recomp host%s\n  lifted functions in dispatch: %u\n"
           "  game %s\n  image %s\n  command line %s\n",
           g_installed ? " (installed)" : "", recomp_dispatch_count, g_game_dir, g_image, g_guest_cmdline);
    if (!registry_setup()) { fprintf(stderr, "no registry file\n"); return 1; }

    /* The system's ddraw.dll first: the game folder's is a wrapper of GOG's,
     * which the recompiled game does not want (native32 wraps the system's).
     * A bare LoadLibraryA("ddraw.dll") later returns the module already
     * loaded under that name, whichever folder it came from. */
    {
        char sys[MAX_PATH], path[MAX_PATH];
        GetSystemDirectoryA(sys, sizeof sys);
        _snprintf(path, sizeof path - 1, "%s\\ddraw.dll", sys);
        path[sizeof path - 1] = 0;
        if (LoadLibraryA(path))
            printf("  ddraw: the system's, from %s\n", path);
        else
            printf("  ddraw: the system's could not be loaded (%lu); the game folder's will be\n", GetLastError());
    }

    /* Fmod.dll and binkw32.dll come from the game folder. */
    SetDllDirectoryA(g_game_dir);

    uint32_t span = native32_map(g_image, EXE_BASE);
    if (!span) { fatal("cannot map the game's image %s", g_image); return 1; }
    printf("  mapped %-14s 0x%08X-0x%08X\n", EXE_NAME, EXE_BASE, EXE_BASE + span);
    int missing = native32_bind(EXE_BASE, g_shims, (int)(sizeof g_shims / sizeof g_shims[0]));
    printf("  imports: %d unresolved\n", missing);
    if (g_native) {
        native32_set_native(EXE_BASE);
        if (g_lift_n) {
            uint32_t* vas = (uint32_t*)malloc(recomp_dispatch_count * sizeof *vas);
            int n = 0;
            for (uint32_t k = 0; k < recomp_dispatch_count; k++)
                for (int r = 0; r < g_lift_n; r++)
                    if (recomp_dispatch_table[k].address >= g_lift_lo[r] && recomp_dispatch_table[k].address < g_lift_hi[r]) {
                        vas[n++] = recomp_dispatch_table[k].address;
                        break;
                    }
            int got = native32_lift_in_native(vas, n);
            printf("  native exe, %d of %d functions in the ranges lifted\n", got, n);
            free(vas);
        } else {
            printf("  native exe: the original machine code runs, nothing lifted\n");
        }
    }
    if (missing && g_installed)
        fatal("%s: some of the game's DLLs were not found (Fmod.dll and binkw32.dll belong beside it)", EXE_NAME);

    uint32_t entry = EXE_BASE + nt_of(EXE_BASE)->OptionalHeader.AddressOfEntryPoint;
    if (!g_run) {
        printf("\n(dry run: mapped and bound; --run enters 0x%08X)\n", entry);
        return missing ? 1 : 0;
    }
    if (!SetCurrentDirectoryA(g_game_dir)) { fatal("cannot enter the game folder %s", g_game_dir); return 1; }
    if (g_watchdog_s) CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
    if (g_shots) CloseHandle(CreateThread(NULL, 0, shot_thread, NULL, 0, NULL));
    if (g_control[0]) CloseHandle(CreateThread(NULL, 0, control_thread, NULL, 0, NULL));
    if (g_prof_n) CloseHandle(CreateThread(NULL, 0, prof_thread, NULL, 0, NULL));
    printf("  entering 0x%08X\n\n", entry);
    native32_call_guest(entry, 0, NULL);
    printf("\nentry returned eax=%08X\n", g_eax);
    return (DWORD)g_eax;
}
