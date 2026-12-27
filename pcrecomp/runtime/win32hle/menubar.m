/*
 * menubar.m - the picture's settings in the Mac's top bar.
 *
 * SDL gives a program the usual menus: its own and Window. This adds one made
 * of the same items as the popup over the picture (hle_screen_menu), and puts
 * the program's own Settings... (Cmd+comma), which SDL leaves gray, to work: on
 * a Mac's keyboard F10 is the mute key, so this is how that popup opens.
 *
 * AppKit runs an item's action inside SDL's event pump, and the game's drawing
 * can be in the middle of that (screen.c's primary_changed): an action only
 * notes what was chosen, and the host asks for it at its poll. While a menu is
 * down AppKit keeps the game's thread, so the machine is given up as around any
 * wait: the game's timers and other threads go on, as they do on Windows.
 */
#ifdef __APPLE__
#import <AppKit/AppKit.h>
#include "host.h"
#include "win32hle.h"

static int g_picked;
static void (*g_checks)(void);

@interface HleMenuBar : NSObject <NSMenuItemValidation>
@end
@implementation HleMenuBar
- (void)pick:(NSMenuItem *)item {
    NSEvent *e = NSApp.currentEvent;
    if (e.type != NSEventTypeKeyDown || !e.isARepeat) g_picked = (int)item.tag;   /* a shortcut held down acts once */
}
- (BOOL)validateMenuItem:(NSMenuItem *)item {
    const hle_menu_item_t *it = [item.representedObject pointerValue];
    if (g_checks) g_checks();
    item.state = it && it->checked ? NSControlStateValueOn : NSControlStateValueOff;
    return YES;
}
@end

static NSMenu *menu_of(NSString *title, const hle_menu_item_t *items, int n, HleMenuBar *to) {
    NSMenu *m = [[[NSMenu alloc] initWithTitle:title] autorelease];
    for (int i = 0; i < n; i++) {
        const hle_menu_item_t *it = &items[i];
        if (!it->label) { [m addItem:NSMenuItem.separatorItem]; continue; }
        /* no shortcuts: the window takes F9 to F12 itself, and Ctrl+Cmd+F is the Window menu's, SDL's */
        NSMenuItem *mi = [m addItemWithTitle:@(it->label) action:it->sub ? nil : @selector(pick:) keyEquivalent:@""];
        if (it->sub) mi.submenu = menu_of(mi.title, it->sub, it->nsub, to);
        else mi.target = to, mi.tag = it->id, mi.representedObject = [NSValue valueWithPointer:it];
    }
    return m;
}

void hle_menubar(const char *title, const hle_menu_item_t *items, int n, int settings, void (*checks)(void)) {
    @autoreleasepool {
        NSMenu *bar = NSApp.mainMenu;
        if (!bar.numberOfItems) return;                  /* no window: SDL_VIDEODRIVER=dummy */
        HleMenuBar *to = [HleMenuBar new];               /* kept as long as the bar, which is as long as the program */
        g_checks = checks;
        for (NSMenuItem *mi in [bar itemAtIndex:0].submenu.itemArray)
            if ([mi.keyEquivalent isEqualToString:@","])
                mi.title = @"Settings\u2026", mi.target = to, mi.action = @selector(pick:), mi.tag = settings;
        NSMenuItem *mine = [[[NSMenuItem alloc] initWithTitle:@(title) action:nil keyEquivalent:@""] autorelease];
        mine.submenu = menu_of(@(title), items, n, to);
        [bar insertItem:mine atIndex:1];
        NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
        [nc addObserverForName:NSMenuDidBeginTrackingNotification object:bar queue:nil usingBlock:^(NSNotification *x) { (void)x; hle_block_begin(); }];
        [nc addObserverForName:NSMenuDidEndTrackingNotification object:bar queue:nil usingBlock:^(NSNotification *x) { (void)x; hle_block_end(); }];
    }
}

int hle_menubar_picked(void) {
    int id = g_picked;
    g_picked = 0;
    return id;
}

/* ---- a test's hands ---- */

static void post_key(NSEventType type, NSEventModifierFlags flags, NSString *ch, unsigned short code) {
    [NSApp postEvent:[NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:flags timestamp:NSProcessInfo.processInfo.systemUptime
                                  windowNumber:NSApp.keyWindow.windowNumber context:nil characters:ch charactersIgnoringModifiers:ch
                                     isARepeat:NO keyCode:code] atStart:NO];
}
/* "F12", "Cmd+,", "Ctrl+Cmd+F": the key as the keyboard sends it, so both SDL and AppKit get it. */
void hle_menubar_press(const char *keys) {
    static const struct { const char *name; unsigned short code, ch; } known[] = {
        { "F9", 101, NSF9FunctionKey }, { "F10", 109, NSF10FunctionKey }, { "F11", 103, NSF11FunctionKey }, { "F12", 111, NSF12FunctionKey },
        { "Up", 126, NSUpArrowFunctionKey }, { "Down", 125, NSDownArrowFunctionKey }, { "Left", 123, NSLeftArrowFunctionKey },
        { "Right", 124, NSRightArrowFunctionKey }, { "Enter", 36, '\r' }, { "Esc", 53, 27 }, { ",", 43, ',' }, { "F", 3, 'f' }, { "O", 31, 'o' },
    };
    const char *plus = strrchr(keys, '+'), *name = plus ? plus + 1 : keys;
    int ctrl = strstr(keys, "Ctrl+") != NULL, cmd = strstr(keys, "Cmd+") != NULL;
    for (size_t i = 0; i < sizeof known / sizeof *known; i++) {
        if (strcasecmp(name, known[i].name)) continue;
        unichar c = known[i].ch;
        unsigned short code = known[i].code;
        NSString *ch = [[NSString alloc] initWithCharacters:&c length:1];
        dispatch_async(dispatch_get_main_queue(), ^{
            NSEventModifierFlags f = 0;
            if (ctrl) post_key(NSEventTypeFlagsChanged, f |= NSEventModifierFlagControl | 0x1, @"", 59);   /* 1, 8: the left one */
            if (cmd) post_key(NSEventTypeFlagsChanged, f |= NSEventModifierFlagCommand | 0x8, @"", 55);
            post_key(NSEventTypeKeyDown, f, ch, code);
            post_key(NSEventTypeKeyUp, f, ch, code);
            if (cmd) post_key(NSEventTypeFlagsChanged, f &= ~(NSEventModifierFlagCommand | 0x8), @"", 55);
            if (ctrl) post_key(NSEventTypeFlagsChanged, 0, @"", 59);
            [ch release];
        });
        return;
    }
    fprintf(stderr, "[menubar] %s: no such key here\n", keys);
}
/* "Picture/Scaling/CRT": the item is chosen as by a click; the log has its menu as it looked. */
void hle_menubar_click(const char *path) {
    NSArray<NSString *> *names = [[@(path) componentsSeparatedByString:@"/"] retain];
    dispatch_async(dispatch_get_main_queue(), ^{
        NSMenu *m = NSApp.mainMenu;
        for (NSString *name in names) {
            NSInteger i = [m indexOfItemWithTitle:name];
            if (i < 0) { fprintf(stderr, "[menubar] no \"%s\"\n", name.UTF8String); break; }
            NSMenuItem *it = [m itemAtIndex:i];
            if (it.submenu) { m = it.submenu; continue; }
            [m update];
            for (NSMenuItem *x in m.itemArray)
                fprintf(stderr, "[menubar]  %c %s%s%s\n", x.state == NSControlStateValueOn ? '*' : ' ', x.separatorItem ? "--" : x.title.UTF8String,
                        x.enabled ? "" : " (gray)", x == it ? "  <- this one" : "");
            [m performActionForItemAtIndex:i];
        }
        [names release];
    });
}
#endif /* __APPLE__ */
