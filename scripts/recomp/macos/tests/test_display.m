/* test_display.m -- drives the window, GL, input and gamepad shims the way the
 * exe's GLFW 3.4 and libepoxy do, on a real (briefly shown) window.
 *
 *   test_display.sh [--fullscreen]     builds and runs it
 *
 * argv: <dir with the game's shaders> <dir for screenshots> [--fullscreen]
 * The "guest" is a few megabytes of the guest range; its code is C functions
 * behind tokens. The caller's stack is checked after every call through one, so
 * a wrong purge fails here rather than in the game. */
#import <Cocoa/Cocoa.h>
#import <Carbon/Carbon.h>
#import <GameController/GameController.h>
#import <ImageIO/ImageIO.h>
#import <OpenGL/gl.h>
#import <objc/runtime.h>

#include <math.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <time.h>

#include "isaac_host.h"
#include "mac_display.h"
#include "shim_decls.h"

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

extern uint32_t isaac_input_focused_hwnd(void);

/* ------------------------------------------------------------- the guest ---- */
#define RAM_VA    0x10000000u
#define RAM_SIZE  0x02000000u
#define STACK_TOP 0x02000000u
static CpuState g_cpu;
static uint32_t g_brk = RAM_VA;
static int g_failed, g_checks, g_verbose;
static unsigned g_pumps, g_slices;

static void check(int ok, const char *fmt, ...) {
    ++g_checks;
    if (ok && !g_verbose) return;
    if (!ok) ++g_failed;
    va_list ap;
    va_start(ap, fmt);
    printf("%s ", ok ? "  ok  " : "FAILED");
    vprintf(fmt, ap);
    putchar('\n');
    va_end(ap);
}
uint32_t isaac_guest_alloc(uint32_t n) {
    const uint32_t p = g_brk;
    g_brk += (n + 15u) & ~15u;
    return p;
}
void isaac_guest_free(uint32_t p) { (void)p; }
void isaac_log(const char *fmt, ...) {
    if (!g_verbose) return;
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    putchar('\n');
    va_end(ap);
}
double emscripten_get_now(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }
void isaac_audio_clock_seed(double now) { (void)now; }
void isaac_audio_clock_invalidate(void) {}
void isaac_audio_pump(const CpuState *cpu) { (void)cpu; ++g_pumps; }
void isaac_threads_slice(CpuState *restrict cpu) { (void)cpu; ++g_slices; }
void isaac_threads_progress(void) {}

static struct { const char *name; isaac_shim_fn fn; uint16_t purge; } g_tok[256];
static unsigned g_tok_n;
uint32_t isaac_native_token(const char *name, isaac_shim_fn fn, uint16_t purge) {
    unsigned i = 0;
    while (i < g_tok_n && strcmp(g_tok[i].name, name)) ++i;
    if (i == g_tok_n) { g_tok[i].name = name; g_tok[i].fn = fn; g_tok[i].purge = purge; ++g_tok_n; }
    return ISAAC_NTOKEN_BASE + 16u * i;
}
isaac_import isaac_imports[] = {
    { "opengl32.dll", "glClear", 0, ISAAC_SHIM_BASE, 4, 1, 0, 0, imp_opengl32__glClear },
    { "dinput8.dll", "IDirectInput8A_EnumDevices", 0, ISAAC_SHIM_BASE + 16u, 20, 1, 0, 0, NULL },
};
const unsigned isaac_import_count = 2;

/* call(shim, args...) with a fresh frame; EAX */
static uint32_t callv(isaac_shim_fn fn, unsigned n, const uint32_t *a) {
    CpuState c = g_cpu;
    c.ESP -= 4u * (n + 1u);
    isaac_w32(c.ESP, 0xDEAD0000u);
    for (unsigned i = 0; i < n; ++i) isaac_w32(c.ESP + 4u + 4u * i, a[i]);
    const uint32_t esp = c.ESP;
    fn(&c);
    if (c.ESP != esp) check(0, "a shim moved ESP");
    return c.EAX;
}
#define ARGS(...) (sizeof((uint32_t[]){ 0, ##__VA_ARGS__ }) / 4u - 1u), ((uint32_t[]){ 0, ##__VA_ARGS__ } + 1)
#define U32(name, ...)  callv(imp_user32__##name, ARGS(__VA_ARGS__))
#define G32(name, ...)  callv(imp_gdi32__##name, ARGS(__VA_ARGS__))
#define WGL(name, ...)  callv(imp_opengl32__##name, ARGS(__VA_ARGS__))
static uint32_t call_token(uint32_t va, unsigned n, const uint32_t *a) {
    const uint32_t i = (va - ISAAC_NTOKEN_BASE) / 16u;
    if (va < ISAAC_NTOKEN_BASE || i >= g_tok_n) { check(0, "call to 0x%08x, which is no token", va); return 0; }
    if (g_tok[i].purge != 4u * n) check(0, "%s purges %u bytes, its caller pushed %u", g_tok[i].name, g_tok[i].purge, 4u * n);
    return callv(g_tok[i].fn, n, a);
}
uint32_t isaac_guest_callv(const isaac_cpu *cpu, uint32_t fn, uint32_t ecx, unsigned n, const uint32_t *a) {
    (void)cpu; (void)ecx;
    CpuState keep = g_cpu;
    g_cpu.ESP -= 0x1000u;
    const uint32_t r = call_token(fn, n, a);
    g_cpu = keep;
    return r;
}
void isaac_guest_call(uint32_t va, isaac_cpu *cpu) {
    uint32_t a[4];
    for (unsigned i = 0; i < 4; ++i) a[i] = isaac_arg(cpu, i);
    cpu->EAX = isaac_guest_callv(cpu, va, 0, 4, a);
}

static uint32_t str8(const char *s) {
    const uint32_t p = isaac_guest_alloc((uint32_t)strlen(s) + 1u);
    strcpy(isaac_g(p), s);
    return p;
}
static uint32_t str16(NSString *s) {
    const uint32_t p = isaac_guest_alloc(2u * (uint32_t)s.length + 2u);
    [s getCharacters:isaac_g(p) range:NSMakeRange(0, s.length)];
    isaac_w16(p + 2u * (uint32_t)s.length, 0);
    return p;
}
static uint32_t words(unsigned n, const uint32_t *w) {
    const uint32_t p = isaac_guest_alloc(4u * n);
    memcpy(isaac_g(p), w, 4u * n);
    return p;
}
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
/* pixels a point: ISAAC_HIDPI=0 makes it one everywhere */
static double scale_of(double backing) { const char *e = getenv("ISAAC_HIDPI"); return e && *e == '0' ? 1.0 : backing; }

/* ------------------------------------------------------- the guest's code ---- */
typedef struct { uint32_t hwnd, message, wParam, lParam; int sent; } seen;
static seen g_seen[512];
static unsigned g_seen_n;
static int g_dispatching;
static void wndproc(CpuState *restrict cpu) {
    if (g_seen_n < 512)
        g_seen[g_seen_n++] = (seen){ isaac_arg(cpu, 0), isaac_arg(cpu, 1), isaac_arg(cpu, 2), isaac_arg(cpu, 3), !g_dispatching };
    cpu->EAX = 0;
}
static uint32_t g_monitors, g_monitor_rect[4];
static void monitor_proc(CpuState *restrict cpu) {
    if (!g_monitors) for (unsigned i = 0; i < 4; ++i) g_monitor_rect[i] = isaac_r32(isaac_arg(cpu, 2) + 4u * i);
    ++g_monitors;
    if (isaac_arg(cpu, 3) != 0x1234u) check(0, "EnumDisplayMonitors lost its LPARAM");
    cpu->EAX = 1;
}
/* glfwPollEvents */
static void poll_events(void) {
    const uint32_t msg = isaac_guest_alloc(28u);
    while (U32(PeekMessageW, msg, 0, 0, 0, 1)) {
        U32(TranslateMessage, msg);
        g_dispatching = 1;
        U32(DispatchMessageW, msg);
        g_dispatching = 0;
    }
}
static void poll_for(double ms) {
    const double end = emscripten_get_now() + ms;
    do { poll_events(); usleep(2000); } while (emscripten_get_now() < end);
}
static const seen *find_seen(uint32_t message) {
    for (unsigned i = g_seen_n; i-- > 0; ) if (g_seen[i].message == message) return &g_seen[i];
    return NULL;
}

/* ---------------------------------------------------------------- helpers ---- */
#define STYLE 0x02CF0000u | 0x04000000u     /* WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_OVERLAPPEDWINDOW */
static uint32_t g_hwnd, g_helper;
static uint32_t reg_class(NSString *name, isaac_shim_fn proc) {
    uint32_t wc[12] = { 48, 0x23, isaac_native_token(name.UTF8String, proc, 16), 0, 0, ISAAC_IMAGE_BASE, 0, 0, 0, 0, str16(name), 0 };
    return U32(RegisterClassExW, words(12, wc));
}
static uint32_t gl_proc(const char *name) { return WGL(wglGetProcAddress, str8(name)); }
#define GLC(name, ...)  call_token(gl_proc(#name), ARGS(__VA_ARGS__))
static uint32_t shader(uint32_t type, NSString *path) {
    NSString *s = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:NULL];
    if (!s) { check(0, "cannot read %s", path.UTF8String); return 0; }
    const uint32_t sh = GLC(glCreateShader, type), ok = isaac_guest_alloc(4);
    GLC(glShaderSource, sh, 1, words(1, (uint32_t[]){ str8(s.UTF8String) }), 0);
    GLC(glCompileShader, sh);
    GLC(glGetShaderiv, sh, 0x8B81, ok);
    if (!isaac_r32(ok)) {
        const uint32_t log = isaac_guest_alloc(1024);
        GLC(glGetShaderInfoLog, sh, 1024, 0, log);
        check(0, "%s: %s", path.lastPathComponent.UTF8String, (char *)isaac_g(log));
    } else check(1, "%s compiles", path.lastPathComponent.UTF8String);
    return sh;
}
static uint32_t link_program(uint32_t vs, uint32_t fs, const char *what) {
    const uint32_t p = GLC(glCreateProgram), ok = isaac_guest_alloc(4);
    GLC(glAttachShader, p, vs);
    GLC(glAttachShader, p, fs);
    GLC(glLinkProgram, p);
    GLC(glGetProgramiv, p, 0x8B82, ok);
    if (!isaac_r32(ok)) {
        const uint32_t log = isaac_guest_alloc(1024);
        GLC(glGetProgramInfoLog, p, 1024, 0, log);
        check(0, "link %s: %s", what, (char *)isaac_g(log));
    } else check(1, "%s links", what);
    return p;
}
static uint32_t uniform(uint32_t p, const char *n) { return GLC(glGetUniformLocation, p, str8(n)); }
/* one vertex: Position xyz, Color rgba, TexCoord uv: 36 bytes, as the game packs them */
static void put_quad(float *v, float x, float y, float w, float h, const float c[4]) {
    for (int i = 0; i < 4; ++i, v += 9) {
        const float s = i & 1, t = i >> 1;
        v[0] = x + s * w; v[1] = y + t * h; v[2] = 0;
        memcpy(v + 3, c, 16);
        v[7] = s; v[8] = t;
    }
}
static void draw_quads(uint32_t prog, uint32_t verts, uint32_t idx, unsigned quads) {
    static const struct { const char *name; unsigned size; } at[3] = { { "Position", 3 }, { "Color", 4 }, { "TexCoord", 2 } };
    uint32_t loc[3], off = 0;
    for (int i = 0; i < 3; ++i) {
        loc[i] = GLC(glGetAttribLocation, prog, str8(at[i].name));
        GLC(glEnableVertexAttribArray, loc[i]);
        GLC(glVertexAttribPointer, loc[i], at[i].size, 0x1406, 0, 36, verts + off);
        off += 4u * at[i].size;
    }
    GLC(glDrawElements, 4, 6u * quads, 0x1403, idx);
    for (int i = 0; i < 3; ++i) GLC(glDisableVertexAttribArray, loc[i]);
}
static void ortho(uint32_t prog, float w, float h) {
    float m[16] = { 2 / w, 0, 0, 0, 0, -2 / h, 0, 0, 0, 0, 1, 0, -1, 1, 0, 1 };
    GLC(glUniformMatrix4fv, uniform(prog, "ProjectionMatrix"), 1, 0, words(16, (uint32_t *)m));
}
typedef struct { size_t w, h; NSData *px; } image;
static image load_png(NSString *path) {
    image r = { 0 };
    CGImageSourceRef s = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:path], NULL);
    CGImageRef i = s ? CGImageSourceCreateImageAtIndex(s, 0, NULL) : NULL;
    if (i) {
        r.w = CGImageGetWidth(i);
        r.h = CGImageGetHeight(i);
        NSMutableData *d = [NSMutableData dataWithLength:r.w * r.h * 4];
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef c = CGBitmapContextCreate(d.mutableBytes, r.w, r.h, 8, r.w * 4, cs, (CGBitmapInfo)kCGImageAlphaNoneSkipLast);
        CGContextDrawImage(c, CGRectMake(0, 0, r.w, r.h), i);
        CGContextRelease(c);
        CGColorSpaceRelease(cs);
        CGImageRelease(i);
        r.px = d;
    }
    if (s) CFRelease(s);
    return r;
}
static void check_pixel(image im, size_t x, size_t y, int r, int g, int b, const char *what) {
    const uint8_t *p = (const uint8_t *)im.px.bytes + (y * im.w + x) * 4;
    if (!im.px || x >= im.w || y >= im.h) { check(0, "%s: no such pixel", what); return; }
    check(abs(p[0] - r) <= 2 && abs(p[1] - g) <= 2 && abs(p[2] - b) <= 2,
          "%s: pixel %zu,%zu is %d,%d,%d, expected %d,%d,%d", what, x, y, p[0], p[1], p[2], r, g, b);
}

/* ------------------------------------------------------------------ parts ---- */
static void test_monitors(void) {
    NSScreen *s = NSScreen.screens.firstObject;
    const uint32_t w = (uint32_t)lround(s.frame.size.width * scale_of(s.backingScaleFactor));
    const uint32_t h = (uint32_t)lround(s.frame.size.height * scale_of(s.backingScaleFactor));
    const uint32_t dd = isaac_guest_alloc(840), dm = isaac_guest_alloc(220), mi = isaac_guest_alloc(104);
    isaac_w32(dd, 840);
    check(U32(EnumDisplayDevicesW, 0, 0, dd, 0) && (isaac_r32(dd + 324) & 5) == 5, "display 1 is attached and primary");
    const uint32_t name = dd + 4;
    check(!U32(EnumDisplayDevicesW, 0, (uint32_t)NSScreen.screens.count, dd + 0, 0), "enumeration ends after the last display");
    U32(EnumDisplayDevicesW, 0, 0, dd, 0);
    check(U32(EnumDisplaySettingsW, name, 0xFFFFFFFFu, dm) && isaac_r32(dm + 172) == w && isaac_r32(dm + 176) == h,
          "current mode %ux%u@%u is the display's %ux%u", isaac_r32(dm + 172), isaac_r32(dm + 176), isaac_r32(dm + 184), w, h);
    check(isaac_r32(dm + 184) >= 24 && isaac_r32(dm + 184) <= 360, "refresh rate %u Hz", isaac_r32(dm + 184));
    unsigned n = 0;
    while (U32(EnumDisplaySettingsW, name, n, dm)) ++n;
    check(n > 1, "%u modes", n);
    check(U32(EnumDisplayMonitors, 0, 0, isaac_native_token("monitor", monitor_proc, 16), 0x1234) == 1
          && g_monitors == NSScreen.screens.count, "%u monitors enumerated", g_monitors);
    check(g_monitor_rect[2] == w && g_monitor_rect[3] == h, "monitor rectangle %ux%u", g_monitor_rect[2], g_monitor_rect[3]);
    isaac_w32(mi, 104);
    check(U32(GetMonitorInfoW, U32(MonitorFromWindow, 0, 2), mi) && !memcmp(isaac_g(mi + 40), isaac_g(name), 26),
          "GetMonitorInfo names the same device");
    check(isaac_r32(mi + 24) > 0 && isaac_r32(mi + 32) <= h, "the work area excludes the menu bar");
    const uint32_t dc = U32(GetDC, 0);
    check(G32(GetDeviceCaps, dc, 88) == lround(96 * scale_of(s.backingScaleFactor)), "%u dpi", G32(GetDeviceCaps, dc, 88));
    check(U32(GetSystemMetrics, 0) == w && U32(GetSystemMetrics, 1) == h, "SM_CXSCREEN x SM_CYSCREEN");
}

static uint32_t client_rect(uint32_t *w, uint32_t *h) {
    const uint32_t r = isaac_guest_alloc(16);
    const uint32_t ok = U32(GetClientRect, g_hwnd, r);
    *w = isaac_r32(r + 8);
    *h = isaac_r32(r + 12);
    return ok;
}
static void test_create(void) {
    g_helper = U32(CreateWindowExW, 0x300, reg_class(@"GLFW3 Helper", wndproc), str16(@"GLFW message window"), STYLE, 0, 0, 1, 1, 0, 0, 0, 0);
    check(g_helper != 0, "helper window");

    /* _glfwInitWGL's dummy context, on the helper */
    const uint32_t hdc = U32(GetDC, g_helper), pfd = isaac_guest_alloc(40);
    const uint32_t f = G32(ChoosePixelFormat, hdc, pfd);
    check(f && G32(SetPixelFormat, hdc, f, pfd), "pixel format");
    const uint32_t dummy = WGL(wglCreateContext, hdc);
    check(dummy && WGL(wglMakeCurrent, hdc, dummy) && WGL(wglGetCurrentContext) == dummy, "dummy context");
    const uint32_t ext = GLC(wglGetExtensionsStringEXT);
    check(ext && strstr(isaac_g(ext), "WGL_EXT_swap_control"), "WGL extensions: %s", (char *)isaac_g(ext));
    check(!gl_proc("wglCreateContextAttribsARB") && !gl_proc("wglGetPixelFormatAttribivARB"), "absent WGL names are NULL");
    WGL(wglMakeCurrent, 0, 0);
    check(WGL(wglDeleteContext, dummy) == 1, "dummy context deleted");

    /* createNativeWindow: 960x540 client at 200,150 */
    const uint32_t rc = words(4, (uint32_t[]){ 0, 0, 960, 540 });
    U32(AdjustWindowRectEx, rc, STYLE, 0, 0x40000);
    const int32_t l = (int32_t)isaac_r32(rc), t = (int32_t)isaac_r32(rc + 4);
    const uint32_t cls = reg_class(@"GLFW30", wndproc);
    g_hwnd = U32(CreateWindowExW, 0x40000, cls, str16(@"Tëst of Isaac"), STYLE, (uint32_t)(200 + l), (uint32_t)(150 + t),
                 isaac_r32(rc + 8) - (uint32_t)l, isaac_r32(rc + 12) - (uint32_t)t, 0, 0, 0, 0);
    check(g_hwnd && g_hwnd != g_helper, "game window");
    U32(SetPropW, g_hwnd, str16(@"GLFW"), 0xABCD);
    check(U32(GetPropW, g_hwnd, str16(@"GLFW")) == 0xABCD, "window property");
    const uint32_t wp = isaac_guest_alloc(44);
    U32(GetWindowPlacement, g_hwnd, wp);
    isaac_w32(wp + 8, 0);
    U32(SetWindowPlacement, g_hwnd, wp);
    check(!U32(IsWindowVisible, g_hwnd), "created hidden");
    uint32_t w, h;
    check(client_rect(&w, &h) && w == 960 && h == 540, "client %ux%u", w, h);
    const uint32_t pt = words(2, (uint32_t[]){ 0, 0 });
    U32(ClientToScreen, g_hwnd, pt);
    check(isaac_r32(pt) == 200 && isaac_r32(pt + 4) == 150, "client origin %d,%d", isaac_r32(pt), isaac_r32(pt + 4));
    U32(ShowWindow, g_hwnd, 8);
    U32(BringWindowToTop, g_hwnd);
    U32(SetForegroundWindow, g_hwnd);
    U32(SetFocus, g_hwnd);
    poll_for(300);
    check(U32(IsWindowVisible, g_hwnd) == 1, "shown");
    NSWindow *win = NSApp.windows.firstObject;
    check([win.title isEqualToString:@"Tëst of Isaac"], "title \"%s\"", win.title.UTF8String);
    if (win.keyWindow) check(find_seen(7) != NULL && isaac_input_focused_hwnd() == g_hwnd, "WM_SETFOCUS");
    else printf("  note  macOS did not give the test the keyboard focus; WM_SETFOCUS not observed\n");
}

static const char *const g_names[] = {     /* what epoxy asks for on this driver */
    "glActiveTexture", "glAttachShader", "glBindFramebuffer", "glBindRenderbuffer", "glBindTexture", "glBlendEquation",
    "glBlendFuncSeparate", "glCheckFramebufferStatus", "glClampColorARB", "glClear", "glClearColor", "glClearDepth",
    "glCompileShader", "glCreateProgram", "glCreateShader", "glCullFace", "glDeleteFramebuffers", "glDeleteProgram",
    "glDeleteRenderbuffers", "glDeleteShader", "glDeleteTextures", "glDepthFunc", "glDisable", "glDisableVertexAttribArray",
    "glDrawElements", "glEnable", "glEnableVertexAttribArray", "glFramebufferRenderbuffer", "glFramebufferTexture2D",
    "glGenFramebuffers", "glGenRenderbuffers", "glGenTextures", "glGetAttribLocation", "glGetIntegerv", "glGetProgramInfoLog",
    "glGetProgramiv", "glGetRenderbufferParameteriv", "glGetShaderInfoLog", "glGetShaderiv", "glGetString",
    "glGetUniformLocation", "glLinkProgram", "glReadPixels", "glRenderbufferStorage", "glShaderSource", "glTexImage2D",
    "glTexParameteri", "glTexSubImage2D", "glUniform1fv", "glUniform1i", "glUniform1iv", "glUniform1uivEXT", "glUniform2fv",
    "glUniform2iv", "glUniform2uivEXT", "glUniform3fv", "glUniform3iv", "glUniform3uivEXT", "glUniform4fv", "glUniform4iv",
    "glUniform4uivEXT", "glUniformMatrix2fv", "glUniformMatrix2x3fv", "glUniformMatrix2x4fv", "glUniformMatrix3fv",
    "glUniformMatrix3x2fv", "glUniformMatrix3x4fv", "glUniformMatrix4fv", "glUniformMatrix4x2fv", "glUniformMatrix4x3fv",
    "glUseProgram", "glVertexAttribPointer", "glViewport",
};
static uint32_t g_dc;
static void test_gl(NSString *shaders, NSString *shots) {
    g_dc = U32(GetDC, g_hwnd);
    const uint32_t rc = WGL(wglCreateContext, g_dc);
    check(rc && WGL(wglMakeCurrent, g_dc, rc), "context on the window");
    unsigned missing = 0;
    for (unsigned i = 0; i < sizeof g_names / sizeof g_names[0]; ++i)
        if (!gl_proc(g_names[i])) { ++missing; check(0, "%s is NULL", g_names[i]); }
    check(!missing, "%zu GL names resolve", sizeof g_names / sizeof g_names[0]);
    const char *v = isaac_g(GLC(glGetString, 0x1F02)), *e = isaac_g(GLC(glGetString, 0x1F03));
    check(!strncmp(v, "2.1", 3) && strstr(e, "GL_ARB_framebuffer_object"), "GL_VERSION \"%s\"", v);
    const uint32_t vp = isaac_guest_alloc(16);
    GLC(glGetIntegerv, 0x0BA2, vp);
    check(isaac_r32(vp + 8) == 960 && isaac_r32(vp + 12) == 540, "the drawable is the client size: %ux%u",
          isaac_r32(vp + 8), isaac_r32(vp + 12));

    /* every shader the game has */
    const uint32_t vs = shader(0x8B31, [shaders stringByAppendingPathComponent:@"basic_colored_textured.vs"]);
    uint32_t prog = 0;
    for (NSString *f in [[NSFileManager.defaultManager contentsOfDirectoryAtPath:shaders error:NULL] sortedArrayUsingSelector:@selector(compare:)]) {
        NSString *p = [shaders stringByAppendingPathComponent:f];
        if ([f hasSuffix:@".vs"]) { shader(0x8B31, p); continue; }
        if (![f hasSuffix:@".fs"]) continue;
        uint32_t with = vs;
        NSString *own = [[p stringByDeletingPathExtension] stringByAppendingPathExtension:@"vs"];
        if ([NSFileManager.defaultManager fileExistsAtPath:own]) with = shader(0x8B31, own);
        else if (![[NSString stringWithContentsOfFile:p encoding:NSUTF8StringEncoding error:NULL] containsString:@"uniform"]) continue;
        const uint32_t fs = shader(0x8B30, p);
        /* effects that take their parameters per vertex have vertex shaders of their own */
        if ([f isEqualToString:@"coloroffset.fs"]) prog = link_program(with, fs, f.UTF8String);
    }
    check(prog != 0, "coloroffset.fs was found");

    /* a 2x2 texture: red green / blue white */
    const uint32_t tex = isaac_guest_alloc(4), img = words(4, (uint32_t[]){ 0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u, 0xFFFFFFFFu });
    GLC(glGenTextures, 1, tex);
    GLC(glActiveTexture, 0x84C0);
    GLC(glBindTexture, 0x0DE1, isaac_r32(tex));
    GLC(glTexParameteri, 0x0DE1, 0x2801, 0x2600);
    GLC(glTexParameteri, 0x0DE1, 0x2800, 0x2600);
    GLC(glTexImage2D, 0x0DE1, 0, 0x1908, 2, 2, 0, 0x1908, 0x1401, img);
    /* and one drawn into, with the game's depth renderbuffer */
    const uint32_t t2 = isaac_guest_alloc(4), fbo = isaac_guest_alloc(4), rb = isaac_guest_alloc(4), q = isaac_guest_alloc(4);
    GLC(glGenTextures, 1, t2);
    GLC(glBindTexture, 0x0DE1, isaac_r32(t2));
    GLC(glTexParameteri, 0x0DE1, 0x2801, 0x2600);
    GLC(glTexParameteri, 0x0DE1, 0x2800, 0x2600);
    GLC(glTexImage2D, 0x0DE1, 0, 0x1908, 64, 64, 0, 0x1908, 0x1401, 0);
    GLC(glGenFramebuffers, 1, fbo);
    GLC(glBindFramebuffer, 0x8D40, isaac_r32(fbo));
    GLC(glGenRenderbuffers, 1, rb);
    GLC(glBindRenderbuffer, 0x8D41, isaac_r32(rb));
    GLC(glRenderbufferStorage, 0x8D41, 0x81A6, 64, 64);
    GLC(glFramebufferRenderbuffer, 0x8D40, 0x8D00, 0x8D41, isaac_r32(rb));
    GLC(glFramebufferTexture2D, 0x8D40, 0x8CE0, 0x0DE1, isaac_r32(t2), 0);
    check(GLC(glCheckFramebufferStatus, 0x8D40) == 0x8CD5, "render target is complete");
    GLC(glGetRenderbufferParameteriv, 0x8D41, 0x8D42, q);
    check(isaac_r32(q) == 64, "renderbuffer width reads back");

    const double one = 1.0;
    uint32_t d[2];
    memcpy(d, &one, 8);
    GLC(glEnable, 0x0BE2);
    GLC(glEnable, 0x0B71);
    GLC(glClearDepth, d[0], d[1]);
    GLC(glDepthFunc, 0x0207);
    GLC(glBlendEquation, 0x8006);
    GLC(glBlendFuncSeparate, 1, 0x0303, 1, 0x0303);
    GLC(glUseProgram, prog);
    GLC(glUniform1i, uniform(prog, "Texture0"), 0);
    float zero[4] = { 0 }, size[2] = { 2, 2 };
    GLC(glUniform4fv, uniform(prog, "Colorize"), 1, words(4, (uint32_t *)zero));
    GLC(glUniform3fv, uniform(prog, "ColorOffset"), 1, words(3, (uint32_t *)zero));
    GLC(glUniform2fv, uniform(prog, "TextureSize"), 1, words(2, (uint32_t *)size));
    GLC(glUniform1fv, uniform(prog, "PixelationAmount"), 1, words(1, (uint32_t *)zero));
    GLC(glUniform3fv, uniform(prog, "ClipPlane"), 1, words(3, (uint32_t *)zero));

    const uint32_t verts = isaac_guest_alloc(4 * 4 * 36), idx = isaac_guest_alloc(4 * 12);
    for (unsigned k = 0; k < 4; ++k) {
        static const uint16_t six[6] = { 0, 1, 2, 2, 1, 3 };
        for (unsigned i = 0; i < 6; ++i) isaac_w16(idx + 2u * (6u * k + i), (uint16_t)(4u * k + six[i]));
    }
    float *vf = isaac_g(verts);
    const float white[4] = { 1, 1, 1, 1 }, half[4] = { 0.5f, 0.5f, 0.5f, 1 }, orange[4] = { 1, 0.5f, 0, 1 };

    /* into the target: white modulated to orange */
    GLC(glViewport, 0, 0, 64, 64);
    GLC(glClearColor, fbits(0), fbits(0), fbits(0), fbits(0));
    GLC(glClear, 0x4100);
    ortho(prog, 64, 64);
    GLC(glBindTexture, 0x0DE1, isaac_r32(tex));
    put_quad(vf, -64, -64, 128, 128, orange);      /* only the white texel is in view */
    draw_quads(prog, verts, idx, 1);
    const uint32_t rp = isaac_guest_alloc(4);
    GLC(glReadPixels, 10, 10, 1, 1, 0x1908, 0x1401, rp);
    check((isaac_r32(rp) & 0xFFu) == 0xFF && abs((int)((isaac_r32(rp) >> 8) & 0xFFu) - 128) <= 1, "glReadPixels 0x%08x", isaac_r32(rp));

    const uint32_t swap = gl_proc("wglSwapIntervalEXT");
    NSString *shot = [shots stringByAppendingPathComponent:@"frame3.png"];
    for (int frame = 1; frame <= 3; ++frame) {
        GLC(glBindFramebuffer, 0x8D40, 0);
        GLC(glViewport, 0, 0, 960, 540);
        GLC(glClearColor, fbits(0.2f), fbits(0.4f), fbits(0.6f * frame / 3), fbits(1));
        GLC(glClear, 0x4100);
        ortho(prog, 960, 540);
        GLC(glBindTexture, 0x0DE1, isaac_r32(tex));
        put_quad(vf, 100, 50, 200, 100, white);
        put_quad(vf + 36, 400, 50, 200, 100, half);
        draw_quads(prog, verts, idx, 2);
        GLC(glBindTexture, 0x0DE1, isaac_r32(t2));
        put_quad(vf, 700, 400, 100, 100, white);
        draw_quads(prog, verts, idx, 1);
        G32(SwapBuffers, g_dc);
        poll_events();
    }
    check(glGetError() == 0, "no GL error");
    check(g_pumps == 3 && g_slices == 3, "audio pump and thread slices ran once a frame");
    const image im = load_png(shot);
    check(im.w == 960 && im.h == 540, "ISAAC_SHOT wrote %zux%zu", im.w, im.h);
    check_pixel(im, 5, 5, 51, 102, 153, "background");
    check_pixel(im, 150, 75, 255, 0, 0, "red texel");
    check_pixel(im, 250, 75, 0, 255, 0, "green texel");
    check_pixel(im, 150, 125, 0, 0, 255, "blue texel");
    check_pixel(im, 250, 125, 255, 255, 255, "white texel");
    check_pixel(im, 100, 50, 255, 0, 0, "first pixel of the quad");
    check_pixel(im, 99, 49, 51, 102, 153, "last pixel before it");
    check_pixel(im, 299, 149, 255, 255, 255, "last pixel of the quad");
    check_pixel(im, 300, 150, 51, 102, 153, "first pixel after it");
    check_pixel(im, 550, 125, 128, 128, 128, "vertex colour");
    check_pixel(im, 750, 450, 255, 128, 0, "render target drawn to the window");
    NSString *again = [shots stringByAppendingPathComponent:@"again.png"];
    check(isaac_mac_screenshot(again.fileSystemRepresentation) && [load_png(again).px isEqualToData:im.px],
          "isaac_mac_screenshot between frames shows the same frame");

    /* unsigned uniforms reach the driver (this program has none: location -1 is ignored) */
    const uint32_t three = words(4, (uint32_t[]){ 1, 2, 3, 4 });
    GLC(glUniform1uivEXT, 0xFFFFFFFFu, 1, three);
    GLC(glUniform4uivEXT, 0xFFFFFFFFu, 1, three);
    check(glGetError() == 0, "glUniform*uiv through EXT_gpu_shader4");

    double ms[2];
    for (uint32_t on = 0; on < 2; ++on) {
        call_token(swap, 1, &on);
        for (int i = 0; i < 5; ++i) { GLC(glClear, 0x4000); G32(SwapBuffers, g_dc); }
        const double t0 = emscripten_get_now();
        for (int i = 0; i < 30; ++i) { GLC(glClear, 0x4000); G32(SwapBuffers, g_dc); poll_events(); }
        ms[on] = (emscripten_get_now() - t0) / 30;
    }
    const double period = 1000.0 / G32(GetDeviceCaps, U32(GetDC, 0), 116);
    check(ms[0] < period / 2, "interval 0: %.2f ms a frame", ms[0]);
    check(fabs(ms[1] - period) < period * 0.15, "interval 1: %.2f ms a frame on a %.2f ms display", ms[1], period);
}

static void post_key(NSEventType type, unsigned key, NSEventModifierFlags f, NSString *chars) {
    NSWindow *w = NSApp.windows.firstObject;
    const int flags = type == NSEventTypeFlagsChanged;
    [NSApp postEvent:[NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:f timestamp:0 windowNumber:w.windowNumber
                                       context:nil characters:flags ? @"" : chars charactersIgnoringModifiers:flags ? @"" : chars
                                     isARepeat:NO keyCode:(unsigned short)key] atStart:NO];
}
static void expect(const char *what, unsigned n, const uint32_t (*want)[3]) {
    poll_for(60);
    unsigned k = 0;
    for (unsigned i = 0; i < g_seen_n; ++i) {
        const seen *s = &g_seen[i];
        if (s->message < 0x100 || s->message > 0x106) continue;
        if (k < n) check(s->message == want[k][0] && s->wParam == want[k][1] && s->lParam == want[k][2] && s->hwnd == g_hwnd,
                         "%s[%u]: 0x%x w 0x%x l 0x%08x, expected 0x%x 0x%x 0x%08x", what, k, s->message, s->wParam, s->lParam,
                         want[k][0], want[k][1], want[k][2]);
        else printf("  extra 0x%x w 0x%x l 0x%08x\n", s->message, s->wParam, s->lParam);
        ++k;
    }
    check(k == n, "%s: %u key messages, expected %u", what, k, n);
    g_seen_n = 0;
}
static void test_keys(void) {
    enum { DOWN = 0x100, UP = 0x101, CHAR = 0x102 };
    /* The table is written for the US layout; on another one only positions hold. */
    uint16_t t[4];
    const int us = isaac_mac_key_text(0x10, 0, NULL, t) == 1 && t[0] == 'q' && isaac_mac_key_text(0x28, 0, NULL, t) == 1 && t[0] == '\'';
    if (!us) printf("  note  the keyboard layout is not US; characters are not compared\n");
    poll_for(50);
    g_seen_n = 0;
    post_key(NSEventTypeKeyDown, 0x00, 0, @"a");
    post_key(NSEventTypeKeyUp, 0x00, 0, @"a");
    if (us) expect("a", 3, (const uint32_t[][3]){ { DOWN, 'A', 0x001E0001 }, { CHAR, 'a', 0x001E0001 }, { UP, 'A', 0xC01E0001 } });
    post_key(NSEventTypeFlagsChanged, 0x3C, NSEventModifierFlagShift | NX_DEVICERSHIFTKEYMASK, nil);
    post_key(NSEventTypeKeyDown, 0x13, NSEventModifierFlagShift, @"@");
    post_key(NSEventTypeKeyDown, 0x13, NSEventModifierFlagShift, @"@");
    post_key(NSEventTypeKeyUp, 0x13, NSEventModifierFlagShift, @"@");
    post_key(NSEventTypeFlagsChanged, 0x3C, 0, nil);
    if (us) expect("right shift + 2, repeated", 7, (const uint32_t[][3]){
        { DOWN, 0x10, 0x00360001 }, { DOWN, '2', 0x00030001 }, { CHAR, '@', 0x00030001 }, { DOWN, '2', 0x40030001 },
        { CHAR, '@', 0x40030001 }, { UP, '2', 0xC0030001 }, { UP, 0x10, 0xC0360001 } });
    post_key(NSEventTypeKeyDown, 0x7E, NSEventModifierFlagFunction, @"\uF700");
    post_key(NSEventTypeKeyUp, 0x7E, NSEventModifierFlagFunction, @"\uF700");
    expect("up arrow", 2, (const uint32_t[][3]){ { DOWN, 0x26, 0x01480001 }, { UP, 0x26, 0xC1480001 } });
    post_key(NSEventTypeKeyDown, 0x24, 0, @"\r");
    post_key(NSEventTypeKeyUp, 0x24, 0, @"\r");
    post_key(NSEventTypeKeyDown, 0x33, 0, @"\x7F");
    post_key(NSEventTypeKeyUp, 0x33, 0, @"\x7F");
    expect("return, backspace", 6, (const uint32_t[][3]){
        { DOWN, 0x0D, 0x001C0001 }, { CHAR, '\r', 0x001C0001 }, { UP, 0x0D, 0xC01C0001 },
        { DOWN, 0x08, 0x000E0001 }, { CHAR, '\b', 0x000E0001 }, { UP, 0x08, 0xC00E0001 } });
    post_key(NSEventTypeKeyDown, 0x32, 0, @"`");
    post_key(NSEventTypeKeyUp, 0x32, 0, @"`");
    if (us && KBGetLayoutType(LMGetKbdType()) != kKeyboardISO)
        expect("the console key", 3, (const uint32_t[][3]){ { DOWN, 0xC0, 0x00290001 }, { CHAR, '`', 0x00290001 }, { UP, 0xC0, 0xC0290001 } });
    else { poll_for(60); g_seen_n = 0; }
    post_key(NSEventTypeFlagsChanged, 0x3E, NSEventModifierFlagControl | NX_DEVICERCTLKEYMASK, nil);
    post_key(NSEventTypeFlagsChanged, 0x3E, 0, nil);
    expect("right control", 2, (const uint32_t[][3]){ { DOWN, 0x11, 0x011D0001 }, { UP, 0x11, 0xC11D0001 } });
    /* Cmd+V arrives as Ctrl+V, which is what the console pastes on */
    post_key(NSEventTypeFlagsChanged, 0x37, NSEventModifierFlagCommand | NX_DEVICELCMDKEYMASK, nil);
    post_key(NSEventTypeKeyDown, 0x09, NSEventModifierFlagCommand, @"v");
    post_key(NSEventTypeKeyUp, 0x09, NSEventModifierFlagCommand, @"v");
    post_key(NSEventTypeFlagsChanged, 0x37, 0, nil);
    if (us) {
        poll_for(60);
        unsigned ctrl = 0, v = 0, order = 0;
        for (unsigned i = 0; i < g_seen_n; ++i) {
            if (g_seen[i].message == DOWN && g_seen[i].wParam == 0x11) ctrl = 1;
            if (g_seen[i].message == DOWN && g_seen[i].wParam == 'V') { v = 1; order = ctrl; }
            if (g_seen[i].message == UP && g_seen[i].wParam == 0x11) ctrl = 0;
        }
        check(v && order && !ctrl, "Cmd+V reaches the game as Ctrl+V");
        g_seen_n = 0;
    }
    check(!(U32(GetKeyState, 0x11) & 0x8000u) && !(U32(GetKeyState, 'V') & 0x8000u), "no key is left down");
    check(U32(MapVirtualKeyW, 0x1E, 1) == 'A' || !us, "MapVirtualKey(0x1e) is A");
    const uint32_t st = isaac_guest_alloc(256), buf = isaac_guest_alloc(16);
    memset(isaac_g(st), 0, 256);
    check((U32(ToUnicode, 'A', 0x1E, st, buf, 8, 0) == 1 && isaac_r16(buf) == 'a') || !us, "ToUnicode names the key");
}
static void test_mouse(void) {
    NSWindow *w = NSApp.windows.firstObject;
    const double k = scale_of(w.backingScaleFactor);
    const NSPoint p = NSMakePoint(100, w.contentView.frame.size.height - 50);
    g_seen_n = 0;
    for (int i = 0; i < 2; ++i)
        [NSApp postEvent:[NSEvent mouseEventWithType:i ? NSEventTypeRightMouseUp : NSEventTypeRightMouseDown location:p modifierFlags:0
                                           timestamp:0 windowNumber:w.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1]
                 atStart:NO];
    poll_for(60);
    const seen *d = find_seen(0x204), *u = find_seen(0x205);
    const uint32_t at = ((uint32_t)(50 * k) << 16) | (uint32_t)(100 * k);
    check(d && u && d->lParam == at && (d->wParam & 2) && !(u->wParam & 2), "right click at %u,%u (0x%08x)",
          at & 0xFFFF, at >> 16, d ? d->lParam : 0);
    isaac_win_wheel(0, -120);
    poll_events();
    check(find_seen(0x20A) && (int16_t)(find_seen(0x20A)->wParam >> 16) == -120, "wheel");
    check(U32(PtInRect, words(4, (uint32_t[]){ 10, 10, 20, 20 }), 19, 10) == 1
          && U32(PtInRect, words(4, (uint32_t[]){ 10, 10, 20, 20 }), 20, 10) == 0, "PtInRect");
    check(U32(SetCursor, 0) != 0 && U32(SetCursor, U32(LoadCursorW, 0, 32512)) == 0, "SetCursor returns the previous one");
}

static NSPasteboard *g_board;
static NSPasteboard *test_board(id self, SEL s) { (void)self; (void)s; return g_board; }
static void test_clipboard(void) {
    /* a private pasteboard: the user's own is left alone */
    g_board = [NSPasteboard pasteboardWithUniqueName];
    Method m = class_getClassMethod(NSPasteboard.class, @selector(generalPasteboard));
    IMP real = method_setImplementation(m, (IMP)test_board);
    NSString *s = @"seed é 漢 😀";
    U32(OpenClipboard, g_helper);
    U32(EmptyClipboard);
    check(U32(SetClipboardData, 13, str16(s)) != 0 && [[g_board stringForType:NSPasteboardTypeString] isEqualToString:s], "copy");
    const uint32_t h = U32(GetClipboardData, 13);
    check(h && [[NSString stringWithCharacters:isaac_g(h) length:s.length] isEqualToString:s] && !isaac_r16(h + 2 * (uint32_t)s.length), "paste, Unicode");
    const uint32_t a = U32(GetClipboardData, 1);
    check(a && !strcmp(isaac_g(a), "seed \xE9 ? ?"), "paste, CF_TEXT");
    U32(CloseClipboard);
    method_setImplementation(m, real);
    [g_board releaseGlobally];
}
static void test_resize(void) {
    uint32_t w, h;
    g_seen_n = 0;
    const uint32_t rc = words(4, (uint32_t[]){ 220, 170, 220 + 1280, 170 + 720 });
    U32(AdjustWindowRectEx, rc, STYLE, 0, 0);
    U32(SetWindowPos, g_hwnd, 0, isaac_r32(rc), isaac_r32(rc + 4), isaac_r32(rc + 8) - isaac_r32(rc), isaac_r32(rc + 12) - isaac_r32(rc + 4), 0x14);
    client_rect(&w, &h);
    const seen *s = find_seen(5);
    check(w == 1280 && h == 720 && s && s->sent && s->lParam == ((720u << 16) | 1280u), "SetWindowPos sends WM_SIZE 1280x720");
    G32(SwapBuffers, g_dc);
    GLint fb[4];
    GLC(glViewport, 0, 0, w, h);
    glGetIntegerv(GL_VIEWPORT, fb);
    NSWindow *win = NSApp.windows.firstObject;
    g_seen_n = 0;
    NSRect f = win.frame;
    f.size.width -= 100;
    [win setFrame:f display:YES];               /* as the user's drag does */
    check(!find_seen(5), "a user's resize is not sent at once");
    poll_events();
    client_rect(&w, &h);
    s = find_seen(5);
    check(s && !s->sent && (s->lParam & 0xFFFF) == w && w == 1280 - (uint32_t)(100 * scale_of(win.backingScaleFactor)), "it is queued: %u wide", w);
    g_seen_n = 0;
    [win performClose:nil];
    poll_events();
    check(find_seen(0x10) != NULL && U32(IsWindow, g_hwnd), "the close button asks with WM_CLOSE");
}
static void test_hidden(void) {
    /* the window server does not pace a window nobody sees; the shim has to */
    call_token(gl_proc("wglSwapIntervalEXT"), 1, (uint32_t[]){ 1 });
    U32(ShowWindow, g_hwnd, 0);
    poll_for(50);
    G32(SwapBuffers, g_dc);
    const double t0 = emscripten_get_now(), period = 1000.0 / G32(GetDeviceCaps, U32(GetDC, 0), 116);
    for (int i = 0; i < 20; ++i) G32(SwapBuffers, g_dc);
    const double ms = (emscripten_get_now() - t0) / 20;
    check(fabs(ms - period) < period * 0.2, "hidden with vsync: %.2f ms a frame", ms);
}
static void test_fullscreen(NSString *shots) {
    /* what the game does (0x00a3af00..0x00a3b03e), then the way back */
    NSScreen *sc = NSScreen.screens.firstObject;
    const uint32_t sw = U32(GetSystemMetrics, 0), sh = U32(GetSystemMetrics, 1);
    uint32_t w, h;
    g_seen_n = 0;
    double t0 = emscripten_get_now();
    U32(SetWindowLongW, g_hwnd, (uint32_t)-16, 0x86000000u);
    U32(SetWindowPos, g_hwnd, 0xFFFFFFFFu, 0xFFFFFFFFu, 0, sw + 1, sh, 0x10);
    client_rect(&w, &h);
    const double k = scale_of(sc.backingScaleFactor);
    printf("  note  full screen in %.0f ms: client %ux%u of a %ux%u display (camera housing %g)\n",
           emscripten_get_now() - t0, w, h, sw, sh, sc.safeAreaInsets.top * k);
    check(w == sw && h <= sh && h + (uint32_t)(sc.safeAreaInsets.top * k) + 2 >= sh, "full screen client");
    check((NSApp.windows.firstObject.styleMask & NSWindowStyleMaskFullScreen) != 0, "a native full-screen space");
    const seen *s = find_seen(5);
    check(s && s->lParam == ((h << 16) | w), "WM_SIZE has the full-screen size");
    GLC(glViewport, 0, 0, w, h);
    GLC(glClearColor, fbits(0), fbits(1), fbits(0), fbits(1));
    GLC(glClear, 0x4000);
    G32(SwapBuffers, g_dc);
    NSString *p = [shots stringByAppendingPathComponent:@"full.png"];
    check(isaac_mac_screenshot(p.fileSystemRepresentation), "screenshot");
    const image im = load_png(p);
    check(im.w == w && im.h == h, "the drawable is as large");
    check_pixel(im, w - 1, 0, 0, 255, 0, "its top right corner");
    U32(SetWindowPos, g_hwnd, 0, 220, 170, 960, 540, 0x14);
    U32(SetWindowLongW, g_hwnd, (uint32_t)-16, STYLE);
    client_rect(&w, &h);
    check(w == 960 && h == 540 && !(NSApp.windows.firstObject.styleMask & NSWindowStyleMaskFullScreen), "back to a %ux%u window", w, h);
}
static uint32_t pad_call(isaac_shim_fn fn, uint32_t slot, uint32_t p) { return callv(fn, 2, (uint32_t[]){ slot, p }); }
static void test_pads(void) {
    const uint32_t st = isaac_guest_alloc(16), caps = isaac_guest_alloc(20);
    if (pad_call(imp_xinput1_4__XInputGetState, 0, st) == 0) { printf("  note  a real controller is connected; gamepad test skipped\n"); return; }
    GCController *c[2] = { [GCController controllerWithExtendedGamepad], [GCController controllerWithExtendedGamepad] };
    NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
    for (int i = 0; i < 2; ++i) [nc postNotificationName:GCControllerDidConnectNotification object:c[i]];
    poll_for(20);
    check(callv(imp_xinput1_4__XInputGetCapabilities, 3, (uint32_t[]){ 1, 0, caps }) == 0
          && pad_call(imp_xinput1_4__XInputGetState, 2, st) == 1167, "two pads, two slots");
    GCExtendedGamepad *g = c[0].extendedGamepad;
    pad_call(imp_xinput1_4__XInputGetState, 0, st);
    const uint32_t packet = isaac_r32(st);
    [g.buttonA setValue:1];
    [g.buttonMenu setValue:1];
    [g.rightShoulder setValue:1];
    [g.dpad setValueForXAxis:-1 yAxis:1];
    [g.leftTrigger setValue:0.5f];
    [g.leftThumbstick setValueForXAxis:-1 yAxis:1];
    [g.rightThumbstick setValueForXAxis:0.5f yAxis:0];
    pad_call(imp_xinput1_4__XInputGetState, 0, st);
    check(isaac_r32(st) != packet && isaac_r16(st + 4) == (0x1000 | 0x10 | 0x200 | 1 | 4), "buttons 0x%04x", isaac_r16(st + 4));
    check(isaac_r8(st + 6) == 127 && (int16_t)isaac_r16(st + 8) == -32768 && (int16_t)isaac_r16(st + 10) == 32767
          && abs((int16_t)isaac_r16(st + 12) - 16383) <= 1, "trigger %u, sticks %d %d %d", isaac_r8(st + 6),
          (int16_t)isaac_r16(st + 8), (int16_t)isaac_r16(st + 10), (int16_t)isaac_r16(st + 12));
    check(pad_call(imp_xinput1_4__XInputSetState, 0, words(1, (uint32_t[]){ 0x40008000u })) == 0, "rumble accepted");
    [nc postNotificationName:GCControllerDidDisconnectNotification object:c[0]];
    poll_for(20);
    check(pad_call(imp_xinput1_4__XInputGetState, 0, st) == 1167 && pad_call(imp_xinput1_4__XInputGetState, 1, st) == 0,
          "unplugging the first leaves the second in its slot");
    [nc postNotificationName:GCControllerDidDisconnectNotification object:c[1]];
    poll_for(20);
}
static void test_dinput(void) {
    const uint32_t out = isaac_guest_alloc(4);
    check(callv(imp_dinput8__DirectInput8Create, 5, (uint32_t[]){ ISAAC_IMAGE_BASE, 0x800, 0xbcfb90, out, 0 }) == 0
          && isaac_r32(isaac_r32(out)) && isaac_r32(isaac_r32(isaac_r32(out)) + 16) == ISAAC_SHIM_BASE + 16u, "DirectInput8Create fills the caller's cell");
}
static void test_headless(void) {
    reg_class(@"GLFW30", wndproc);
    uint32_t w, h;
    g_hwnd = U32(CreateWindowExW, 0, 0xC000, str16(@"x"), 0x86000000u, 0, 0, 1280, 720, 0, 0, 0, 0);
    check(g_hwnd && client_rect(&w, &h) && w == 1280 && h == 720, "headless window");
    U32(ShowWindow, g_hwnd, 5);
    poll_events();
    check(find_seen(7) != NULL && isaac_input_focused_hwnd() == g_hwnd, "headless focus");
    const uint32_t dc = U32(GetDC, g_hwnd), rc = WGL(wglCreateContext, dc);
    check(rc && WGL(wglMakeCurrent, dc, rc) && WGL(wglGetProcAddress, str8("glClear")) == ISAAC_SHIM_BASE, "headless context");
    callv(imp_opengl32__glClear, 1, (uint32_t[]){ 0x4000 });
    check(!strcmp(isaac_g(WGL(glGetString, 0x1F02)), "4.6.0"), "the fake GL answers");
    isaac_input_key('A', 0x1E, 0, 1);
    isaac_input_key('A', 0x1E, 0, 0);
    G32(SwapBuffers, dc);
    poll_events();
    check(find_seen(0x102) && find_seen(0x102)->wParam == 'a', "scripted keys get the US table");
    check(!NSClassFromString(@"NSApplication") || NSApp == nil, "no NSApplication was made");
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    g_verbose = getenv("VERBOSE") != NULL;
    void *base = mmap((void *)ISAAC_MEM_BASE, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0);
    if (base == MAP_FAILED) { perror("mmap"); return 2; }
    mprotect(isaac_g(STACK_TOP - 0x100000u), 0x120000u, PROT_READ | PROT_WRITE);     /* stack, TEB page range */
    mprotect(isaac_g(RAM_VA), RAM_SIZE, PROT_READ | PROT_WRITE);
    memset(&g_cpu, 0, sizeof g_cpu);
    g_cpu.ESP = STACK_TOP - 0x1000u;
    @autoreleasepool {
        if (isaac_mac_headless()) test_headless();
        else {
            NSString *shots = @(argv[2]);
            setenv("ISAAC_SHOT", [NSString stringWithFormat:@"3:%@/frame3.png", shots].UTF8String, 1);
            isaac_mac_app_init();
            test_monitors();
            test_create();
            test_gl(@(argv[1]), shots);
            test_keys();
            test_mouse();
            test_clipboard();
            test_resize();
            if (argc > 3 && !strcmp(argv[3], "--fullscreen")) test_fullscreen(shots);
            test_hidden();
            test_pads();
            test_dinput();
            U32(DestroyWindow, g_hwnd);
            check(!U32(IsWindow, g_hwnd), "destroyed");
            poll_events();
        }
    }
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
