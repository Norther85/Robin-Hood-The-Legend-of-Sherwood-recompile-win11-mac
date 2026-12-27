/*
 * Robin Hood: The Legend of Sherwood, natively on macOS (and Linux): the port's whole
 * host, on pcrecomp's win32hle (runtime/win32hle/apphost.h; pcrecomp/docs/MACOS.md).
 * What it does and why is src/runtime/host.c's, the Windows host: the same picture sizes,
 * languages, mouse and pauses, with the reasons in docs/plan.md.
 *
 * C:\ is the game's folder (--game), the GOG release as innoextract unpacks it. FMOD,
 * Bink and DirectDraw are win32hle's (fmod.c, bink.c, ddraw.c): the game's own DLLs are
 * not used.
 */
#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <SDL.h>
#include "apphost.h"

static int g_headless, g_script;                         /* --control: a script plays, there is nobody to ask */
static char **g_argv;
static char g_start_dir[1024];

/* win32hle's own answer to a call this port answers first. */
static recomp_func_t theirs(const win32hle_shim *t, const char *name) {
    while (t->name && strcmp(t->name, name)) t++;
    return t->fn;
}

/* ---- the game's messages ---------------------------------------------------
 * (fatal, file, line, format, ...), not lifted (HOST_BODIES in run_lift.py): its release
 * build dropped them all but the fatal ones. Logged here, each place a few times. */
static size_t put(char *out, size_t n, size_t k, const char *spec, char kind, uint32_t *args) {
    char one[600] = "";
    if (kind == 's') {
        const char *s = *args ? (const char *)hle_ptr(MEM32(*args)) : NULL;
        snprintf(one, sizeof one, spec, MEM32(*args) && s ? s : "(null)");
        *args += 4;
    } else if (strchr("eEfgG", kind)) {
        double d;
        memcpy(&d, hle_ptr(*args), 8);
        snprintf(one, sizeof one, spec, d);
        *args += 8;
    } else {
        snprintf(one, sizeof one, spec, MEM32(*args));
        *args += 4;
    }
    size_t len = strlen(one);
    if (k + len >= n) len = n - 1 - k;
    memcpy(out + k, one, len);
    return k + len;
}
static void guest_format(char *out, size_t n, const char *f, uint32_t args) {
    size_t k = 0;
    while (*f && k + 1 < n) {
        if (*f != '%') { out[k++] = *f++; continue; }
        if (f[1] == '%') { out[k++] = '%', f += 2; continue; }
        char spec[24] = "%";
        size_t s = 1;
        for (f++; *f && strchr("-+ #0123456789.*", *f); f++) {
            if (*f == '*') s += (size_t)snprintf(spec + s, sizeof spec - s, "%d", (int)MEM32(args)), args += 4;
            else if (s < 16) spec[s++] = *f;
        }
        while (*f == 'l' || *f == 'h') f++;              /* 32 bits, all of them */
        if (!*f) break;
        char kind = *f++;
        if (!strchr("diouxXcsfeEgGp", kind)) kind = 'x';
        spec[s++] = kind == 'p' ? 'x' : kind, spec[s] = 0;
        k = put(out, n, k, spec, kind, &args);
    }
    out[k] = 0;
}
void sub_005F8030(void) {
    static struct { uint32_t line, file; int n; } seen[256];
    int fatal = (int)(A32(0) & 0xFF);
    uint32_t file = A32(1), line = A32(2);
    int k = 0;
    while (k < 255 && seen[k].n && (seen[k].line != line || seen[k].file != file)) k++;
    seen[k].line = line, seen[k].file = file;
    if (seen[k].n++ < 5 || fatal) {
        char msg[1024];
        const char *name = file ? (const char *)hle_ptr(file) : "?", *f = strrchr(name, '\\');
        guest_format(msg, sizeof msg, A32(3) ? ASTR(3) : "", g_esp + 4 + 4 * 4);
        fprintf(stderr, "[game] %s%s:%u in sub_%08X: %s%s", fatal ? "FATAL " : "", f ? f + 1 : name, line, g_cur_func, msg,
                *msg && msg[strlen(msg) - 1] == '\n' ? "" : "\n");
        if (fatal) {
            if (!g_headless && pthread_main_np()) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, apphost->title, msg, hle_screen_sdl_window());
            hle_exit(3);
        }
    }
    g_esp += 4;                                          /* cdecl: the caller takes its arguments back */
}

/* ---- the language ----------------------------------------------------------
 * The game works in the folder its registry value Language names: 2047 English, 1045
 * Polish. A second language brings its own of the files both share a place for in
 * <folder>/Edition (build-mac.sh puts them there), and they are read in place of DATA's
 * while it is on. Its Fonts folder stands for the whole of DATA's: the Polish edition has
 * no .tfn, and the English ones, which it would take first, have no Polish letters. */
static const struct { const char *dir, *name; } g_languages[] = {   /* the game's order (sub_004090D0) */
    { "1031", "Deutsch" }, { "2047", "English" }, { "1036", "Francais" }, { "1040", "Italiano" },
    { "2070", "Portugues" }, { "3082", "Espanol" }, { "1049", "Russian" }, { "1041", "Japanese" },
    { "1029", "Czech" }, { "1045", "Polski" }, { "1046", "Portugues (Brasil)" }, { "1028", "Chinese (traditional)" },
    { "1042", "Korean" }, { "2052", "Chinese (simplified)" }, { "1054", "Thai" },
};
#define LANGUAGES ((int)(sizeof g_languages / sizeof *g_languages))
static int g_language = -1;
static const char *g_language_arg;                       /* --language 1045 */
static char g_data[1100];                                /* <game>/DATA/ */

static int is_dir(const char *p) { struct stat st; return !stat(p, &st) && S_ISDIR(st.st_mode); }
static int language_there(int i, int own) {              /* own: the one the game was installed with */
    char p[1100];
    snprintf(p, sizeof p, "%s/%s", apphost_game_dir, g_languages[i].dir);
    if (!is_dir(p)) return 0;
    snprintf(p, sizeof p, "%s/%s/Edition", apphost_game_dir, g_languages[i].dir);
    return !own || !is_dir(p);
}
static int edition_file(const char *host, char *guest, size_t n) {
    size_t k = strlen(g_data);
    if (strncasecmp(host, g_data, k)) return 0;
    snprintf(guest, n, "C:\\%s\\Edition\\%s", g_languages[g_language].dir, host + k);
    return strncasecmp(host + k, "Interface/Fonts", 15) ? 1 : 2;
}
static void language_start(void) {
    const char *v = g_language_arg ? g_language_arg : apphost_setting("language");
    char p[1100], real[1024];
    for (int i = 0; i < LANGUAGES; i++) if (v && !strcmp(v, g_languages[i].dir) && language_there(i, 0)) g_language = i;
    for (int i = 0; i < LANGUAGES && g_language < 0; i++) if (language_there(i, 1)) g_language = i;
    if (g_language < 0) return;                          /* the game says so itself */
    snprintf(g_data, sizeof g_data, "%s/DATA/", realpath(apphost_game_dir, real) ? real : apphost_game_dir);
    snprintf(p, sizeof p, "%s/%s/Edition", apphost_game_dir, g_languages[g_language].dir);
    if (is_dir(p)) hle_path_hook = edition_file;
    if (!strcmp(g_languages[g_language].dir, "1045")) hle_code_page = 1250;   /* its texts, and Option+L and the rest in names */
    hle_reg_set_string(APPHOST_HKLM, "Software\\Spellbound Software\\Robin Hood 1.0", "Language", g_languages[g_language].dir);
    fprintf(stderr, "[language] %s (%s)%s\n", g_languages[g_language].name, g_languages[g_language].dir,
            hle_path_hook ? ", with the shared files of its own edition" : "");
}

/* The program again, in this one's place, with the arguments it had. */
static void start_again(void) {
    char me[1024];
    char **a = calloc(64, sizeof *a);
    int n = 0;
    if (!hle_exe_path(me, sizeof me)) snprintf(me, sizeof me, "%s", g_argv[0]);
    for (char **v = g_argv; *v && n < 62; v++)
        if (!strcmp(*v, "--language") && v[1]) v++;      /* what was chosen now comes instead */
        else a[n++] = *v;
    fflush(NULL);
    if (SDL_WasInit(0)) SDL_Quit();
    if (g_start_dir[0] && chdir(g_start_dir)) {}         /* where the paths in the arguments count from */
    execv(me, a);
    fprintf(stderr, "[language] cannot start %s: %s\n", me, strerror(errno));
    exit(1);
}
static void language_chosen(int i) {
    if (i == g_language || !language_there(i, 0)) return;
    apphost_set("language", g_languages[i].dir);
    int yes = g_script;
    SDL_MessageBoxButtonData b[2] = { { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "No / Nie" }, { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Yes / Tak" } };
    SDL_MessageBoxData d = { SDL_MESSAGEBOX_INFORMATION, hle_screen_sdl_window(), "Robin Hood",
        "The game has to start again for the other language. Anything not saved is lost. Start it again now?\n\n"
        "Gra musi uruchomi\xC4\x87 si\xC4\x99 ponownie. Niezapisany post\xC4\x99p przepadnie. Uruchomi\xC4\x87 teraz?", 2, b, NULL };
    hle_block_begin();                                   /* the sound goes on meanwhile */
    if (!yes) SDL_ShowMessageBox(&d, &yes);
    hle_block_end();
    if (yes == 1) start_again();
}

/* ---- the picture's size -----------------------------------------------------
 * Two floats in the player's profile; the menus and the missions lay themselves out for
 * whatever is there. host.c has the reasons for these sizes, their names and their order.
 * `picture=` in robin.window, chosen in the settings (Cmd+comma), from the next start. */
#define PICTURE_MAX_W 1408
#define PICTURE_MAX_H 1040
#define PICTURE_DEFAULT "1280x720"
enum { ID_PICTURE = APPHOST_MENU, ID_LANGUAGE = APPHOST_MENU + 100 };
static hle_menu_item_t g_picture_items[] = {             /* hint: the setting's value, moved out before it is shown */
    { "Wide, 1280 x 720", "1280x720" },
    { "Wide, 1152 x 648 (experimental)", "1152x648" },
    { "Wide, 1408 x 792 (experimental)", "1408x792" },
    { NULL },
    { "Normal, 640 x 480", "640x480" },
    { "Normal, 800 x 600", "800x600" },
    { "Normal, 1024 x 768", "1024x768" },
    { "Normal, as chosen in the game's Options", "game" },
};
#define PICTURES ((int)(sizeof g_picture_items / sizeof *g_picture_items))
static const char *g_picture_keys[PICTURES];
static hle_menu_item_t g_language_items[LANGUAGES];
static hle_menu_item_t g_menu[2] = {
    { "Picture size (from the next start)", NULL, 0, 0, g_picture_items, PICTURES },
    { "Language", NULL, 0, 0, g_language_items, 0 },
};
static int g_picture_w, g_picture_h;                     /* 0: the game's own */
static const char *g_picture_arg;                        /* --picture WxH: any size, for tests */

static void picture_check(const char *key) {
    for (int i = 0; i < PICTURES; i++) g_picture_items[i].checked = g_picture_keys[i] && !strcmp(key, g_picture_keys[i]);
}
static void picture_start(void) {
    const char *v = apphost_setting("picture");
    int w = 0, h = 0;
    if (!v) v = PICTURE_DEFAULT;
    for (int i = 0; i < PICTURES; i++)
        if (g_picture_items[i].label) g_picture_keys[i] = g_picture_items[i].hint, g_picture_items[i].hint = NULL, g_picture_items[i].id = ID_PICTURE + i;
    picture_check(v);
    if (g_picture_arg) v = g_picture_arg;
    if (sscanf(v, "%dx%d", &w, &h) != 2) return;
    if (w < 640 || h < 480 || (w & 7) || (!g_picture_arg && (w > PICTURE_MAX_W || h > PICTURE_MAX_H))) {
        fprintf(stderr, "[picture] %s refused: 640x480 to %dx%d, the width a multiple of 8\n", v, PICTURE_MAX_W, PICTURE_MAX_H);
        return;
    }
    g_picture_w = w, g_picture_h = h;
    fprintf(stderr, "[picture] %dx%d\n", w, h);
    /* The window in the picture's shape; a wide one point for point. */
    SDL_Window *win = hle_screen_sdl_window();
    if (!win || w * 3 == h * 4) return;
    SDL_SetWindowSize(win, w, h);
    SDL_SetWindowPosition(win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
}
/* 0x0055DBB0: the current player's profile (ecx the profile manager, 0x006C0E48, the
 * profile at +0x28). The game reads the picture's size only from what this returns. */
void sub_0055DBB0(void) {
    uint32_t p = MEM32(g_ecx + 0x28);
    if (p && g_ecx == 0x006C0E48) {
        float w = MEMF(p + 0x54);
        if (g_picture_w) MEMF(p + 0x54) = (float)g_picture_w, MEMF(p + 0x58) = (float)g_picture_h;
        else if (w != 640.0f && w != 800.0f && w != 1024.0f) MEMF(p + 0x54) = 1024.0f, MEMF(p + 0x58) = 768.0f;
    }
    g_eax = p;
    g_esp += 4;
}
/* The leaves along the bottom of a mission, in a picture wider than the game knew: its
 * one middle piece, drawn again beside itself up to the right corner's (host.c). */
void sub_0044FD20(void);
static void draw_button(void) {
    uint32_t w = g_ecx, box = w + 0x80 + 8;              /* left, top, right, bottom */
    sub_0044FD20();
    if (MEM32(w + 0x80 + 0x38) != 0x33 || MEMF(box) != 320.0f) return;
    float left = MEMF(box), right = MEMF(box + 8), wide = right - left, end = (float)MEM16(w - 0x2700) - 320.0f;
    uint32_t eax = g_eax;
    for (float x = right; wide > 0 && x < end; x += wide) {
        MEMF(box) = x + wide > end ? end - wide : x;
        MEMF(box + 8) = MEMF(box) + wide;
        g_ecx = w;
        g_esp -= 4;                                      /* the return address it pops */
        MEM32(g_esp) = 0xDEAD0000u;
        sub_0044FD20();
    }
    MEMF(box) = left, MEMF(box + 8) = right;
    g_eax = eax;
}
recomp_func_t recomp_lookup_manual(uint32_t va) { return va == 0x0044FD20 ? draw_button : NULL; }

static void menu_chosen(int id) {
    if (id >= ID_LANGUAGE) { language_chosen(id - ID_LANGUAGE); return; }
    const char *key = g_picture_keys[id - ID_PICTURE];
    char note[64];
    apphost_set("picture", key);
    picture_check(key);
    snprintf(note, sizeof note, "picture %s from the next start", key);
    apphost_note(note);
}

/* ---- the mouse, and the game in the background ------------------------------
 * The game takes the mouse for itself (DISCL_EXCLUSIVE); here, as on Windows, it stays
 * free, and the game's own pointer (0x006C1300, two floats, in the picture's pixels)
 * follows the Mac's: each movement is made the way from one to the other, so that
 * everything that adds the movements up agrees. */
static int follow(int axis, int *move) {
    static int last[2];
    int at[2];
    hle_input_position(&at[0], &at[1]);
    /* its pointer stands still while it is switched off (0x006C12AC): then plain movements */
    *move = at[axis] - (MEM8(0x006C12AC) ? (int)MEMF(0x006C1300 + 4u * (uint32_t)axis) : last[axis]);
    last[axis] = at[axis];
    return 1;
}
/* A mission puts the pointer in the middle of the window at every step (0x0050F98E),
 * which kept it out of the way in 2002. Now both would stay there. */
static void p_SetCursorPos(void) { RET(1, 2); }

/* On Windows the game stops while another program is in front (WM_ACTIVATEAPP, 0x0040959F):
 * its input let go, its sound silent. win32hle never tells it, so it is told here. */
static int g_paused, g_outside;
static void (*g_poll)(void);
static void in_front(SDL_Window *win) {
    static uint32_t since;
    uint32_t h = hle_first_hwnd(), now = hle_ticks_ms();
    int front = (SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS) != 0;
    if (front) since = 0;
    if (!h || strcmp(hle_window_class(h), "SBDRAW") || front == !g_paused) return;
    if (!front) {                                        /* a moment later: the focus may only be on its way */
        if (!since) since = now | 1;
        if (now - since < 700) return;
    }
    g_paused = !front;
    fprintf(stderr, "[port] %s\n", front ? "in front again" : "another program is in front: paused");
    hle_post_message(h, 0x001C /* WM_ACTIVATEAPP */, (uint32_t)front, 0);
    char t[160];
    snprintf(t, sizeof t, "%s%s", apphost->title, front ? "" : " - paused, click here to go on");
    hle_screen_title(t);
}
/* The window tells of the mouse only while it is over it. The map scrolls while the
 * pointer is on the picture's last pixel: just outside the window still counts as that,
 * further away the player is somewhere else. */
static void poll(void) {
    if (g_poll) g_poll();
    SDL_Window *win = hle_screen_sdl_window();
    if (!win) return;
    in_front(win);
    if (g_paused) return;
    int mx, my, ww, wh, x, y, nx, ny, w, h, bpp;
    hle_screen_pointer(&mx, &my);
    SDL_GetWindowSize(win, &ww, &wh);
    g_outside = !hle_screen_to_game(mx, my, &x, &y);
    if ((mx >= 0 && my >= 0 && mx < ww && my < wh) || hle_screen_menu_open()) return;
    if (mx < -40 || my < -40 || mx >= ww + 40 || my >= wh + 40) {
        hle_dd_mode(&w, &h, &bpp);
        x = x < 8 ? 8 : x > w - 9 ? w - 9 : x, y = y < 8 ? 8 : y > h - 9 ? h - 9 : y;
    }
    hle_input_position(&nx, &ny);
    if (x != nx || y != ny) hle_input_mouse(0x0200 /* WM_MOUSEMOVE */, x, y);
}
static int show_pointer(void) { return g_outside || g_paused; }   /* over the picture the game draws its own */

/* ---- the DirectX it asks for -------------------------------------------------
 * It wants DirectX 7 or later, and takes DirectMusic for the sign of 6.1 (0x005E1440,
 * Microsoft's own example): it makes one and lets it go again, nothing more. */
static uint32_t music_create(const uint8_t *iid, uint32_t *out) {
    static const win32hle_shim unknown[] = { { "DirectMusic::QueryInterface", hle_com_QueryInterface },
        { "DirectMusic::AddRef", hle_com_AddRef }, { "DirectMusic::Release", hle_com_Release }, { NULL, NULL } };
    static uint32_t vt;
    (void)iid;
    if (!vt) vt = hle_com_vtable(unknown);
    *out = hle_com_new(vt, 8);
    return 0;
}
static const uint8_t CLSID_DirectMusic[16] = { 0x10, 0x9F, 0x6B, 0x63, 0x7D, 0x0C, 0xD1, 0x11,
                                               0x95, 0xB2, 0x00, 0x20, 0xAF, 0xDC, 0x74, 0x21 };

/* ---- the game's waits, and its end ----------------------------------------- */

/* A mission's step lasts until 40 ms have passed, asked for again and again (0x0051011D).
 * Who asks many times within one millisecond is waiting, and rests until the next. */
static void p_GetTickCount(void) {
    static uint32_t last;
    static int same;
    uint32_t t = hle_ticks_ms();
    if (t != last) same = 0;
    else if (++same >= 8) {
        hle_block_begin(), hle_sleep_us(1000), hle_block_end();
        same = 0, t = hle_ticks_ms();
    }
    last = t;
    RET(t, 0);
}
/* The window's close button. The menus and the movies never look whether the window is
 * still there, and the game went on unseen. Its files are open only while it saves or
 * loads, on this same thread: nothing is half written here. */
static void p_DefWindowProcA(void) {
    if (A32(1) == 0x0010 /* WM_CLOSE */ && A32(0) == hle_first_hwnd()) {
        fprintf(stderr, "[port] the window was closed\n");
        hle_exit(0);
    }
    theirs(win32hle_user32, "DefWindowProcA")();
}

static const win32hle_shim shims[] = {
    { "SetCursorPos", p_SetCursorPos }, { "GetTickCount", p_GetTickCount }, { "DefWindowProcA", p_DefWindowProcA },
    { NULL, NULL },
};

static int option(int argc, char **argv, int i) {
    if (!strcmp(argv[i], "--headless")) { g_headless = 1; return 0; }   /* apphost's, heard of here too */
    if (i + 1 >= argc) return 0;
    if (!strcmp(argv[i], "--control")) { g_script = 1; return 0; }
    if (!strcmp(argv[i], "--picture")) { g_picture_arg = argv[i + 1]; return 2; }
    if (!strcmp(argv[i], "--language")) { g_language_arg = argv[i + 1]; return 2; }
    return 0;
}
static apphost_game game;
static void setup(int argc, char **argv) {
    (void)argc, (void)argv;
    picture_start();
    language_start();
    int n = 0;
    for (int i = 0; i < LANGUAGES; i++)
        if (language_there(i, 0)) g_language_items[n++] = (hle_menu_item_t){ g_languages[i].name, NULL, ID_LANGUAGE + i, i == g_language };
    g_menu[1].nsub = n;
    game.menu_n = n > 1 ? 2 : 1;                         /* one language: nothing to choose */
    hle_com_register_class(CLSID_DirectMusic, music_create);
    hle_dinput_follow_hook = follow;
    hle_screen_confine(0);
    g_poll = hle_screen_poll_hook, hle_screen_poll_hook = poll;
    hle_screen_cursor_hook = show_pointer;
}
static apphost_game game = {
    .title = "Robin Hood: The Legend of Sherwood",
    .id = "robin",
    .exe = "Game.exe",
    .shims = shims,
    .setup = setup,
    .option = option,
    .usage = "  --picture WxH|game    the picture's size (default " PICTURE_DEFAULT ")\n"
             "  --language 2047|1045  English or Polish, where both are there",
    /* Painted and rendered art, not pixel by pixel. */
    .scale = "fsr",
    .menu = g_menu, .menu_n = 1, .menu_chosen = menu_chosen,
};

int main(int argc, char **argv) {
    g_argv = argv;
    if (!getcwd(g_start_dir, sizeof g_start_dir)) g_start_dir[0] = 0;
    return apphost_main(&game, argc, argv);
}
