/* EGL + OpenGL ES 2 for libunity, on vitaGL (milestone 4).
 *
 * libunity 4.7 (a NativeActivity build) drives EGL itself: eglGetDisplay,
 * eglChooseConfig, eglCreateWindowSurface on the ANativeWindow it got from
 * the Surface, eglCreateContext(GLES2), eglMakeCurrent, eglSwapBuffers.
 * vitaGL has one display-sized framebuffer and no EGL, so EGL here is
 * bookkeeping around ecd_gl_init() and vglSwapBuffers.
 *
 * GL: integer-only entry points go straight to vitaGL. The libraries are
 * softfp and we are hardfp, so every entry point that takes or returns a
 * float has a SOFTFP wrapper; never hand out a vitaGL pointer for one
 * (eglGetProcAddress only answers from this table for that reason).
 * A few more are wrapped to log what Unity asks for (strings, shader
 * failures, compressed texture formats) or to adapt Unity's GLSL to
 * SceShaccCg (from the Bladeslinger port's egl_shim.c).
 */
#include "android/gles.h"
#include "platform/log.h"
#include "platform/platform.h"

#include <psp2/kernel/processmgr.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vitaGL.h>

#include "game/prof.h"

#define SOFTFP __attribute__((pcs("aapcs")))

/* ------------------------------------------------------------------ */
/* float entry points */

static SOFTFP void w_glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) { glClearColor(r, g, b, a); }
static SOFTFP void w_glClearDepthf(GLclampf d) { glClearDepthf(d); }
static SOFTFP void w_glPolygonOffset(GLfloat f, GLfloat u) { glPolygonOffset(f, u); }
/* Not imported, but reachable through eglGetProcAddress. */
static SOFTFP void w_glDepthRangef(GLclampf n, GLclampf f) { glDepthRangef(n, f); }
static SOFTFP void w_glLineWidth(GLfloat w) { glLineWidth(w); }
static SOFTFP void w_glBlendColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) { (void)r; (void)g; (void)b; (void)a; }
static SOFTFP void w_glTexParameterf(GLenum t, GLenum p, GLfloat v) { glTexParameterf(t, p, v); }
static GLint vloc(GLint l);   /* uniform location remap, see below */
static SOFTFP void w_glUniform1f(GLint l, GLfloat a) { if ((l = vloc(l)) != -1) glUniform1f(l, a); }
static SOFTFP void w_glUniform2f(GLint l, GLfloat a, GLfloat b) { if ((l = vloc(l)) != -1) glUniform2f(l, a, b); }
static SOFTFP void w_glUniform3f(GLint l, GLfloat a, GLfloat b, GLfloat c) { if ((l = vloc(l)) != -1) glUniform3f(l, a, b, c); }
static SOFTFP void w_glUniform4f(GLint l, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { if ((l = vloc(l)) != -1) glUniform4f(l, a, b, c, d); }
static SOFTFP void w_glVertexAttrib4f(GLuint i, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { glVertexAttrib4f(i, a, b, c, d); }

/* ------------------------------------------------------------------ */
/* logged / adapted entry points */

/* What Unity sees. GL_EXTENSIONS is ours, not vitaGL's: Unity calls
 * eglGetProcAddress for what an extension promises and may call the
 * result unchecked, so only list what this file can back. The texture
 * formats are those vitaGL uploads natively (ETC1 is decoded by vitaGL). */
static const char k_extensions[] =
    "GL_OES_compressed_ETC1_RGB8_texture "
    "GL_EXT_texture_compression_dxt1 "
    "GL_EXT_texture_compression_s3tc "
    "GL_IMG_texture_compression_pvrtc "
    "GL_OES_depth24 "
    "GL_OES_packed_depth_stencil "
    "GL_OES_rgb8_rgba8 "
    "GL_OES_texture_npot "
    "GL_OES_element_index_uint";

static const GLubyte *w_glGetString(GLenum name)
{
    if (name == GL_EXTENSIONS) return (const GLubyte *)k_extensions;
    return glGetString(name);
}

static void w_glGetIntegerv(GLenum pname, GLint *v)
{
    if (!v) return;
    switch (pname) {
    case GL_NUM_COMPRESSED_TEXTURE_FORMATS: *v = 7; return;
    case GL_COMPRESSED_TEXTURE_FORMATS:
        v[0] = GL_ETC1_RGB8_OES;
        v[1] = GL_COMPRESSED_RGB_S3TC_DXT1_EXT;
        v[2] = GL_COMPRESSED_RGBA_S3TC_DXT3_EXT;
        v[3] = GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
        v[4] = GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG;
        v[5] = GL_COMPRESSED_RGBA_PVRTC_4BPPV1_IMG;
        v[6] = GL_COMPRESSED_RGBA_PVRTC_2BPPV1_IMG;
        return;
    default:
        glGetIntegerv(pname, v);
    }
}

static int is_ident(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* Unity's GLSL ES 1.00 vs SceShaccCg (Bladeslinger's findings, Unity 3.5;
 * re-check against 4.7's shaders): #extension lines are rejected, and a
 * few Cg keywords appear as identifiers in Unity-generated code. */
static char *adapt_glsl(const char *src, size_t len)
{
    static const struct { const char *kw; const char *rep; } k_kw[] = {
        { "texture", "ecd_tex" }, { "sample", "ecd_smp" },
        { "output", "ecd_out" },  { "input", "ecd_in_" },
    };
    char *s = malloc(len + 1), *p;
    if (!s) return NULL;
    memcpy(s, src, len);
    s[len] = 0;
    for (p = s; (p = strstr(p, "#extension")) != NULL;) {
        while (*p && *p != '\n') *p++ = ' ';
    }
    for (size_t i = 0; i < len; i++) {
        if (i && (is_ident(s[i - 1]) || s[i - 1] == '.')) continue;
        for (size_t k = 0; k < sizeof(k_kw) / sizeof(k_kw[0]); k++) {
            size_t kl = strlen(k_kw[k].kw);
            if (i + kl <= len && !memcmp(s + i, k_kw[k].kw, kl) && (i + kl == len || !is_ident(s[i + kl]))) {
                memcpy(s + i, k_kw[k].rep, kl);   /* same length */
                i += kl - 1;
                break;
            }
        }
    }
    return s;
}

static void w_glShaderSource(GLuint sh, GLsizei count, const GLchar *const *str, const GLint *len)
{
    size_t total = 0, off = 0;
    char *joined, *clean;
    for (GLsizei i = 0; i < count; i++)
        if (str[i]) total += (len && len[i] >= 0) ? (size_t)len[i] : strlen(str[i]);
    joined = malloc(total + 1);
    if (!joined) { glShaderSource(sh, count, str, len); return; }
    for (GLsizei i = 0; i < count; i++) {
        size_t l;
        if (!str[i]) continue;
        l = (len && len[i] >= 0) ? (size_t)len[i] : strlen(str[i]);
        memcpy(joined + off, str[i], l);
        off += l;
    }
    joined[off] = 0;
    clean = adapt_glsl(joined, off);
    {
        const GLchar *one = clean ? clean : joined;
        glShaderSource(sh, 1, &one, NULL);
    }
    free(clean);
    free(joined);
}

static unsigned s_shaders_ok, s_shaders_bad, s_programs_ok, s_programs_bad;

static void w_glCompileShader(GLuint sh)
{
    GLint ok = 0;
    glCompileShader(sh);
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (ok) {
        s_shaders_ok++;
        return;
    }
    if (++s_shaders_bad <= 20) {
        char log[512] = "";
        glGetShaderInfoLog(sh, sizeof(log) - 1, NULL, log);
        LOGW("GL: shader %u failed to compile (%u so far): %s", sh, s_shaders_bad, log);
    }
}

/* Unity binds attribute locations before attaching the shaders, and
 * vitaGL's glBindAttribLocation dereferences the program's vertex shader
 * (NULL until glAttachShader): data abort. Record the binds and apply
 * them just before linking, when both shaders are attached (the
 * Bladeslinger port's fix, same Unity behaviour). */
#define MAX_PROGS 4096
#define MAX_BINDS 16
typedef struct { int n; GLuint idx[MAX_BINDS]; char name[MAX_BINDS][48]; } attr_binds;
static attr_binds *s_binds[MAX_PROGS];

static void w_glBindAttribLocation(GLuint prog, GLuint index, const GLchar *name)
{
    attr_binds *b;
    int i;
    if (!prog || !name || prog >= MAX_PROGS) return;
    if (!s_binds[prog]) s_binds[prog] = calloc(1, sizeof(attr_binds));
    b = s_binds[prog];
    if (!b) return;
    for (i = 0; i < b->n; i++)
        if (!strcmp(b->name[i], name)) break;
    if (i == b->n) {
        if (b->n == MAX_BINDS) return;
        b->n++;
        snprintf(b->name[i], sizeof(b->name[i]), "%s", name);
    }
    b->idx[i] = index;
}

/* Viewport/framebuffer trace (first calls only): the loading screen came
 * out as a ~129x129 box in the bottom-left corner. */
static unsigned s_vp_logs;
static void w_glViewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (s_vp_logs < 40) { s_vp_logs++; LOGI("GL: glViewport(%d, %d, %d, %d)", x, y, w, h); }
    glViewport(x, y, w, h);
}
static void w_glScissor(GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (s_vp_logs < 40) { s_vp_logs++; LOGI("GL: glScissor(%d, %d, %d, %d)", x, y, w, h); }
    glScissor(x, y, w, h);
}
static void w_glBindFramebuffer(GLenum target, GLuint fb)
{
    if (s_vp_logs < 40) { s_vp_logs++; LOGI("GL: glBindFramebuffer(%#x, %u)", target, fb); }
    glBindFramebuffer(target, fb);
}

/* Uniform locations. vitaGL returns -(address of its uniform record) as
 * the location (about 0x0E2xxxxx here), and Unity 4.7 sizes a per-program
 * table as (largest location + 1) * 16 bytes (libunity FUN_00390f9c,
 * label "Shader"): a 3.7 GB memalign. Unity gets small per-program
 * indices instead, and every glUniform* call maps them back through the
 * table of the program in use. -1 stays -1, and calls with -1 (or an
 * unknown index) are dropped, as GL says; vitaGL would dereference it. */
typedef struct { int n, cap; GLint *vgl; } uni_map;
static uni_map s_uni[MAX_PROGS];
static GLuint s_cur_prog;

static void uni_reset(GLuint prog)
{
    if (prog < MAX_PROGS) s_uni[prog].n = 0;
}

static GLint w_glGetUniformLocation(GLuint prog, const GLchar *name)
{
    GLint v = glGetUniformLocation(prog, name);
    uni_map *m;
    int i;
    if (v == -1 || !prog || prog >= MAX_PROGS) return -1;
    m = &s_uni[prog];
    for (i = 0; i < m->n; i++)
        if (m->vgl[i] == v) return i;
    if (m->n == m->cap) {
        int cap = m->cap ? m->cap * 2 : 16;
        GLint *nv = realloc(m->vgl, (size_t)cap * sizeof(GLint));
        if (!nv) return -1;
        m->vgl = nv;
        m->cap = cap;
    }
    m->vgl[m->n] = v;
    return m->n++;
}

static GLint vloc(GLint l)
{
    if (l < 0 || s_cur_prog >= MAX_PROGS || l >= s_uni[s_cur_prog].n) return -1;
    return s_uni[s_cur_prog].vgl[l];
}

static void w_glUseProgram(GLuint prog) { s_cur_prog = prog; glUseProgram(prog); }

#define UNI_V(fn, T) \
    static void w_##fn(GLint l, GLsizei c, const T *v) { if ((l = vloc(l)) != -1) fn(l, c, v); }
#define UNI_M(fn) \
    static void w_##fn(GLint l, GLsizei c, GLboolean t, const GLfloat *v) { if ((l = vloc(l)) != -1) fn(l, c, t, v); }
UNI_V(glUniform1fv, GLfloat) UNI_V(glUniform2fv, GLfloat) UNI_V(glUniform3fv, GLfloat) UNI_V(glUniform4fv, GLfloat)
UNI_V(glUniform1iv, GLint)   UNI_V(glUniform2iv, GLint)   UNI_V(glUniform3iv, GLint)   UNI_V(glUniform4iv, GLint)
UNI_M(glUniformMatrix2fv) UNI_M(glUniformMatrix3fv) UNI_M(glUniformMatrix4fv)
static void w_glUniform1i(GLint l, GLint a) { if ((l = vloc(l)) != -1) glUniform1i(l, a); }
static void w_glUniform2i(GLint l, GLint a, GLint b) { if ((l = vloc(l)) != -1) glUniform2i(l, a, b); }
static void w_glUniform3i(GLint l, GLint a, GLint b, GLint c) { if ((l = vloc(l)) != -1) glUniform3i(l, a, b, c); }
static void w_glUniform4i(GLint l, GLint a, GLint b, GLint c, GLint d) { if ((l = vloc(l)) != -1) glUniform4i(l, a, b, c, d); }

static void w_glDeleteProgram(GLuint prog)
{
    if (prog && prog < MAX_PROGS && s_binds[prog]) s_binds[prog]->n = 0;
    uni_reset(prog);
    glDeleteProgram(prog);
}

static void w_glLinkProgram(GLuint prog)
{
    GLint ok = 0;
    uni_reset(prog);   /* a (re)link makes new vitaGL uniform records */
    if (prog < MAX_PROGS && s_binds[prog])
        for (int i = 0; i < s_binds[prog]->n; i++)
            glBindAttribLocation(prog, s_binds[prog]->idx[i], s_binds[prog]->name[i]);
    glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (ok) {
        s_programs_ok++;
        return;
    }
    if (++s_programs_bad <= 20) {
        char log[512] = "";
        glGetProgramInfoLog(prog, sizeof(log) - 1, NULL, log);
        LOGW("GL: program %u failed to link (%u so far): %s", prog, s_programs_bad, log);
    }
}

/* Log each compressed format the first time Unity uploads it. */
static void note_format(GLenum fmt, GLsizei w, GLsizei h)
{
    static GLenum seen[16];
    static int n;
    for (int i = 0; i < n; i++)
        if (seen[i] == fmt) return;
    if (n < 16) seen[n++] = fmt;
    LOGI("GL: first compressed texture in format 0x%04x (%dx%d)", fmt, w, h);
}

static void w_glCompressedTexImage2D(GLenum target, GLint level, GLenum fmt, GLsizei w, GLsizei h,
                                     GLint border, GLsizei size, const void *data)
{
    note_format(fmt, w, h);
    glCompressedTexImage2D(target, level, fmt, w, h, border, size, data);
}

static void w_glCompressedTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w,
                                        GLsizei h, GLenum fmt, GLsizei size, const void *data)
{
    static int warned;
    (void)target; (void)level; (void)x; (void)y; (void)size; (void)data;
    if (!warned++) LOGW("GL: glCompressedTexSubImage2D (0x%04x %dx%d) is not supported by vitaGL; ignored", fmt, w, h);
}

/* ------------------------------------------------------------------ */
/* EGL */

/* vitaGL.h defines the EGL types (as macros) and some constants. */

#ifndef EGL_SUCCESS
#define EGL_SUCCESS 0x3000
#endif
#ifndef EGL_BUFFER_SIZE
#define EGL_BUFFER_SIZE 0x3020
#endif
#ifndef EGL_ALPHA_SIZE
#define EGL_ALPHA_SIZE 0x3021
#endif
#ifndef EGL_BLUE_SIZE
#define EGL_BLUE_SIZE 0x3022
#endif
#ifndef EGL_GREEN_SIZE
#define EGL_GREEN_SIZE 0x3023
#endif
#ifndef EGL_RED_SIZE
#define EGL_RED_SIZE 0x3024
#endif
#ifndef EGL_DEPTH_SIZE
#define EGL_DEPTH_SIZE 0x3025
#endif
#ifndef EGL_STENCIL_SIZE
#define EGL_STENCIL_SIZE 0x3026
#endif
#ifndef EGL_CONFIG_CAVEAT
#define EGL_CONFIG_CAVEAT 0x3027
#endif
#ifndef EGL_CONFIG_ID
#define EGL_CONFIG_ID 0x3028
#endif
#ifndef EGL_LEVEL
#define EGL_LEVEL 0x3029
#endif
#ifndef EGL_NATIVE_RENDERABLE
#define EGL_NATIVE_RENDERABLE 0x302D
#endif
#ifndef EGL_NATIVE_VISUAL_ID
#define EGL_NATIVE_VISUAL_ID 0x302E
#endif
#ifndef EGL_NATIVE_VISUAL_TYPE
#define EGL_NATIVE_VISUAL_TYPE 0x302F
#endif
#ifndef EGL_SAMPLES
#define EGL_SAMPLES 0x3031
#endif
#ifndef EGL_SAMPLE_BUFFERS
#define EGL_SAMPLE_BUFFERS 0x3032
#endif
#ifndef EGL_SURFACE_TYPE
#define EGL_SURFACE_TYPE 0x3033
#endif
#ifndef EGL_NONE
#define EGL_NONE 0x3038
#endif
#ifndef EGL_COLOR_BUFFER_TYPE
#define EGL_COLOR_BUFFER_TYPE 0x303F
#endif
#ifndef EGL_RENDERABLE_TYPE
#define EGL_RENDERABLE_TYPE 0x3040
#endif
#ifndef EGL_CONFORMANT
#define EGL_CONFORMANT 0x3042
#endif
#ifndef EGL_CONTEXT_CLIENT_VERSION
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#endif
#ifndef EGL_RGB_BUFFER
#define EGL_RGB_BUFFER 0x308E
#endif
#ifndef EGL_WINDOW_BIT
#define EGL_WINDOW_BIT 0x0004
#endif
#ifndef EGL_OPENGL_ES2_BIT
#define EGL_OPENGL_ES2_BIT 0x0004
#endif
#ifndef EGL_DONT_CARE
#define EGL_DONT_CARE ((EGLint)-1)
#endif

#define DPY  ((EGLDisplay)0xEC0D15)
#define SURF ((EGLSurface)0xEC05F0)
#define CTX  ((EGLContext)0xEC0C70)

typedef struct { EGLint id, r, g, b, a, depth, stencil; } cfg;
/* vitaGL renders RGBA8888 with depth+stencil; the first is the real one. */
static const cfg k_cfgs[] = {
    { 1, 8, 8, 8, 8, 24, 8 },
    { 2, 8, 8, 8, 0, 24, 8 },
    { 3, 5, 6, 5, 0, 24, 8 },
    { 4, 5, 6, 5, 0, 16, 0 },
};
#define NCFG (int)(sizeof(k_cfgs) / sizeof(k_cfgs[0]))

static EGLDisplay e_eglGetDisplay(void *native) { (void)native; return DPY; }

static EGLBoolean e_eglInitialize(EGLDisplay d, EGLint *major, EGLint *minor)
{
    (void)d;
    ecd_gl_init();
    if (major) *major = 1;
    if (minor) *minor = 4;
    LOGI("EGL: eglInitialize; GL_VENDOR \"%s\", GL_RENDERER \"%s\", GL_VERSION \"%s\"",
         glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION));
    return 1;
}

static EGLBoolean e_eglTerminate(EGLDisplay d) { (void)d; return 1; }
static EGLint e_eglGetError(void) { return EGL_SUCCESS; }

static EGLBoolean e_eglChooseConfig(EGLDisplay d, const EGLint *attr, EGLConfig *out, EGLint size, EGLint *num)
{
    EGLint want[6] = { 0, 0, 0, 0, 0, 0 }, samples = 0;
    int n = 0;
    (void)d;
    for (; attr && attr[0] != EGL_NONE; attr += 2) {
        EGLint v = attr[1] == EGL_DONT_CARE ? 0 : attr[1];
        switch (attr[0]) {
        case EGL_RED_SIZE:     want[0] = v; break;
        case EGL_GREEN_SIZE:   want[1] = v; break;
        case EGL_BLUE_SIZE:    want[2] = v; break;
        case EGL_ALPHA_SIZE:   want[3] = v; break;
        case EGL_DEPTH_SIZE:   want[4] = v; break;
        case EGL_STENCIL_SIZE: want[5] = v; break;
        case EGL_SAMPLES:      samples = v; break;
        case EGL_SAMPLE_BUFFERS: if (v > 0) samples = 1; break;
        default: break;
        }
    }
    for (int i = 0; i < NCFG; i++) {
        const cfg *c = &k_cfgs[i];
        if (samples > 0) break;     /* no multisampled configs */
        if (c->r < want[0] || c->g < want[1] || c->b < want[2] || c->a < want[3] ||
            c->depth < want[4] || c->stencil < want[5])
            continue;
        if (out && n < size) out[n] = (EGLConfig)c;
        n++;
    }
    if (out && n > size) n = size;
    if (num) *num = n;
    LOGI("EGL: eglChooseConfig(R%d G%d B%d A%d D%d S%d, %d samples) -> %d configs",
         want[0], want[1], want[2], want[3], want[4], want[5], samples, n);
    return 1;
}

static EGLBoolean e_eglGetConfigAttrib(EGLDisplay d, EGLConfig cf, EGLint a, EGLint *v)
{
    const cfg *c = (const cfg *)cf;
    (void)d;
    if (!c || !v) return 0;
    switch (a) {
    case EGL_BUFFER_SIZE:   *v = c->r + c->g + c->b + c->a; break;
    case EGL_RED_SIZE:      *v = c->r; break;
    case EGL_GREEN_SIZE:    *v = c->g; break;
    case EGL_BLUE_SIZE:     *v = c->b; break;
    case EGL_ALPHA_SIZE:    *v = c->a; break;
    case EGL_DEPTH_SIZE:    *v = c->depth; break;
    case EGL_STENCIL_SIZE:  *v = c->stencil; break;
    case EGL_CONFIG_ID:     *v = c->id; break;
    case EGL_CONFIG_CAVEAT: *v = EGL_NONE; break;
    case EGL_SURFACE_TYPE:  *v = EGL_WINDOW_BIT; break;
    case EGL_COLOR_BUFFER_TYPE: *v = EGL_RGB_BUFFER; break;
    case EGL_RENDERABLE_TYPE:
    case EGL_CONFORMANT:    *v = EGL_OPENGL_ES2_BIT; break;
    /* ANativeWindow format: WINDOW_FORMAT_RGBA_8888 / RGB_565 */
    case EGL_NATIVE_VISUAL_ID: *v = c->a ? 1 : (c->r == 5 ? 4 : 2); break;
    default:                *v = 0; break;
    }
    return 1;
}

static EGLSurface e_eglCreateWindowSurface(EGLDisplay d, EGLConfig c, void *win, const EGLint *attrs)
{
    (void)d; (void)attrs;
    LOGI("EGL: eglCreateWindowSurface(config %d, window %p)", c ? ((const cfg *)c)->id : -1, win);
    return SURF;
}

static EGLBoolean e_eglDestroySurface(EGLDisplay d, EGLSurface s) { (void)d; (void)s; return 1; }

static EGLContext e_eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext share, const EGLint *attrs)
{
    int version = 1;
    (void)d; (void)share;
    for (; attrs && attrs[0] != EGL_NONE; attrs += 2)
        if (attrs[0] == EGL_CONTEXT_CLIENT_VERSION) version = attrs[1];
    LOGI("EGL: eglCreateContext(config %d, GLES %d)", c ? ((const cfg *)c)->id : -1, version);
    return CTX;
}

static EGLBoolean e_eglDestroyContext(EGLDisplay d, EGLContext c) { (void)d; (void)c; return 1; }

static EGLBoolean e_eglMakeCurrent(EGLDisplay d, EGLSurface dr, EGLSurface rd, EGLContext c)
{
    (void)d; (void)rd;
    LOGI("EGL: eglMakeCurrent(surface %p, context %p)", dr, c);
    return 1;
}

static unsigned s_frames;
static uint64_t s_window_start;
static unsigned s_window_frames;

/* Frame timing, logged with the fps every 5 s: "cpu" is the time from
 * the end of one swap to the start of the next (Unity's whole frame on
 * the CPU, GL calls included), "swap" the time inside vglSwapBuffers
 * (waiting for the GPU and vblank). */
static uint64_t s_swap_end, s_cpu_sum, s_swap_sum;
static uint32_t s_cpu_max, s_slow, s_draws, s_draw_sum, s_draw_max;

static uint64_t s_draw_us, s_upload_us, s_upload_bytes;
/* Upload detail: glBufferData calls (and with NULL data), glBufferSubData. */
static uint32_t s_bd_n, s_bd_null, s_bsd_n;
static uint64_t s_bd_us, s_bsd_us;
#define T0() uint64_t t0_ = sceKernelGetProcessTimeWide()
#define T1(acc) (acc) += sceKernelGetProcessTimeWide() - t0_

static void w_glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    T0();
    s_draws++;
    glDrawArrays(mode, first, count);
    T1(s_draw_us);
}
static void w_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *idx)
{
    T0();
    s_draws++;
    glDrawElements(mode, count, type, idx);
    T1(s_draw_us);
}
static void w_glBufferData(GLenum t, GLsizeiptr size, const void *data, GLenum usage)
{
    T0();
    glBufferData(t, size, data, usage);
    s_upload_bytes += (uint64_t)size;
    s_bd_n++;
    if (!data) s_bd_null++;
    T1(s_upload_us);
    s_bd_us += sceKernelGetProcessTimeWide() - t0_;
}

/* Unity 4.7 updates its dynamic meshes' VBOs and IBOs (UI, particles,
 * ...) with glBufferSubData at offset 0, writing a prefix of the buffer,
 * and then draws only that prefix (~20-25 calls a frame while driving).
 * When the buffer was drawn in the last 4 frames, vitaGL's SubData
 * allocates a new copy of the whole buffer and fills it from the old
 * one, reading uncached GPU memory: ~85 us a call, ~1.8 ms a frame for
 * ~50 KB of data (measured on the Vita 2026-12-21). An update at offset
 * 0 instead orphans the buffer (glBufferData with no data: a fresh
 * allocation, the old one is freed once the GPU is done with it) and
 * writes the prefix into it. The bytes past the prefix are left
 * undefined, which is fine because Unity never draws them. */
static void w_glBufferSubData(GLenum t, GLintptr off, GLsizeiptr size, const void *data)
{
    T0();
    if (off == 0) {
        GLint whole = 0;
        glGetBufferParameteriv(t, GL_BUFFER_SIZE, &whole);
        if ((GLint)size >= whole) {
            glBufferData(t, size, data, GL_STREAM_DRAW);
        } else {
            glBufferData(t, whole, NULL, GL_STREAM_DRAW);
            glBufferSubData(t, 0, size, data);   /* in place: the buffer is unused */
        }
    } else {
        glBufferSubData(t, off, size, data);
    }
    s_upload_bytes += (uint64_t)size;
    s_bsd_n++;
    T1(s_upload_us);
    s_bsd_us += sceKernelGetProcessTimeWide() - t0_;
}

/* The first clears of a run: one took ~1 s on the Vita at boot. */
static void w_glClear(GLbitfield mask)
{
    static int n;
    if (n >= 4) { glClear(mask); return; }
    uint64_t t0 = sceKernelGetProcessTimeWide();
    glClear(mask);
    LOGI("GL: glClear #%d (%#x) took %u us", n, (unsigned)mask,
         (unsigned)(sceKernelGetProcessTimeWide() - t0));
    n++;
}

static EGLBoolean e_eglSwapBuffers(EGLDisplay d, EGLSurface s)
{
    uint64_t start = sceKernelGetProcessTimeWide(), now;
    (void)d; (void)s;
    vglSwapBuffers(GL_FALSE);
    now = sceKernelGetProcessTimeWide();
    if (s_frames++ == 0) {
        LOGI("EGL: first eglSwapBuffers (vglSwapBuffers %u us)", (unsigned)(now - start));
        s_window_start = now;
    } else {
        uint32_t cpu = (uint32_t)(start - s_swap_end);
        s_cpu_sum += cpu;
        s_swap_sum += now - start;
        if (cpu > s_cpu_max) s_cpu_max = cpu;
        if (cpu > 16000) s_slow++;
        s_draw_sum += s_draws;
        if (s_draws > s_draw_max) s_draw_max = s_draws;
    }
    s_swap_end = now;
    s_draws = 0;
    ecd_prof_frame();
    s_window_frames++;
    if (now - s_window_start >= 5000000) {
        unsigned n = s_window_frames ? s_window_frames : 1;
        LOGI("GL: frame %u, %.1f fps; cpu %.1f ms avg / %.1f max, %u frames over 16 ms; "
             "swap %.1f ms; draws %u avg / %u max, %.1f ms; buffer uploads %.1f ms, %u KB; "
             "shaders %u, programs %u",
             s_frames, s_window_frames * 1e6 / (double)(now - s_window_start),
             s_cpu_sum / 1000.0 / n, s_cpu_max / 1000.0, s_slow,
             s_swap_sum / 1000.0 / n, s_draw_sum / n, s_draw_max, s_draw_us / 1000.0 / n,
             s_upload_us / 1000.0 / n, (unsigned)(s_upload_bytes / 1024 / n),
             s_shaders_ok, s_programs_ok);
        LOGI("GL: uploads/frame: BufferData %.1f (%.1f NULL) %.2f ms; BufferSubData %.1f %.2f ms",
             s_bd_n / (double)n, s_bd_null / (double)n, s_bd_us / 1000.0 / n,
             s_bsd_n / (double)n, s_bsd_us / 1000.0 / n);
        s_bd_n = s_bd_null = s_bsd_n = 0;
        s_bd_us = s_bsd_us = 0;
        s_draw_us = s_upload_us = s_upload_bytes = 0;
        s_window_start = now;
        s_window_frames = 0;
        s_cpu_sum = s_swap_sum = 0;
        s_cpu_max = s_slow = s_draw_sum = s_draw_max = 0;
    }
    return 1;
}

static void *e_eglGetProcAddress(const char *name);

/* ------------------------------------------------------------------ */

#define D(n)    { #n, (uintptr_t)&n }
#define W(n)    { #n, (uintptr_t)&w_##n }
#define E(n)    { #n, (uintptr_t)&e_##n }

const so_default_dynlib ecd_gles_dynlib[] = {
    /* EGL */
    E(eglGetDisplay), E(eglInitialize), E(eglTerminate), E(eglGetError),
    E(eglChooseConfig), E(eglGetConfigAttrib), E(eglCreateWindowSurface),
    E(eglDestroySurface), E(eglCreateContext), E(eglDestroyContext),
    E(eglMakeCurrent), E(eglSwapBuffers), E(eglGetProcAddress),

    /* GL, wrapped */
    W(glClearColor), W(glClearDepthf), W(glPolygonOffset), W(glDepthRangef),
    W(glLineWidth), W(glBlendColor), W(glTexParameterf), W(glUniform1f),
    W(glUniform2f), W(glUniform3f), W(glUniform4f), W(glVertexAttrib4f),
    W(glGetString), W(glGetIntegerv), W(glShaderSource), W(glCompileShader),
    W(glLinkProgram), W(glCompressedTexImage2D), W(glCompressedTexSubImage2D),
    W(glBindAttribLocation), W(glDeleteProgram),
    W(glGetUniformLocation), W(glUseProgram),
    W(glUniform1fv), W(glUniform2fv), W(glUniform3fv), W(glUniform4fv),
    W(glUniform1iv), W(glUniform2iv), W(glUniform3iv), W(glUniform4iv),
    W(glUniformMatrix2fv), W(glUniformMatrix3fv), W(glUniformMatrix4fv),
    W(glUniform1i), W(glUniform2i), W(glUniform3i), W(glUniform4i),

    /* GL, integer-only: straight to vitaGL */
    D(glActiveTexture), D(glAttachShader), D(glBindBuffer),
    W(glBindFramebuffer), D(glBindRenderbuffer), D(glBindTexture),
    D(glBlendEquationSeparate), D(glBlendFuncSeparate), D(glBlendFunc), D(glBlendEquation),
    W(glBufferData), W(glBufferSubData), D(glCheckFramebufferStatus), W(glClear),
    D(glClearStencil), D(glColorMask), D(glCopyTexSubImage2D), D(glCreateProgram),
    D(glCreateShader), D(glCullFace), D(glDeleteBuffers), D(glDeleteFramebuffers),
    D(glDeleteRenderbuffers), D(glDeleteShader), D(glDeleteTextures),
    D(glDepthFunc), D(glDepthMask), D(glDisable), D(glDisableVertexAttribArray),
    W(glDrawArrays), W(glDrawElements), D(glEnable), D(glEnableVertexAttribArray),
    D(glFinish), D(glFlush), D(glFramebufferRenderbuffer), D(glFramebufferTexture2D),
    D(glFrontFace), D(glGenBuffers), D(glGenFramebuffers), D(glGenRenderbuffers),
    D(glGenTextures), D(glGenerateMipmap), D(glGetActiveAttrib), D(glGetActiveUniform),
    D(glGetAttribLocation), D(glGetError), D(glGetFramebufferAttachmentParameteriv),
    D(glGetProgramInfoLog), D(glGetProgramiv), D(glGetShaderInfoLog), D(glGetShaderiv),
    D(glGetVertexAttribPointerv), D(glGetVertexAttribiv),
    D(glPixelStorei), D(glReadPixels), D(glRenderbufferStorage), W(glScissor),
    D(glStencilFunc), D(glStencilFuncSeparate), D(glStencilMask), D(glStencilOp),
    D(glStencilOpSeparate), D(glTexImage2D), D(glTexParameteri), D(glTexSubImage2D),
    D(glVertexAttribPointer), W(glViewport), D(glIsEnabled), D(glGetBooleanv),
    D(glGetFloatv), 
    D(glGetShaderSource), D(glIsTexture), D(glHint),
};
const int ecd_gles_dynlib_size = (int)sizeof(ecd_gles_dynlib);

static void *e_eglGetProcAddress(const char *name)
{
    for (size_t i = 0; i < sizeof(ecd_gles_dynlib) / sizeof(ecd_gles_dynlib[0]); i++)
        if (!strcmp(ecd_gles_dynlib[i].symbol, name)) return (void *)ecd_gles_dynlib[i].func;
    LOGI("EGL: eglGetProcAddress(\"%s\") -> NULL", name);
    return NULL;
}
