/* mac_window.m -- the game's window, keyboard, pointer, clipboard, displays and
 * OpenGL drawable on Cocoa. Compile with -fobjc-arc.
 *
 * The Win32 side lives in host_shims_win.c; this file only turns Cocoa events
 * into the isaac_win_* / isaac_input_* calls of mac_display.h, which queue
 * messages, so no guest code ever runs inside a Cocoa callback.
 *
 * UNITS. One guest pixel is one backing pixel. The process looks to the guest
 * like a DPI-aware Windows program: on a 2x display it sees twice the points
 * and 192 dpi, and its client size, glViewport and mouse positions are all the
 * same numbers. ISAAC_HIDPI=0 makes one guest pixel one point instead (the
 * window server scales the picture up).
 *
 * FULL SCREEN is the native one, and it animates. A request of the guest waits
 * for the end of the animation (0.5 to 1 s without a frame), because GLFW goes
 * on to read the client size and to place the window again. One of the user
 * runs on its own and reports one size at its end. */
#import <Cocoa/Cocoa.h>
#import <Carbon/Carbon.h>
#import <ImageIO/ImageIO.h>
#import <OpenGL/OpenGL.h>
#import <OpenGL/gl.h>
#import <OpenGL/glext.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "mac_display.h"

/* AppKit has deprecated its OpenGL classes since 10.14; they are the only way
 * to a legacy-profile context, which this game needs (see mac_gl.c). */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

extern double emscripten_get_now(void);
extern void isaac_log(const char *fmt, ...);

@interface IsaacView : NSView
@end
@interface IsaacDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@end

static NSWindow *g_window;
static IsaacView *g_view;
static IsaacDelegate *g_delegate;
static NSOpenGLContext *g_ctx;              /* current; attached if g_attached */
static int g_attached;
static int g_interval;
static id g_activity;

static int g_want_fs, g_is_fs, g_transition, g_have_rest, g_placing;
static mac_rect g_rest;
static mac_rect g_headless_client;
static int g_headless_visible;

static int env_is(const char *name, char value) {
    const char *e = getenv(name);
    return e && *e == value;
}
int isaac_mac_headless(void) {
    static int v = -1;
    if (v < 0) v = env_is("ISAAC_HEADLESS", '1');
    return v;
}
static int hidpi(void) {
    static int v = -1;
    if (v < 0) v = !env_is("ISAAC_HIDPI", '0');
    return v;
}

/* ------------------------------------------------------------ displays ---- */

static double screen_scale(NSScreen *s) { return hidpi() ? s.backingScaleFactor : 1.0; }

/* Origins of all displays are laid out at the largest factor in use, so two
 * displays with different factors never overlap in guest coordinates. */
static double layout_scale(void) {
    double m = 1.0;
    for (NSScreen *s in NSScreen.screens) m = MAX(m, screen_scale(s));
    return m;
}
static double main_top(void) { return NSMaxY(NSScreen.screens.firstObject.frame); }

static mac_rect screen_to_guest(NSScreen *s, NSRect r) {
    const double k = screen_scale(s), l = layout_scale();
    const NSRect f = s.frame;
    return (mac_rect){
        (int32_t)lround(f.origin.x * l + (r.origin.x - f.origin.x) * k),
        (int32_t)lround((main_top() - NSMaxY(f)) * l + (NSMaxY(f) - NSMaxY(r)) * k),
        (int32_t)lround(r.size.width * k), (int32_t)lround(r.size.height * k) };
}
static NSScreen *screen_at_guest(int32_t x, int32_t y) {
    for (NSScreen *s in NSScreen.screens) {
        const mac_rect b = screen_to_guest(s, s.frame);
        if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) return s;
    }
    return NSScreen.screens.firstObject;
}
static NSRect guest_to_cocoa(mac_rect r) {
    NSScreen *s = screen_at_guest(r.x + r.w / 2, r.y + r.h / 2);
    const double k = screen_scale(s);
    const mac_rect b = screen_to_guest(s, s.frame);
    const NSRect f = s.frame;
    return NSMakeRect(f.origin.x + (r.x - b.x) / k,
                      NSMaxY(f) - (r.y - b.y + r.h) / k, r.w / k, r.h / k);
}
static NSPoint guest_point_to_cocoa(int32_t x, int32_t y) {
    return guest_to_cocoa((mac_rect){ x, y, 0, 0 }).origin;
}
static CGDirectDisplayID display_id(NSScreen *s) {
    return [s.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
}
static uint32_t screen_hz(NSScreen *s) {
    CGDisplayModeRef m = CGDisplayCopyDisplayMode(display_id(s));
    double hz = m ? CGDisplayModeGetRefreshRate(m) : 0.0;
    if (m) CGDisplayModeRelease(m);
    if (hz < 1.0) hz = (double)s.maximumFramesPerSecond;
    return hz < 1.0 ? 60u : (uint32_t)lround(hz);
}

unsigned isaac_mac_screens(mac_screen *out, unsigned cap) {
    if (isaac_mac_headless()) {
        if (cap) out[0] = (mac_screen){ { 0, 0, 1280, 720 }, { 0, 0, 1280, 720 }, 60, 96, 338, 190, "Headless" };
        return 1;
    }
    isaac_mac_app_init();
    @autoreleasepool {
        unsigned n = 0;
        for (NSScreen *s in NSScreen.screens) {
            if (n >= cap) break;
            mac_screen *o = &out[n++];
            memset(o, 0, sizeof *o);
            o->bounds = screen_to_guest(s, s.frame);
            o->work = screen_to_guest(s, s.visibleFrame);
            o->hz = screen_hz(s);
            o->dpi = (uint32_t)lround(96.0 * screen_scale(s));
            const CGSize mm = CGDisplayScreenSize(display_id(s));
            o->mm_w = (uint32_t)lround(mm.width);
            o->mm_h = (uint32_t)lround(mm.height);
            snprintf(o->name, sizeof o->name, "%s", s.localizedName.UTF8String);
        }
        return n;
    }
}

static int mode_cmp(const void *a, const void *b) {
    const mac_mode *x = a, *y = b;
    if (x->w != y->w) return x->w < y->w ? -1 : 1;
    if (x->h != y->h) return x->h < y->h ? -1 : 1;
    return (x->hz > y->hz) - (x->hz < y->hz);
}
unsigned isaac_mac_modes(unsigned screen, mac_mode *out, unsigned cap) {
    if (!cap) return 0;
    if (isaac_mac_headless()) { out[0] = (mac_mode){ 1280, 720, 60 }; return screen == 0; }
    isaac_mac_app_init();
    @autoreleasepool {
        if (screen >= NSScreen.screens.count) return 0;
        NSScreen *s = NSScreen.screens[screen];
        const mac_rect b = screen_to_guest(s, s.frame);
        unsigned n = 0;
        out[n++] = (mac_mode){ (uint32_t)b.w, (uint32_t)b.h, screen_hz(s) };
        NSArray *all = CFBridgingRelease(CGDisplayCopyAllDisplayModes(display_id(s),
            (__bridge CFDictionaryRef)@{ (__bridge NSString *)kCGDisplayShowDuplicateLowResolutionModes: @YES }));
        for (id obj in all) {
            CGDisplayModeRef m = (__bridge CGDisplayModeRef)obj;
            if (n >= cap || !CGDisplayModeIsUsableForDesktopGUI(m)) continue;
            double hz = CGDisplayModeGetRefreshRate(m);
            mac_mode e = { (uint32_t)(hidpi() ? CGDisplayModeGetPixelWidth(m) : CGDisplayModeGetWidth(m)),
                           (uint32_t)(hidpi() ? CGDisplayModeGetPixelHeight(m) : CGDisplayModeGetHeight(m)),
                           hz < 1.0 ? out[0].hz : (uint32_t)lround(hz) };
            unsigned i = 0;
            while (i < n && mode_cmp(&out[i], &e)) ++i;
            if (i == n) out[n++] = e;
        }
        qsort(out + 1, n - 1, sizeof *out, mode_cmp);
        return n;
    }
}
int32_t isaac_mac_titlebar(void) {
    if (isaac_mac_headless()) return 30;
    static double pt;
    if (pt == 0.0) {
        const NSRect c = NSMakeRect(0, 0, 100, 100);
        pt = [NSWindow frameRectForContentRect:c styleMask:NSWindowStyleMaskTitled].size.height - 100.0;
    }
    return (int32_t)lround(pt * layout_scale());
}

/* ------------------------------------------------------------ keyboard ---- */

/* macOS virtual key code -> PC set-1 scancode; 0x100 marks an E0 key. A Mac
 * key code names a position, so this needs no layout. */
static const uint16_t g_mac_sc[128] = {
    [0x00] = 0x1E, [0x01] = 0x1F, [0x02] = 0x20, [0x03] = 0x21, [0x04] = 0x23, [0x05] = 0x22, [0x06] = 0x2C,
    [0x07] = 0x2D, [0x08] = 0x2E, [0x09] = 0x2F, [0x0A] = 0x56, [0x0B] = 0x30, [0x0C] = 0x10, [0x0D] = 0x11,
    [0x0E] = 0x12, [0x0F] = 0x13, [0x10] = 0x15, [0x11] = 0x14, [0x12] = 0x02, [0x13] = 0x03, [0x14] = 0x04,
    [0x15] = 0x05, [0x16] = 0x07, [0x17] = 0x06, [0x18] = 0x0D, [0x19] = 0x0A, [0x1A] = 0x08, [0x1B] = 0x0C,
    [0x1C] = 0x09, [0x1D] = 0x0B, [0x1E] = 0x1B, [0x1F] = 0x18, [0x20] = 0x16, [0x21] = 0x1A, [0x22] = 0x17,
    [0x23] = 0x19, [0x24] = 0x1C, [0x25] = 0x26, [0x26] = 0x24, [0x27] = 0x28, [0x28] = 0x25, [0x29] = 0x27,
    [0x2A] = 0x2B, [0x2B] = 0x33, [0x2C] = 0x35, [0x2D] = 0x31, [0x2E] = 0x32, [0x2F] = 0x34, [0x30] = 0x0F,
    [0x31] = 0x39, [0x32] = 0x29, [0x33] = 0x0E, [0x35] = 0x01, [0x36] = 0x15C, [0x37] = 0x15B, [0x38] = 0x2A,
    [0x39] = 0x3A, [0x3A] = 0x38, [0x3B] = 0x1D, [0x3C] = 0x36, [0x3D] = 0x138, [0x3E] = 0x11D, [0x40] = 0x68,
    [0x41] = 0x53, [0x43] = 0x37, [0x45] = 0x4E, [0x47] = 0x145, [0x4B] = 0x135, [0x4C] = 0x11C, [0x4E] = 0x4A,
    [0x4F] = 0x69, [0x50] = 0x6A, [0x51] = 0x59, [0x52] = 0x52, [0x53] = 0x4F, [0x54] = 0x50, [0x55] = 0x51,
    [0x56] = 0x4B, [0x57] = 0x4C, [0x58] = 0x4D, [0x59] = 0x47, [0x5A] = 0x6B, [0x5B] = 0x48, [0x5C] = 0x49,
    [0x5D] = 0x7D, [0x5E] = 0x73, [0x5F] = 0x7E, [0x60] = 0x3F, [0x61] = 0x40, [0x62] = 0x41, [0x63] = 0x3D,
    [0x64] = 0x42, [0x65] = 0x43, [0x67] = 0x57, [0x69] = 0x64, [0x6A] = 0x67, [0x6B] = 0x65, [0x6D] = 0x44,
    [0x6E] = 0x15D, [0x6F] = 0x58, [0x71] = 0x66, [0x72] = 0x152, [0x73] = 0x147, [0x74] = 0x149,
    [0x75] = 0x153, [0x76] = 0x3E, [0x77] = 0x14F, [0x78] = 0x3C, [0x79] = 0x151, [0x7A] = 0x3B,
    [0x7B] = 0x14B, [0x7C] = 0x14D, [0x7D] = 0x150, [0x7E] = 0x148,
};
/* set-1 scancode -> VK of the US layout (kbdus), NumLock on */
static const uint8_t g_sc_vk[0x80] = {
    [0x01] = 0x1B, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', 0xBD, 0xBB, 0x08, 0x09,
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', 0xDB, 0xDD, 0x0D, 0x11,
    'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', 0xBA, 0xDE, 0xC0, 0x10, 0xDC,
    'Z', 'X', 'C', 'V', 'B', 'N', 'M', 0xBC, 0xBE, 0xBF, 0x10, 0x6A, 0x12, 0x20, 0x14,
    0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x13, 0x91,
    0x67, 0x68, 0x69, 0x6D, 0x64, 0x65, 0x66, 0x6B, 0x61, 0x62, 0x63, 0x60, 0x6E,
    [0x56] = 0xE2, 0x7A, 0x7B, 0x92,
    [0x64] = 0x7C, 0x7D, 0x7E, 0x7F, 0x80, 0x81, 0x82, 0x83,
    [0x73] = 0xC1, [0x7D] = 0xDC, [0x7E] = 0xC2,
};
static const struct { uint8_t sc, vk; } g_ext_vk[] = {
    { 0x1C, 0x0D }, { 0x1D, 0x11 }, { 0x35, 0x6F }, { 0x37, 0x2C }, { 0x38, 0x12 }, { 0x45, 0x90 }, { 0x46, 0x03 },
    { 0x47, 0x24 }, { 0x48, 0x26 }, { 0x49, 0x21 }, { 0x4B, 0x25 }, { 0x4D, 0x27 }, { 0x4F, 0x23 }, { 0x50, 0x28 },
    { 0x51, 0x22 }, { 0x52, 0x2D }, { 0x53, 0x2E }, { 0x5B, 0x5B }, { 0x5C, 0x5C }, { 0x5D, 0x5D },
};

/* An ISO Mac keyboard reports the key left of `1` as 0x0A and the one right of
 * the left Shift as 0x32, the other way round from its ANSI sibling. */
static uint32_t mac_to_scancode(unsigned key) {
    if (key == 0x0A || key == 0x32) {
        const int iso = KBGetLayoutType(LMGetKbdType()) == kKeyboardISO;
        return (key == 0x0A) == iso ? 0x29u : 0x56u;
    }
    return key < 128 ? g_mac_sc[key] : 0u;
}
static int scancode_to_mac(uint32_t sc) {
    for (unsigned k = 0; k < 128; ++k)
        if (mac_to_scancode(k) == sc && sc) return (int)k;
    return -1;
}

static NSData *g_layout;
static const UCKeyboardLayout *key_layout(void) {
    if (!g_layout) {
        TISInputSourceRef src = TISCopyCurrentKeyboardLayoutInputSource();
        CFDataRef d = src ? TISGetInputSourceProperty(src, kTISPropertyUnicodeKeyLayoutData) : NULL;
        if (d) g_layout = [(__bridge NSData *)d copy];
        if (src) CFRelease(src);
    }
    return g_layout.bytes;
}
static int layout_text(int mac_key, uint32_t mods, uint32_t *dead, uint16_t out[4]) {
    const UCKeyboardLayout *l = key_layout();
    if (!l || mac_key < 0) return 0;
    UInt32 st = dead ? *dead : 0;
    UniCharCount n = 0;
    const UInt32 m = ((mods & 1u) ? shiftKey : 0) | ((mods & 2u) ? alphaLock : 0) | ((mods & 4u) ? optionKey : 0);
    if (UCKeyTranslate(l, (UInt16)mac_key, kUCKeyActionDown, (m >> 8) & 0xFF, LMGetKbdType(),
                       dead ? 0 : kUCKeyTranslateNoDeadKeysMask, &st, 4, &n, out) != noErr) return 0;
    if (dead) *dead = st;
    if (!n) return dead && st ? -1 : 0;
    return (int)n;
}
int isaac_mac_key_text(uint32_t sc, uint32_t mods, uint32_t *dead, uint16_t out[4]) {
    /* What Windows posts for these is not what the layout holds for them. */
    switch (sc) {
    case 0x1C: case 0x11C: out[0] = '\r'; return 1;
    case 0x0E: out[0] = '\b'; return 1;
    case 0x0F: out[0] = '\t'; return 1;
    case 0x01: out[0] = 0x1B; return 1;
    default: break;
    }
    int n = layout_text(scancode_to_mac(sc), mods, dead, out);
    if (n > 0 && (out[0] < 0x20 || out[0] == 0x7F || (out[0] >= 0xF700 && out[0] <= 0xF8FF))) return 0;
    return n;
}
uint32_t isaac_mac_scancode_vk(uint32_t sc) {
    if (sc & 0x100u) {
        for (unsigned i = 0; i < sizeof g_ext_vk / sizeof g_ext_vk[0]; ++i)
            if (g_ext_vk[i].sc == (sc & 0xFFu)) return g_ext_vk[i].vk;
        return 0;
    }
    if (sc >= 0x80u) return 0;
    const uint32_t us = g_sc_vk[sc];
    const int letter = us >= 'A' && us <= 'Z';
    if (isaac_mac_headless() || (!letter && us < 0xBA)) return us;
    /* Letters follow the layout, as on Windows (AZERTY's A is VK_A). */
    uint16_t t[4];
    if (layout_text(scancode_to_mac(sc), 0, NULL, t) != 1) return us;
    if (t[0] >= 'a' && t[0] <= 'z') return t[0] - 'a' + 'A';
    if (!letter) return us;
    switch (t[0]) {
    case ',': return 0xBC;
    case '.': return 0xBE;
    case ';': return 0xBA;
    case '-': return 0xBD;
    case '/': return 0xBF;
    case '\'': return 0xDE;
    default: return us;                     /* Cyrillic, Greek...: the US key */
    }
}
uint32_t isaac_mac_vk_scancode(uint32_t vk) {
    switch (vk) {
    case 0xA0: return 0x2A;
    case 0xA1: return 0x36;
    case 0xA2: return 0x1D;
    case 0xA3: return 0x11D;
    case 0xA4: return 0x38;
    case 0xA5: return 0x138;
    default: break;
    }
    for (uint32_t sc = 1; sc < 0x80u && vk; ++sc)
        if (isaac_mac_scancode_vk(sc) == vk) return sc;
    for (unsigned i = 0; i < sizeof g_ext_vk / sizeof g_ext_vk[0]; ++i)
        if (g_ext_vk[i].vk == vk) return 0x100u | g_ext_vk[i].sc;
    return 0;
}

static uint8_t g_mod_down[128];             /* by Mac key code */
static UInt32 g_dead;
static uint32_t g_cmd_key;                  /* a Cmd shortcut held as Ctrl: scancode + 1 */

static void send_key(uint32_t sc, int down) {
    isaac_input_key(isaac_mac_scancode_vk(sc), sc & 0xFFu, (int)(sc >> 8), down);
}
static void end_cmd_shortcut(void) {
    if (!g_cmd_key) return;
    send_key(g_cmd_key - 1u, 0);
    send_key(0x1D, 0);
    g_cmd_key = 0;
}
static void key_event(NSEvent *e) {
    const int down = e.type == NSEventTypeKeyDown;
    const NSEventModifierFlags f = e.modifierFlags;
    const uint32_t sc = mac_to_scancode(e.keyCode);
    if (down && (f & NSEventModifierFlagCommand)) {
        if ([NSApp.mainMenu performKeyEquivalent:e]) return;
        /* the editing shortcuts of a Mac reach the game as Ctrl+key */
        const uint32_t vk = isaac_mac_scancode_vk(sc);
        if (vk == 'A' || vk == 'C' || vk == 'V' || vk == 'X' || vk == 'Z') {
            if (g_cmd_key != sc + 1u) {
                end_cmd_shortcut();
                send_key(0x1D, 1);
                g_cmd_key = sc + 1u;
            }
            send_key(sc, 1);
            return;
        }
    }
    if (!sc) return;
    if (!down && g_cmd_key == sc + 1u) { end_cmd_shortcut(); return; }
    send_key(sc, down);
    if (!down || (f & NSEventModifierFlagCommand)) return;
    uint16_t t[4];
    if (f & NSEventModifierFlagControl) {
        const uint32_t vk = isaac_mac_scancode_vk(sc);
        if (vk >= 'A' && vk <= 'Z') { t[0] = (uint16_t)(vk & 0x1Fu); isaac_win_key_text(t, 1); }
        else isaac_win_key_text(NULL, 0);
        return;
    }
    const uint32_t mods = ((f & NSEventModifierFlagShift) ? 1u : 0u) | ((f & NSEventModifierFlagCapsLock) ? 2u : 0u)
                        | ((f & NSEventModifierFlagOption) ? 4u : 0u);
    const int n = isaac_mac_key_text(sc, mods, &g_dead, t);
    isaac_win_key_text(t, n > 0 ? n : 0);
}
static void flags_event(NSEvent *e) {
    static const struct { uint8_t key; uint32_t device; NSEventModifierFlags any; } mods[] = {
        { 0x38, NX_DEVICELSHIFTKEYMASK, NSEventModifierFlagShift },   { 0x3C, NX_DEVICERSHIFTKEYMASK, NSEventModifierFlagShift },
        { 0x3B, NX_DEVICELCTLKEYMASK, NSEventModifierFlagControl },   { 0x3E, NX_DEVICERCTLKEYMASK, NSEventModifierFlagControl },
        { 0x3A, NX_DEVICELALTKEYMASK, NSEventModifierFlagOption },    { 0x3D, NX_DEVICERALTKEYMASK, NSEventModifierFlagOption },
        { 0x37, NX_DEVICELCMDKEYMASK, NSEventModifierFlagCommand },   { 0x36, NX_DEVICERCMDKEYMASK, NSEventModifierFlagCommand },
    };
    const NSEventModifierFlags f = e.modifierFlags;
    if (e.keyCode == 0x39) {                /* one event per toggle, not per edge */
        send_key(0x3A, 1);
        send_key(0x3A, 0);
        return;
    }
    if (!(f & NSEventModifierFlagCommand)) end_cmd_shortcut();
    for (unsigned i = 0; i < sizeof mods / sizeof mods[0]; ++i) {
        const uint8_t k = mods[i].key;
        /* both keys of the pair: a release can be missed while another
         * application has the keyboard. The device bits say which side; an
         * event without them (a synthetic one) moves the key it names. */
        const uint32_t pair = mods[i].device | mods[i ^ 1u].device;
        int down = g_mod_down[k];
        if (!(f & mods[i].any)) down = 0;
        else if (f & pair) down = (f & mods[i].device) != 0;
        else if (e.keyCode == k) down = !down;
        if (down == g_mod_down[k]) continue;
        g_mod_down[k] = (uint8_t)down;
        send_key(mac_to_scancode(k), down);
    }
}

/* ------------------------------------------------------------- pointer ---- */

static int g_cursor = MAC_CURSOR_ARROW;
static double g_wheel_x, g_wheel_y;
static mac_rect g_clip;
static int g_clipped;

static NSCursor *cursor_object(void) {
    static NSCursor *blank;
    switch (g_cursor) {
    case MAC_CURSOR_NONE:
        if (!blank) blank = [[NSCursor alloc] initWithImage:[[NSImage alloc] initWithSize:NSMakeSize(16, 16)]
                                                    hotSpot:NSZeroPoint];
        return blank;
    case MAC_CURSOR_IBEAM: return NSCursor.IBeamCursor;
    case MAC_CURSOR_CROSS: return NSCursor.crosshairCursor;
    case MAC_CURSOR_HAND: return NSCursor.pointingHandCursor;
    case MAC_CURSOR_SIZE_EW: return NSCursor.resizeLeftRightCursor;
    case MAC_CURSOR_SIZE_NS: return NSCursor.resizeUpDownCursor;
    default: return NSCursor.arrowCursor;
    }
}
static double view_scale(void) { return hidpi() && g_window ? g_window.backingScaleFactor : 1.0; }
/* macOS has no ClipCursor: a pointer that got out is put back at the edge. */
static void enforce_clip(void) {
    if (!g_clipped || !g_window.keyWindow || g_clip.w <= 0 || g_clip.h <= 0) return;
    int32_t x, y;
    isaac_mac_cursor_pos(&x, &y);
    const int32_t cx = MIN(MAX(x, g_clip.x), g_clip.x + g_clip.w - 1);
    const int32_t cy = MIN(MAX(y, g_clip.y), g_clip.y + g_clip.h - 1);
    if (cx != x || cy != y) isaac_mac_cursor_warp(cx, cy);
}

@implementation IsaacView
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)isOpaque { return YES; }
- (BOOL)mouseDownCanMoveWindow { return NO; }
- (void)resetCursorRects { [self addCursorRect:self.bounds cursor:cursor_object()]; }
- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    for (NSTrackingArea *a in self.trackingAreas.copy) [self removeTrackingArea:a];
    [self addTrackingArea:[[NSTrackingArea alloc] initWithRect:NSZeroRect
        options:NSTrackingMouseEnteredAndExited | NSTrackingMouseMoved | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
          owner:self userInfo:nil]];
}
- (void)moved:(NSEvent *)e {
    enforce_clip();
    const NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    const double k = view_scale();
    isaac_input_mouse_move((int32_t)floor(p.x * k), (int32_t)floor((self.bounds.size.height - p.y) * k));
}
- (void)button:(int)b down:(int)down event:(NSEvent *)e {
    [self moved:e];
    isaac_input_mouse_button(b, down);
}
- (void)mouseMoved:(NSEvent *)e { [self moved:e]; }
- (void)mouseDragged:(NSEvent *)e { [self moved:e]; }
- (void)rightMouseDragged:(NSEvent *)e { [self moved:e]; }
- (void)otherMouseDragged:(NSEvent *)e { [self moved:e]; }
- (void)mouseEntered:(NSEvent *)e { [self moved:e]; }
- (void)mouseExited:(NSEvent *)e { enforce_clip(); isaac_win_mouse_leave(); }
- (void)mouseDown:(NSEvent *)e { [self button:0 down:1 event:e]; }
- (void)mouseUp:(NSEvent *)e { [self button:0 down:0 event:e]; }
- (void)rightMouseDown:(NSEvent *)e { [self button:1 down:1 event:e]; }
- (void)rightMouseUp:(NSEvent *)e { [self button:1 down:0 event:e]; }
- (void)otherMouseDown:(NSEvent *)e { if (e.buttonNumber <= 4) [self button:(int)e.buttonNumber down:1 event:e]; }
- (void)otherMouseUp:(NSEvent *)e { if (e.buttonNumber <= 4) [self button:(int)e.buttonNumber down:0 event:e]; }
- (void)scrollWheel:(NSEvent *)e {
    /* a trackpad reports points; ten of them make a notch, as in GLFW */
    const double k = e.hasPreciseScrollingDeltas ? 12.0 : 120.0;
    g_wheel_x -= e.scrollingDeltaX * k;     /* Windows counts to the right */
    g_wheel_y += e.scrollingDeltaY * k;
    const int32_t dx = (int32_t)g_wheel_x, dy = (int32_t)g_wheel_y;
    g_wheel_x -= dx;
    g_wheel_y -= dy;
    if (dx || dy) isaac_win_wheel(dx, dy);
}
@end

void isaac_mac_cursor_shape(int shape) {
    if (shape == g_cursor) return;
    g_cursor = shape;
    if (!g_window) return;
    @autoreleasepool {
        [g_window invalidateCursorRectsForView:g_view];
        const NSPoint p = [g_view convertPoint:g_window.mouseLocationOutsideOfEventStream fromView:nil];
        if (g_window.keyWindow && NSPointInRect(p, g_view.bounds)) [cursor_object() set];
    }
}
void isaac_mac_cursor_pos(int32_t *x, int32_t *y) {
    *x = *y = 0;
    if (isaac_mac_headless()) return;
    isaac_mac_app_init();
    @autoreleasepool {
        const NSPoint p = NSEvent.mouseLocation;
        NSScreen *s = NSScreen.screens.firstObject;
        for (NSScreen *c in NSScreen.screens) if (NSMouseInRect(p, c.frame, NO)) { s = c; break; }
        const mac_rect r = screen_to_guest(s, NSMakeRect(p.x, p.y, 0, 0));
        *x = r.x;
        *y = r.y;
    }
}
void isaac_mac_cursor_warp(int32_t x, int32_t y) {
    if (isaac_mac_headless()) return;
    @autoreleasepool {
        const NSPoint p = guest_point_to_cocoa(x, y);
        CGWarpMouseCursorPosition(CGPointMake(p.x, main_top() - p.y));
        CGAssociateMouseAndMouseCursorPosition(true);   /* else it freezes for 0.25 s */
    }
}
void isaac_mac_cursor_clip(const mac_rect *r) {
    g_clipped = r != NULL;
    if (!r) return;
    g_clip = *r;
    enforce_clip();
}
char *isaac_mac_clipboard_get(void) {
    if (isaac_mac_headless()) return NULL;
    @autoreleasepool {
        NSString *s = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString];
        return s ? strdup(s.UTF8String) : NULL;
    }
}
int isaac_mac_clipboard_set(const char *utf8) {
    if (isaac_mac_headless()) return 0;
    @autoreleasepool {
        NSString *s = @(utf8);
        [NSPasteboard.generalPasteboard clearContents];
        return s && [NSPasteboard.generalPasteboard setString:s forType:NSPasteboardTypeString];
    }
}

/* -------------------------------------------------------------- window ---- */

static void frame_changed(void) {
    if (g_ctx && g_attached) [g_ctx update];
    if (!g_transition && !g_placing) isaac_win_frame_changed();
}
static void set_client(mac_rect r) {
    const NSRect c = guest_to_cocoa(r);
    [g_window setFrame:[g_window frameRectForContentRect:c] display:YES];
}
/* Bring the window to what was last asked for, one step at a time. */
static void reconcile(void) {
    if (!g_window || g_transition) return;
    if (g_window.visible && g_want_fs != g_is_fs) {
        g_transition = 1;
        [g_window toggleFullScreen:nil];
        return;
    }
    if (!g_want_fs && g_have_rest) {
        g_have_rest = 0;
        set_client(g_rest);
    }
}
/* Finish what reconcile() started, events and all; they only queue messages. */
static void dispatch(NSEvent *e);
static void settle(void) {
    g_placing = 1;
    reconcile();
    const double limit = emscripten_get_now() + 4000.0;
    while (g_transition && emscripten_get_now() < limit) {
        NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]
                                           inMode:NSDefaultRunLoopMode dequeue:YES];
        if (e) dispatch(e);
    }
    if (g_transition) isaac_log("[isaac][ui] the full-screen animation did not end within 4 s");
    g_placing = 0;
}

@implementation IsaacDelegate
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)a {
    /* Cmd+Q asks the game to close, so that it saves; main() returns then. */
    if (!g_window) return NSTerminateNow;
    isaac_win_close_requested();
    return NSTerminateCancel;
}
- (BOOL)applicationSupportsSecureRestorableState:(NSApplication *)a { return YES; }
- (void)displaysChanged:(NSNotification *)n { isaac_win_displays_changed(); }
- (void)layoutChanged:(NSNotification *)n { g_layout = nil; g_dead = 0; }
- (BOOL)windowShouldClose:(NSWindow *)w { isaac_win_close_requested(); return NO; }
- (void)windowDidResize:(NSNotification *)n { frame_changed(); }
- (void)windowDidMove:(NSNotification *)n { frame_changed(); }
- (void)windowDidChangeBackingProperties:(NSNotification *)n { frame_changed(); }
- (void)windowDidMiniaturize:(NSNotification *)n { frame_changed(); }
- (void)windowDidDeminiaturize:(NSNotification *)n { frame_changed(); }
- (void)windowDidBecomeKey:(NSNotification *)n {
    isaac_win_capslock((NSEvent.modifierFlags & NSEventModifierFlagCapsLock) != 0);
    isaac_win_focus(1);
    if (!g_activity)
        g_activity = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated | NSActivityLatencyCritical
                                                                       | NSActivityIdleDisplaySleepDisabled
                                                                  reason:@"playing"];
}
- (void)windowDidResignKey:(NSNotification *)n {
    memset(g_mod_down, 0, sizeof g_mod_down);
    g_cmd_key = 0;
    g_dead = 0;
    isaac_win_focus(0);
    if (g_activity) [NSProcessInfo.processInfo endActivity:g_activity];
    g_activity = nil;
}
- (void)windowWillEnterFullScreen:(NSNotification *)n { g_transition = 1; g_want_fs = 1; }
- (void)windowWillExitFullScreen:(NSNotification *)n { g_transition = 1; g_want_fs = 0; }
- (void)ended:(int)fs {
    g_transition = 0;
    g_is_fs = fs;
    reconcile();
    frame_changed();
}
- (void)windowDidEnterFullScreen:(NSNotification *)n { [self ended:1]; }
- (void)windowDidExitFullScreen:(NSNotification *)n { [self ended:0]; }
- (void)windowDidFailToEnterFullScreen:(NSWindow *)w {
    isaac_log("[isaac][ui] macOS refused full screen; staying in a window");
    g_want_fs = 0;
    [self ended:0];
}
- (void)windowDidFailToExitFullScreen:(NSWindow *)w { g_want_fs = 1; [self ended:1]; }
@end

static NSMenuItem *menu_item(NSMenu *m, NSString *title, SEL action, NSString *key) {
    return [m addItemWithTitle:title action:action keyEquivalent:key];
}
void isaac_mac_app_init(void) {
    static int done;
    if (done || isaac_mac_headless()) return;
    done = 1;
    @autoreleasepool {
        [NSUserDefaults.standardUserDefaults registerDefaults:@{ @"ApplePressAndHoldEnabled": @NO,
                                                                 @"NSQuitAlwaysKeepsWindows": @NO }];
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        g_delegate = [IsaacDelegate new];
        NSApp.delegate = g_delegate;

        NSMenu *bar = [NSMenu new], *app = [NSMenu new], *win = [[NSMenu alloc] initWithTitle:@"Window"];
        menu_item(app, @"Hide", @selector(hide:), @"h");
        [app addItem:NSMenuItem.separatorItem];
        menu_item(app, @"Quit", @selector(terminate:), @"q");
        menu_item(win, @"Minimize", @selector(performMiniaturize:), @"m");
        menu_item(win, @"Close", @selector(performClose:), @"w");
        menu_item(win, @"Enter Full Screen", @selector(toggleFullScreen:), @"f").keyEquivalentModifierMask =
            NSEventModifierFlagCommand | NSEventModifierFlagControl;
        [bar addItemWithTitle:@"" action:nil keyEquivalent:@""].submenu = app;
        [bar addItemWithTitle:@"" action:nil keyEquivalent:@""].submenu = win;
        NSApp.mainMenu = bar;
        NSApp.windowsMenu = win;

        NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
        [nc addObserver:g_delegate selector:@selector(displaysChanged:)
                   name:NSApplicationDidChangeScreenParametersNotification object:nil];
        [nc addObserver:g_delegate selector:@selector(layoutChanged:)
                   name:NSTextInputContextKeyboardSelectionDidChangeNotification object:nil];
        [NSApp finishLaunching];
    }
}

/* Keys are taken before NSApplication sees them: it swallows the key-up of a
 * Cmd combination, and a view would beep at every key it does not handle. */
static void dispatch(NSEvent *e) {
    if (g_window && e.window == g_window) {
        if (e.type == NSEventTypeKeyDown || e.type == NSEventTypeKeyUp) { key_event(e); return; }
        if (e.type == NSEventTypeFlagsChanged) flags_event(e);
    }
    [NSApp sendEvent:e];
}
void isaac_mac_pump_events(void) {
    if (isaac_mac_headless()) return;
    isaac_mac_app_init();
    @autoreleasepool {
        NSEvent *e;
        while ((e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:nil
                                          inMode:NSDefaultRunLoopMode dequeue:YES]))
            dispatch(e);
    }
}
void isaac_mac_wait_events(uint32_t ms) {
    if (isaac_mac_headless()) return;
    isaac_mac_app_init();
    @autoreleasepool {
        NSDate *until = ms == UINT32_MAX ? NSDate.distantFuture : [NSDate dateWithTimeIntervalSinceNow:ms / 1000.0];
        NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until
                                           inMode:NSDefaultRunLoopMode dequeue:YES];
        if (e) dispatch(e);
    }
}

int isaac_mac_window_open(const char *title, mac_rect client) {
    if (isaac_mac_headless()) { g_headless_client = client; return 1; }
    isaac_mac_app_init();
    @autoreleasepool {
        if (g_window) return 0;
        g_window = [[NSWindow alloc] initWithContentRect:guest_to_cocoa(client)
            styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable
                    | NSWindowStyleMaskResizable
              backing:NSBackingStoreBuffered defer:NO];
        g_window.releasedWhenClosed = NO;
        g_window.restorable = NO;
        g_window.tabbingMode = NSWindowTabbingModeDisallowed;
        g_window.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
        g_window.contentMinSize = NSMakeSize(240, 135);
        g_window.backgroundColor = NSColor.blackColor;
        g_window.delegate = g_delegate;
        g_window.title = @(title);
        g_view = [[IsaacView alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)];
        g_view.wantsBestResolutionOpenGLSurface = hidpi();
        g_window.contentView = g_view;
        [g_window makeFirstResponder:g_view];
        g_want_fs = g_is_fs = g_transition = g_have_rest = 0;
        return 1;
    }
}
void isaac_mac_window_close(void) {
    if (!g_window) { g_headless_visible = 0; return; }
    @autoreleasepool {
        if (g_ctx && g_attached) { [g_ctx clearDrawable]; g_attached = 0; }
        g_window.delegate = nil;
        [g_window close];
        g_window = nil;
        g_view = nil;
        if (g_activity) [NSProcessInfo.processInfo endActivity:g_activity];
        g_activity = nil;
    }
}
void isaac_mac_window_show(int visible) {
    if (isaac_mac_headless()) {
        if (visible && !g_headless_visible) isaac_win_focus(1);
        g_headless_visible = visible;
        return;
    }
    if (!g_window) return;
    @autoreleasepool {
        if (!visible) { [g_window orderOut:nil]; return; }
        [g_window orderFront:nil];
        settle();
    }
}
void isaac_mac_window_activate(void) {
    if (!g_window || !g_window.visible) return;
    @autoreleasepool {
        if (g_window.keyWindow) return;
        [NSApp activateIgnoringOtherApps:YES];
        [g_window makeKeyAndOrderFront:nil];
    }
}
void isaac_mac_window_title(const char *title) {
    @autoreleasepool { g_window.title = @(title) ?: @""; }
}
void isaac_mac_window_place(mac_rect client, int fullscreen) {
    if (isaac_mac_headless()) { g_headless_client = client; return; }
    if (!g_window) return;
    @autoreleasepool {
        g_want_fs = fullscreen;
        if (!fullscreen) { g_rest = client; g_have_rest = 1; }
        settle();
    }
}
void isaac_mac_window_client(mac_rect *out) {
    if (isaac_mac_headless()) { *out = g_headless_client; return; }
    *out = (mac_rect){ 0, 0, 0, 0 };
    if (!g_window) return;
    @autoreleasepool {
        const NSRect c = [g_window convertRectToScreen:[g_view convertRect:g_view.bounds toView:nil]];
        NSScreen *s = g_window.screen ?: NSScreen.screens.firstObject;
        *out = screen_to_guest(s, c);
        /* the size is the framebuffer's, whichever display the frame leans on */
        const double k = view_scale();
        out->w = (int32_t)lround(c.size.width * k);
        out->h = (int32_t)lround(c.size.height * k);
    }
}
int isaac_mac_window_visible(void) {
    return isaac_mac_headless() ? g_headless_visible : g_window && (g_window.visible || g_window.miniaturized);
}
int isaac_mac_window_focused(void) { return isaac_mac_headless() ? g_headless_visible : g_window.keyWindow; }
int isaac_mac_window_iconic(void) { return g_window.miniaturized; }
int isaac_mac_window_zoomed(void) { return g_window && !g_is_fs && !g_transition && g_window.zoomed; }
void isaac_mac_window_iconify(int on) {
    @autoreleasepool { if (on) [g_window miniaturize:nil]; else [g_window deminiaturize:nil]; }
}
void isaac_mac_window_zoom(int on) {
    if (!g_window || g_want_fs || g_transition || (int)g_window.zoomed == on) return;
    @autoreleasepool { g_placing = 1; [g_window zoom:nil]; g_placing = 0; }
}
int isaac_mac_window_at(int32_t x, int32_t y) {
    if (!g_window) return 0;
    @autoreleasepool {
        const NSPoint p = guest_point_to_cocoa(x, y);
        return [NSWindow windowNumberAtPoint:p belowWindowWithWindowNumber:0] == g_window.windowNumber
            && NSPointInRect([g_view convertPoint:[g_window convertPointFromScreen:p] fromView:nil], g_view.bounds);
    }
}
void isaac_mac_window_flash(void) {
    if (g_window) [NSApp requestUserAttention:NSInformationalRequest];
}

/* ------------------------------------------------------------------ GL ---- */

void *isaac_mac_gl_create(void) {
    if (isaac_mac_headless()) return NULL;
    isaac_mac_app_init();
    @autoreleasepool {
        const NSOpenGLPixelFormatAttribute at[] = {
            NSOpenGLPFAOpenGLProfile, NSOpenGLProfileVersionLegacy, NSOpenGLPFAAccelerated, NSOpenGLPFADoubleBuffer,
            NSOpenGLPFAColorSize, 24, NSOpenGLPFAAlphaSize, 8, NSOpenGLPFADepthSize, 24, NSOpenGLPFAStencilSize, 8, 0 };
        NSOpenGLPixelFormat *pf = [[NSOpenGLPixelFormat alloc] initWithAttributes:at];
        NSOpenGLContext *c = pf ? [[NSOpenGLContext alloc] initWithFormat:pf shareContext:nil] : nil;
        if (!c) { isaac_log("[isaac][gl] macOS gave no legacy OpenGL context"); return NULL; }
        return (void *)CFBridgingRetain(c);
    }
}
void isaac_mac_gl_destroy(void *ctx) {
    if (!ctx) return;
    @autoreleasepool {
        NSOpenGLContext *c = CFBridgingRelease(ctx);
        if (g_ctx == c) isaac_mac_gl_make_current(NULL, 0);
        [c clearDrawable];
    }
}
int isaac_mac_gl_make_current(void *ctx, int on_window) {
    @autoreleasepool {
        NSOpenGLContext *c = (__bridge NSOpenGLContext *)ctx;
        if (!c) { [NSOpenGLContext clearCurrentContext]; g_ctx = nil; g_attached = 0; return 1; }
        [c makeCurrentContext];
        g_ctx = c;
        g_attached = on_window && g_view;
        if (g_attached && c.view != g_view) { c.view = g_view; [c update]; }
        const GLint v = g_interval;
        [c setValues:&v forParameter:NSOpenGLContextParameterSwapInterval];
        return 1;
    }
}
void isaac_mac_gl_interval(int interval) {
    g_interval = interval != 0;             /* macOS knows on and off */
    const GLint v = g_interval;
    [g_ctx setValues:&v forParameter:NSOpenGLContextParameterSwapInterval];
}

int isaac_mac_screenshot(const char *path) {
    if (!g_ctx || !g_attached) return 0;
    @autoreleasepool {
        mac_rect r;
        isaac_mac_window_client(&r);
        if (r.w <= 0 || r.h <= 0) return 0;
        const size_t row = (size_t)r.w * 4u;
        NSMutableData *px = [NSMutableData dataWithLength:row * (size_t)r.h];
        GLint fbo, align, len, skip_r, skip_p;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &fbo);
        glGetIntegerv(GL_PACK_ALIGNMENT, &align);
        glGetIntegerv(GL_PACK_ROW_LENGTH, &len);
        glGetIntegerv(GL_PACK_SKIP_ROWS, &skip_r);
        glGetIntegerv(GL_PACK_SKIP_PIXELS, &skip_p);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glReadBuffer(GL_FRONT);             /* the flip leaves the shown frame here */
        glReadPixels(0, 0, r.w, r.h, GL_RGBA, GL_UNSIGNED_BYTE, px.mutableBytes);
        glReadBuffer(GL_BACK);
        glPixelStorei(GL_PACK_ALIGNMENT, align);
        glPixelStorei(GL_PACK_ROW_LENGTH, len);
        glPixelStorei(GL_PACK_SKIP_ROWS, skip_r);
        glPixelStorei(GL_PACK_SKIP_PIXELS, skip_p);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)fbo);

        uint8_t *b = px.mutableBytes;
        uint8_t *tmp = malloc(row);
        if (!tmp) return 0;
        for (int y = 0; y < r.h / 2; ++y) { /* GL's rows run upwards */
            uint8_t *lo = b + (size_t)y * row, *hi = b + (size_t)(r.h - 1 - y) * row;
            memcpy(tmp, lo, row); memcpy(lo, hi, row); memcpy(hi, tmp, row);
        }
        free(tmp);
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGDataProviderRef dp = CGDataProviderCreateWithCFData((__bridge CFDataRef)px);
        CGImageRef img = CGImageCreate((size_t)r.w, (size_t)r.h, 8, 32, row, cs,
                                       kCGImageAlphaNoneSkipLast | kCGBitmapByteOrderDefault, dp, NULL, false,
                                       kCGRenderingIntentDefault);
        NSURL *url = [NSURL fileURLWithPath:@(path)];
        CGImageDestinationRef d = CGImageDestinationCreateWithURL((__bridge CFURLRef)url,
                                                                  (__bridge CFStringRef)UTTypePNG.identifier, 1, NULL);
        int ok = 0;
        if (d && img) { CGImageDestinationAddImage(d, img, NULL); ok = CGImageDestinationFinalize(d); }
        if (d) CFRelease(d);
        CGImageRelease(img);
        CGDataProviderRelease(dp);
        CGColorSpaceRelease(cs);
        isaac_log("[isaac][gl] screenshot %dx%d -> %s%s", r.w, r.h, path, ok ? "" : ": FAILED");
        return ok;
    }
}

/* ISAAC_SHOT=<frame>:<path>[,<frame>:<path>...] */
static void take_shots(uint32_t frame) {
    static const char *spec;
    static int read_env;
    if (!read_env) { read_env = 1; spec = getenv("ISAAC_SHOT"); }
    for (const char *p = spec; p && *p; ) {
        char *end;
        const unsigned long at = strtoul(p, &end, 10);
        const char *next = strchr(p, ',');
        const size_t n = next ? (size_t)(next - p) : strlen(p);
        if (*end == ':' && at == frame && end + 1 < p + n) {
            char path[1024];
            snprintf(path, sizeof path, "%.*s", (int)(p + n - end - 1), end + 1);
            isaac_mac_screenshot(path);
        }
        p = next ? next + 1 : NULL;
    }
}

/* ISAAC_KEYS=<frame>:<key>[:<frames held>][,...]: key presses for tests, with
 * <key> a letter, a digit or one of the names below. A tap lasts six frames. */
static void script_keys(uint32_t frame) {
    static const struct { const char *name; uint32_t sc; } named[] = {
        { "enter", 0x1C }, { "esc", 0x01 }, { "space", 0x39 }, { "tab", 0x0F }, { "shift", 0x2A }, { "ctrl", 0x1D },
        { "left", 0x14B }, { "right", 0x14D }, { "up", 0x148 }, { "down", 0x150 },
    };
    static const char *spec;
    static int read_env;
    if (!read_env) { read_env = 1; spec = getenv("ISAAC_KEYS"); }
    for (const char *p = spec; p && *p; p = (p = strchr(p, ',')) ? p + 1 : NULL) {
        char key[8];
        unsigned at, held = 6;
        if (sscanf(p, "%u:%7[a-z0-9]:%u", &at, key, &held) < 2 || (frame != at && frame != at + held)) continue;
        uint32_t sc = key[1] ? 0 : isaac_mac_vk_scancode((uint32_t)toupper((unsigned char)key[0]));
        for (size_t i = 0; i < sizeof named / sizeof *named; ++i)
            if (!strcmp(key, named[i].name)) sc = named[i].sc;
        if (sc) send_key(sc, frame == at);
    }
}

double isaac_mac_present(uint32_t frame) {
    static double last;
    script_keys(frame);
    if (g_ctx && g_attached) {
        @autoreleasepool {
            [g_ctx flushBuffer];
            take_shots(frame);
            /* With vsync on, a flush does not always wait for the display: not
             * for a hidden window, and now and then not for a visible one. The
             * game trusts it for its speed, so a frame that was let through
             * well inside the refresh period waits the period out here. */
            if (g_interval) {
                static uint32_t hz;
                if (!hz || frame % 600u == 0) hz = screen_hz(g_window.screen ?: NSScreen.screens.firstObject);
                const double period = 1000.0 / hz, wait = last + period - emscripten_get_now();
                if (wait > period * 0.25 && wait <= period) {
                    nanosleep(&(struct timespec){ 0, (long)(wait * 1e6) }, NULL);
                    last += period;         /* the deadline, so that waking late does not add up */
                    return emscripten_get_now();
                }
            }
        }
    }
    return last = emscripten_get_now();
}
