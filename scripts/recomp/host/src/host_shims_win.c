/* host_shims_win.c -- user32 window-class / window handlers for the boot.
 *
 * The game reaches these while creating its main window (RegisterClassExW at
 * 0x00a813a5, then CreateWindowExW etc.). There is no real HWND in the wasm
 * harness; window handles and class atoms are stable magic tokens that the
 * game only compares and passes back, so identity is preserved without a
 * window. The eventual render work unit replaces these with real GLFW-style
 * handles; nothing here is part of the shipped frame path.
 *
 * Window size answers a fixed 1280x720 "display"; CreateWindowEx stores the
 * requested size and GetClientRect/GetWindowRect return it, so resolution
 * detection sees a plausible window.
 */
#include "isaac_host.h"
#include "shim_decls.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <emscripten.h>
#ifdef ISAAC_NATIVE
#include "mac_display.h"
#endif

#define WIN_CLASS_MAX 32
#define WIN_HWND_MAX  32
#define WIN_ATOM_BASE 0xC000u
#define WIN_HWND_BASE 0x00020000u
#define DISPLAY_W 1280
#define DISPLAY_H 720

static struct {
    char     name[64];
    uint32_t atom;
    uint32_t wndproc, hinst;
} g_wc[WIN_CLASS_MAX];
static int g_wc_n;

static struct {
    uint32_t hwnd;
    uint32_t style, ex_style;
    uint32_t x, y, w, h;
    int      cls;                 /* index into g_wc, -1 if unknown */
#ifdef ISAAC_NATIVE
    int      game;                /* the Cocoa window; the others are records */
#endif
} g_win[WIN_HWND_MAX];
static int g_win_n;

static int win_find_hwnd(uint32_t hwnd) {
    for (int i = 0; i < g_win_n; ++i)
        if (g_win[i].hwnd == hwnd) return i;
    return -1;
}

/* Resolve a WNDCLASS/WNDCLASSEX class-name argument: a MAKEINTRESOURCE atom
 * (high word 0) or a guest pointer to a (wide or ansi) string. */
static const char *win_class_of(uint32_t name_va, int wide, char *buf,
                                size_t cap) {
    if ((name_va & 0xFFFF0000u) == 0) {
        uint32_t atom = name_va & 0xFFFFu;
        for (int i = 0; i < g_wc_n; ++i)
            if (g_wc[i].atom == atom) return g_wc[i].name;
        return NULL;
    }
    if (wide) {
        size_t n = 0;
        while (n + 1 < cap && isaac_is_guest_va(name_va + 2 * n) &&
               isaac_r16(name_va + 2 * n)) {
            uint16_t c = isaac_r16(name_va + 2 * n);
            buf[n++] = c < 0x80 ? (char)c : '?';
        }
        buf[n] = 0;
    } else {
        isaac_guest_cstr(name_va, buf, cap, "window class");
    }
    return buf;
}

static uint32_t win_register_class(uint32_t pwcx, int wide, CpuState *cpu) {
    (void)cpu;
    if (!isaac_is_guest_va(pwcx)) return 0;
    char name[64];
    uint32_t name_va = isaac_r32(pwcx + 0x28);
    uint32_t wndproc = isaac_r32(pwcx + 0x08);
    uint32_t hinst = isaac_r32(pwcx + 0x14);
    const char *cls = win_class_of(name_va, wide, name, sizeof name);
    if (!cls || !cls[0]) return 0;
    for (int i = 0; i < g_wc_n; ++i)
        if (!strcmp(g_wc[i].name, cls)) return 0;   /* already exists */
    if (g_wc_n >= WIN_CLASS_MAX) return 0;
    snprintf(g_wc[g_wc_n].name, sizeof g_wc[g_wc_n].name, "%s", cls);
    g_wc[g_wc_n].atom = WIN_ATOM_BASE + (uint32_t)g_wc_n;
    g_wc[g_wc_n].wndproc = wndproc;
    g_wc[g_wc_n].hinst = hinst;
    ++g_wc_n;
    isaac_log("[isaac][ui] RegisterClassEx%c(\"%s\") -> atom 0x%04x wndproc 0x%08x",
              wide ? 'W' : 'A', cls, WIN_ATOM_BASE + g_wc_n - 1, wndproc);
    return WIN_ATOM_BASE + (uint32_t)(g_wc_n - 1);
}

#ifndef ISAAC_NATIVE
static uint32_t win_create(uint32_t ex_style, uint32_t cls_va, int wide,
                           uint32_t name_va, uint32_t style,
                           uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                           CpuState *cpu) {
    (void)cpu;
    char cls[64], title[128];
    const char *c = win_class_of(cls_va, wide, cls, sizeof cls);
    char tbuf[128];
    isaac_guest_cstr(name_va, tbuf, sizeof tbuf, "window title");
    snprintf(title, sizeof title, "%s", tbuf);
    if (!c) return 0;
    if (g_win_n >= WIN_HWND_MAX) return 0;
    uint32_t hwnd = WIN_HWND_BASE + (uint32_t)g_win_n;
    g_win[g_win_n].hwnd = hwnd;
    g_win[g_win_n].style = style;
    g_win[g_win_n].ex_style = ex_style;
    g_win[g_win_n].x = x;
    g_win[g_win_n].y = y;
    g_win[g_win_n].w = (w == 0 || w == 0x80000000u) ? DISPLAY_W : w;
    g_win[g_win_n].h = (h == 0 || h == 0x80000000u) ? DISPLAY_H : h;
    g_win[g_win_n].cls = -1;
    for (int i = 0; i < g_wc_n; ++i)
        if (strcmp(g_wc[i].name, c) == 0) { g_win[g_win_n].cls = i; break; }
    ++g_win_n;
    isaac_log("[isaac][ui] CreateWindowEx%c class=\"%s\" title=\"%s\" "
              "style=0x%08x %ux%u -> hwnd 0x%08x",
              wide ? 'W' : 'A', c, title[0] ? title : "(untitled)", style,
              g_win[g_win_n - 1].w, g_win[g_win_n - 1].h, hwnd);
    return hwnd;
}
#endif

/* ------------------------------------------------------- icons --------- */

/* HICON LoadIconA(HINSTANCE, LPCSTR) -- token 0x10001. */
void imp_user32__LoadIconA(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 0x10001u;
}

/* HANDLE LoadImageA(HINSTANCE, LPCSTR name, UINT type, int cx, int cy, UINT fuLoad)
 * -- 6 stdcall args (purge 24). Reached REGISTER-HELD (`call ebx` at
 * 0x00949b03: hInstance, MAKEINTRESOURCE(101), IMAGE_ICON, ...) for the
 * window icon, so the call-site census saw 0 sites and the purge was
 * UNKNOWN; boot round 11b stopped on that trap. No icon: return NULL, which
 * the caller tolerates (it only hands the result to SetClassLongA). */
void imp_user32__LoadImageA(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1); (void)isaac_arg(cpu, 2);
    (void)isaac_arg(cpu, 3); (void)isaac_arg(cpu, 4); (void)isaac_arg(cpu, 5);
    cpu->EAX = 0;
}

#ifndef ISAAC_NATIVE
/* int GetDeviceCaps(HDC, int index) -- gdi32, 8 bytes. Reached register-held
 * from GLFW's monitor/DPI code (0x00a5cd20, 0x00a5dc90, 0x00a816f0); an
 * inert 0 would put 0 dpi / 0 Hz into ratios. Answer a 96-dpi 60 Hz 32-bpp
 * display of the emulated size. */
void imp_gdi32__GetDeviceCaps(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    uint32_t index = isaac_arg(cpu, 1);
    switch (index) {
        case 8:   cpu->EAX = DISPLAY_W; break;   /* HORZRES */
        case 10:  cpu->EAX = DISPLAY_H; break;   /* VERTRES */
        case 12:  cpu->EAX = 32; break;          /* BITSPIXEL */
        case 14:  cpu->EAX = 1; break;           /* PLANES */
        case 88:  cpu->EAX = 96; break;          /* LOGPIXELSX */
        case 90:  cpu->EAX = 96; break;          /* LOGPIXELSY */
        case 116: cpu->EAX = 60; break;          /* VREFRESH */
        case 118: cpu->EAX = DISPLAY_W; break;   /* DESKTOPHORZRES */
        case 117: cpu->EAX = DISPLAY_H; break;   /* DESKTOPVERTRES */
        default:  cpu->EAX = 0; break;
    }
}
#endif

/* UINT GetRawInputDeviceList(PRAWINPUTDEVICELIST list, PUINT count, UINT size)
 * -- user32, 12 bytes. Reached register-held (0x00a6d5ea, 0x00aa80ac: raw
 * input / gamepad enumeration). The two-call protocol (NULL list: report
 * the count; then fill) must write *count, or the caller sizes its buffer
 * from stack garbage. No raw input devices: *count = 0, return 0. */
void imp_user32__GetRawInputDeviceList(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 2);
    uint32_t pcount = isaac_arg(cpu, 1);
    if (pcount && isaac_is_guest_va(pcount)) isaac_w32(pcount, 0);
    cpu->EAX = 0;
}

/* LONG SetClassLongA(HWND, int, LONG) -- no class storage; old value 0. */
void imp_user32__SetClassLongA(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1); (void)isaac_arg(cpu, 2);
    cpu->EAX = 0;
}

/* ------------------------------------------------------- class atoms ---- */

void imp_user32__RegisterClassExW(CpuState *restrict cpu) {
    cpu->EAX = win_register_class(isaac_arg(cpu, 0), 1, cpu);
}
void imp_user32__RegisterClassExA(CpuState *restrict cpu) {
    cpu->EAX = win_register_class(isaac_arg(cpu, 0), 0, cpu);
}
#ifndef ISAAC_NATIVE
void imp_user32__UnregisterClassA(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 1;
}

/* ------------------------------------------------------- windows -------- */

void imp_user32__CreateWindowExW(CpuState *restrict cpu) {
    cpu->EAX = win_create(isaac_arg(cpu, 0), isaac_arg(cpu, 1), 1,
                          isaac_arg(cpu, 2), isaac_arg(cpu, 3),
                          isaac_arg(cpu, 4), isaac_arg(cpu, 5),
                          isaac_arg(cpu, 6), isaac_arg(cpu, 7), cpu);
}
void imp_user32__CreateWindowExA(CpuState *restrict cpu) {
    cpu->EAX = win_create(isaac_arg(cpu, 0), isaac_arg(cpu, 1), 0,
                          isaac_arg(cpu, 2), isaac_arg(cpu, 3),
                          isaac_arg(cpu, 4), isaac_arg(cpu, 5),
                          isaac_arg(cpu, 6), isaac_arg(cpu, 7), cpu);
}
void imp_user32__DestroyWindow(CpuState *restrict cpu) {
    uint32_t h = isaac_arg(cpu, 0);
    int i = win_find_hwnd(h);
    if (i >= 0) {
        g_win[i] = g_win[--g_win_n];
    }
    cpu->EAX = 1;
}
void imp_user32__ShowWindow(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 1;                       /* previously visible */
}
void imp_user32__IsWindow(CpuState *restrict cpu) {
    cpu->EAX = win_find_hwnd(isaac_arg(cpu, 0)) >= 0 ? 1u : 0u;
}
void imp_user32__IsWindowVisible(CpuState *restrict cpu) {
    cpu->EAX = win_find_hwnd(isaac_arg(cpu, 0)) >= 0 ? 1u : 0u;
}
void imp_user32__IsIconic(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 0;
}
void imp_user32__IsZoomed(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 0;
}
#endif
void imp_user32__GetAncestor(CpuState *restrict cpu) {
    cpu->EAX = isaac_arg(cpu, 0);
}
void imp_user32__GetLastActivePopup(CpuState *restrict cpu) {
    cpu->EAX = isaac_arg(cpu, 0);
}
void imp_user32__GetWindowThreadProcessId(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 1;                       /* our single fake thread id */
}
#ifndef ISAAC_NATIVE
void imp_user32__BringWindowToTop(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 1;
}
void imp_user32__SetForegroundWindow(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 1;
}
void imp_user32__SetFocus(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 0;                       /* previous focus: none */
}
#endif
void imp_user32__SetCapture(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 0;
}
void imp_user32__ReleaseCapture(CpuState *restrict cpu) {
    cpu->EAX = 1;
}
#ifndef ISAAC_NATIVE
void imp_user32__WindowFromPoint(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 0;
}
void imp_user32__DefWindowProcW(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3);
    cpu->EAX = 0;
}
void imp_user32__GetWindowRect(CpuState *restrict cpu) {
    uint32_t h = isaac_arg(cpu, 0), r = isaac_arg(cpu, 1);
    int i = win_find_hwnd(h);
    if (i < 0) { cpu->EAX = 0; return; }
    if (isaac_is_guest_va(r)) {
        isaac_w32(r + 0,  g_win[i].x);
        isaac_w32(r + 4,  g_win[i].y);
        isaac_w32(r + 8,  g_win[i].x + g_win[i].w);
        isaac_w32(r + 12, g_win[i].y + g_win[i].h);
    }
    cpu->EAX = 1;
}
void imp_user32__GetClientRect(CpuState *restrict cpu) {
    uint32_t h = isaac_arg(cpu, 0), r = isaac_arg(cpu, 1);
    int i = win_find_hwnd(h);
    if (i < 0) { cpu->EAX = 0; return; }
    if (isaac_is_guest_va(r)) {
        isaac_w32(r + 0, 0);
        isaac_w32(r + 4, 0);
        isaac_w32(r + 8,  g_win[i].w);
        isaac_w32(r + 12, g_win[i].h);
    }
    cpu->EAX = 1;
}
void imp_user32__ClientToScreen(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 1;                       /* identity: window at 0,0 */
}
void imp_user32__ScreenToClient(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 1;
}
void imp_user32__GetWindowPlacement(CpuState *restrict cpu) {
    uint32_t p = isaac_arg(cpu, 1);
    if (isaac_is_guest_va(p)) {
        isaac_w32(p + 0, 44);           /* length */
        isaac_w32(p + 4, 0);            /* flags */
        isaac_w32(p + 8, 1);            /* showCmd SW_SHOWNORMAL */
        /* ptMinPosition, ptMaxPosition */
        isaac_w32(p + 12, 0); isaac_w32(p + 16, 0);
        isaac_w32(p + 20, 0); isaac_w32(p + 24, 0);
        isaac_w32(p + 28, 0); isaac_w32(p + 32, 0);
        isaac_w32(p + 36, DISPLAY_W); isaac_w32(p + 40, DISPLAY_H);
    }
    cpu->EAX = 1;
}
void imp_user32__SetWindowPlacement(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 1;
}
void imp_user32__MoveWindow(CpuState *restrict cpu) {
    uint32_t h = isaac_arg(cpu, 0);
    int i = win_find_hwnd(h);
    if (i >= 0) {
        g_win[i].x = isaac_arg(cpu, 1);
        g_win[i].y = isaac_arg(cpu, 2);
        g_win[i].w = isaac_arg(cpu, 3);
        g_win[i].h = isaac_arg(cpu, 4);
    }
    cpu->EAX = 1;
}
void imp_user32__SetWindowTextW(CpuState *restrict cpu) {
    char t[128];
    isaac_guest_cstr(isaac_arg(cpu, 1), t, sizeof t, "window title");
    isaac_log("[isaac][ui] SetWindowTextW: \"%s\"", t);
    cpu->EAX = 1;
}
void imp_user32__FlashWindow(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 1;
}
#endif
void imp_user32__GetTitleBarInfo(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 1;
}
#ifndef ISAAC_NATIVE
void imp_user32__SetWindowPos(CpuState *restrict cpu) {
    (void)cpu;
    cpu->EAX = 1;
}
void imp_user32__GetWindowLongA(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 0;
}
void imp_user32__SetWindowLongA(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1); (void)isaac_arg(cpu, 2);
    cpu->EAX = 0;
}
void imp_user32__GetWindowLongW(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 0;
}
void imp_user32__SetWindowLongW(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1); (void)isaac_arg(cpu, 2);
    cpu->EAX = 0;
}
void imp_user32__AdjustWindowRectEx(CpuState *restrict cpu) {
    uint32_t r = isaac_arg(cpu, 0), style = isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2);
    if (isaac_is_guest_va(r)) {
        int32_t l = (int32_t)isaac_r32(r + 0), t = (int32_t)isaac_r32(r + 4);
        int32_t rr = (int32_t)isaac_r32(r + 8), b = (int32_t)isaac_r32(r + 12);
        if (style & 0x00CF0000u) {      /* WS_CAPTION | WS_THICKFRAME ... */
            l -= 8; t -= 30; rr += 8; b += 8;
        }
        isaac_w32(r + 0, (uint32_t)l); isaac_w32(r + 4, (uint32_t)t);
        isaac_w32(r + 8, (uint32_t)rr); isaac_w32(r + 12, (uint32_t)b);
    }
    cpu->EAX = 1;
}

/* ------------------------------------------------------- drawing ------- */

void imp_user32__GetDC(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 1;                       /* opaque HDC token */
}
void imp_user32__ReleaseDC(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 1;
}
void imp_user32__GetSystemMetrics(CpuState *restrict cpu) {
    uint32_t i = isaac_arg(cpu, 0);
    switch (i) {
        case 0:  cpu->EAX = DISPLAY_W; break;   /* SM_CXSCREEN */
        case 1:  cpu->EAX = DISPLAY_H; break;   /* SM_CYSCREEN */
        case 11: cpu->EAX = DISPLAY_W; break;   /* SM_CXMONITOR */
        case 12: cpu->EAX = DISPLAY_H; break;   /* SM_CYMONITOR */
        case 13: cpu->EAX = 32; break;          /* SM_CXCURSOR */
        case 14: cpu->EAX = 32; break;          /* SM_CYCURSOR */
        case 34: cpu->EAX = DISPLAY_W; break;   /* SM_CXMINTRACK */
        case 35: cpu->EAX = DISPLAY_H; break;   /* SM_CYMINTRACK */
        case 49: cpu->EAX = 16; break;          /* SM_CXSMICON */
        case 50: cpu->EAX = 16; break;          /* SM_CYSMICON */
        case 76: cpu->EAX = 0; break;           /* SM_XVIRTUALSCREEN */
        case 77: cpu->EAX = 0; break;           /* SM_YVIRTUALSCREEN */
        case 78: cpu->EAX = DISPLAY_W; break;   /* SM_CXVIRTUALSCREEN */
        case 79: cpu->EAX = DISPLAY_H; break;   /* SM_CYVIRTUALSCREEN */
        case 80: cpu->EAX = 1; break;           /* SM_CMONITORS */
        default: cpu->EAX = 0; break;
    }
}
void imp_user32__GetMonitorInfoW(CpuState *restrict cpu) {
    uint32_t mi = isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 0);
    if (isaac_is_guest_va(mi)) {
        isaac_w32(mi + 0, 40);          /* cbSize */
        isaac_w32(mi + 4, 0);  isaac_w32(mi + 8, 0);
        isaac_w32(mi + 12, DISPLAY_W); isaac_w32(mi + 16, DISPLAY_H);
        isaac_w32(mi + 20, 0); isaac_w32(mi + 24, 0);
        isaac_w32(mi + 28, DISPLAY_W); isaac_w32(mi + 32, DISPLAY_H);
        isaac_w32(mi + 36, 1);          /* MONITORINFOF_PRIMARY */
    }
    cpu->EAX = 1;
}
void imp_user32__MonitorFromWindow(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 1;                       /* the single fake monitor */
}
void imp_user32__EnumDisplayMonitors(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3);
    cpu->EAX = 1;                       /* nothing enumerated */
}
#endif
/* Round 31: one display adapter with one monitor and one mode. GLFW's
 * _glfwPollMonitorsWin32 builds its monitor list from EnumDisplayDevicesW
 * (adapters, then the monitors of each) and reads the current mode with
 * EnumDisplaySettingsW(adapter, ENUM_CURRENT_SETTINGS); with nothing
 * enumerated glfwGetPrimaryMonitor() is NULL and the game's VSync setter
 * (0x00925ce0, reached when a written options.ini is read back) asserts
 * `monitor != NULL` -- the second load of a persisted profile aborted on it.
 * DISPLAY_DEVICEW is 840 bytes: cb, DeviceName[32], DeviceString[128],
 * StateFlags, DeviceID[128], DeviceKey[128] (wide strings). DEVMODEW is 220
 * bytes: dmDeviceName[32] at 0, dmSize at 68, dmFields at 72, dmBitsPerPel
 * at 168, dmPelsWidth 172, dmPelsHeight 176, dmDisplayFrequency 184. */
static void put_wstr(uint32_t va, const char *s, uint32_t max_chars) {
    uint32_t i = 0;
    for (; s[i] && i + 1 < max_chars; ++i) isaac_w16(va + 2u * i, (uint16_t)(uint8_t)s[i]);
    isaac_w16(va + 2u * i, 0);
}
static int wstr_is(uint32_t va, const char *s) {
    if (!isaac_is_guest_va(va)) return 0;
    for (uint32_t i = 0; ; ++i) {
        uint16_t c = isaac_r16(va + 2u * i);
        if (c != (uint16_t)(uint8_t)s[i]) return 0;
        if (!s[i]) return 1;
    }
}
#ifndef ISAAC_NATIVE
#define ISAAC_ADAPTER_NAME "\\\\.\\DISPLAY1"
#define ISAAC_MONITOR_NAME "\\\\.\\DISPLAY1\\Monitor0"
void imp_user32__EnumDisplayDevicesW(CpuState *restrict cpu) {
    uint32_t dev = isaac_arg(cpu, 0), idx = isaac_arg(cpu, 1), out = isaac_arg(cpu, 2);
    (void)isaac_arg(cpu, 3);
    if (idx != 0 || !isaac_is_guest_va(out) || !isaac_is_guest_va(out + 839u)) { cpu->EAX = 0; return; }
    int adapter = (dev == 0);
    if (!adapter && !wstr_is(dev, ISAAC_ADAPTER_NAME)) { cpu->EAX = 0; return; }
    for (uint32_t i = 4; i < 840u; i += 4) isaac_w32(out + i, 0);
    isaac_w32(out + 0, 840);
    put_wstr(out + 4, adapter ? ISAAC_ADAPTER_NAME : ISAAC_MONITOR_NAME, 32);
    put_wstr(out + 68, adapter ? "Isaac Display Adapter" : "Isaac Monitor", 128);
    /* adapter: ATTACHED_TO_DESKTOP | PRIMARY_DEVICE; monitor: ACTIVE | ATTACHED */
    isaac_w32(out + 324, adapter ? (0x1u | 0x4u) : (0x1u | 0x2u));
    put_wstr(out + 328, adapter ? "PCI\\VEN_1AF4&DEV_1050" : "MONITOR\\ISAAC01", 128);
    put_wstr(out + 584, "", 128);
    cpu->EAX = 1;
}
static void fill_devmode(uint32_t dm) {
    for (uint32_t i = 0; i < 220u; i += 4) isaac_w32(dm + i, 0);
    put_wstr(dm, ISAAC_ADAPTER_NAME, 32);
    isaac_w16(dm + 64, 0x0401);         /* dmSpecVersion */
    isaac_w16(dm + 66, 0x0401);         /* dmDriverVersion */
    isaac_w16(dm + 68, 220);            /* dmSize */
    isaac_w32(dm + 72, 0x40000u | 0x80000u | 0x100000u | 0x400000u | 0x20u); /* BITSPERPEL|PELSWIDTH|PELSHEIGHT|DISPLAYFREQUENCY|POSITION */
    isaac_w32(dm + 168, 32);            /* dmBitsPerPel */
    isaac_w32(dm + 172, DISPLAY_W);
    isaac_w32(dm + 176, DISPLAY_H);
    isaac_w32(dm + 184, 60);            /* dmDisplayFrequency */
}
void imp_user32__EnumDisplaySettingsW(CpuState *restrict cpu) {
    uint32_t dev = isaac_arg(cpu, 0), mode = isaac_arg(cpu, 1), dm = isaac_arg(cpu, 2);
    /* the one mode: index 0, ENUM_CURRENT_SETTINGS (-1) and ENUM_REGISTRY_SETTINGS (-2) */
    if (!(mode == 0 || mode == 0xFFFFFFFFu || mode == 0xFFFFFFFEu) || !isaac_is_guest_va(dm) || !isaac_is_guest_va(dm + 219u)
        || (dev && !wstr_is(dev, ISAAC_ADAPTER_NAME))) { cpu->EAX = 0; return; }
    fill_devmode(dm);
    cpu->EAX = 1;
}
void imp_user32__EnumDisplaySettingsExW(CpuState *restrict cpu) {
    uint32_t dev = isaac_arg(cpu, 0), mode = isaac_arg(cpu, 1), dm = isaac_arg(cpu, 2);
    (void)isaac_arg(cpu, 3);
    if (!(mode == 0 || mode == 0xFFFFFFFFu || mode == 0xFFFFFFFEu) || !isaac_is_guest_va(dm) || !isaac_is_guest_va(dm + 219u)
        || (dev && !wstr_is(dev, ISAAC_ADAPTER_NAME))) { cpu->EAX = 0; return; }
    fill_devmode(dm);
    cpu->EAX = 1;
}
void imp_user32__ChangeDisplaySettingsExW(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3); (void)isaac_arg(cpu, 4);
    cpu->EAX = 0;                       /* DISP_CHANGE_SUCCESSFUL */
}
#endif
void imp_user32__SetLayeredWindowAttributes(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3);
    cpu->EAX = 1;
}
void imp_user32__GetLayeredWindowAttributes(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3);
    cpu->EAX = 0;
}
#ifndef ISAAC_NATIVE
void imp_user32__SetCursorPos(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 1;
}
#endif
/* ---- input state (round 14a) -------------------------------------------- */
/* Screen coordinates == client coordinates here: ScreenToClient and
 * ClientToScreen are identity shims and the window sits at the origin. */
static int32_t g_cur_x, g_cur_y;
static uint8_t g_keydown[256];          /* physical: set as the events are queued (isaac_input_key) */
/* Round 32: Windows keeps two keyboard states. The physical one above is
 * what GetAsyncKeyState would read; the SYNCHRONOUS one changes only as key
 * messages are removed from the queue ("the key status ... changes as a
 * thread reads key messages from its message queue") -- GetKeyState reads
 * it, and it is the modifier state TranslateMessage translates under, so a
 * batch queued in one frame (Shift down, S down, S up, Shift up) translates
 * in message order rather than in whatever state the batch left. A generic
 * VK_SHIFT / VK_CONTROL / VK_MENU message sets its left/right vk too, from
 * the scancode / extended bit, as the kernel does. The toggle byte carries
 * CapsLock / NumLock / ScrollLock (GetKeyState bit 0), flipped when the
 * lock key's non-repeat key-down is removed. */
static uint8_t g_keysync[256], g_keytoggle[256];
static uint32_t g_mouse_mk;             /* MK_LBUTTON 1 | MK_RBUTTON 2 */
#ifndef ISAAC_NATIVE
void imp_user32__GetCursorPos(CpuState *restrict cpu) {
    uint32_t p = isaac_arg(cpu, 0);
    if (isaac_is_guest_va(p)) { isaac_w32(p, (uint32_t)g_cur_x); isaac_w32(p + 4, (uint32_t)g_cur_y); }
    cpu->EAX = 1;
}
void imp_user32__ClipCursor(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 1;
}
void imp_user32__SetCursor(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 0;                       /* previous cursor: none */
}
#endif
void imp_user32__GetKeyState(CpuState *restrict cpu) {
    uint32_t vk = isaac_arg(cpu, 0) & 0xFFu;
    /* SHORT: bit 15 = down (sign-extended as the real API does), bit 0 =
     * toggled; the synchronous state, i.e. the key messages removed so far */
    int down = g_keysync[vk] ||
        (vk == 0x10u && (g_keysync[0xA0] || g_keysync[0xA1])) ||   /* VK_SHIFT   */
        (vk == 0x11u && (g_keysync[0xA2] || g_keysync[0xA3])) ||   /* VK_CONTROL */
        (vk == 0x12u && (g_keysync[0xA4] || g_keysync[0xA5]));     /* VK_MENU    */
    cpu->EAX = (down ? 0xFFFF8000u : 0u) | (g_keytoggle[vk] & 1u);
}
#ifndef ISAAC_NATIVE
void imp_user32__SendInput(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1); (void)isaac_arg(cpu, 2);
    cpu->EAX = 0;                       /* nothing injected */
}
void imp_user32__MapVirtualKeyW(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 0;
}
void imp_user32__ToUnicode(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3);
    (void)isaac_arg(cpu, 4); (void)isaac_arg(cpu, 5);
    cpu->EAX = 0;
}
#endif

/* ------------------------------------------------------- input --------- */

void imp_user32__RegisterRawInputDevices(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1); (void)isaac_arg(cpu, 2);
    cpu->EAX = 1;
}
void imp_user32__GetRawInputData(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3); (void)isaac_arg(cpu, 4);
    cpu->EAX = 0;
}
void imp_user32__GetRawInputDeviceInfoA(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3);
    cpu->EAX = 0;
}

/* ------------------------------------------------------- messages ------ */

/* Frame cap. The game's main loop ends only when GLFW's window reports
 * shouldClose, so a boot that reaches the loop never returns. With
 * ISAAC_MAX_FRAMES=N the SwapBuffers shim counts presented frames (and
 * stamps every 60th with the elapsed wall time: the only per-frame timing
 * the log has) and, once N are presented, PeekMessageW hands GLFW's own
 * pump a single WM_QUIT; glfwPollEvents turns that into shouldClose and
 * main returns normally -- the same path a real Alt+F4 takes. */
static uint32_t g_frames_presented;
static int g_max_frames = -1;         /* -1 = env not read yet, 0 = unlimited */
static int g_quit_sent;
static int frame_cap(void) {
    if (g_max_frames < 0) {
        const char *e = getenv("ISAAC_MAX_FRAMES");
        g_max_frames = (e && *e) ? atoi(e) : 0;
    }
    return g_max_frames;
}
uint32_t isaac_frames_presented(void) { return g_frames_presented; }
#ifdef ISAAC_WEB
/* Round 37: the per-frame yield is not a timer. emscripten_sleep(0) is
 * setTimeout(0), which Chrome clamps to 4 ms once timers nest five deep --
 * and every frame resumes inside the previous timer's task, so the clamp
 * was permanent: the profile at a 4x CPU throttle showed 11% of the frame
 * idle. A MessageChannel message is a plain task with no clamp, queued
 * behind whatever else is waiting (input, fetch completions, IndexedDB,
 * the DevTools protocol), so the page stays responsive between frames.
 * Not scheduler.yield(): its continuation outranks those tasks, and when
 * the game is CPU-bound (a 4x throttle) nothing else ever ran -- the perf
 * driver's evaluate calls hung for minutes.
 *
 * Pacing: the engine has no frame limiter of its own here (unclamped, the
 * 4x-throttled page ran 122 fps), and frames the compositor never shows are
 * wasted work. So a frame that took less than a display period (< 15 ms of
 * work) waits for requestAnimationFrame -- one game frame per refresh, and
 * a hidden tab pauses -- while a slower frame takes the message, so a 20 ms
 * frame gives 50 fps rather than the 30 that vsync quantisation would.
 * A hidden document gets no requestAnimationFrame at all, so a frame there
 * waits on a 250 ms timer instead (the browser stretches it to about a
 * second): the game ticks along slowly like the desktop game does
 * unfocused, the engine's wall-clock delta stays small, and a tab brought
 * back after an hour does not replay the hour. */
/* Round 52: the save-select screen's EDIT FILE menu. The engine's
 * Menu_Save::Update (0x009d9c60) is about to show its "ARE YOU SURE?" prompt
 * for the file the cursor is on (state 1 -> 2 at 0x9d9d59); the page's menu
 * opens instead -- export, import, delete, the fps viewer -- and the engine's
 * own prompt runs only when that menu chose Delete: the page then sets
 * window.isaacEditFileDelete to the slot and presses confirm again, and the
 * gate lets the transition through. Without a page (node, a page without
 * the menu) the engine's flow is untouched. */
EM_JS(int, isaac_editfile_js, (int slot), {
    if (typeof window === "undefined" || typeof window.isaacEditFile !== "function") return 1;
    if (window.isaacEditFileDelete === slot) { window.isaacEditFileDelete = -1; return 1; }
    try { window.isaacEditFile(slot); } catch (e) { return 1; }
    return 0;
});
int isaac_editfile_gate(uint32_t menu_va) {
    int slot;
    if (!isaac_is_guest_va(menu_va) || !isaac_is_guest_va(menu_va + 7u)) return 1;
    slot = (int)*(const uint32_t *)isaac_g(menu_va + 4u);      /* this[1]: the file the cursor is on, 0..2 */
    if (slot < 0 || slot > 2) return 1;
    return isaac_editfile_js(slot);
}

/* returns 1 when the frame waited (for the browser's frame, or the hidden
 * page's timer), 0 when it only yielded (round 93's render gate paces those);
 * work: the pass's time since the last present resumed (isaac_yield_work_ms) */
EM_ASYNC_JS(int, isaac_yield_js, (double work), {
    var waited = 1;
    if (typeof document !== "undefined" && document.hidden) {
        await new Promise(function (resolve) { setTimeout(resolve, 250); });
    } else if (work < 15 && typeof requestAnimationFrame === "function") {
        /* round 49: a page can read as visible and still get no animation
         * frames (an occluded embedded view; a tab throttled without
         * document.hidden flipping) -- the frame then ticks on a 250 ms
         * timer, like the hidden path, instead of never resuming */
        var M = Module;
        var rafTs = 0;
        var timedOut = false;
        await new Promise(function (resolve) {
            var done = false;
            var timer = setTimeout(function () {
                if (done) return; done = true; timedOut = true;
                Module.isaacYieldNoRaf = (Module.isaacYieldNoRaf | 0) + 1;
                if (typeof window !== "undefined") window.isaacYieldNoRaf = Module.isaacYieldNoRaf;
                resolve();
            }, 250);
            requestAnimationFrame(function (ts) { rafTs = ts; });
            requestAnimationFrame(function () { if (done) return; done = true; clearTimeout(timer); resolve(); });
        });
        /* Release 33: display-aware VSync-locked 60 Hz pacing on >66 Hz
         * monitors (120/144/165/240 Hz) using rAF DOMHighResTimeStamps. On
         * 60 Hz (period >= 14 ms) this adds zero waits; on 120/240 Hz it
         * locks to exact 2x/4x VSync, and on 144 Hz to optimal Bresenham
         * 2-3-2-3-2 VSync cadence with zero setTimeout/spin-wait judder. */
        if (!timedOut && rafTs > 0) {
            if (M.isaacRafLast > 0) {
                var rdt = rafTs - M.isaacRafLast;
                if (rdt >= 1.5 && rdt <= 25.0) {
                    M.isaacRafPeriod = M.isaacRafPeriod > 0
                        ? (M.isaacRafPeriod * 0.8 + rdt * 0.2)
                        : rdt;
                    if (rdt < 14.0) M.isaacHighHz = (M.isaacHighHz | 0) + 1;
                    else if (rdt >= 14.5) M.isaacHighHz = 0;
                }
            }
            M.isaacRafLast = rafTs;
            var period = M.isaacRafPeriod || 0;
            if ((M.isaacHighHz | 0) >= 4 && period > 0 && period < 14.0) {
                var STEP = 1000.0 / 60.0;
                if (!(M.isaacNextPresentTs > 0) || rafTs - M.isaacNextPresentTs > 60.0 || M.isaacNextPresentTs - rafTs > 60.0) {
                    M.isaacNextPresentTs = rafTs + STEP;
                } else {
                    var guard = 0;
                    while (rafTs + period * 0.5 < M.isaacNextPresentTs && guard++ < 8) {
                        var prevTs = rafTs;
                        await new Promise(function (resolve) {
                            var done2 = false;
                            var t2 = setTimeout(function () { if (done2) return; done2 = true; resolve(); }, 100);
                            requestAnimationFrame(function (ts2) {
                                if (done2) return; done2 = true; clearTimeout(t2);
                                rafTs = ts2;
                                var stepDt = ts2 - prevTs;
                                if (stepDt >= 1.5 && stepDt <= 25.0) {
                                    M.isaacRafPeriod = M.isaacRafPeriod * 0.75 + stepDt * 0.25;
                                    period = M.isaacRafPeriod;
                                    if (stepDt >= 14.5) M.isaacHighHz = 0;
                                }
                                resolve();
                            });
                        });
                        if (rafTs <= prevTs) break;
                    }
                    M.isaacRafLast = rafTs;
                    M.isaacNextPresentTs += STEP;
                    if (rafTs - M.isaacNextPresentTs > STEP) M.isaacNextPresentTs = rafTs + STEP;
                }
            } else {
                M.isaacNextPresentTs = 0;
            }
        }
    } else {
        waited = 0;
        if (!Module.isaacYieldChannel) {
            Module.isaacYieldChannel = new MessageChannel();
            Module.isaacYieldChannel.port1.onmessage = function () {
                var r = Module.isaacYieldResolve; Module.isaacYieldResolve = null; if (r) r();
            };
        }
        await new Promise(function (resolve) {
            Module.isaacYieldResolve = resolve;
            Module.isaacYieldChannel.port2.postMessage(0);
        });
    }
    return waited;
});
/* ISAAC_YIELD=1: the web build yields to the event loop per frame and paces
 * itself on the wall clock -- interactive mode (round 25). */
int isaac_web_yield_enabled(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("ISAAC_YIELD");
        v = (e && *e && *e != '0') ? 1 : 0;
        if (v) {
            extern void isaac_time_set_mode(int mode);
            isaac_time_set_mode(1);
            isaac_log("[isaac][web] interactive: yielding to the event loop every frame, wall-clock time");
        }
    }
    return v;
}
/* Round 107: the render gate's waits (a skipped frame's wait, a drawn
 * in-between frame's pace) wake at their deadline. They were plain timers
 * (emscripten_sleep), and a browser timer fires late: measured at CPU x4 in
 * the heavy room, each wait asked 5.4 ms and slept 10.9 -- about 8% of the
 * wall clock lost, the carry stuck at its 8 ms cap. Here the timer is set
 * that much before the deadline and the rest is spent in MessageChannel hops
 * (plain tasks: input, fetches and frames still run between them) until the
 * deadline has passed for modes that use hops.
 *   mode 1: the timer to 10 ms before a deadline more than
 *           12 ms away, hops for the rest (the profiling prototype);
 *   mode 2: the timer to the deadline less the timers' running mean lateness
 *           (learnt from each timer that fired), hops only for what is left
 *           when it fires early -- a late timer costs no hops at all;
 *   mode 3: as 2, less also twice the lateness's running mean deviation, so
 *           most timers fire early and the hops make the rest exact.
 *   mode 4 (default): at most 3 ms of lead and eight tasks on desktop.
 * Low RAM uses one rounded timer with up to 4 ms of mean compensation.
 * Short and hidden waits use plain timers. Modes 0..3 retain
 * their original timing for comparisons. Returns the hops taken. */
EM_ASYNC_JS(int, isaac_wait_js, (double ms, int mode, int low_ram), {
    var M = Module, t0 = performance.now(), end = t0 + ms, hops = 0;
    function ensureChannel() {
        if (M.isaacWaitChannel) return;
        M.isaacWaitChannel = new MessageChannel();
        M.isaacWaitChannel.port1.onmessage = function () {
            var r = M.isaacWaitResolve; M.isaacWaitResolve = null; if (r) r();
        };
    }
    if (mode === 4) {
        var hidden = function () { return typeof document !== "undefined" && document.hidden; };
        var reset = function () { M.isaacWaitLate = M.isaacWaitDev = 0; };
        var background = hidden();
        if (!(M.isaacWaitLate >= 0) || t0 - M.isaacWaitLast > 50 || background) reset();
        var noHops = low_ram >= 1 || ms <= 4 || background;
        var adaptive = !background && ms > 4;
        var lowTimer = adaptive && low_ram >= 1;
        var lead4 = !adaptive ? 0 : lowTimer ? Math.min(4, M.isaacWaitLate)
                                             : Math.min(3, M.isaacWaitLate + M.isaacWaitDev);
        var delay = lowTimer ? Math.max(0, Math.round(ms - lead4)) : Math.ceil(ms - lead4);
        await new Promise(function (resolve) { setTimeout(resolve, delay); });
        var now = performance.now(), late4 = now - t0 - delay;
        if (hidden() || late4 > 50) {
            reset();
            noHops = true;
            lowTimer = false;
        } else if (adaptive) {
            late4 = Math.max(0, late4);
            M.isaacWaitDev += (Math.abs(late4 - M.isaacWaitLate) - M.isaacWaitDev) / 8;
            M.isaacWaitLate += (late4 - M.isaacWaitLate) / 8;
        }
        if (now < end && !noHops && end - now <= 3) {
            ensureChannel();
            await new Promise(function (resolve) {
                var step = function () {
                    now = performance.now();
                    if (hidden()) { reset(); resolve(); return; }
                    if (now >= end || hops >= 8) { resolve(); return; }
                    ++hops;
                    M.isaacWaitResolve = step;
                    M.isaacWaitChannel.port2.postMessage(0);
                };
                step();
            });
        }
        // Re-arming a slightly early low-RAM timer would pay the same
        // overshoot twice. Keep the backstop for a stalled or early clock
        // outside the lead plus half a millisecond of rounding.
        if (now < end && !(lowTimer && now > t0 && end - now <= 4.5)) {
            await new Promise(function (resolve) { setTimeout(resolve, Math.ceil(end - now)); });
            now = performance.now();
        }
        if (hidden() || now - end > 50) reset();
        M.isaacWaitLast = now;
        return hops;
    }
    if (mode === 0 || (typeof document !== "undefined" && document.hidden)) {
        await new Promise(function (resolve) { setTimeout(resolve, ms); });
        return 0;
    }
    ensureChannel();
    if (!(M.isaacWaitLate >= 0)) { M.isaacWaitLate = 0; M.isaacWaitDev = 0; }
    await new Promise(function (resolve) {
        var hop = function () {
            if (end - performance.now() <= 0.25) { resolve(); return; }
            ++hops;
            M.isaacWaitResolve = hop;
            M.isaacWaitChannel.port2.postMessage(0);
        };
        var lead = mode === 1 ? (ms > 12 ? 10 : ms) : M.isaacWaitLate + (mode === 3 ? 2 * M.isaacWaitDev : 0);
        var at = ms - lead;
        if (at >= 1) {
            var target = t0 + at;
            setTimeout(function () {
                var late = performance.now() - target;
                if (mode >= 2) {
                    if (late < 0) late = 0;
                    M.isaacWaitDev = M.isaacWaitDev * 0.875 + Math.abs(late - M.isaacWaitLate) * 0.125;
                    M.isaacWaitLate = M.isaacWaitLate * 0.875 + late * 0.125;
                }
                hop();
            }, at);
        } else {
            /* the whole wait is shorter than the timers' lateness: hop it, and let
             * the estimate decay so a device that got faster is measured again */
            if (mode >= 2) { M.isaacWaitLate *= 0.9; M.isaacWaitDev *= 0.9; }
            hop();
        }
    });
    return hops;
});
#endif
#ifndef ISAAC_WEB
/* No page to hand the menu to (the node profile, the selftest): the engine's
 * own DELETE FILE prompt, as in the binary. The lifted block patch at
 * 0x009d9d59 calls this in every profile. */
int isaac_editfile_gate(uint32_t menu_va) { (void)menu_va; return 1; }
#endif
/* ---- round 93: the in-between frame a slow device does not draw ----------
 * The engine ticks on every other pass of main's loop: Manager::Update
 * (0x00954cd0) returns at once when its frame count [+0x4abbc] is odd, and the
 * render that follows (0x009555c0, called at 0x009312f1) then draws the scene
 * again between two ticks. Each pass waits for the browser's frame, so the
 * game holds its speed only while a pass fits in 16.7 ms: a device slower than
 * that runs the whole game slower (stage 8 at CPU x6: 29 passes and 14.6 ticks
 * a second, half speed). The lift patch at 0x009312f1 asks this gate first,
 * and the in-between render is skipped when drawing it would make the next
 * tick late: when this render (its measured cost, from the gate to the
 * present -- the wait for the browser's frame is not cost) and the next
 * pass's update would end a tick (1/30 s) or more after the last tick's
 * update ended. A skipped frame then waits out what is left before the
 * next tick is due -- less than the render would have cost -- so the game
 * never ticks faster than 30 a second either; and so does a drawn in-between
 * frame whose present did not wait for the browser's frame (a pass of 15 ms
 * or more yields at once, isaac_yield_js): two such passes in 30 ms ran the
 * game 10% fast. The due instant runs on a schedule: a tick that came late (a
 * browser timer fires late; measured +5 ms a sleep under CPU throttling)
 * makes the next wait that much shorter, at most 8 ms, so the waits' errors
 * do not add up into a slower game. An early tick is not made up -- a display
 * a little faster than 60 Hz must not grow into waits on every frame. Only a
 * wait reads the schedule; whether to draw is decided from the last tick
 * alone, so a device that keeps up never skips however its ticks drift. One
 * skip at most after each tick and none before the first: a paused game or a
 * menu never ticks and always draws, and a device that keeps up never skips,
 * so nothing changes where the game already runs at full speed (CPU x1 and
 * x2: 0 skips, every tick 33.33 ms). Stage 8 at CPU x6: 21.1 -> 27.7 ticks a
 * second; x8: 13.8 -> 17.7. The decision is pure (the selftest drives it);
 * the web build feeds it the clock, the Game's frame counter [Game+0x264f8]
 * and the resume of the last present. ISAAC_RENDER_GATE=0 turns it off; =2
 * logs the tick intervals, waits and presents every 150 ticks; =3 logs the
 * same with nothing skipped or paced, a measure of the plain loop. */
static double g_rg_tick_at, g_rg_update, g_rg_resume, g_rg_render, g_rg_draw_at, g_rg_wait, g_rg_due, g_rg_carry;
static double g_rg_pace_at;
static uint32_t g_rg_ticks, g_rg_skipped, g_rg_drawn;
static uint32_t g_rg_kept;      /* round 111: in-between frames drawn because a press was in them */
static int g_rg_after_tick, g_rg_seen, g_rg_cls, g_rg_pace_pending;
static int g_rg_next_heavy, g_rg_uncomposited;
static int g_rg_low_ram_override = -1; /* R39 (#40): selftest override (-1 = read ISAAC_LOW_RAM) */
/* tick intervals by what the pass between them did: 0 no decision, 1 drew, 2 skipped */
static double g_rg_iv_sum[3], g_rg_iv_max[3];
static uint32_t g_rg_iv_n[3];
void isaac_render_gate_set_low_ram(int level) { g_rg_low_ram_override = level; }
static int rg_low_ram_level(void) {
    if (g_rg_low_ram_override >= 0) return g_rg_low_ram_override;
    static int cached = -1;
    if (cached < 0) {
        const char *e = getenv("ISAAC_LOW_RAM");
        unsigned long v = (e && *e) ? strtoul(e, NULL, 10) : 0ul;
        cached = v >= 2ul ? 2 : (v >= 1ul ? 1 : 0);
    }
    return cached;
}
void isaac_render_gate_reset(void) {
    g_rg_tick_at = g_rg_update = g_rg_resume = g_rg_render = g_rg_draw_at = g_rg_wait = 0.0;
    g_rg_due = g_rg_carry = g_rg_pace_at = 0.0;
    g_rg_ticks = g_rg_skipped = g_rg_drawn = g_rg_kept = 0u;
    g_rg_after_tick = g_rg_seen = g_rg_cls = g_rg_pace_pending = 0;
    g_rg_next_heavy = g_rg_uncomposited = 0;
    g_rg_low_ram_override = -1;
    for (int i = 0; i < 3; ++i) { g_rg_iv_sum[i] = g_rg_iv_max[i] = 0.0; g_rg_iv_n[i] = 0u; }
}
/* Release 33: 1 only right after a DRAWN odd frame — meaning the upcoming pass
 * after 0x009312ff Lua GC is a heavy EVEN game-tick frame (and the game is
 * keeping 60 FPS rather than skipping odd frames or sitting paused/in menus).
 * Lets host_lua.c shift incremental GC steps onto light odd frames. */
int isaac_render_gate_next_is_heavy(void) {
    return g_rg_next_heavy;
}
/* when the loop resumed after a present (or a skipped one): the next update's start */
void isaac_render_gate_resumed(double now_ms) { g_rg_resume = now_ms; }
/* Round 97: the main thread slept (kernel32 Sleep): waiting, not update work.
 * On a display faster than 66 Hz the game turns its own frame limiter back on
 * (main, 0x0093134d: the pass is padded to 1/60 s with Sleep after the present),
 * and that sleep fell inside the update the gate measures from the resume: on a
 * 164 Hz screen the update read 17 ms against a real 5, the gate skipped nearly
 * every in-between frame, and the game showed 30 fps. The resume moves past it.
 * The present's yield reads its pass's work the same way (isaac_yield_work_ms):
 * counting the sleep, a limited pass never waited for the browser's frame, and
 * the gate's pace then slept past the limiter's deadline (58 fps, not 60). */
static double g_slept_since_yield;
void isaac_render_gate_slept(double ms) {
    if (ms <= 0.0) return;
    g_slept_since_yield += ms;
    if (g_rg_resume > 0.0) g_rg_resume += ms;
}
/* the main thread's sleeps since the last present's yield, taken once */
double isaac_yield_take_slept(void) { double s = g_slept_since_yield; g_slept_since_yield = 0.0; return s; }
/* a pass's work before its present: the time since the last present resumed,
 * less the main thread's sleeps; none resumed yet reads as a long pass */
double isaac_yield_work_ms(double now_ms, double resumed_ms, double slept_ms) {
    return resumed_ms > 0.0 ? now_ms - resumed_ms - slept_ms : 1e9;
}
/* a present begins: the render drawn since the gate said draw cost this much */
void isaac_render_gate_presenting(double now_ms) {
    if (g_rg_draw_at > 0.0) {
        double r = now_ms - g_rg_draw_at;
        if (r >= 0.0 && r < 250.0) g_rg_render = g_rg_render > 0.0 ? g_rg_render * 0.75 + r * 0.25 : r;
    }
    g_rg_draw_at = 0.0;
}
double isaac_render_gate_render_ms(void) { return g_rg_render; }
/* after a skip: how long to wait so the next tick is not early */
double isaac_render_gate_wait_ms(void) { return g_rg_wait; }
uint32_t isaac_render_gate_skipped(void) { return g_rg_skipped; }
uint32_t isaac_render_gate_drawn(void) { return g_rg_drawn; }
double isaac_render_gate_update_ms(void) { return g_rg_update; }
double isaac_render_gate_carry_ms(void) { return g_rg_carry; }
/* a present has ended: after a drawn in-between frame, how long until the next
 * tick's update may begin (asked once; the caller waits only when the present
 * did not wait for the browser's frame) */
double isaac_render_gate_pace_ms(double now_ms) {
    if (!g_rg_pace_pending) return 0.0;
    g_rg_pace_pending = 0;
    return g_rg_pace_at > now_ms ? g_rg_pace_at - now_ms : 0.0;
}
/* the mean and longest tick interval of a class since the last call, then forgotten */
uint32_t isaac_render_gate_intervals(int cls, double *mean_ms, double *max_ms) {
    uint32_t n = g_rg_iv_n[cls];
    *mean_ms = n ? g_rg_iv_sum[cls] / n : 0.0;
    *max_ms = g_rg_iv_max[cls];
    g_rg_iv_n[cls] = 0u; g_rg_iv_sum[cls] = g_rg_iv_max[cls] = 0.0;
    return n;
}
/* ---- round 111: an in-between pass that holds a new press is drawn ------
 * A mod reads its keys in MC_POST_RENDER (Input.IsButtonTriggered,
 * IsActionTriggered: Dead Sea Scrolls menus, Fiend Folio's changelog). The
 * devices advance on every pass of main's loop, the in-between one included:
 * Manager::Update (0x00954cd0) runs its body on an odd frame count when
 * [Manager+0x2a3c0] is set (0x00954d0f; the game logic itself only on even
 * counts, 0x009551cf), and that body polls the pads (0x00a6de60, 0x00954f73)
 * and updates every device (0x00a1fc00, 0x00954f7d). A press that reaches the
 * game in the in-between pass is "triggered" (current set, previous clear) in
 * that pass only: the next pass's update makes previous := current. A skipped
 * render took that one chance from the mods (6 of 24 presses seen with the
 * gate, 24 of 24 without). So the gate draws an in-between pass that holds a
 * newly triggered key or button, exactly as with the gate off: no device
 * state is touched, so no consumer, engine or mod, sees a trigger twice, and
 * every consumer sees what it sees without the gate. What it costs is one
 * render per press on a device that is behind.
 *
 * "Holds a new trigger" is read off the devices after the pass's update (the
 * gate is asked at 0x009312f1, after Manager::Update and before the render;
 * nothing between the two updates a device). The devices are the input
 * manager's (0x00c57b18) vector at [+8, +0xc) of 8-byte entries, object
 * first (0x00a20fb0, its slot +0x74: `sar eax, 3`, `mov ecx, [ecx+edx*8]`).
 * The local device classes are two (RTTI: InputDeviceKeyboard,
 * InputDeviceGamepad; the third, NetInputDevice, answers its slots 9/10 with
 * 0x0042cb80):
 *  - keyboard (vtable 0x00ba1678): IsButtonTriggered (slot 10, 0x00a6c540) is
 *    key < 0x15d, current [0x00c78c10+key] != 0 and previous [0x00c78950+key]
 *    == 0 (and the device's flag [+8] & 2); its update (slot 30, 0x00a6c650)
 *    copies current to previous and the pending keys (0x00c78ab0) to current.
 *  - gamepad (vtable 0x00b82c80): IsButtonTriggered (slot 10, 0x00a1e640)
 *    answers true for a button only when its bit is set in the 64-bit set
 *    [+0x20,+0x24] and clear in [+0x28,+0x2c] (a raw button, slot 35
 *    0x00a22d20), or set in [+0x30,+0x34] and clear in [+0x38,+0x3c] (an
 *    axis direction, slot 36 0x00a22d80), after IsButtonPressed (slot 9).
 *    Its third way, the ids 0xcdcd/0xcdce (slot 37 0x00a1f930, a record
 *    list read through slot 25), is not covered.
 * Both are supersets of the trigger (the flag and IsButtonPressed tests are
 * left out): a pass drawn for nothing costs a render, never a press. */
int isaac_input_keyboard_edge(const uint8_t *cur, const uint8_t *prev, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i)
        if (cur[i] && !prev[i]) return 1;
    return 0;
}
/* w = the gamepad device's words at +0x20, +0x24, +0x28, +0x2c, +0x30, +0x34, +0x38, +0x3c */
int isaac_input_pad_edge(const uint32_t w[8]) {
    return ((w[0] & ~w[2]) | (w[1] & ~w[3]) | (w[4] & ~w[6]) | (w[5] & ~w[7])) != 0u;
}
#define ISAAC_INPUT_MANAGER_VA   0x00c57b18u
#define ISAAC_KBD_VTABLE_VA      0x00ba1678u
#define ISAAC_PAD_VTABLE_VA      0x00b82c80u
#define ISAAC_KBD_CURRENT_VA     0x00c78c10u
#define ISAAC_KBD_PREVIOUS_VA    0x00c78950u
#define ISAAC_KBD_KEYS           0x15du
/* any local device holding a trigger now: 1 keyboard, 2 gamepad, 0 none */
int isaac_input_edge_now(void) {
    uint32_t b = isaac_r32(ISAAC_INPUT_MANAGER_VA + 8u), e = isaac_r32(ISAAC_INPUT_MANAGER_VA + 0xcu);
    if (!b || e <= b || ((e - b) & 7u) || e - b > 32u * 8u || !isaac_is_guest_va(b) || !isaac_is_guest_va(e - 1u)) return 0;
    int kbd = 0;
    for (uint32_t p = b; p < e; p += 8u) {
        uint32_t obj = isaac_r32(p);
        if (!obj || !isaac_is_guest_va(obj) || !isaac_is_guest_va(obj + 0x3fu)) continue;
        uint32_t vt = isaac_r32(obj);
        if (vt == ISAAC_KBD_VTABLE_VA) kbd = 1;
        else if (vt == ISAAC_PAD_VTABLE_VA) {
            uint32_t w[8];
            for (int i = 0; i < 8; ++i) w[i] = isaac_r32(obj + 0x20u + 4u * (uint32_t)i);
            if (isaac_input_pad_edge(w)) return 2;
        }
    }
    if (kbd && isaac_input_keyboard_edge((const uint8_t *)isaac_g(ISAAC_KBD_CURRENT_VA),
                                         (const uint8_t *)isaac_g(ISAAC_KBD_PREVIOUS_VA), ISAAC_KBD_KEYS))
        return 1;
    return 0;
}
uint32_t isaac_render_gate_kept(void) { return g_rg_kept; }
int isaac_render_gate_decide_input(double now_ms, int have_game, uint32_t game_ticks, int input_edge);
int isaac_render_gate_decide(double now_ms, int have_game, uint32_t game_ticks) {
    return isaac_render_gate_decide_input(now_ms, have_game, game_ticks, 0);
}
/* the decision, told whether this pass holds a new press (isaac_input_edge_now) */
int isaac_render_gate_decide_input(double now_ms, int have_game, uint32_t game_ticks, int input_edge) {
    g_rg_next_heavy = 0;
    if (!have_game) { g_rg_after_tick = g_rg_seen = g_rg_pace_pending = 0; g_rg_due = g_rg_carry = 0.0; return 0; }
    if (!g_rg_seen || game_ticks != g_rg_ticks) {
        int first = !g_rg_seen;
        g_rg_seen = 1;
        g_rg_ticks = game_ticks;
        g_rg_draw_at = now_ms;
        if (first) { g_rg_due = g_rg_carry = 0.0; g_rg_cls = 0; return 0; }   /* a counter seen first is not a tick */
        if (g_rg_resume > 0.0) {                 /* this tick's update, from the last resume */
            double u = now_ms - g_rg_resume;
            if (u >= 0.0 && u < 250.0) g_rg_update = g_rg_update > 0.0 ? g_rg_update * 0.75 + u * 0.25 : u;
        }
        if (g_rg_tick_at > 0.0) {
            double iv = now_ms - g_rg_tick_at;
            if (iv >= 0.0 && iv < 250.0) {
                g_rg_iv_sum[g_rg_cls] += iv; ++g_rg_iv_n[g_rg_cls];
                if (iv > g_rg_iv_max[g_rg_cls]) g_rg_iv_max[g_rg_cls] = iv;
            }
        }
        g_rg_cls = 0;
        g_rg_pace_pending = 0;
        /* how late this tick came against its due instant, made up on the next */
        g_rg_carry = g_rg_due > 0.0 ? now_ms - g_rg_due : 0.0;
        if (g_rg_carry > 8.0) g_rg_carry = 8.0;
        if (g_rg_carry < 0.0) g_rg_carry = 0.0;
        g_rg_due = now_ms + 1000.0 / 30.0 - g_rg_carry;
        g_rg_tick_at = now_ms;
        g_rg_after_tick = 1;
        return 0;
    }
    if (!g_rg_after_tick) { g_rg_draw_at = now_ms; return 0; }    /* not the pass right after a tick */
    g_rg_after_tick = 0;
    g_rg_pace_at = g_rg_due - g_rg_update;        /* the next tick's update begins no earlier */
    /* Release 39 (#40): on <= 2 GB devices (ISAAC_LOW_RAM >= 2), or on <= 4 GB
     * mobile (ISAAC_LOW_RAM >= 1) whenever rolling tick+render exceeds 14.0 ms,
     * lock smoothly to 1 render per 30 Hz game tick (skip interpolated odd
     * frames unless an input edge needs MC_POST_RENDER) to halve GPU/CPU load
     * with even 33.3 ms pacing. Desktop (0) and fast LOW_RAM=1 phones stay 60 FPS. */
    int low_ram = rg_low_ram_level();
    int mobile_30hz = (low_ram >= 2) || (low_ram >= 1 && (g_rg_update + g_rg_render) > 14.0);
    if (!mobile_30hz && now_ms - g_rg_tick_at + g_rg_render + g_rg_update < 1000.0 / 30.0) {
        g_rg_draw_at = now_ms; ++g_rg_drawn; g_rg_cls = 1; g_rg_pace_pending = 1; g_rg_next_heavy = 1; return 0;
    }
    if (input_edge) {                             /* round 111: a press is in this pass: drawn, and paced like any drawn one */
        g_rg_draw_at = now_ms; ++g_rg_drawn; ++g_rg_kept; g_rg_cls = 1; g_rg_pace_pending = 1; g_rg_next_heavy = 1; return 0;
    }
    g_rg_wait = g_rg_pace_at - now_ms;
    if (g_rg_wait < 0.0) g_rg_wait = 0.0;
    ++g_rg_skipped; g_rg_cls = 2;
    return 1;
}
#ifdef ISAAC_WEB
int isaac_web_frame_limiter_skip(void) {
    static int mode = -1;
    if (mode < 0) {
        const char *e = getenv("ISAAC_WIN_LIMITER");
        mode = (e && *e == '1') ? 0 : 1;
    }
    return (mode && isaac_web_yield_enabled()) ? 1 : 0;
}
static double g_rg_asked, g_rg_slept, g_rg_pace_asked, g_rg_pace_slept;
static uint32_t g_rg_sleeps, g_rg_paces, g_rg_presents_waited, g_rg_presents_yielded, g_rg_hops;
/* round 107: how the gate's waits sleep (isaac_wait_js; 0 = the plain timer) */
static int gate_wait_mode(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("ISAAC_SKIPWAIT");
        v = (e && *e >= '0' && *e <= '4') ? *e - '0' : 4;
        if (e && *e) isaac_log("[isaac][frame] ISAAC_SKIPWAIT=%d: the render gate's waits are %s", v,
                               v ? "timers that end in hops at the deadline (isaac_wait_js)" : "plain timers");
    }
    return v;
}
static void gate_wait(double ms) {
    int m = gate_wait_mode();
    if (!m) emscripten_sleep((unsigned)(ms + 0.5));
    else g_rg_hops += (uint32_t)isaac_wait_js(ms, m, m == 4 ? rg_low_ram_level() : 0);
}
int isaac_render_gate(void) {
    static int mode = -1;
    if (mode < 0) {
        const char *e = getenv("ISAAC_RENDER_GATE");
        mode = (e && *e >= '0' && *e <= '3') ? *e - '0' : 1;
        if (!mode) isaac_log("[isaac][frame] ISAAC_RENDER_GATE=0: every in-between frame is drawn");
    }
    if (!mode || !isaac_web_yield_enabled()) return 0;
    uint32_t game = isaac_r32(0x00c71678u);
    int have = game && isaac_is_guest_va(game + 0x264fbu);
    /* round 111: ISAAC_GATE_INPUT=0 skips an in-between frame even when a
     * press is in it (the round 93..110 rule, for measuring) */
    static int input_rule = -1;
    if (input_rule < 0) {
        const char *e = getenv("ISAAC_GATE_INPUT");
        input_rule = (e && *e == '0') ? 0 : 1;
        if (!input_rule) isaac_log("[isaac][frame] ISAAC_GATE_INPUT=0: an in-between frame holding a press may be skipped");
    }
    uint32_t before = g_rg_ticks, kept = g_rg_kept;
    int edge = (have && input_rule) ? isaac_input_edge_now() : 0;
    double now_rg = emscripten_get_now();
    int skip = isaac_render_gate_decide_input(now_rg, have, have ? isaac_r32(game + 0x264f8u) : 0u, edge);
    /* Release 33: if the previous even frame yielded via MessageChannel without
     * waiting for rAF (un-composited WebGL drawingBuffer), skip the immediately
     * following odd render (unless a new input edge needs MC_POST_RENDER) so we
     * never overwrite an un-displayed frame and instead let Chrome composite it. */
    if (!skip && mode != 3 && g_rg_uncomposited && !edge && g_rg_cls == 1) {
        skip = 1;
        g_rg_pace_pending = 0;
        g_rg_wait = g_rg_pace_at - now_rg;
        if (g_rg_wait < 0.0) g_rg_wait = 0.0;
        ++g_rg_skipped;
        if (g_rg_drawn) --g_rg_drawn;
        g_rg_cls = 2;
        g_rg_next_heavy = 0;
        g_rg_uncomposited = 0;
    }
    if (mode == 3) { skip = 0; g_rg_pace_pending = 0; }   /* measure only: every frame drawn, nothing paced */
    if (skip && (g_rg_skipped == 1u || g_rg_skipped % 1800u == 0u))
        isaac_log("[isaac][frame] render gate: %u in-between frame(s) skipped, %u drawn (%u of them for a press; update %.1f ms, render %.1f ms)",
                  g_rg_skipped, g_rg_drawn, g_rg_kept, g_rg_update, g_rg_render);
    if (g_rg_kept != kept && (g_rg_kept <= 5u || g_rg_kept % 50u == 0u))
        isaac_log("[isaac][frame] render gate: in-between frame drawn for a %s press (%u so far, %u skipped)",
                  edge == 2 ? "gamepad" : "keyboard", g_rg_kept, g_rg_skipped);
    /* ISAAC_RENDER_GATE=2: the tick intervals and the waits, every 150 ticks
     * (=3: the same, measured with every frame drawn and nothing paced) */
    if (mode >= 2 && have && g_rg_ticks != before && g_rg_ticks % 150u == 0u) {
        double m[3], x[3];
        uint32_t n[3];
        for (int i = 0; i < 3; ++i) n[i] = isaac_render_gate_intervals(i, &m[i], &x[i]);
        isaac_log("[isaac][frame] render gate ticks: drawn %u x %.2f ms (max %.1f), skipped %u x %.2f ms (max %.1f), "
                  "other %u x %.2f ms; waits asked %.1f ms, slept %.1f ms (%u); paces asked %.1f ms, slept %.1f ms (%u); "
                  "presents waited %u, yielded %u; update %.1f render %.1f carry %.1f; hops %u",
                  n[1], m[1], x[1], n[2], m[2], x[2], n[0], m[0], g_rg_asked, g_rg_slept, g_rg_sleeps,
                  g_rg_pace_asked, g_rg_pace_slept, g_rg_paces, g_rg_presents_waited, g_rg_presents_yielded,
                  g_rg_update, g_rg_render, g_rg_carry, g_rg_hops);
        g_rg_asked = g_rg_slept = g_rg_pace_asked = g_rg_pace_slept = 0.0;
        g_rg_sleeps = g_rg_paces = g_rg_presents_waited = g_rg_presents_yielded = g_rg_hops = 0u;
    }
    return skip;
}
/* the frame's other duties when its render is skipped: what SwapBuffers does
 * besides presenting -- one audio-thread iteration, one slice per thread job */
void isaac_render_skipped(CpuState *restrict cpu) {
    isaac_audio_clock_invalidate();
    { extern void isaac_audio_pump(const CpuState *cpu); isaac_audio_pump(cpu); }
    { extern void isaac_threads_slice(CpuState *restrict cpu); isaac_threads_slice(cpu); }
    /* the next tick may not come early: wait out the rest (a JSPI suspension,
     * like the present's own yield; the browser composites meanwhile) */
    if (g_rg_wait >= 1.0) {
        double t0 = emscripten_get_now();
        gate_wait(g_rg_wait);                    /* round 107: wakes at the deadline */
        double t1 = emscripten_get_now();
        g_rg_asked += g_rg_wait; g_rg_slept += t1 - t0; ++g_rg_sleeps;
        isaac_audio_clock_seed(t1);
        /* Release 33: the skipped pass + gate_wait yielded to the browser;
         * subtract the elapsed interval from the next present's work meter so
         * the following even frame is measured strictly from this wake time. */
        isaac_render_gate_slept((g_rg_resume > 0.0 && t1 > g_rg_resume) ? (t1 - g_rg_resume) : (t1 - t0));
        isaac_render_gate_resumed(t1);
    } else {
        isaac_render_gate_resumed(emscripten_get_now());
    }
}
#else
int isaac_web_frame_limiter_skip(void) { return 0; }
int isaac_render_gate(void) { return 0; }
void isaac_render_skipped(CpuState *restrict cpu) { (void)cpu; }
#endif
/* BOOL SwapBuffers(HDC) -- gdi32, 4 bytes. One call per presented frame. */
void imp_gdi32__SwapBuffers(CpuState *restrict cpu) {
#ifdef ISAAC_WEB
    extern double isaac_web_present(void);
    double now = isaac_web_present();
#elif defined(ISAAC_NATIVE)
    double now = isaac_mac_present(g_frames_presented + 1u);
#else
    double now = emscripten_get_now();
#endif
    (void)isaac_arg(cpu, 0);
    static double last_ms;
    isaac_audio_clock_seed(now);
    isaac_render_gate_presenting(now);           /* round 93: the render that ends here, timed */
    ++g_frames_presented;
    /* The engine mixes on a thread this port does not have; one iteration
     * of it per presented frame is what feeds OpenAL (round 16b). */
    { extern void isaac_audio_pump(const CpuState *cpu); isaac_audio_pump(cpu); }
    /* every adopted thread job gets one slice per frame (round 24) */
#ifdef ISAAC_WEB
    { extern void isaac_threads_slice_at(CpuState *restrict cpu, double now); isaac_threads_slice_at(cpu, now); }
#else
    { extern void isaac_threads_slice(CpuState *restrict cpu); isaac_threads_slice(cpu); }
#endif
#ifndef ISAAC_NATIVE   /* both poke at v1.9.7.17 addresses */
    /* Release 37 (#28): drain any queued online co-op real-EntityPlayer spawns (1-branch no-op in solo) */
    { extern void isaac_coop_drain_spawns(CpuState *restrict cpu); isaac_coop_drain_spawns(cpu); }
    /* ISAAC_CUTSCENE=<frame>:<id> (round 26): at that presented frame, call
     * Manager::ShowCutscene(id, cleanup=1, 0) (0x00958e60, thiscall on the
     * Manager at [0x00c7169c]) on a scratch frame. Nothing in the scripted
     * input reaches the Theora video path (the endings, cutscenes.xml
     * <videopart>), so this is how a run exercises it. */
    {
        static int parsed = -1;
        static uint32_t at_frame, id;
        if (parsed < 0) {
            const char *e = getenv("ISAAC_CUTSCENE");
            unsigned f = 0, i = 0;
            parsed = (e && *e && sscanf(e, "%u:%u", &f, &i) == 2) ? 1 : 0;
            at_frame = f; id = i;
        }
        if (parsed == 1 && g_frames_presented == at_frame) {
            CpuState sub = *cpu;
            sub.ECX = isaac_r32(0x00c7169cu);
            sub.ESP = (cpu->ESP - 0x1000u) & ~0xFu;
            sub.ESP -= 4; isaac_w32(sub.ESP, 0u);     /* third argument */
            sub.ESP -= 4; isaac_w32(sub.ESP, 1u);     /* shouldCleanup */
            sub.ESP -= 4; isaac_w32(sub.ESP, id);     /* cutsceneID */
            sub.ESP -= 4; isaac_w32(sub.ESP, 0u);     /* return address */
            isaac_log("[isaac][video] ISAAC_CUTSCENE: Manager::ShowCutscene(%u) at presented frame %u", id, at_frame);
            isaac_guest_call(0x00958e60u, &sub);
        }
    }
#endif
    /* every frame for the first 10 (with the frame's wall time), then every
     * 60th: the per-frame cost of the lifted code is a number the log must
     * carry (boot round 12: the loop ran at well under 0.1 fps, invisible
     * behind a 60-frame cadence). */
    if (g_frames_presented <= 10u || g_frames_presented % 60u == 0)
        isaac_log("[isaac][frame] %u frames presented (%.0f ms since the previous)",
                  g_frames_presented, last_ms > 0.0 ? now - last_ms : 0.0);
    last_ms = now;
    cpu->EAX = 1;
#ifdef ISAAC_WEB
    /* Round 25: hand the frame to the browser. emscripten_sleep(0) is a JSPI
     * suspension -- the whole wasm stack is parked, the page's event loop
     * runs (input events are delivered, the canvas is composited), and the
     * stack resumes on the next macrotask. Off unless ISAAC_YIELD=1, so the
     * headless runner keeps its as-fast-as-possible behaviour. */
    if (isaac_web_yield_enabled()) {
        static double resumed_at;
        int waited = isaac_yield_js(isaac_yield_work_ms(emscripten_get_now(), resumed_at, isaac_yield_take_slept()));
        double t = emscripten_get_now();
        resumed_at = t;
        if (waited) ++g_rg_presents_waited; else ++g_rg_presents_yielded;
        g_rg_uncomposited = waited ? 0 : 1;
        /* round 93: a drawn in-between frame that did not wait for the
         * browser's frame may not bring the next tick early */
        double pace = isaac_render_gate_pace_ms(t);
        if (!waited && pace >= 1.0) {
            gate_wait(pace);                     /* round 107: wakes at the deadline */
            double t1 = emscripten_get_now();
            g_rg_pace_asked += pace; g_rg_pace_slept += t1 - t; ++g_rg_paces;
            t = t1;
            resumed_at = t1;
        }
        isaac_audio_clock_seed(t);
        isaac_render_gate_resumed(t);
    }
#endif
}
/* ---- message queue (round 14a) ------------------------------------------ */
/* Events arrive from the page (Module.isaacInputPoll(frame, out): four int32s
 * [type, a, b, c] per call, 0 when none is due) or from C (the selftest, the
 * node driver) and become Win32 messages for GLFW's pump:
 *   [1, vk, scancode | (extended << 8), down] -> WM_KEYDOWN / WM_KEYUP with
 *       lParam = repeat 1 | scancode << 16 | extended << 24 | (up: bits 30,31),
 *       which is exactly what GLFW's windowProc decodes (HIWORD & 0x1ff)
 *   [2, x, y, 0]      -> WM_MOUSEMOVE, lParam = x | y << 16
 *   [3, button, down] -> WM_LBUTTONDOWN/UP (0x201/0x202) or WM_RBUTTONDOWN/UP
 * and, round 32, TranslateMessage (below) turns a WM_KEYDOWN of a printable
 * key into the WM_CHAR (0x102) Windows would post, queued at the FRONT.
 * The queue is drained by PeekMessageW one message per call; the frame cap's
 * WM_QUIT (below) goes out only once the queue is empty, so scripted input
 * before the cap is always delivered. */
#define MSGQ_MAX 256u
#ifdef ISAAC_NATIVE
/* text: what the keyboard layout made of a key-down, for TranslateMessage;
 * ntext -1 when the key did not come from a keyboard (the US table then) */
typedef struct { uint32_t hwnd, message, wParam, lParam, time, x, y; int ntext; uint16_t text[4]; } win_msg;
static win_msg g_last_msg;              /* the last one a pump removed */
static int win_post_text(uint32_t msg);
#else
typedef struct { uint32_t hwnd, message, wParam, lParam, time, x, y; } win_msg;
#endif
static win_msg g_msgq[MSGQ_MAX];
static unsigned g_msgq_head, g_msgq_count;
static uint32_t g_input_events, g_input_dropped, g_input_dispatched, g_chars_posted;
static uint32_t main_hwnd(void) {
    /* The game's real window is GLFW's "GLFW30" class (0x00a5b7b0's proc);
     * "GLFW3 Helper" is GLFW's hidden helper and "Message" the DirectInput
     * hotplug window created LAST -- keys sent to that one reach 0x00a6cef0
     * and never the game (round 14a's first run). */
    for (int i = g_win_n - 1; i >= 0; --i) {
        int c = g_win[i].cls;
        if (c >= 0 && strncmp(g_wc[c].name, "GLFW3", 5) == 0 && !strstr(g_wc[c].name, "Helper"))
            return g_win[i].hwnd;
    }
    /* fallback: the biggest window, then the last one */
    int best = -1;
    for (int i = 0; i < g_win_n; ++i)
        if (best < 0 || (uint64_t)g_win[i].w * g_win[i].h > (uint64_t)g_win[best].w * g_win[best].h) best = i;
    return best >= 0 ? g_win[best].hwnd : 0u;
}
static void msgq_push(uint32_t message, uint32_t wParam, uint32_t lParam) {
    if (g_msgq_count >= MSGQ_MAX) { ++g_input_dropped; return; }
    win_msg *m = &g_msgq[(g_msgq_head + g_msgq_count) % MSGQ_MAX];
    m->hwnd = main_hwnd(); m->message = message; m->wParam = wParam; m->lParam = lParam;
    m->time = (uint32_t)emscripten_get_now();
    m->x = (uint32_t)g_cur_x; m->y = (uint32_t)g_cur_y;
#ifdef ISAAC_NATIVE
    m->ntext = -1;
#endif
    ++g_msgq_count;
}
/* A message that must be retrieved next (the WM_CHAR TranslateMessage
 * posts: Windows serves posted messages before the remaining hardware
 * input, so the character follows its key-down at once). */
static void msgq_push_front(const win_msg *m) {
    if (g_msgq_count >= MSGQ_MAX) { ++g_input_dropped; return; }
    g_msgq_head = (g_msgq_head + MSGQ_MAX - 1u) % MSGQ_MAX;
    g_msgq[g_msgq_head] = *m;
    ++g_msgq_count;
}
/* The left/right vk a generic modifier message also sets (Windows posts
 * VK_SHIFT in wParam and lets the scancode say which one; GLFW's
 * pollEvents reads GetKeyState(VK_LSHIFT) to decide whether a Shift it
 * holds pressed was released). */
static uint32_t vk_specific(uint32_t vk, uint32_t lParam) {
    uint32_t sc = (lParam >> 16) & 0xFFu, ext = (lParam >> 24) & 1u;
    if (vk == 0x10u) return sc == 0x36u ? 0xA1u : 0xA0u;      /* VK_RSHIFT : VK_LSHIFT     */
    if (vk == 0x11u) return ext ? 0xA3u : 0xA2u;              /* VK_RCONTROL : VK_LCONTROL */
    if (vk == 0x12u) return ext ? 0xA5u : 0xA4u;              /* VK_RMENU : VK_LMENU       */
    return 0u;
}
/* The synchronous keyboard state follows the key messages as they are
 * removed from the queue. */
static void keysync_apply(uint32_t message, uint32_t vk, uint32_t lParam) {
    vk &= 0xFFu;
    uint32_t side = vk_specific(vk, lParam);
    if (message == 0x100u || message == 0x104u) {             /* WM_KEYDOWN / WM_SYSKEYDOWN */
        /* CapsLock, NumLock, ScrollLock: a fresh press (bit 30 clear) toggles */
        if ((vk == 0x14u || vk == 0x90u || vk == 0x91u) && !(lParam & (1u << 30))) g_keytoggle[vk] ^= 1u;
        g_keysync[vk] = 1u;
        if (side) g_keysync[side] = 1u;
    } else if (message == 0x101u || message == 0x105u) {      /* WM_KEYUP / WM_SYSKEYUP */
        g_keysync[vk] = 0u;
        if (side) g_keysync[side] = 0u;
    }
}
void isaac_input_key(uint32_t vk, uint32_t scancode, int extended, int down) {
    vk &= 0xFFu;
    uint32_t lp = 1u | ((scancode & 0xFFu) << 16) | (extended ? (1u << 24) : 0u);
    if (down) { if (g_keydown[vk]) lp |= 1u << 30; }
    else lp |= (1u << 30) | (1u << 31);
    g_keydown[vk] = down ? 1u : 0u;
    msgq_push(down ? 0x100u : 0x101u, vk, lp);
    ++g_input_events;
}
#ifndef ISAAC_NATIVE
void isaac_input_mouse_move(int32_t x, int32_t y) {
    g_cur_x = x; g_cur_y = y;
    msgq_push(0x200u, g_mouse_mk, ((uint32_t)y << 16) | ((uint32_t)x & 0xFFFFu));
    ++g_input_events;
}
void isaac_input_mouse_button(int button, int down) {
    uint32_t bit = button ? 2u : 1u;
    if (down) g_mouse_mk |= bit; else g_mouse_mk &= ~bit;
    uint32_t message = button ? (down ? 0x204u : 0x205u) : (down ? 0x201u : 0x202u);
    msgq_push(message, g_mouse_mk, ((uint32_t)g_cur_y << 16) | ((uint32_t)g_cur_x & 0xFFFFu));
    ++g_input_events;
}
#endif
uint32_t isaac_input_queued(void) { return g_msgq_count; }
uint32_t isaac_input_dropped(void) { return g_input_dropped; }
#ifdef ISAAC_NATIVE
static void input_poll_page(void) { if (!g_msgq_count) isaac_mac_pump_events(); }
#else
EM_JS(int, isaac_input_poll_js, (int frame, int32_t *out), {
    if (typeof Module.isaacInputPoll !== "function") return 0;
    return Module.isaacInputPoll(frame, out) ? 1 : 0;
});
static void input_poll_page(void) {
    int32_t ev[4];
    for (unsigned n = 0; n < 64; ++n) {
        if (!isaac_input_poll_js((int)g_frames_presented, ev)) break;
        if (g_input_events < 12)
            isaac_log("[isaac][input] frame %u: scripted event [%d, %d, %d, %d]",
                      g_frames_presented, ev[0], ev[1], ev[2], ev[3]);
        switch (ev[0]) {
        case 1: isaac_input_key((uint32_t)ev[1], (uint32_t)ev[2] & 0xFFu, (ev[2] >> 8) & 1, ev[3] != 0); break;
        case 2: isaac_input_mouse_move(ev[1], ev[2]); break;
        case 3: isaac_input_mouse_button(ev[1], ev[2] != 0); break;
        default: break;
        }
    }
}
#endif
/* GLFW's LCtrl AltGr lookahead at 0x00a5c101 uses PM_NOREMOVE.
 * A peek must neither consume the next key nor advance GetKeyState.
 * https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-peekmessagew */
static int msgq_read_into(uint32_t msg, uint32_t hwnd, uint32_t min,
                          uint32_t max, uint32_t flags) {
    if (!g_msgq_count || !msg || !isaac_is_guest_va(msg + 27u)) return 0;
    min &= 0xFFFFu;
    max &= 0xFFFFu;
    for (unsigned offset = 0; offset < g_msgq_count; ++offset) {
        win_msg *m = &g_msgq[(g_msgq_head + offset) % MSGQ_MAX];
        if (hwnd && (hwnd == UINT32_MAX ? m->hwnd != 0 : m->hwnd != hwnd)) continue;
        if (m->message != 0x12u && (min || max) &&
            (m->message < min || m->message > max)) continue;
        isaac_w32(msg + 0u, m->hwnd);
        isaac_w32(msg + 4u, m->message);
        isaac_w32(msg + 8u, m->wParam);
        isaac_w32(msg + 12u, m->lParam);
        isaac_w32(msg + 16u, m->time);
        isaac_w32(msg + 20u, m->x);
        isaac_w32(msg + 24u, m->y);
        if (flags & 1u) {              /* PM_REMOVE, independent of PM_NOYIELD */
            keysync_apply(m->message, m->wParam, m->lParam);
#ifdef ISAAC_NATIVE
            g_last_msg = *m;
            if (m->message == 0x08u) {          /* WM_KILLFOCUS: no key is down now */
                memset(g_keysync, 0, sizeof g_keysync);
            }
#endif
            if (!offset) {
                g_msgq_head = (g_msgq_head + 1u) % MSGQ_MAX;
            } else {
                for (unsigned i = offset; i + 1u < g_msgq_count; ++i)
                    g_msgq[(g_msgq_head + i) % MSGQ_MAX] =
                        g_msgq[(g_msgq_head + i + 1u) % MSGQ_MAX];
            }
            --g_msgq_count;
        }
        return 1;
    }
    return 0;
}
#ifdef ISAAC_NATIVE
static void focus_main_window(void) {}          /* Cocoa says when: isaac_win_focus */
uint32_t isaac_input_focused_hwnd(void) { return isaac_mac_window_focused() ? main_hwnd() : 0u; }
#else
/* Focus. A real window receives WM_ACTIVATEAPP, WM_ACTIVATE and WM_SETFOCUS
 * before any key; GLFW turns them into its focused state and games gate
 * input on it. Sent once, at the first pump after the window exists. */
static int g_focus_sent;
static void focus_main_window(void) {
    if (g_focus_sent || !g_win_n) return;
    g_focus_sent = 1;
    msgq_push(0x1Cu, 1u, 0u);                     /* WM_ACTIVATEAPP, activating */
    msgq_push(0x06u, 1u, 0u);                     /* WM_ACTIVATE, WA_ACTIVE     */
    msgq_push(0x07u, 0u, 0u);                     /* WM_SETFOCUS                */
}
uint32_t isaac_input_focused_hwnd(void) { return g_win_n ? main_hwnd() : 0u; }
#endif
void imp_user32__PeekMessageW(CpuState *restrict cpu) {
    uint32_t msg = isaac_arg(cpu, 0);
    uint32_t hwnd = isaac_arg(cpu, 1), min = isaac_arg(cpu, 2);
    uint32_t max = isaac_arg(cpu, 3), flags = isaac_arg(cpu, 4);
    focus_main_window();
    input_poll_page();
    if (msgq_read_into(msg, hwnd, min, max, flags)) { cpu->EAX = 1; return; }
    int cap = frame_cap();
    if (cap > 0 && (int)g_frames_presented >= cap && !g_quit_sent && !g_msgq_count && msg &&
        isaac_is_guest_va(msg + 27u)) {
        /* MSG { HWND hwnd; UINT message; WPARAM wParam; LPARAM lParam;
         *       DWORD time; POINT pt; } -- WM_QUIT (0x12) */
        isaac_w32(msg + 0u, 0);
        isaac_w32(msg + 4u, 0x12u);
        isaac_w32(msg + 8u, 0);
        isaac_w32(msg + 12u, 0);
        isaac_w32(msg + 16u, 0);
        isaac_w32(msg + 20u, 0);
        isaac_w32(msg + 24u, 0);
        if (flags & 1u) {
            g_quit_sent = 1;
            isaac_log("[isaac][frame] ISAAC_MAX_FRAMES=%d reached after %u presented frames: "
                      "posting WM_QUIT", cap, g_frames_presented);
        }
        cpu->EAX = 1;
        return;
    }
    cpu->EAX = 0;                       /* no messages */
}
#ifndef ISAAC_NATIVE
void imp_user32__GetMessageA(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3);
    cpu->EAX = 0;                       /* WM_QUIT: ends the pump */
}
void imp_user32__GetMessageW(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3);
    cpu->EAX = 0;
}
void imp_user32__DispatchMessageA(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 0;
}
#endif
/* LRESULT DispatchMessageW(const MSG*): call the window class's WndProc as a
 * guest sub-call (stdcall: lParam, wParam, message, hwnd pushed right to
 * left, then a 0 return address; the callee's `ret 0x10` pops its arguments
 * and the dispatcher returns when EIP reaches 0). This is the same shape
 * host_shims_crt.c uses for _initterm entries. */
void imp_user32__DispatchMessageW(CpuState *restrict cpu) {
    uint32_t msg = isaac_arg(cpu, 0);
    cpu->EAX = 0;
    if (!msg || !isaac_is_guest_va(msg + 15u)) return;
    uint32_t hwnd = isaac_r32(msg), message = isaac_r32(msg + 4u),
             wParam = isaac_r32(msg + 8u), lParam = isaac_r32(msg + 12u);
    int wi = win_find_hwnd(hwnd);
    if (wi < 0 || g_win[wi].cls < 0 || !g_wc[g_win[wi].cls].wndproc) return;
    uint32_t proc = g_wc[g_win[wi].cls].wndproc;
    CpuState sub = *cpu;
    sub.ESP = (cpu->ESP - 0x400u) & ~0xFu;
    sub.ESP -= 4; isaac_w32(sub.ESP, lParam);
    sub.ESP -= 4; isaac_w32(sub.ESP, wParam);
    sub.ESP -= 4; isaac_w32(sub.ESP, message);
    sub.ESP -= 4; isaac_w32(sub.ESP, hwnd);
    sub.ESP -= 4; isaac_w32(sub.ESP, 0);
    ++g_input_dispatched;
    if (g_input_dispatched <= 8)
        isaac_log("[isaac][input] DispatchMessageW -> WndProc 0x%08x(hwnd 0x%08x, msg 0x%x, w 0x%x, l 0x%08x)",
                  proc, hwnd, message, wParam, lParam);
    isaac_guest_call(proc, &sub);
    cpu->EAX = sub.EAX;
}
uint32_t isaac_input_dispatched(void) { return g_input_dispatched; }
/* ---- TranslateMessage (round 32) ---------------------------------------- */
/* Windows turns the WM_KEYDOWN of a printable key into a WM_CHAR: the
 * character the keyboard layout gives that virtual key under the
 * synchronous modifier state, posted to the thread's queue -- and a posted
 * message is retrieved before the remaining hardware input, so the pump's
 * next PeekMessage/GetMessage is the character: the same window, wParam =
 * the character, lParam = the key-down's lParam (repeat count, scancode,
 * extended bit, previous state). GLFW's WndProc (0x00a5b7b0) hands WM_CHAR
 * and WM_SYSCHAR to _glfwInputChar (0x00a25d60), which drops codepoints
 * below 0x20 (so '\r', '\b', 0x1b and the Ctrl characters reach no callback,
 * as on Windows) and calls the char callback at window+0x2a8; the debug
 * console's (0x00686730) inserts 0x20..0x7f at its cursor while the console
 * is open (state 2). Round 30 had to recall its commands from
 * cmd_history.txt because this was a stub (§21.45).
 *
 * The map is the US layout (kbdus.c): a base, a Shift and a Ctrl column per
 * key. Letters are computed: CapsLock swaps the case Shift gives, and Ctrl
 * (Shift or not) makes 0x01..0x1a. Shift+Ctrl has no column; Ctrl+Alt
 * (AltGr) yields nothing on this layout. NumLock needs no state: a numpad
 * key arrives as VK_NUMPADn only while NumLock is on (otherwise it is
 * VK_HOME and friends), so those rows are unconditional. NOCH: no
 * character. One row per line: tests/recomp-console.test.js parses them. */
#define NOCH 0xFFFFu
typedef struct { uint16_t vk, base, shift, ctrl; } vk_char;
static const vk_char g_vk_chars[] = {
    { 0x30, '0', ')', NOCH },       /* the digit row and its shifted symbols */
    { 0x31, '1', '!', NOCH },
    { 0x32, '2', '@', 0x00 },       /* Ctrl+2 is NUL (Ctrl+@) */
    { 0x33, '3', '#', NOCH },
    { 0x34, '4', '$', NOCH },
    { 0x35, '5', '%', NOCH },
    { 0x36, '6', '^', 0x1E },       /* Ctrl+6 is RS (Ctrl+^) */
    { 0x37, '7', '&', NOCH },
    { 0x38, '8', '*', NOCH },
    { 0x39, '9', '(', NOCH },
    { 0x20, ' ', ' ', ' ' },        /* VK_SPACE */
    { 0x0D, '\r', '\r', '\n' },     /* VK_RETURN */
    { 0x08, '\b', '\b', 0x7F },     /* VK_BACK */
    { 0x09, '\t', '\t', NOCH },     /* VK_TAB */
    { 0x1B, 0x1B, 0x1B, 0x1B },     /* VK_ESCAPE */
    { 0xBA, ';', ':', NOCH },       /* VK_OEM_1 */
    { 0xBB, '=', '+', NOCH },       /* VK_OEM_PLUS */
    { 0xBC, ',', '<', NOCH },       /* VK_OEM_COMMA */
    { 0xBD, '-', '_', 0x1F },       /* VK_OEM_MINUS; Ctrl+- is US (Ctrl+_) */
    { 0xBE, '.', '>', NOCH },       /* VK_OEM_PERIOD */
    { 0xBF, '/', '?', NOCH },       /* VK_OEM_2 */
    { 0xC0, '`', '~', NOCH },       /* VK_OEM_3: the console key */
    { 0xDB, '[', '{', 0x1B },       /* VK_OEM_4 */
    { 0xDC, '\\', '|', 0x1C },      /* VK_OEM_5 */
    { 0xDD, ']', '}', 0x1D },       /* VK_OEM_6 */
    { 0xDE, '\'', '"', NOCH },      /* VK_OEM_7 */
    { 0xE2, '\\', '|', 0x1C },      /* VK_OEM_102 */
    { 0x60, '0', NOCH, NOCH },      /* VK_NUMPAD0..9 */
    { 0x61, '1', NOCH, NOCH },
    { 0x62, '2', NOCH, NOCH },
    { 0x63, '3', NOCH, NOCH },
    { 0x64, '4', NOCH, NOCH },
    { 0x65, '5', NOCH, NOCH },
    { 0x66, '6', NOCH, NOCH },
    { 0x67, '7', NOCH, NOCH },
    { 0x68, '8', NOCH, NOCH },
    { 0x69, '9', NOCH, NOCH },
    { 0x6A, '*', '*', NOCH },       /* VK_MULTIPLY */
    { 0x6B, '+', '+', NOCH },       /* VK_ADD */
    { 0x6D, '-', '-', NOCH },       /* VK_SUBTRACT */
    { 0x6E, '.', NOCH, NOCH },      /* VK_DECIMAL */
    { 0x6F, '/', '/', NOCH },       /* VK_DIVIDE */
};
static uint32_t vk_to_char(uint32_t vk) {
    int shift = g_keysync[0x10] || g_keysync[0xA0] || g_keysync[0xA1];
    int ctrl  = g_keysync[0x11] || g_keysync[0xA2] || g_keysync[0xA3];
    int alt   = g_keysync[0x12] || g_keysync[0xA4] || g_keysync[0xA5];
    if (ctrl && alt) return NOCH;                         /* AltGr: nothing on the US layout */
    if (vk >= 0x41u && vk <= 0x5Au) {                     /* A..Z */
        if (ctrl) return vk & 0x1Fu;                      /* 0x01..0x1a, Shift or not */
        int upper = shift ^ (g_keytoggle[0x14] & 1u);     /* CapsLock swaps the case */
        return upper ? vk : vk + 0x20u;
    }
    for (size_t i = 0; i < sizeof g_vk_chars / sizeof g_vk_chars[0]; ++i) {
        if (g_vk_chars[i].vk != vk) continue;
        if (ctrl) return shift ? NOCH : g_vk_chars[i].ctrl;
        return shift ? g_vk_chars[i].shift : g_vk_chars[i].base;
    }
    return NOCH;
}
/* BOOL TranslateMessage(const MSG*): nonzero for any key message whether or
 * not a character was posted, 0 for anything else (MSDN); a WM_KEYDOWN /
 * WM_SYSKEYDOWN with a character posts WM_CHAR / WM_SYSCHAR ahead of the
 * queue. The caller's MSG is read, never written. */
void imp_user32__TranslateMessage(CpuState *restrict cpu) {
    uint32_t msg = isaac_arg(cpu, 0);
    cpu->EAX = 0;
    if (!msg || !isaac_is_guest_va(msg + 27u)) return;
    uint32_t message = isaac_r32(msg + 4u);
    if (message != 0x100u && message != 0x101u && message != 0x104u && message != 0x105u) return;
    cpu->EAX = 1;
    if (message == 0x101u || message == 0x105u) return;
#ifdef ISAAC_NATIVE
    if (win_post_text(msg)) return;
#endif
    uint32_t vk = isaac_r32(msg + 8u) & 0xFFu, lParam = isaac_r32(msg + 12u);
    uint32_t ch = vk_to_char(vk);
    if (ch == NOCH) return;
    win_msg m;
    m.hwnd = isaac_r32(msg);
    m.message = message == 0x104u ? 0x106u : 0x102u;
    m.wParam = ch; m.lParam = lParam;
    m.time = isaac_r32(msg + 16u); m.x = isaac_r32(msg + 20u); m.y = isaac_r32(msg + 24u);
    msgq_push_front(&m);
    ++g_chars_posted;
    if (g_chars_posted <= 48u)
        isaac_log("[isaac][input] frame %u: TranslateMessage vk 0x%02x -> %s 0x%02x%s",
                  g_frames_presented, vk, m.message == 0x106u ? "WM_SYSCHAR" : "WM_CHAR", ch,
                  (ch >= 0x20u && ch < 0x7Fu) ? "" : " (control)");
}
uint32_t isaac_input_chars_posted(void) { return g_chars_posted; }
#ifndef ISAAC_NATIVE
void imp_user32__WaitMessage(CpuState *restrict cpu) {
    cpu->EAX = 0;
}
void imp_user32__GetMessageTime(CpuState *restrict cpu) {
    cpu->EAX = 0;
}
void imp_user32__PostMessageW(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3);
    cpu->EAX = 1;
}
#endif
void imp_user32__SendMessageTimeoutA(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3);
    (void)isaac_arg(cpu, 4); (void)isaac_arg(cpu, 5); (void)isaac_arg(cpu, 6);
    cpu->EAX = 0;
}
#ifndef ISAAC_NATIVE
void imp_user32__MsgWaitForMultipleObjects(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3);
    cpu->EAX = 0x102u;                  /* WAIT_TIMEOUT */
}
#endif
void imp_user32__ChangeWindowMessageFilterEx(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3);
    cpu->EAX = 1;
}
void imp_user32__EnumWindows(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 1;                       /* nothing enumerated */
}

/* ------------------------------------------------------- misc ---------- */

#ifndef ISAAC_NATIVE
void imp_user32__OpenClipboard(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 1;
}
void imp_user32__CloseClipboard(CpuState *restrict cpu) {
    cpu->EAX = 1;
}
void imp_user32__EmptyClipboard(CpuState *restrict cpu) {
    cpu->EAX = 1;
}
void imp_user32__GetClipboardData(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 0;
}
void imp_user32__SetClipboardData(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 0;
}
#endif
/* Window properties: GLFW stores its window object with SetPropW(hWnd,
 * L"GLFW", window) and its WndProc reads it back with GetPropW; a 0 answer
 * makes every message fall through to DefWindowProc. Keyed by hwnd and the
 * FNV-1a hash of the wide name (an atom argument hashes its value). */
#define WIN_PROPS 64
static struct { uint32_t hwnd, key, value; int live; } g_props[WIN_PROPS];
static uint32_t prop_key(uint32_t name_va) {
    if ((name_va & 0xFFFF0000u) == 0) return name_va;          /* atom */
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < 128 && isaac_is_guest_va(name_va + 2u * i); ++i) {
        uint16_t c = isaac_r16(name_va + 2u * i);
        if (!c) break;
        h ^= c; h *= 16777619u;
    }
    return h;
}
void imp_user32__SetPropW(CpuState *restrict cpu) {
    uint32_t hwnd = isaac_arg(cpu, 0), key = prop_key(isaac_arg(cpu, 1)), value = isaac_arg(cpu, 2);
    int free_slot = -1;
    for (int i = 0; i < WIN_PROPS; ++i) {
        if (g_props[i].live && g_props[i].hwnd == hwnd && g_props[i].key == key) { g_props[i].value = value; cpu->EAX = 1; return; }
        if (!g_props[i].live && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) { cpu->EAX = 0; return; }
    g_props[free_slot].hwnd = hwnd; g_props[free_slot].key = key;
    g_props[free_slot].value = value; g_props[free_slot].live = 1;
    cpu->EAX = 1;
}
void imp_user32__GetPropW(CpuState *restrict cpu) {
    uint32_t hwnd = isaac_arg(cpu, 0), key = prop_key(isaac_arg(cpu, 1));
    cpu->EAX = 0;
    for (int i = 0; i < WIN_PROPS; ++i)
        if (g_props[i].live && g_props[i].hwnd == hwnd && g_props[i].key == key) { cpu->EAX = g_props[i].value; return; }
}
void imp_user32__RemovePropW(CpuState *restrict cpu) {
    uint32_t hwnd = isaac_arg(cpu, 0), key = prop_key(isaac_arg(cpu, 1));
    cpu->EAX = 0;
    for (int i = 0; i < WIN_PROPS; ++i)
        if (g_props[i].live && g_props[i].hwnd == hwnd && g_props[i].key == key) {
            cpu->EAX = g_props[i].value; g_props[i].live = 0; return;
        }
}
void imp_user32__TrackMouseEvent(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 1;
}
void imp_user32__SystemParametersInfoW(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3);
    cpu->EAX = 0;
}
void imp_user32__RegisterDeviceNotificationA(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1); (void)isaac_arg(cpu, 2);
    cpu->EAX = 1;
}
void imp_user32__RegisterDeviceNotificationW(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1); (void)isaac_arg(cpu, 2);
    cpu->EAX = 1;
}
void imp_user32__UnregisterDeviceNotification(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 1;
}
#ifndef ISAAC_NATIVE
void imp_user32__LoadImageW(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2); (void)isaac_arg(cpu, 3);
    (void)isaac_arg(cpu, 4); (void)isaac_arg(cpu, 5);
    cpu->EAX = 0x10001u;                /* image token */
}
void imp_user32__CreateIconIndirect(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 0x10001u;
}
void imp_user32__DestroyIcon(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0);
    cpu->EAX = 1;
}
void imp_user32__LoadCursorW(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    cpu->EAX = 0x10001u;                /* cursor token */
}
#endif
void imp_user32__SetRect(CpuState *restrict cpu) {
    uint32_t r = isaac_arg(cpu, 0);
    if (isaac_is_guest_va(r)) {
        isaac_w32(r + 0, isaac_arg(cpu, 1));
        isaac_w32(r + 4, isaac_arg(cpu, 2));
        isaac_w32(r + 8, isaac_arg(cpu, 3));
        isaac_w32(r + 12, isaac_arg(cpu, 4));
    }
    cpu->EAX = 1;
}
void imp_user32__OffsetRect(CpuState *restrict cpu) {
    uint32_t r = isaac_arg(cpu, 0);
    int32_t dx = (int32_t)isaac_arg(cpu, 1), dy = (int32_t)isaac_arg(cpu, 2);
    if (isaac_is_guest_va(r)) {
        isaac_w32(r + 0, isaac_r32(r + 0) + (uint32_t)dx);
        isaac_w32(r + 4, isaac_r32(r + 4) + (uint32_t)dy);
        isaac_w32(r + 8, isaac_r32(r + 8) + (uint32_t)dx);
        isaac_w32(r + 12, isaac_r32(r + 12) + (uint32_t)dy);
    }
    cpu->EAX = 1;
}
#ifndef ISAAC_NATIVE
void imp_user32__PtInRect(CpuState *restrict cpu) {
    (void)isaac_arg(cpu, 0); (void)isaac_arg(cpu, 1);
    (void)isaac_arg(cpu, 2);
    cpu->EAX = 0;
}
#endif

#ifdef ISAAC_NATIVE
/* ==== the native window ====================================================
 * Win32 semantics over mac_window.m. The game window (GLFW's class "GLFW30")
 * is a Cocoa window; GLFW's helper and the joystick code's "Message" window
 * are only records. Screen coordinates are the display's pixels (see
 * mac_display.h), so unlike the web build they differ from client ones.
 *
 * As on Windows, a change the guest asks for is SENT to its WndProc before the
 * call returns, and one the user makes is QUEUED for the next pump. */
#define WS_POPUP      0x80000000u
#define WS_MINIMIZE   0x20000000u
#define WS_VISIBLE    0x10000000u
#define WS_MAXIMIZE   0x01000000u
#define WS_CAPTION    0x00C00000u
#define WM_MOVE       0x0003u
#define WM_SIZE       0x0005u
#define CW_DEFAULT    0x80000000u
#define DC_WINDOW     0x00030000u       /* | low half of the HWND */
#define DC_SCREEN     0x00038000u       /* + display index        */
#define HMON_BASE     0x00040001u       /* + display index        */
#define ICON_TOKEN    0x00010001u
#define CURSOR_TOKEN  0x00010000u       /* | IDC_* / OCR_* number */

/* ---- strings ---- */
static size_t utf16_to_utf8(uint32_t va, char *out, size_t cap) {
    size_t n = 0;
    for (; isaac_is_guest_range(va, 2u); va += 2u) {
        uint32_t c = isaac_r16(va);
        if (!c) break;
        if (c >= 0xD800u && c < 0xDC00u && isaac_is_guest_range(va + 2u, 2u) && (isaac_r16(va + 2u) & 0xFC00u) == 0xDC00u) {
            va += 2u;
            c = 0x10000u + ((c - 0xD800u) << 10) + (isaac_r16(va) - 0xDC00u);
        } else if (c >= 0xD800u && c < 0xE000u) c = 0xFFFDu;
        const size_t need = c < 0x80u ? 1u : c < 0x800u ? 2u : c < 0x10000u ? 3u : 4u;
        if (n + need >= cap) break;
        if (need == 1) out[n++] = (char)c;
        else {
            static const uint8_t lead[5] = { 0, 0, 0xC0, 0xE0, 0xF0 };
            out[n++] = (char)(lead[need] | (c >> (6u * (need - 1u))));
            for (size_t k = need - 1u; k-- > 0; ) out[n++] = (char)(0x80u | ((c >> (6u * k)) & 0x3Fu));
        }
    }
    out[n] = 0;
    return n;
}
/* the next code point of valid UTF-8 (all of it comes from Foundation) */
static uint32_t utf8_next(const char **p) {
    const uint8_t *s = (const uint8_t *)*p;
    const unsigned len = s[0] < 0x80u ? 1u : s[0] < 0xE0u ? 2u : s[0] < 0xF0u ? 3u : 4u;
    uint32_t c = len == 1u ? s[0] : s[0] & (0x7Fu >> len);
    for (unsigned i = 1; i < len; ++i) c = (c << 6) | (s[i] & 0x3Fu);
    *p += len;
    return c;
}

/* ---- displays ---- */
#define SCREENS_MAX 8u
#define MODES_MAX   256u
static mac_screen g_scr[SCREENS_MAX];
static mac_mode   g_modes[MODES_MAX];
static unsigned   g_scr_n, g_modes_n, g_modes_of;
static unsigned screens(void) {
    if (!g_scr_n) g_scr_n = isaac_mac_screens(g_scr, SCREENS_MAX);
    return g_scr_n;
}
static unsigned modes(unsigned screen) {
    if (!g_modes_n || g_modes_of != screen) {
        g_modes_n = isaac_mac_modes(screen, g_modes, MODES_MAX);
        g_modes_of = screen;
    }
    return g_modes_n;
}
static unsigned screen_of(mac_rect r) {
    const int32_t x = r.x + r.w / 2, y = r.y + r.h / 2;
    for (unsigned i = 0; i < screens(); ++i) {
        const mac_rect b = g_scr[i].bounds;
        if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) return i;
    }
    return 0;
}
/* the display a "\\.\DISPLAYn" names (NULL is the main one), or -1 */
static int screen_named(uint32_t name_va) {
    if (!name_va) return 0;
    char want[32];
    for (unsigned i = 0; i < screens(); ++i) {
        snprintf(want, sizeof want, "\\\\.\\DISPLAY%u", i + 1u);
        if (wstr_is(name_va, want)) return (int)i;
    }
    return -1;
}
static void put_rect(uint32_t va, mac_rect r) {
    isaac_w32(va + 0u, (uint32_t)r.x);
    isaac_w32(va + 4u, (uint32_t)r.y);
    isaac_w32(va + 8u, (uint32_t)(r.x + r.w));
    isaac_w32(va + 12u, (uint32_t)(r.y + r.h));
}
static mac_rect get_rect(uint32_t va) {
    const int32_t l = (int32_t)isaac_r32(va), t = (int32_t)isaac_r32(va + 4u);
    return (mac_rect){ l, t, (int32_t)isaac_r32(va + 8u) - l, (int32_t)isaac_r32(va + 12u) - t };
}

/* ---- geometry ---- */
/* A Mac window has a title bar and no other border. One without a caption is
 * how GLFW and the game ask for full screen; its client is all of it. */
static int32_t caption_of(uint32_t style) {
    return (style & WS_CAPTION) == WS_CAPTION ? isaac_mac_titlebar() : 0;
}
static mac_rect win_client(int i) {
    mac_rect r = { (int32_t)g_win[i].x, (int32_t)g_win[i].y, (int32_t)g_win[i].w, (int32_t)g_win[i].h };
    if (g_win[i].game) isaac_mac_window_client(&r);
    return r;
}
static mac_rect win_outer(int i) {
    mac_rect r = win_client(i);
    if (g_win[i].game) {
        const int32_t t = caption_of(g_win[i].style);
        r.y -= t;
        r.h += t;
    }
    return r;
}

/* ---- messages out of the window ---- */
static uint32_t win_send(const CpuState *cpu, int i, uint32_t message, uint32_t wParam, uint32_t lParam) {
    if (g_win[i].cls < 0 || !g_wc[g_win[i].cls].wndproc) return 0;
    const uint32_t args[4] = { g_win[i].hwnd, message, wParam, lParam };
    return isaac_guest_callv(cpu, g_wc[g_win[i].cls].wndproc, 0, 4, args);
}
static void msgq_push_to(uint32_t hwnd, uint32_t message, uint32_t wParam, uint32_t lParam) {
    const unsigned n = g_msgq_count;
    msgq_push(message, wParam, lParam);
    if (g_msgq_count != n) g_msgq[(g_msgq_head + n) % MSGQ_MAX].hwnd = hwnd;
}
static win_msg *msgq_find(uint32_t message) {
    for (unsigned i = 0; i < g_msgq_count; ++i) {
        win_msg *m = &g_msgq[(g_msgq_head + i) % MSGQ_MAX];
        if (m->message == message && m->hwnd == main_hwnd()) return m;
    }
    return NULL;
}
static void msgq_forget(uint32_t hwnd, uint32_t message) {      /* message 0: all */
    unsigned kept = 0;
    for (unsigned i = 0; i < g_msgq_count; ++i) {
        const win_msg m = g_msgq[(g_msgq_head + i) % MSGQ_MAX];
        if (m.hwnd == hwnd && (!message || m.message == message)) continue;
        g_msgq[(g_msgq_head + kept++) % MSGQ_MAX] = m;
    }
    g_msgq_count = kept;
}
static int game_window(void) {
    for (int i = 0; i < g_win_n; ++i) if (g_win[i].game) return i;
    return -1;
}
/* WM_MOVE / WM_SIZE for what changed since the guest was last told: sent when
 * there is a guest frame to send from, queued (latest only) when not. */
static mac_rect g_told;
static uint32_t g_told_state;
static void tell_frame(const CpuState *cpu) {
    const int i = game_window();
    if (i < 0) return;
    const mac_rect c = win_client(i);
    const uint32_t state = isaac_mac_window_iconic() ? 1u : isaac_mac_window_zoomed() ? 2u : 0u;
    const int moved = state != 1u && (c.x != g_told.x || c.y != g_told.y);
    const int sized = state != g_told_state || (state != 1u && (c.w != g_told.w || c.h != g_told.h));
    if (state != 1u) g_told = c;
    g_told_state = state;
    const struct { int due; uint32_t message, wParam, lParam; } out[2] = {
        { moved, WM_MOVE, 0, ((uint32_t)c.y << 16) | ((uint32_t)c.x & 0xFFFFu) },
        { sized, WM_SIZE, state, state == 1u ? 0u : ((uint32_t)c.h << 16) | ((uint32_t)c.w & 0xFFFFu) },
    };
    for (int k = 0; k < 2; ++k) {
        if (cpu) msgq_forget(g_win[i].hwnd, out[k].message);
        if (!out[k].due) continue;
        win_msg *m;
        if (cpu) win_send(cpu, i, out[k].message, out[k].wParam, out[k].lParam);
        else if ((m = msgq_find(out[k].message))) { m->wParam = out[k].wParam; m->lParam = out[k].lParam; }
        else msgq_push(out[k].message, out[k].wParam, out[k].lParam);
    }
}
void isaac_win_frame_changed(void) { tell_frame(NULL); }
void isaac_win_close_requested(void) { msgq_push(0x10u, 0u, 0u); }          /* WM_CLOSE */
void isaac_win_displays_changed(void) {
    g_scr_n = g_modes_n = 0;
    for (int i = 0; i < g_win_n; ++i)
        if (g_win[i].cls >= 0 && strstr(g_wc[g_win[i].cls].name, "Helper"))
            msgq_push_to(g_win[i].hwnd, 0x7Eu, 32u, 0u);                    /* WM_DISPLAYCHANGE */
}
void isaac_win_focus(int on) {
    if (on) {
        msgq_push(0x1Cu, 1u, 0u);                 /* WM_ACTIVATEAPP */
        msgq_push(0x06u, 1u, 0u);                 /* WM_ACTIVATE    */
        msgq_push(0x07u, 0u, 0u);                 /* WM_SETFOCUS    */
        return;
    }
    memset(g_keydown, 0, sizeof g_keydown);
    g_mouse_mk = 0;
    msgq_push(0x06u, 0u, 0u);
    msgq_push(0x08u, 0u, 0u);                     /* WM_KILLFOCUS   */
    msgq_push(0x1Cu, 0u, 0u);
}

/* ---- keyboard and mouse input ---- */
void isaac_win_capslock(int on) { g_keytoggle[0x14] = on ? 1u : 0u; }
void isaac_win_key_text(const uint16_t *text, int n) {
    if (!g_msgq_count) return;
    win_msg *m = &g_msgq[(g_msgq_head + g_msgq_count - 1u) % MSGQ_MAX];
    if (m->message != 0x100u) return;             /* the queue was full */
    m->ntext = n;
    for (int i = 0; i < n; ++i) m->text[i] = text[i];
}
/* The characters the layout made of the key-down in the guest's MSG. 0 when it
 * is not the message last removed, or came without any (isaac_input_key). */
static int win_post_text(uint32_t msg) {
    const win_msg k = g_last_msg;
    if (k.ntext < 0 || isaac_r32(msg + 4u) != k.message || isaac_r32(msg + 8u) != k.wParam
        || isaac_r32(msg + 12u) != k.lParam) return 0;
    for (int i = k.ntext; i-- > 0; ) {
        win_msg m = k;
        m.message = 0x102u;                       /* WM_CHAR */
        m.wParam = k.text[i];
        m.ntext = -1;
        msgq_push_front(&m);
        ++g_chars_posted;
    }
    return 1;
}
static uint32_t client_lparam(void) { return ((uint32_t)g_cur_y << 16) | ((uint32_t)g_cur_x & 0xFFFFu); }
static uint32_t screen_lparam(void) {
    mac_rect c;
    isaac_mac_window_client(&c);
    return ((uint32_t)(c.y + g_cur_y) << 16) | ((uint32_t)(c.x + g_cur_x) & 0xFFFFu);
}
static int g_mouse_in;
void isaac_input_mouse_move(int32_t x, int32_t y) {
    g_cur_x = x; g_cur_y = y;
    ++g_input_events;
    if (!g_mouse_in) {                            /* GLFW picks its cursor on WM_SETCURSOR */
        g_mouse_in = 1;
        msgq_push(0x20u, main_hwnd(), 1u | (0x200u << 16));
    }
    if (g_msgq_count) {                           /* Windows keeps one WM_MOUSEMOVE, too */
        win_msg *m = &g_msgq[(g_msgq_head + g_msgq_count - 1u) % MSGQ_MAX];
        if (m->message == 0x200u) { m->wParam = g_mouse_mk; m->lParam = client_lparam(); return; }
    }
    msgq_push(0x200u, g_mouse_mk, client_lparam());
}
void isaac_win_mouse_leave(void) { g_mouse_in = 0; msgq_push(0x2A3u, 0u, 0u); }
void isaac_input_mouse_button(int button, int down) {
    static const struct { uint32_t mk, message, x; } b[5] = {
        { 0x01, 0x201, 0 }, { 0x02, 0x204, 0 }, { 0x10, 0x207, 0 }, { 0x20, 0x20B, 1u << 16 }, { 0x40, 0x20B, 2u << 16 } };
    if (button < 0 || button > 4) return;
    if (down) g_mouse_mk |= b[button].mk; else g_mouse_mk &= ~b[button].mk;
    msgq_push(b[button].message + (down ? 0u : 1u), g_mouse_mk | b[button].x, client_lparam());
    ++g_input_events;
}
void isaac_win_wheel(int32_t dx, int32_t dy) {
    if (dy) msgq_push(0x20Au, ((uint32_t)dy << 16) | g_mouse_mk, screen_lparam());
    if (dx) msgq_push(0x20Eu, ((uint32_t)dx << 16) | g_mouse_mk, screen_lparam());
}
/* UINT SendInput(UINT n, INPUT *in, int size): the game lifts a Ctrl it thinks
 * is stuck (0x00696a6e). INPUT is 28 bytes: type, then wVk, wScan, dwFlags. */
void imp_user32__SendInput(CpuState *restrict cpu) {
    const uint32_t n = isaac_arg(cpu, 0), in = isaac_arg(cpu, 1), size = isaac_arg(cpu, 2);
    cpu->EAX = 0;
    if (size != 28u || n > 64u || !isaac_is_guest_range(in, n * size)) return;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t p = in + i * size, vk = isaac_r16(p + 4u), flags = isaac_r32(p + 8u);
        if (isaac_r32(p) != 1u) {                 /* INPUT_KEYBOARD */
            isaac_log("[isaac][input] SendInput: type %u is not implemented", isaac_r32(p));
            return;
        }
        const uint32_t sc = isaac_r16(p + 6u) ? isaac_r16(p + 6u) | ((flags & 1u) << 8) : isaac_mac_vk_scancode(vk);
        isaac_input_key(vk, sc & 0xFFu, (int)(sc >> 8), !(flags & 2u));
        ++cpu->EAX;
    }
}
void imp_user32__MapVirtualKeyW(CpuState *restrict cpu) {
    const uint32_t code = isaac_arg(cpu, 0), type = isaac_arg(cpu, 1);
    uint16_t t[4];
    uint32_t sc;
    cpu->EAX = 0;
    switch (type) {
    case 0: cpu->EAX = isaac_mac_vk_scancode(code) & 0xFFu; break;          /* MAPVK_VK_TO_VSC */
    case 1: cpu->EAX = isaac_mac_scancode_vk(code & 0x1FFu); break;         /* MAPVK_VSC_TO_VK */
    case 2:                                                                 /* MAPVK_VK_TO_CHAR */
        sc = isaac_mac_vk_scancode(code);
        if (sc && isaac_mac_key_text(sc, 0, NULL, t) == 1) cpu->EAX = t[0] >= 'a' && t[0] <= 'z' ? t[0] - 32u : t[0];
        break;
    default: isaac_log("[isaac][input] MapVirtualKeyW: map type %u is not implemented", type);
    }
}
/* int ToUnicode(vk, scancode, state[256], buf, cch, flags): GLFW names keys with it */
void imp_user32__ToUnicode(CpuState *restrict cpu) {
    const uint32_t st = isaac_arg(cpu, 2), buf = isaac_arg(cpu, 3), cch = isaac_arg(cpu, 4);
    uint32_t sc = isaac_arg(cpu, 1) & 0x1FFu, mods = 0;
    uint16_t t[4];
    cpu->EAX = 0;
    if (!sc) sc = isaac_mac_vk_scancode(isaac_arg(cpu, 0));
    if (isaac_is_guest_range(st, 256u))
        mods = ((isaac_r8(st + 0x10u) >> 7) & 1u) | ((isaac_r8(st + 0x14u) & 1u) << 1)
             | ((isaac_r8(st + 0x11u) & isaac_r8(st + 0x12u) & 0x80u) ? 4u : 0u);
    const int n = isaac_mac_key_text(sc, mods, NULL, t);
    if (n <= 0 || (uint32_t)n > cch || !isaac_is_guest_range(buf, 2u * cch)) return;
    for (int i = 0; i < n; ++i) isaac_w16(buf + 2u * (uint32_t)i, t[i]);
    if ((uint32_t)n < cch) isaac_w16(buf + 2u * (uint32_t)n, 0);
    cpu->EAX = (uint32_t)n;
}

/* ---- message pump ---- */
void imp_user32__PeekMessageA(CpuState *restrict cpu) { imp_user32__PeekMessageW(cpu); }
void imp_user32__GetMessageW(CpuState *restrict cpu) {
    const uint32_t msg = isaac_arg(cpu, 0), hwnd = isaac_arg(cpu, 1), min = isaac_arg(cpu, 2), max = isaac_arg(cpu, 3);
    for (;;) {
        isaac_mac_pump_events();
        if (msgq_read_into(msg, hwnd, min, max, 1u)) { cpu->EAX = isaac_r32(msg + 4u) != 0x12u; return; }
        if (isaac_mac_headless()) { cpu->EAX = 0; return; }     /* nothing will ever come */
        isaac_mac_wait_events(UINT32_MAX);
    }
}
void imp_user32__GetMessageA(CpuState *restrict cpu) { imp_user32__GetMessageW(cpu); }
void imp_user32__DispatchMessageA(CpuState *restrict cpu) { imp_user32__DispatchMessageW(cpu); }
void imp_user32__WaitMessage(CpuState *restrict cpu) {
    if (!g_msgq_count) isaac_mac_wait_events(UINT32_MAX);
    cpu->EAX = 1;
}
void imp_user32__MsgWaitForMultipleObjects(CpuState *restrict cpu) {
    if (isaac_arg(cpu, 0)) isaac_log("[isaac][ui] MsgWaitForMultipleObjects: %u handles are not waited for", isaac_arg(cpu, 0));
    if (!g_msgq_count) isaac_mac_wait_events(isaac_arg(cpu, 3));
    cpu->EAX = g_msgq_count ? isaac_arg(cpu, 0) : 0x102u;       /* WAIT_OBJECT_0 + n : WAIT_TIMEOUT */
}
void imp_user32__GetMessageTime(CpuState *restrict cpu) { cpu->EAX = g_last_msg.time; }
void imp_user32__PostMessageW(CpuState *restrict cpu) {
    const uint32_t hwnd = isaac_arg(cpu, 0);
    cpu->EAX = win_find_hwnd(hwnd) >= 0;
    if (cpu->EAX) msgq_push_to(hwnd, isaac_arg(cpu, 1), isaac_arg(cpu, 2), isaac_arg(cpu, 3));
}
void imp_user32__SendMessageW(CpuState *restrict cpu) {
    const int i = win_find_hwnd(isaac_arg(cpu, 0));
    cpu->EAX = i < 0 ? 0u : win_send(cpu, i, isaac_arg(cpu, 1), isaac_arg(cpu, 2), isaac_arg(cpu, 3));
}
void imp_user32__SendMessageA(CpuState *restrict cpu) { imp_user32__SendMessageW(cpu); }
void imp_user32__DefWindowProcW(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_user32__DefWindowProcA(CpuState *restrict cpu) { cpu->EAX = 0; }

/* ---- windows ---- */
static void unregister_class(CpuState *restrict cpu, int wide) {
    char name[64];
    const char *c = win_class_of(isaac_arg(cpu, 0), wide, name, sizeof name);
    cpu->EAX = 0;
    for (int i = 0; c && i < g_wc_n; ++i)
        if (g_wc[i].name[0] && !strcmp(g_wc[i].name, c)) { g_wc[i].name[0] = 0; cpu->EAX = 1; return; }
}
void imp_user32__UnregisterClassA(CpuState *restrict cpu) { unregister_class(cpu, 0); }
void imp_user32__UnregisterClassW(CpuState *restrict cpu) { unregister_class(cpu, 1); }
void imp_user32__GetClassLongW(CpuState *restrict cpu) { cpu->EAX = 0; }

static void create_window(CpuState *restrict cpu, int wide) {
    static uint32_t next_hwnd = WIN_HWND_BASE;      /* never reused: a stale handle stays stale */
    char cls[64], title[256] = "";
    const char *c = win_class_of(isaac_arg(cpu, 1), wide, cls, sizeof cls);
    const uint32_t name = isaac_arg(cpu, 2), style = isaac_arg(cpu, 3);
    cpu->EAX = 0;
    if (!c || g_win_n >= WIN_HWND_MAX) return;
    if (name && wide) utf16_to_utf8(name, title, sizeof title);
    else if (name) isaac_guest_cstr(name, title, sizeof title, "window title");
    int k = -1;
    for (int i = 0; i < g_wc_n; ++i) if (!strcmp(g_wc[i].name, c)) { k = i; break; }
    if (k < 0) return;

    const uint32_t x = isaac_arg(cpu, 4), y = isaac_arg(cpu, 5), w = isaac_arg(cpu, 6), h = isaac_arg(cpu, 7);
    const mac_rect work = (screens(), g_scr[0].work);
    mac_rect r = { (int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h };
    if (w == CW_DEFAULT) { r.w = work.w * 2 / 3; r.h = work.h * 2 / 3; }
    if (x == CW_DEFAULT) { r.x = work.x + (work.w - r.w) / 2; r.y = work.y + (work.h - r.h) / 2; }

    const int i = g_win_n;
    memset(&g_win[i], 0, sizeof g_win[i]);
    g_win[i].hwnd = next_hwnd;
    g_win[i].style = style & ~WS_VISIBLE;
    g_win[i].ex_style = isaac_arg(cpu, 0);
    g_win[i].cls = k;
    g_win[i].x = (uint32_t)r.x; g_win[i].y = (uint32_t)r.y;
    g_win[i].w = (uint32_t)r.w; g_win[i].h = (uint32_t)r.h;
    if (!strcmp(c, "GLFW30") && game_window() < 0) {
        const int32_t t = caption_of(style);
        r.y += t; r.h -= t;
        if (r.w < 1) r.w = 1;
        if (r.h < 1) r.h = 1;
        if (!isaac_mac_window_open(title, r)) { isaac_log("[isaac][ui] the Cocoa window could not be created"); return; }
        g_win[i].game = 1;
        g_told_state = 0;
        isaac_mac_window_client(&g_told);
    }
    ++next_hwnd;
    ++g_win_n;
    if (g_win[i].game && (style & WS_VISIBLE)) isaac_mac_window_show(1);
    isaac_log("[isaac][ui] CreateWindowEx%c class=\"%s\" title=\"%s\" style=0x%08x client %dx%d at %d,%d -> hwnd 0x%08x%s",
              wide ? 'W' : 'A', c, title, style, r.w, r.h, r.x, r.y, g_win[i].hwnd, g_win[i].game ? "" : " (a record)");
    cpu->EAX = g_win[i].hwnd;
}
void imp_user32__CreateWindowExW(CpuState *restrict cpu) { create_window(cpu, 1); }
void imp_user32__CreateWindowExA(CpuState *restrict cpu) { create_window(cpu, 0); }
void imp_user32__DestroyWindow(CpuState *restrict cpu) {
    const uint32_t h = isaac_arg(cpu, 0);
    const int i = win_find_hwnd(h);
    cpu->EAX = 0;
    if (i < 0) return;
    if (g_win[i].game) isaac_mac_window_close();
    msgq_forget(h, 0);
    for (int p = 0; p < WIN_PROPS; ++p) if (g_props[p].live && g_props[p].hwnd == h) g_props[p].live = 0;
    g_win[i] = g_win[--g_win_n];
    cpu->EAX = 1;
}
static int game_arg(const CpuState *cpu) {           /* arg 0 if it is the Cocoa window, else -1 */
    const int i = win_find_hwnd(isaac_arg(cpu, 0));
    return i >= 0 && g_win[i].game ? i : -1;
}
void imp_user32__ShowWindow(CpuState *restrict cpu) {
    const int i = game_arg(cpu);
    const uint32_t cmd = isaac_arg(cpu, 1);
    cpu->EAX = 0;
    if (i < 0) return;
    const uint32_t was = (uint32_t)isaac_mac_window_visible();
    switch (cmd) {
    case 0: isaac_mac_window_show(0); break;                                 /* SW_HIDE */
    case 2: case 6: case 7: isaac_mac_window_iconify(1); break;              /* SW_*MINIMIZE* */
    default:
        if (isaac_mac_window_iconic()) isaac_mac_window_iconify(0);
        isaac_mac_window_show(1);
        if (cmd == 3u || (cmd == 9u && isaac_mac_window_zoomed())) isaac_mac_window_zoom(cmd == 3u);
        if (cmd != 4u && cmd != 8u) isaac_mac_window_activate();             /* not SW_SHOWNOACTIVATE, SW_SHOWNA */
    }
    tell_frame(cpu);
    cpu->EAX = was;
}
void imp_user32__IsWindow(CpuState *restrict cpu) { cpu->EAX = win_find_hwnd(isaac_arg(cpu, 0)) >= 0; }
void imp_user32__IsWindowVisible(CpuState *restrict cpu) { cpu->EAX = game_arg(cpu) >= 0 && isaac_mac_window_visible(); }
void imp_user32__IsIconic(CpuState *restrict cpu) { cpu->EAX = game_arg(cpu) >= 0 && isaac_mac_window_iconic(); }
void imp_user32__IsZoomed(CpuState *restrict cpu) { cpu->EAX = game_arg(cpu) >= 0 && isaac_mac_window_zoomed(); }
static void activate(CpuState *restrict cpu) {
    const int i = game_arg(cpu);
    if (i >= 0) isaac_mac_window_activate();
    cpu->EAX = i >= 0;
}
void imp_user32__BringWindowToTop(CpuState *restrict cpu) { activate(cpu); }
void imp_user32__SetForegroundWindow(CpuState *restrict cpu) { activate(cpu); }
void imp_user32__SetFocus(CpuState *restrict cpu) {
    const uint32_t before = isaac_input_focused_hwnd();
    activate(cpu);
    cpu->EAX = before;
}
void imp_user32__FlashWindow(CpuState *restrict cpu) { isaac_mac_window_flash(); cpu->EAX = 1; }
void imp_user32__SetWindowTextW(CpuState *restrict cpu) {
    char t[256];
    utf16_to_utf8(isaac_arg(cpu, 1), t, sizeof t);
    if (game_arg(cpu) >= 0) isaac_mac_window_title(t);
    cpu->EAX = 1;
}
static void style_long(CpuState *restrict cpu, int set) {
    const int i = win_find_hwnd(isaac_arg(cpu, 0)), index = (int)isaac_arg(cpu, 1);
    cpu->EAX = 0;
    if (i < 0) return;
    if (index != -16 && index != -20) {              /* GWL_STYLE, GWL_EXSTYLE */
        isaac_log("[isaac][ui] Get/SetWindowLong index %d is not implemented", index);
        return;
    }
    uint32_t *v = index == -16 ? &g_win[i].style : &g_win[i].ex_style;
    cpu->EAX = *v;
    if (index == -16 && g_win[i].game)
        cpu->EAX |= (isaac_mac_window_visible() ? WS_VISIBLE : 0u) | (isaac_mac_window_iconic() ? WS_MINIMIZE : 0u)
                  | (isaac_mac_window_zoomed() ? WS_MAXIMIZE : 0u);
    if (set) *v = index == -16 ? isaac_arg(cpu, 2) & ~(WS_VISIBLE | WS_MINIMIZE | WS_MAXIMIZE) : isaac_arg(cpu, 2);
}
void imp_user32__GetWindowLongA(CpuState *restrict cpu) { style_long(cpu, 0); }
void imp_user32__GetWindowLongW(CpuState *restrict cpu) { style_long(cpu, 0); }
void imp_user32__SetWindowLongA(CpuState *restrict cpu) { style_long(cpu, 1); }
void imp_user32__SetWindowLongW(CpuState *restrict cpu) { style_long(cpu, 1); }
void imp_user32__AdjustWindowRectEx(CpuState *restrict cpu) {
    const uint32_t r = isaac_arg(cpu, 0);
    cpu->EAX = isaac_is_guest_range(r, 16u);
    if (cpu->EAX) isaac_w32(r + 4u, isaac_r32(r + 4u) - (uint32_t)caption_of(isaac_arg(cpu, 1)));
}
/* Put the window's outer rectangle at r. A captionless one that covers its
 * display is a request for full screen (the game asks for one pixel more). */
static void set_outer(const CpuState *cpu, int i, mac_rect r) {
    g_win[i].x = (uint32_t)r.x; g_win[i].y = (uint32_t)r.y;
    g_win[i].w = (uint32_t)r.w; g_win[i].h = (uint32_t)r.h;
    if (!g_win[i].game) return;
    const int32_t t = caption_of(g_win[i].style);
    r.y += t; r.h -= t;
    if (r.w < 1) r.w = 1;
    if (r.h < 1) r.h = 1;
    const mac_rect b = g_scr[screen_of(r)].bounds;
    const int covers = r.x <= b.x && r.y <= b.y && r.x + r.w >= b.x + b.w && r.y + r.h >= b.y + b.h;
    isaac_mac_window_place(r, (g_win[i].style & WS_POPUP) && covers);
    tell_frame(cpu);
}
void imp_user32__SetWindowPos(CpuState *restrict cpu) {
    const int i = win_find_hwnd(isaac_arg(cpu, 0));
    const uint32_t flags = isaac_arg(cpu, 6);
    cpu->EAX = 0;
    if (i < 0) return;
    if ((flags & 3u) != 3u) {                        /* not SWP_NOSIZE | SWP_NOMOVE */
        mac_rect r = win_outer(i);
        if (!(flags & 2u)) { r.x = (int32_t)isaac_arg(cpu, 2); r.y = (int32_t)isaac_arg(cpu, 3); }
        if (!(flags & 1u)) { r.w = (int32_t)isaac_arg(cpu, 4); r.h = (int32_t)isaac_arg(cpu, 5); }
        set_outer(cpu, i, r);
    }
    if (g_win[i].game && (flags & 0xC0u)) isaac_mac_window_show((flags & 0x40u) != 0);
    cpu->EAX = 1;
}
void imp_user32__MoveWindow(CpuState *restrict cpu) {
    const int i = win_find_hwnd(isaac_arg(cpu, 0));
    cpu->EAX = i >= 0;
    if (i >= 0) set_outer(cpu, i, (mac_rect){ (int32_t)isaac_arg(cpu, 1), (int32_t)isaac_arg(cpu, 2),
                                              (int32_t)isaac_arg(cpu, 3), (int32_t)isaac_arg(cpu, 4) });
}
/* WINDOWPLACEMENT: length, flags, showCmd, ptMin, ptMax, rcNormalPosition */
void imp_user32__GetWindowPlacement(CpuState *restrict cpu) {
    const int i = win_find_hwnd(isaac_arg(cpu, 0));
    const uint32_t p = isaac_arg(cpu, 1);
    cpu->EAX = 0;
    if (i < 0 || !isaac_is_guest_range(p, 44u)) return;
    for (uint32_t o = 4; o < 44u; o += 4u) isaac_w32(p + o, 0);
    isaac_w32(p, 44u);
    isaac_w32(p + 8u, !g_win[i].game ? 1u : isaac_mac_window_iconic() ? 2u : isaac_mac_window_zoomed() ? 3u : 1u);
    put_rect(p + 28u, win_outer(i));
    cpu->EAX = 1;
}
void imp_user32__SetWindowPlacement(CpuState *restrict cpu) {
    const int i = win_find_hwnd(isaac_arg(cpu, 0));
    const uint32_t p = isaac_arg(cpu, 1);
    cpu->EAX = 0;
    if (i < 0 || !isaac_is_guest_range(p, 44u)) return;
    set_outer(cpu, i, get_rect(p + 28u));
    if (g_win[i].game) {
        const uint32_t show = isaac_r32(p + 8u);
        isaac_mac_window_show(show != 0);
        if (show == 3u) isaac_mac_window_zoom(1);
        tell_frame(cpu);
    }
    cpu->EAX = 1;
}
static void window_rect(CpuState *restrict cpu, int client) {
    const int i = win_find_hwnd(isaac_arg(cpu, 0));
    const uint32_t out = isaac_arg(cpu, 1);
    cpu->EAX = i >= 0 && isaac_is_guest_range(out, 16u);
    if (!cpu->EAX) return;
    mac_rect r = client ? win_client(i) : win_outer(i);
    if (client) r.x = r.y = 0;
    put_rect(out, r);
}
void imp_user32__GetWindowRect(CpuState *restrict cpu) { window_rect(cpu, 0); }
void imp_user32__GetClientRect(CpuState *restrict cpu) { window_rect(cpu, 1); }
static void translate_point(CpuState *restrict cpu, int sign) {
    const int i = win_find_hwnd(isaac_arg(cpu, 0));
    const uint32_t p = isaac_arg(cpu, 1);
    cpu->EAX = i >= 0 && isaac_is_guest_range(p, 8u);
    if (!cpu->EAX) return;
    const mac_rect c = win_client(i);
    isaac_w32(p, isaac_r32(p) + (uint32_t)(sign * c.x));
    isaac_w32(p + 4u, isaac_r32(p + 4u) + (uint32_t)(sign * c.y));
}
void imp_user32__ClientToScreen(CpuState *restrict cpu) { translate_point(cpu, 1); }
void imp_user32__ScreenToClient(CpuState *restrict cpu) { translate_point(cpu, -1); }
void imp_user32__WindowFromPoint(CpuState *restrict cpu) {
    cpu->EAX = isaac_mac_window_at((int32_t)isaac_arg(cpu, 0), (int32_t)isaac_arg(cpu, 1)) ? main_hwnd() : 0u;
}
void imp_user32__PtInRect(CpuState *restrict cpu) {
    const uint32_t p = isaac_arg(cpu, 0);
    cpu->EAX = 0;
    if (!isaac_is_guest_range(p, 16u)) return;
    const mac_rect r = get_rect(p);
    const int32_t x = (int32_t)isaac_arg(cpu, 1), y = (int32_t)isaac_arg(cpu, 2);
    cpu->EAX = x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

/* ---- monitors ---- */
void imp_user32__MonitorFromWindow(CpuState *restrict cpu) {
    const int i = win_find_hwnd(isaac_arg(cpu, 0));
    cpu->EAX = HMON_BASE + (i < 0 ? 0u : screen_of(win_outer(i)));
}
void imp_user32__EnumDisplayMonitors(CpuState *restrict cpu) {
    const uint32_t proc = isaac_arg(cpu, 2), data = isaac_arg(cpu, 3);
    const uint32_t rc = isaac_guest_alloc(16u);
    cpu->EAX = 0;
    if (!rc) return;
    uint32_t go = 1;
    for (unsigned i = 0; go && i < screens(); ++i) {
        put_rect(rc, g_scr[i].bounds);
        const uint32_t args[4] = { HMON_BASE + i, 0, rc, data };
        go = isaac_guest_callv(cpu, proc, 0, 4, args);
    }
    isaac_guest_free(rc);
    cpu->EAX = go != 0;
}
void imp_user32__GetMonitorInfoW(CpuState *restrict cpu) {
    const uint32_t k = isaac_arg(cpu, 0) - HMON_BASE, mi = isaac_arg(cpu, 1);
    cpu->EAX = 0;
    if (k >= screens() || !isaac_is_guest_range(mi, 40u)) return;
    put_rect(mi + 4u, g_scr[k].bounds);
    put_rect(mi + 20u, g_scr[k].work);
    isaac_w32(mi + 36u, k == 0);                     /* MONITORINFOF_PRIMARY */
    if (isaac_r32(mi) >= 104u) {                     /* MONITORINFOEXW */
        char name[32];
        snprintf(name, sizeof name, "\\\\.\\DISPLAY%u", k + 1u);
        put_wstr(mi + 40u, name, 32);
    }
    cpu->EAX = 1;
}
/* DISPLAY_DEVICEW and DEVMODEW: the layouts are described above put_wstr. */
void imp_user32__EnumDisplayDevicesW(CpuState *restrict cpu) {
    const uint32_t dev = isaac_arg(cpu, 0), idx = isaac_arg(cpu, 1), out = isaac_arg(cpu, 2);
    const int k = dev ? screen_named(dev) : idx < screens() ? (int)idx : -1;
    char name[48];
    cpu->EAX = 0;
    if (k < 0 || (dev && idx) || !isaac_is_guest_range(out, 840u)) return;
    for (uint32_t i = 4; i < 840u; i += 4) isaac_w32(out + i, 0);
    snprintf(name, sizeof name, dev ? "\\\\.\\DISPLAY%d\\Monitor0" : "\\\\.\\DISPLAY%d", k + 1);
    put_wstr(out + 4u, name, 32);
    put_wstr(out + 68u, dev ? g_scr[k].name : "Apple GPU", 128);
    isaac_w32(out + 324u, dev ? 0x3u : 0x1u | (k == 0 ? 0x4u : 0u));    /* ACTIVE, ATTACHED; PRIMARY */
    cpu->EAX = 1;
}
static void enum_settings(CpuState *restrict cpu) {
    const uint32_t mode = isaac_arg(cpu, 1), dm = isaac_arg(cpu, 2);
    const int k = screen_named(isaac_arg(cpu, 0));
    cpu->EAX = 0;
    if (k < 0 || !isaac_is_guest_range(dm, 220u)) return;
    const uint32_t i = mode >= 0xFFFFFFFEu ? 0u : mode;                 /* ENUM_CURRENT / REGISTRY_SETTINGS */
    if (i >= modes((unsigned)k)) return;
    char name[32];
    for (uint32_t o = 0; o < 220u; o += 4) isaac_w32(dm + o, 0);
    snprintf(name, sizeof name, "\\\\.\\DISPLAY%d", k + 1);
    put_wstr(dm, name, 32);
    isaac_w16(dm + 64u, 0x0401);
    isaac_w16(dm + 66u, 0x0401);
    isaac_w16(dm + 68u, 220);
    isaac_w32(dm + 72u, 0x5C0020u);          /* POSITION BITSPERPEL PELSWIDTH PELSHEIGHT DISPLAYFREQUENCY */
    isaac_w32(dm + 76u, (uint32_t)g_scr[k].bounds.x);
    isaac_w32(dm + 80u, (uint32_t)g_scr[k].bounds.y);
    isaac_w32(dm + 168u, 32);
    isaac_w32(dm + 172u, g_modes[i].w);
    isaac_w32(dm + 176u, g_modes[i].h);
    isaac_w32(dm + 184u, g_modes[i].hz);
    cpu->EAX = 1;
}
void imp_user32__EnumDisplaySettingsW(CpuState *restrict cpu) { enum_settings(cpu); }
void imp_user32__EnumDisplaySettingsExW(CpuState *restrict cpu) { enum_settings(cpu); }
/* The display is never switched: a full-screen window has all of it, and the
 * game asks for the current mode. Anything else is refused, aloud. */
void imp_user32__ChangeDisplaySettingsExW(CpuState *restrict cpu) {
    const uint32_t dm = isaac_arg(cpu, 1);
    const int k = screen_named(isaac_arg(cpu, 0));
    cpu->EAX = 0;                            /* DISP_CHANGE_SUCCESSFUL */
    if (!dm) return;
    if (k >= 0 && isaac_is_guest_range(dm, 220u) && modes((unsigned)k)
        && isaac_r32(dm + 172u) == g_modes[0].w && isaac_r32(dm + 176u) == g_modes[0].h) return;
    isaac_log("[isaac][ui] ChangeDisplaySettingsExW: the display mode is not changed on macOS");
    cpu->EAX = (uint32_t)-2;                 /* DISP_CHANGE_BADMODE */
}
void imp_user32__GetSystemMetrics(CpuState *restrict cpu) {
    const unsigned n = screens();
    const mac_rect b = g_scr[0].bounds, w = g_scr[0].work;
    int32_t l = b.x, t = b.y, r = b.x + b.w, d = b.y + b.h;
    for (unsigned i = 1; i < n; ++i) {
        const mac_rect s = g_scr[i].bounds;
        if (s.x < l) l = s.x;
        if (s.y < t) t = s.y;
        if (s.x + s.w > r) r = s.x + s.w;
        if (s.y + s.h > d) d = s.y + s.h;
    }
    const int32_t k = (int32_t)(g_scr[0].dpi / 96u);
    int32_t v = 0;
    switch (isaac_arg(cpu, 0)) {
    case 0:  v = b.w; break;                 /* SM_CXSCREEN */
    case 1:  v = b.h; break;
    case 4:  v = isaac_mac_titlebar(); break;/* SM_CYCAPTION */
    case 11: case 12: case 13: case 14: v = 32 * k; break;      /* icon, cursor */
    case 16: v = w.w; break;                 /* SM_CXFULLSCREEN */
    case 17: v = w.h - isaac_mac_titlebar(); break;
    case 19: case 75: case 91: v = 1; break; /* mouse, wheel, horizontal wheel */
    case 43: v = 5; break;                   /* SM_CMOUSEBUTTONS */
    case 49: case 50: v = 16 * k; break;     /* small icon */
    case 76: v = l; break;                   /* SM_*VIRTUALSCREEN */
    case 77: v = t; break;
    case 78: v = r - l; break;
    case 79: v = d - t; break;
    case 80: v = (int32_t)n; break;          /* SM_CMONITORS */
    default: break;                          /* frames have no width; no remote session */
    }
    cpu->EAX = (uint32_t)v;
}

/* ---- device contexts ---- */
void imp_user32__GetDC(CpuState *restrict cpu) {
    const uint32_t h = isaac_arg(cpu, 0);
    cpu->EAX = !h ? DC_SCREEN : win_find_hwnd(h) >= 0 ? DC_WINDOW | (h & 0x7FFFu) : 0u;
}
void imp_user32__ReleaseDC(CpuState *restrict cpu) { cpu->EAX = 1; }
int isaac_win_dc_is_game(uint32_t dc) {
    const int i = game_window();
    return i >= 0 && dc == (DC_WINDOW | (g_win[i].hwnd & 0x7FFFu));
}
void imp_gdi32__CreateDCW(CpuState *restrict cpu) {
    const int k = screen_named(isaac_arg(cpu, 1));
    cpu->EAX = k < 0 ? 0u : DC_SCREEN + (uint32_t)k;
}
void imp_gdi32__DeleteDC(CpuState *restrict cpu) { cpu->EAX = 1; }
void imp_gdi32__DeleteObject(CpuState *restrict cpu) { cpu->EAX = 1; }
void imp_gdi32__GetDeviceCaps(CpuState *restrict cpu) {
    const uint32_t dc = isaac_arg(cpu, 0);
    const unsigned n = screens();
    const mac_screen *s = &g_scr[dc >= DC_SCREEN && dc < DC_SCREEN + n ? dc - DC_SCREEN : 0];
    switch (isaac_arg(cpu, 1)) {
    case 4:   cpu->EAX = s->mm_w; break;                /* HORZSIZE, VERTSIZE */
    case 6:   cpu->EAX = s->mm_h; break;
    case 8:   case 118: cpu->EAX = (uint32_t)s->bounds.w; break;
    case 10:  case 117: cpu->EAX = (uint32_t)s->bounds.h; break;
    case 12:  cpu->EAX = 32; break;                     /* BITSPIXEL */
    case 14:  cpu->EAX = 1; break;                      /* PLANES */
    case 88:  case 90: cpu->EAX = s->dpi; break;        /* LOGPIXELSX/Y */
    case 116: cpu->EAX = s->hz; break;                  /* VREFRESH */
    default:  cpu->EAX = 0; break;
    }
}
/* The game's gamma is a shader; the display's own ramp stays the user's. */
void imp_gdi32__GetDeviceGammaRamp(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_gdi32__SetDeviceGammaRamp(CpuState *restrict cpu) {
    isaac_log("[isaac][ui] SetDeviceGammaRamp is not implemented");
    cpu->EAX = 0;
}
/* Only GLFW's glfwCreateCursor, glfwSetWindowIcon and transparent windows
 * come here, and the game calls none of them. */
static void no_gdi(CpuState *restrict cpu, const char *name) {
    isaac_log("[isaac][ui] %s is not implemented (custom cursors and icons, transparency)", name);
    cpu->EAX = 0;
}
void imp_gdi32__CreateDIBSection(CpuState *restrict cpu) { no_gdi(cpu, "CreateDIBSection"); }
void imp_gdi32__CreateBitmap(CpuState *restrict cpu) { no_gdi(cpu, "CreateBitmap"); }
void imp_gdi32__CreateRectRgn(CpuState *restrict cpu) { no_gdi(cpu, "CreateRectRgn"); }
void imp_user32__CreateIconIndirect(CpuState *restrict cpu) { no_gdi(cpu, "CreateIconIndirect"); }

/* ---- cursor ---- */
void imp_user32__LoadCursorW(CpuState *restrict cpu) {
    const uint32_t id = isaac_arg(cpu, 1);
    cpu->EAX = id < 0x10000u ? CURSOR_TOKEN | id : ICON_TOKEN;
}
void imp_user32__LoadImageW(CpuState *restrict cpu) {
    const uint32_t id = isaac_arg(cpu, 1);
    cpu->EAX = isaac_arg(cpu, 2) == 2u && id < 0x10000u ? CURSOR_TOKEN | id : ICON_TOKEN;     /* IMAGE_CURSOR */
}
void imp_user32__DestroyIcon(CpuState *restrict cpu) { cpu->EAX = 1; }
void imp_user32__SetCursor(CpuState *restrict cpu) {
    static uint32_t current = CURSOR_TOKEN | 32512u;
    const uint32_t c = isaac_arg(cpu, 0);
    cpu->EAX = current;
    current = c;
    int shape = MAC_CURSOR_ARROW;
    if (!c) shape = MAC_CURSOR_NONE;
    else switch (c & 0xFFFFu) {
    case 32513: shape = MAC_CURSOR_IBEAM; break;
    case 32515: shape = MAC_CURSOR_CROSS; break;
    case 32649: shape = MAC_CURSOR_HAND; break;
    case 32644: shape = MAC_CURSOR_SIZE_EW; break;
    case 32645: shape = MAC_CURSOR_SIZE_NS; break;
    default: break;
    }
    isaac_mac_cursor_shape(shape);
}
void imp_user32__GetCursorPos(CpuState *restrict cpu) {
    const uint32_t p = isaac_arg(cpu, 0);
    int32_t x, y;
    cpu->EAX = isaac_is_guest_range(p, 8u);
    if (!cpu->EAX) return;
    isaac_mac_cursor_pos(&x, &y);
    isaac_w32(p, (uint32_t)x);
    isaac_w32(p + 4u, (uint32_t)y);
}
void imp_user32__SetCursorPos(CpuState *restrict cpu) {
    const int32_t x = (int32_t)isaac_arg(cpu, 0), y = (int32_t)isaac_arg(cpu, 1);
    isaac_mac_cursor_warp(x, y);
    /* Windows reports the move; macOS does not */
    mac_rect c;
    isaac_mac_window_client(&c);
    if (x >= c.x && x < c.x + c.w && y >= c.y && y < c.y + c.h) isaac_input_mouse_move(x - c.x, y - c.y);
    cpu->EAX = 1;
}
void imp_user32__ClipCursor(CpuState *restrict cpu) {
    const uint32_t p = isaac_arg(cpu, 0);
    if (p && isaac_is_guest_range(p, 16u)) {
        const mac_rect r = get_rect(p);
        isaac_mac_cursor_clip(&r);
    } else isaac_mac_cursor_clip(NULL);
    cpu->EAX = 1;
}

/* ---- clipboard ---- */
/* Handles are GlobalAlloc's, which are plain guest pointers. The block handed
 * out by GetClipboardData belongs to the clipboard until the next request. */
#define CF_TEXT        1u
#define CF_UNICODETEXT 13u
static uint32_t g_clip_block;
void imp_user32__OpenClipboard(CpuState *restrict cpu) { cpu->EAX = 1; }
void imp_user32__CloseClipboard(CpuState *restrict cpu) { cpu->EAX = 1; }
void imp_user32__EmptyClipboard(CpuState *restrict cpu) { cpu->EAX = 1; }    /* SetClipboardData replaces */
void imp_user32__GetClipboardData(CpuState *restrict cpu) {
    const uint32_t format = isaac_arg(cpu, 0);
    cpu->EAX = 0;
    if (format != CF_TEXT && format != CF_UNICODETEXT) return;
    char *s = isaac_mac_clipboard_get();
    if (!s) return;
    const size_t len = strlen(s);                    /* UTF-16 never has more units than UTF-8 bytes */
    if (len < 1u << 24) {
        if (g_clip_block) isaac_guest_free(g_clip_block);
        g_clip_block = isaac_guest_alloc(2u * (uint32_t)len + 2u);
    }
    if (len < 1u << 24 && g_clip_block) {
        uint32_t o = g_clip_block;
        for (const char *p = s; *p; ) {
            const uint32_t c = utf8_next(&p);
            if (format == CF_TEXT) { *(uint8_t *)isaac_g(o) = c < 0x100u ? (uint8_t)c : '?'; ++o; }
            else if (c < 0x10000u) { isaac_w16(o, (uint16_t)c); o += 2u; }
            else {
                isaac_w16(o, (uint16_t)(0xD7C0u + (c >> 10)));
                isaac_w16(o + 2u, (uint16_t)(0xDC00u | (c & 0x3FFu)));
                o += 4u;
            }
        }
        if (format == CF_TEXT) *(uint8_t *)isaac_g(o) = 0; else isaac_w16(o, 0);
        cpu->EAX = g_clip_block;
    }
    free(s);
}
void imp_user32__SetClipboardData(CpuState *restrict cpu) {
    const uint32_t format = isaac_arg(cpu, 0), h = isaac_arg(cpu, 1);
    cpu->EAX = 0;
    if (format != CF_UNICODETEXT || !isaac_is_guest_range(h, 2u)) {
        isaac_log("[isaac][ui] SetClipboardData: format %u is not implemented", format);
        return;
    }
    size_t units = 0;
    while (isaac_is_guest_range(h + 2u * (uint32_t)units, 2u) && isaac_r16(h + 2u * (uint32_t)units)) ++units;
    char *s = malloc(3u * units + 2u);
    if (!s) return;
    utf16_to_utf8(h, s, 3u * units + 2u);
    if (isaac_mac_clipboard_set(s)) {
        isaac_guest_free(h);                         /* the clipboard owns it now, and has copied it */
        cpu->EAX = h;
    }
    free(s);
}

/* ---- shell32: files are never dropped on the window ---- */
void imp_shell32__DragAcceptFiles(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_shell32__DragQueryFileW(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_shell32__DragQueryPoint(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_shell32__DragFinish(CpuState *restrict cpu) { cpu->EAX = 0; }
#endif /* ISAAC_NATIVE */
