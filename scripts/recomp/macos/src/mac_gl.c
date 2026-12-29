/* mac_gl.c -- the game's OpenGL on Apple's driver.
 *
 * ROUTE. The game asks GLFW for no version, so on Windows it gets a
 * compatibility context, and it is written for one: 24 resource shaders and
 * the seven in the exe carry no #version and use attribute / varying /
 * gl_FragColor (GLSL 1.20), glVertexAttribPointer and glDrawElements take
 * client memory (the exe never touches a buffer object or a VAO), and nothing
 * is instanced. Apple's legacy profile (2.1, GLSL 1.20) has all of that, so
 * every call goes straight to the driver. The core profile would need the
 * shaders rewritten and every array staged; the web build's helpers for that
 * (host_gl_webgl, _clientarrays, _fast, _cache, _lazy) are not used here.
 *
 * NAMES. libepoxy exports 3221 slots; the v1.9.7.22 exe calls through 74 of
 * them (gl_census2.py --exe). For each, epoxy asks for the name its first
 * usable provider gives it: with version 2.1 and Apple's extension list that
 * is the plain core name, except glUniform{1,2,3,4}uiv, which are GL 3.0 and
 * come from GL_EXT_gpu_shader4 as ...uivEXT. The table below has them all.
 * What the driver lacks, and the answer: glGetStringi (GL 3.0; GLFW and epoxy
 * ask only from 3.0 on) and every WGL extension but the two at the end of the
 * table resolve to NULL, as on a driver without them.
 *
 * ISAAC_HEADLESS=1 sends every call to the fakes of host_shims_gl.c instead.
 * ISAAC_GL_CHECK=1 logs the first GL errors with the call that raised them. */
#define GL_SILENCE_DEPRECATION 1
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>

#include <stdlib.h>
#include <string.h>

#include "isaac_host.h"
#include "shim_decls.h"
#include "mac_display.h"

#define A(n)  isaac_arg(cpu, (n))
#define I(n)  ((GLint)isaac_arg(cpu, (n)))

static inline float arg_f32(const CpuState *cpu, unsigned n) {
    const uint32_t u = isaac_arg(cpu, n);
    float f;
    memcpy(&f, &u, 4);
    return f;
}
/* A guest pointer argument; guest NULL stays NULL. */
static inline void *arg_ptr(const CpuState *cpu, unsigned n) {
    const uint32_t va = isaac_arg(cpu, n);
    return va ? isaac_g(va) : NULL;
}
#define F(n)  arg_f32(cpu, (n))
#define P(n)  arg_ptr(cpu, (n))

static void check_error(const char *name) {
    static int on = -1, left = 50;
    if (on < 0) { const char *e = getenv("ISAAC_GL_CHECK"); on = e && *e == '1'; }
    if (!on || left <= 0) return;
    for (GLenum e; left > 0 && (e = glGetError()) != GL_NO_ERROR; --left)
        isaac_log("[isaac][gl] %s: GL error 0x%04x", name, e);
}

/* GL(name, bytes the callee pops, body): the shim and its headless fallback */
#define GL(name, bytes, ...)                                                   \
    enum { purge_##name = (bytes) };                                           \
    extern void isaac_fake_##name(CpuState *restrict cpu);                     \
    void imp_opengl32__##name(CpuState *restrict cpu) {                        \
        if (isaac_mac_headless()) { isaac_fake_##name(cpu); return; }          \
        cpu->EAX = 0;                                                          \
        __VA_ARGS__                                                            \
        check_error(#name);                                                    \
    }

/* ---- state ---- */
GL(glActiveTexture, 4, glActiveTexture(A(0));)
GL(glBlendEquation, 4, glBlendEquation(A(0));)
GL(glBlendFuncSeparate, 16, glBlendFuncSeparate(A(0), A(1), A(2), A(3));)
GL(glClampColorARB, 8, glClampColorARB(A(0), A(1));)
GL(glClear, 4, glClear(A(0));)
GL(glClearColor, 16, glClearColor(F(0), F(1), F(2), F(3));)
GL(glClearDepth, 8, glClearDepth(isaac_arg_f64(cpu, 0));)
GL(glCullFace, 4, glCullFace(A(0));)
GL(glDepthFunc, 4, glDepthFunc(A(0));)
GL(glDisable, 4, glDisable(A(0));)
GL(glEnable, 4, glEnable(A(0));)
GL(glViewport, 16, glViewport(I(0), I(1), I(2), I(3));)
GL(glGetIntegerv, 8, glGetIntegerv(A(0), P(1));)

/* The guest gets a copy of its own: the driver's strings are host memory. */
static uint32_t guest_string(const char *s) {
    const uint32_t n = (uint32_t)strlen(s) + 1u, va = isaac_guest_alloc(n);
    if (va) memcpy(isaac_g(va), s, n);
    return va;
}
static uint32_t get_string(GLenum name) {
    static struct { GLenum name; uint32_t va; } kept[8];
    unsigned i = 0;
    for (; i < 8 && kept[i].va; ++i) if (kept[i].name == name) return kept[i].va;
    const char *s = (const char *)glGetString(name);
    if (!s || i == 8) return 0;
    kept[i].name = name;
    return kept[i].va = guest_string(s);
}
GL(glGetString, 4, cpu->EAX = get_string(A(0));)
GL(glGetStringi, 8, isaac_log("[isaac][gl] glGetStringi does not exist in OpenGL 2.1");)

/* ---- textures and targets ---- */
GL(glBindTexture, 8, glBindTexture(A(0), A(1));)
GL(glGenTextures, 8, glGenTextures(I(0), P(1));)
GL(glDeleteTextures, 8, glDeleteTextures(I(0), P(1));)
GL(glTexParameteri, 12, glTexParameteri(A(0), A(1), I(2));)
GL(glTexImage2D, 36, glTexImage2D(A(0), I(1), I(2), I(3), I(4), I(5), A(6), A(7), P(8));)
GL(glTexSubImage2D, 36, glTexSubImage2D(A(0), I(1), I(2), I(3), I(4), I(5), A(6), A(7), P(8));)
GL(glReadPixels, 28, glReadPixels(I(0), I(1), I(2), I(3), A(4), A(5), P(6));)

GL(glGenFramebuffers, 8, glGenFramebuffers(I(0), P(1));)
GL(glDeleteFramebuffers, 8, glDeleteFramebuffers(I(0), P(1));)
GL(glBindFramebuffer, 8, glBindFramebuffer(A(0), A(1));)
GL(glCheckFramebufferStatus, 4, cpu->EAX = glCheckFramebufferStatus(A(0));)
GL(glFramebufferTexture2D, 20, glFramebufferTexture2D(A(0), A(1), A(2), A(3), I(4));)
GL(glFramebufferRenderbuffer, 16, glFramebufferRenderbuffer(A(0), A(1), A(2), A(3));)
GL(glGenRenderbuffers, 8, glGenRenderbuffers(I(0), P(1));)
GL(glDeleteRenderbuffers, 8, glDeleteRenderbuffers(I(0), P(1));)
GL(glBindRenderbuffer, 8, glBindRenderbuffer(A(0), A(1));)
GL(glRenderbufferStorage, 16, glRenderbufferStorage(A(0), A(1), I(2), I(3));)
GL(glGetRenderbufferParameteriv, 12, glGetRenderbufferParameteriv(A(0), A(1), P(2));)

/* ---- shaders ---- */
static void shader_source(const CpuState *cpu) {
    const uint32_t n = A(1), strings = A(2);
    if (!n || !isaac_is_guest_range(strings, n * 4u)) return;
    const char **s = malloc(n * sizeof *s);         /* the guest's pointers are 4 bytes */
    if (!s) return;
    for (uint32_t i = 0; i < n; ++i) s[i] = isaac_g(isaac_r32(strings + 4u * i));
    glShaderSource(A(0), (GLsizei)n, s, P(3));
    free(s);
}
static void compile_shader(GLuint shader) {
    GLint ok = 0;
    glCompileShader(shader);
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) return;
    char log[2048] = "";
    glGetShaderInfoLog(shader, sizeof log, NULL, log);
    isaac_log("[isaac][gl] shader %u does not compile: %s", shader, log);
}
GL(glCreateShader, 4, cpu->EAX = glCreateShader(A(0));)
GL(glDeleteShader, 4, glDeleteShader(A(0));)
GL(glShaderSource, 16, shader_source(cpu);)
GL(glCompileShader, 4, compile_shader(A(0));)
GL(glGetShaderiv, 12, glGetShaderiv(A(0), A(1), P(2));)
GL(glGetShaderInfoLog, 16, glGetShaderInfoLog(A(0), I(1), P(2), P(3));)
GL(glCreateProgram, 0, cpu->EAX = glCreateProgram();)
GL(glDeleteProgram, 4, glDeleteProgram(A(0));)
GL(glAttachShader, 8, glAttachShader(A(0), A(1));)
GL(glLinkProgram, 4, glLinkProgram(A(0));)
GL(glUseProgram, 4, glUseProgram(A(0));)
GL(glGetProgramiv, 12, glGetProgramiv(A(0), A(1), P(2));)
GL(glGetProgramInfoLog, 16, glGetProgramInfoLog(A(0), I(1), P(2), P(3));)
GL(glGetUniformLocation, 8, cpu->EAX = (uint32_t)glGetUniformLocation(A(0), P(1));)
GL(glGetAttribLocation, 8, cpu->EAX = (uint32_t)glGetAttribLocation(A(0), P(1));)

GL(glUniform1i, 8, glUniform1i(I(0), I(1));)
#define UNIFORM(name)  GL(name, 12, name(I(0), I(1), P(2));)
UNIFORM(glUniform1fv) UNIFORM(glUniform2fv) UNIFORM(glUniform3fv) UNIFORM(glUniform4fv)
UNIFORM(glUniform1iv) UNIFORM(glUniform2iv) UNIFORM(glUniform3iv) UNIFORM(glUniform4iv)
#define UNIFORM_U(name)  GL(name, 12, name##EXT(I(0), I(1), P(2));)
UNIFORM_U(glUniform1uiv) UNIFORM_U(glUniform2uiv) UNIFORM_U(glUniform3uiv) UNIFORM_U(glUniform4uiv)
#define UNIFORM_M(name)  GL(name, 16, name(I(0), I(1), (GLboolean)A(2), P(3));)
UNIFORM_M(glUniformMatrix2fv) UNIFORM_M(glUniformMatrix2x3fv) UNIFORM_M(glUniformMatrix2x4fv)
UNIFORM_M(glUniformMatrix3fv) UNIFORM_M(glUniformMatrix3x2fv) UNIFORM_M(glUniformMatrix3x4fv)
UNIFORM_M(glUniformMatrix4fv) UNIFORM_M(glUniformMatrix4x2fv) UNIFORM_M(glUniformMatrix4x3fv)

/* ---- drawing: both pointers are client memory, no buffer is ever bound ---- */
GL(glEnableVertexAttribArray, 4, glEnableVertexAttribArray(A(0));)
GL(glDisableVertexAttribArray, 4, glDisableVertexAttribArray(A(0));)
GL(glVertexAttribPointer, 24, glVertexAttribPointer(A(0), I(1), A(2), (GLboolean)A(3), I(4), P(5));)
GL(glDrawElements, 16, glDrawElements(A(0), I(1), A(2), P(3));)

/* ------------------------------------------------------------------ WGL ---- */

#define HGLRC_BASE 0x77880000u
#define CONTEXTS   8u
static void *g_ctx[CONTEXTS];
static uint32_t g_dc, g_rc;

static uint32_t create_context(void) {
    for (uint32_t i = 0; i < CONTEXTS; ++i) {
        if (g_ctx[i]) continue;
        g_ctx[i] = isaac_mac_gl_create();
        return g_ctx[i] ? HGLRC_BASE + 1u + i : 0u;
    }
    isaac_log("[isaac][gl] wglCreateContext: %u contexts are alive already", CONTEXTS);
    return 0;
}
static void **context(uint32_t rc) {
    const uint32_t i = rc - HGLRC_BASE - 1u;
    return i < CONTEXTS && g_ctx[i] ? &g_ctx[i] : NULL;
}
static uint32_t make_current(uint32_t dc, uint32_t rc) {
    void **c = context(rc);
    if (rc && !c) return 0;
    g_dc = rc ? dc : 0u;
    g_rc = rc;
    return (uint32_t)isaac_mac_gl_make_current(c ? *c : NULL, isaac_win_dc_is_game(dc));
}
static uint32_t delete_context(uint32_t rc) {
    void **c = context(rc);
    if (!c) return 0;
    if (g_rc == rc) make_current(0, 0);
    isaac_mac_gl_destroy(*c);
    *c = NULL;
    return 1;
}
GL(wglCreateContext, 4, cpu->EAX = create_context(); return;)
GL(wglDeleteContext, 4, cpu->EAX = delete_context(A(0)); return;)
GL(wglMakeCurrent, 8, cpu->EAX = make_current(A(0), A(1)); return;)
GL(wglGetCurrentDC, 0, cpu->EAX = g_dc; return;)
GL(wglGetCurrentContext, 0, cpu->EAX = g_rc; return;)
GL(wglShareLists, 8, isaac_log("[isaac][gl] wglShareLists is not implemented"); return;)

static void swap_interval(CpuState *restrict cpu) {
    isaac_mac_gl_interval(I(0));
    cpu->EAX = 1;
}
static void extensions_string(CpuState *restrict cpu) {
    static uint32_t va;
    if (!va) va = guest_string("WGL_EXT_extensions_string WGL_EXT_swap_control");
    cpu->EAX = va;
}

#define ROW(name)  { #name, imp_opengl32__##name, purge_##name }
#define ROW_U(name)  { #name "EXT", imp_opengl32__##name, purge_##name }, ROW(name)
static const struct { const char *name; isaac_shim_fn fn; uint16_t purge; } g_procs[] = {
    ROW(glActiveTexture), ROW(glAttachShader), ROW(glBindFramebuffer), ROW(glBindRenderbuffer), ROW(glBindTexture),
    ROW(glBlendEquation), ROW(glBlendFuncSeparate), ROW(glCheckFramebufferStatus), ROW(glClampColorARB), ROW(glClear),
    ROW(glClearColor), ROW(glClearDepth), ROW(glCompileShader), ROW(glCreateProgram), ROW(glCreateShader), ROW(glCullFace),
    ROW(glDeleteFramebuffers), ROW(glDeleteProgram), ROW(glDeleteRenderbuffers), ROW(glDeleteShader), ROW(glDeleteTextures),
    ROW(glDepthFunc), ROW(glDisable), ROW(glDisableVertexAttribArray), ROW(glDrawElements), ROW(glEnable),
    ROW(glEnableVertexAttribArray), ROW(glFramebufferRenderbuffer), ROW(glFramebufferTexture2D), ROW(glGenFramebuffers),
    ROW(glGenRenderbuffers), ROW(glGenTextures), ROW(glGetAttribLocation), ROW(glGetIntegerv), ROW(glGetProgramInfoLog),
    ROW(glGetProgramiv), ROW(glGetRenderbufferParameteriv), ROW(glGetShaderInfoLog), ROW(glGetShaderiv), ROW(glGetString),
    ROW(glGetUniformLocation), ROW(glLinkProgram), ROW(glReadPixels), ROW(glRenderbufferStorage), ROW(glShaderSource),
    ROW(glTexImage2D), ROW(glTexParameteri), ROW(glTexSubImage2D), ROW(glUniform1fv), ROW(glUniform1i), ROW(glUniform1iv),
    ROW(glUniform2fv), ROW(glUniform2iv), ROW(glUniform3fv), ROW(glUniform3iv), ROW(glUniform4fv), ROW(glUniform4iv),
    ROW_U(glUniform1uiv), ROW_U(glUniform2uiv), ROW_U(glUniform3uiv), ROW_U(glUniform4uiv),
    ROW(glUniformMatrix2fv), ROW(glUniformMatrix2x3fv), ROW(glUniformMatrix2x4fv), ROW(glUniformMatrix3fv),
    ROW(glUniformMatrix3x2fv), ROW(glUniformMatrix3x4fv), ROW(glUniformMatrix4fv), ROW(glUniformMatrix4x2fv),
    ROW(glUniformMatrix4x3fv), ROW(glUseProgram), ROW(glVertexAttribPointer), ROW(glViewport),
    { "wglSwapIntervalEXT", swap_interval, 4 },
    { "wglGetExtensionsStringEXT", extensions_string, 0 },
};
/* A guest-callable address for a name, 0 for one this driver does not have. */
static uint32_t proc_address(uint32_t name_va) {
    char name[96];
    if (!isaac_guest_cstr(name_va, name, sizeof name, "wglGetProcAddress")) return 0;
    for (unsigned i = 0; i < sizeof g_procs / sizeof g_procs[0]; ++i)
        if (!strcmp(g_procs[i].name, name)) return isaac_native_token(g_procs[i].name, g_procs[i].fn, g_procs[i].purge);
    isaac_log("[isaac][gl] wglGetProcAddress(\"%s\") -> NULL", name);
    return 0;
}
GL(wglGetProcAddress, 4, cpu->EAX = proc_address(A(0)); return;)
