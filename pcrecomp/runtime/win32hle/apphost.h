/*
 * apphost.h - a lifted Win32 game's whole host on win32hle, for macOS (and
 * Linux): main(), the options every port has, the game's drives and CD, its
 * registry, crash reports, and the test hooks a pipeline drives it with.
 *
 * A port is one small file: an apphost_game saying which exe it is and what
 * the game expects to find (registry keys, a CD), its own shims if it needs
 * any, and
 *
 *     int main(int argc, char **argv) { return apphost_main(&game, argc, argv); }
 *
 * The game runs on the process's main thread, because on macOS only that
 * thread may own a window (the program is linked with a large main stack:
 * cmake/pcrecomp_hle.cmake). Its other threads are win32hle's.
 *
 * Drives: C:\ is the game's folder (--game, default ./game), and the current
 * directory; D:\ is the CD (--cd, a folder tools/macport/disc.py made), which
 * reports itself as a CD-ROM with the disc's label and plays its audio tracks;
 * Z:\ is the host's /. With --data DIR, everything the game writes goes to DIR
 * and the game's folder is left as it was.
 *
 * In a .app (tools/macport/macport.py app), the defaults are the bundle's:
 * Contents/Resources/game, disc and rebased, and writes (saves, settings, the
 * registry, crash reports) in ~/Library/Application Support/<the app's name>.
 */
#ifndef WIN32HLE_APPHOST_H
#define WIN32HLE_APPHOST_H
#include <stdint.h>
#include "win32hle.h"

/* A registry value the game expects (an installer wrote it). In a string,
 * $GAME is the game's folder as the guest sees it (C:\) and $CD the CD's root
 * (D:\, or the game's folder when there is no --cd). A value "dword:N" is a
 * REG_DWORD. Roots are the HKEY_ values (HKLM 0x80000002). */
typedef struct {
    uint32_t root;
    const char *path, *name, *value;
} apphost_reg;

#define APPHOST_HKLM 0x80000002u
#define APPHOST_HKCU 0x80000001u

typedef struct apphost_game {
    const char *title;          /* the window's */
    const char *id;             /* short and plain: its crash log, its data folder ("commandos") */
    const char *exe;            /* the lifted exe's file name (work/rebased/<exe> is mapped) */
    const win32hle_shim *shims; /* the port's own answers, ahead of win32hle's; NULL-terminated, or NULL */
    const apphost_reg *registry;/* ended by an entry with a NULL path, or NULL */
    /* Before the boot, with the drives, registry and window set up: a port's
     * own setup (hooks, more shims). argc/argv as main had them. */
    void (*setup)(int argc, char **argv);
    /* A port's own options: return how many arguments it took at argv[*i]
     * (0: not its own). */
    int (*option)(int argc, char **argv, int i);
    const char *usage;          /* a line on the port's own options, or NULL */
    int console;                /* a console program: no window, its text on the terminal */
    const char *scale;          /* the scaling (--scale) until the player picks one; NULL: sharp */
    /* A port's own lines in the picture's settings, the popup and the top bar both
     * (8 at most, with submenus). Their ids are APPHOST_MENU and up, and the port
     * keeps their check marks itself. menu_chosen, on the game's thread, gets the
     * id of the one that was picked. */
    hle_menu_item_t *menu;
    int menu_n;
    void (*menu_chosen)(int id);
} apphost_game;
#define APPHOST_MENU 1000

int apphost_main(const apphost_game *game, int argc, char **argv);

/* For a port. */
extern const apphost_game *apphost;   /* the game being run */
extern char apphost_game_dir[1024];   /* the host folder that is C:\ */
extern char apphost_cd_dir[1024];     /* the disc folder that is D:\, or "" */
extern char apphost_own_dir[1024];    /* where the host keeps its own files: --data, or beside the program */
/* A port's own settings, kept with the picture's in <id>.window. From setup on. */
const char *apphost_setting(const char *name);              /* NULL: never set */
void apphost_set(const char *name, const char *value);      /* and written now */
void apphost_note(const char *note);                        /* a word in the window's title, for a while */
int  apphost_frame_bmp(const char *file);   /* the picture now, as a 24-bit .bmp; 0 if there is none yet */

#endif /* WIN32HLE_APPHOST_H */
