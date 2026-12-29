/* mac_display.h -- the seam between the Win32 shims (host_shims_win.c,
 * host_shims_gl.c, mac_gl.c) and Cocoa (mac_window.m, mac_gamepad.m).
 *
 * Nothing here knows about guest memory. All coordinates are GUEST PIXELS:
 * one unit is one backing pixel of the display (so a client size is also a
 * framebuffer size), the origin is the top left of the main display and y
 * grows downwards, as on Windows. Main thread only. */
#ifndef ISAAC_MAC_DISPLAY_H
#define ISAAC_MAC_DISPLAY_H

#include <stdint.h>

typedef struct { int32_t x, y, w, h; } mac_rect;

typedef struct {
    mac_rect bounds, work;          /* whole display; less menu bar and Dock */
    uint32_t hz, dpi;               /* dpi: 96 per point-to-pixel factor     */
    uint32_t mm_w, mm_h;
    char     name[64];
} mac_screen;

typedef struct { uint32_t w, h, hz; } mac_mode;

/* ISAAC_HEADLESS=1: no Cocoa, no GL; one synthetic 1280x720 display. */
int      isaac_mac_headless(void);
void     isaac_mac_app_init(void);
void     isaac_mac_pump_events(void);
/* Block until an event arrives or `ms` pass (UINT32_MAX: no limit). */
void     isaac_mac_wait_events(uint32_t ms);

unsigned isaac_mac_screens(mac_screen *out, unsigned cap);      /* main first */
/* The current mode is entry 0; the others follow, smallest first. */
unsigned isaac_mac_modes(unsigned screen, mac_mode *out, unsigned cap);
int32_t  isaac_mac_titlebar(void);

/* ---- the game's one window ---- */
int      isaac_mac_window_open(const char *title, mac_rect client);
void     isaac_mac_window_close(void);
void     isaac_mac_window_show(int visible);
void     isaac_mac_window_activate(void);
void     isaac_mac_window_title(const char *title);
/* The client rectangle, or with `fullscreen` the display it is on; returns when
 * the window is there. */
void     isaac_mac_window_place(mac_rect client, int fullscreen);
void     isaac_mac_window_client(mac_rect *out);
int      isaac_mac_window_visible(void);
int      isaac_mac_window_focused(void);
int      isaac_mac_window_iconic(void);
int      isaac_mac_window_zoomed(void);
void     isaac_mac_window_iconify(int on);
void     isaac_mac_window_zoom(int on);
int      isaac_mac_window_at(int32_t x, int32_t y);             /* topmost there? */
void     isaac_mac_window_flash(void);

/* ---- pointer and clipboard ---- */
enum { MAC_CURSOR_NONE, MAC_CURSOR_ARROW, MAC_CURSOR_IBEAM, MAC_CURSOR_CROSS,
       MAC_CURSOR_HAND, MAC_CURSOR_SIZE_EW, MAC_CURSOR_SIZE_NS };
void     isaac_mac_cursor_shape(int shape);
void     isaac_mac_cursor_pos(int32_t *x, int32_t *y);
void     isaac_mac_cursor_warp(int32_t x, int32_t y);
void     isaac_mac_cursor_clip(const mac_rect *r);              /* NULL: free */
char    *isaac_mac_clipboard_get(void);                         /* UTF-8, free() */
int      isaac_mac_clipboard_set(const char *utf8);

/* ---- keyboard layout ----
 * `scancode` is a PC set-1 code, 0x100 set for an extended key. The text of a
 * key under modifiers (1 Shift, 2 CapsLock, 4 AltGr/Option), into out[]; 0
 * none, -1 a dead key. `dead` carries a pending accent, NULL ignores them. */
int      isaac_mac_key_text(uint32_t scancode, uint32_t mods, uint32_t *dead,
                            uint16_t out[4]);
uint32_t isaac_mac_scancode_vk(uint32_t scancode);              /* current layout */
uint32_t isaac_mac_vk_scancode(uint32_t vk);

/* ---- GL context and presentation ---- */
void    *isaac_mac_gl_create(void);
void     isaac_mac_gl_destroy(void *ctx);
/* `on_window`: draw into the game window, else no drawable. NULL detaches. */
int      isaac_mac_gl_make_current(void *ctx, int on_window);
void     isaac_mac_gl_interval(int interval);
/* Flip, take the ISAAC_SHOT screenshots due at `frame`, pace a hidden window.
 * Returns the time in emscripten_get_now() milliseconds. */
double   isaac_mac_present(uint32_t frame);
/* The last presented frame of the window as a PNG. 1 on success. */
int      isaac_mac_screenshot(const char *png_path);

/* ---- gamepads: 16-byte XINPUT_STATE; 0 when the slot is empty ---- */
int      isaac_mac_pad_state(int slot, uint8_t out[16]);
void     isaac_mac_pad_rumble(int slot, uint32_t left, uint32_t right);

/* ---- called BY mac_window.m, implemented in host_shims_win.c ----
 * They only queue Win32 messages; no guest code runs inside them. */
void     isaac_input_key(uint32_t vk, uint32_t scancode, int extended, int down);
void     isaac_win_key_text(const uint16_t *text, int n);        /* of the key just queued */
void     isaac_input_mouse_move(int32_t x, int32_t y);           /* client pixels */
void     isaac_input_mouse_button(int button, int down);         /* 0 L 1 R 2 M 3 X1 4 X2 */
void     isaac_win_wheel(int32_t dx, int32_t dy);                /* 120 per notch */
void     isaac_win_mouse_leave(void);
void     isaac_win_focus(int on);
void     isaac_win_capslock(int on);
void     isaac_win_frame_changed(void);
void     isaac_win_close_requested(void);
void     isaac_win_displays_changed(void);
/* 1 when a device context is the game window's (wglMakeCurrent asks) */
int      isaac_win_dc_is_game(uint32_t dc);

#endif
