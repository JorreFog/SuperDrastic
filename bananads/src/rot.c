/* kms.rotate: panels mounted on their side (the AYN Thor's two portrait DSI panels, 1080x1920 and 1080x1240, held
 * landscape). The display planes there can't turn a linear (dumb) buffer by 90 degrees, so each picture that goes to
 * such a panel is drawn by the GPU, turned and scaled into its rectangle, into a panel-sized buffer of the panel's
 * own (portrait) shape, which the plane then shows 1:1. Everything before this (the frames, the shader's pass, the
 * in-game menu) stays in the landscape shape it has on the RG DS.
 *
 * Its own EGL context (surfaceless), made current only around each draw and the caller's context put back after:
 * add_plane runs on the presenter thread (where shader.c's context lives), the committer thread and the menu's, so
 * one lock serialises the draws. Nothing here runs unless a panel is rotated. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>
#include <drm_fourcc.h>

#include "rot.h"

void dsflip_log(const char *fmt, ...);
#define RLOG(...) dsflip_log(__VA_ARGS__)

typedef void *EGLDisplay, *EGLContext, *EGLImage, *EGLSurface, *EGLConfig;
typedef int EGLint;
typedef unsigned EGLBoolean, EGLenum;
typedef unsigned GLuint, GLenum;
typedef int GLint, GLsizei;
typedef float GLfloat;

#define EGL_EXTENSIONS 0x3055
#define EGL_OPENGL_ES_API 0x30A0
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_NONE 0x3038
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_SURFACE_TYPE 0x3033
#define EGL_OPENGL_ES2_BIT 4
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#define EGL_LINUX_DMA_BUF_EXT 0x3270
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056
#define EGL_LINUX_DRM_FOURCC_EXT 0x3271
#define EGL_DMA_BUF_PLANE0_FD_EXT 0x3272
#define EGL_DMA_BUF_PLANE0_OFFSET_EXT 0x3273
#define EGL_DMA_BUF_PLANE0_PITCH_EXT 0x3274
#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_LINEAR 0x2601
#define GL_NEAREST 0x2600
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_FRAMEBUFFER 0x8D40
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_TRIANGLE_STRIP 0x0005
#define GL_FLOAT 0x1406
#define GL_TEXTURE0 0x84C0
#define GL_BLEND 0x0BE2
#define GL_DITHER 0x0BD0
#define GL_SCISSOR_TEST 0x0C11
#define GL_COLOR_BUFFER_BIT 0x4000

static EGLDisplay (*eglGetPlatformDisplayEXT)(EGLenum, void *, const EGLint *);
static EGLDisplay (*eglGetDisplay)(void *);
static EGLint (*eglGetError)(void);
static EGLBoolean (*eglInitialize)(EGLDisplay, EGLint *, EGLint *);
static EGLBoolean (*eglBindAPI)(EGLenum);
static EGLContext (*eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
static EGLBoolean (*eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
static EGLBoolean (*eglChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
static const char *(*eglQueryString)(EGLDisplay, EGLint);
static void *(*eglGetProcAddress)(const char *);
static EGLContext (*eglGetCurrentContext)(void);
static EGLDisplay (*eglGetCurrentDisplay)(void);
static EGLSurface (*eglGetCurrentSurface)(EGLint);
static EGLImage (*eglCreateImageKHR)(EGLDisplay, EGLContext, EGLenum, void *, const EGLint *);
static EGLBoolean (*eglDestroyImageKHR)(EGLDisplay, EGLImage);
static void (*glEGLImageTargetTexture2DOES)(GLenum, void *);

#define GLFN(r, n, ...) static r (*n)(__VA_ARGS__);
GLFN(GLuint, glCreateShader, GLenum) GLFN(void, glShaderSource, GLuint, GLsizei, const char *const *, const GLint *)
GLFN(void, glCompileShader, GLuint) GLFN(void, glGetShaderiv, GLuint, GLenum, GLint *)
GLFN(void, glGetShaderInfoLog, GLuint, GLsizei, GLsizei *, char *) GLFN(GLuint, glCreateProgram, void)
GLFN(void, glAttachShader, GLuint, GLuint) GLFN(void, glBindAttribLocation, GLuint, GLuint, const char *)
GLFN(void, glLinkProgram, GLuint) GLFN(void, glGetProgramiv, GLuint, GLenum, GLint *) GLFN(void, glUseProgram, GLuint)
GLFN(GLint, glGetUniformLocation, GLuint, const char *) GLFN(void, glUniform1i, GLint, GLint)
GLFN(void, glGenTextures, GLsizei, GLuint *) GLFN(void, glDeleteTextures, GLsizei, const GLuint *)
GLFN(void, glBindTexture, GLenum, GLuint) GLFN(void, glTexParameteri, GLenum, GLenum, GLint)
GLFN(void, glActiveTexture, GLenum) GLFN(void, glGenFramebuffers, GLsizei, GLuint *)
GLFN(void, glDeleteFramebuffers, GLsizei, const GLuint *) GLFN(void, glBindFramebuffer, GLenum, GLuint)
GLFN(void, glFramebufferTexture2D, GLenum, GLenum, GLenum, GLuint, GLint) GLFN(GLenum, glCheckFramebufferStatus, GLenum)
GLFN(void, glViewport, GLint, GLint, GLsizei, GLsizei)
GLFN(void, glVertexAttribPointer, GLuint, GLint, GLenum, unsigned char, GLsizei, const void *)
GLFN(void, glEnableVertexAttribArray, GLuint) GLFN(void, glDrawArrays, GLenum, GLint, GLsizei) GLFN(void, glFinish, void)
GLFN(GLenum, glGetError, void) GLFN(void, glDisable, GLenum) GLFN(void, glClear, GLenum)
GLFN(void, glClearColor, GLfloat, GLfloat, GLfloat, GLfloat)
GLFN(void, glUniform2f, GLint, GLfloat, GLfloat)

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static int drm_fd = -1, ready = 0;
static EGLDisplay dpy;
static EGLContext ctx;
static GLuint prog;

/* imported buffers, by framebuffer id (rot_forget drops one when its buffer is freed: ids are reused) */
typedef struct { uint32_t fb, handle; int w, h, pitch; uint32_t fourcc; EGLImage img; GLuint tex, fbo; } rimg;
#define NCACHE 48
static rimg cache[NCACHE];

static const char *vs =
    "attribute vec2 a_position;\nattribute vec2 a_texcoord;\nvarying vec2 v_texcoord;\n"
    "void main() { gl_Position = vec4(a_position, 0.0, 1.0); v_texcoord = a_texcoord; }\n";
static const char *fs =
    "precision mediump float;\nvarying vec2 v_texcoord;\nuniform sampler2D u_tex;\n"
    "void main() { gl_FragColor = vec4(texture2D(u_tex, v_texcoord).rgb, 1.0); }\n";

/* render.scale 5..15 (frames wider than 1024, up to 3840x2880, onto a rectangle of ~1440x1080): the texture
 * coordinates in highp (mediump's 11 bits can't address 1792+ texels), and where a destination pixel covers more
 * than 2 source texels on an axis an area filter instead of one bilinear tap (which skips texels: aliasing): ku x kv
 * bilinear taps spread evenly over the pixel's footprint u_foot (texture coordinates), k = ceil(texels / 2) on each
 * axis, each tap averaging the 2x2 texels around it, the taps averaged. One program per (ku, kv), made when first
 * needed. Frames up to 1024 wide (render.scale 1..4) keep the program above, as before */
#define AREA_KMAX 8
static GLuint area_prog[AREA_KMAX + 1][AREA_KMAX + 1];
static GLint area_foot[AREA_KMAX + 1][AREA_KMAX + 1];
static int area_failed;

static GLuint compile(GLenum t, const char *src) {
    GLuint s = glCreateShader(t);
    glShaderSource(s, 1, &src, 0);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[512] = ""; glGetShaderInfoLog(s, sizeof log, 0, log); RLOG("[rotate] shader: %s\n", log); return 0; }
    return s;
}

/* with ctx current */
static int setup(void) {
    void *egl = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL), *gl = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!egl || !gl) { RLOG("[rotate] no libEGL/libGLESv2\n"); return 0; }
#define E(n) if (!(*(void **)&n = dlsym(egl, #n))) { RLOG("[rotate] missing " #n "\n"); return 0; }
    E(eglGetDisplay) E(eglGetError) E(eglInitialize) E(eglBindAPI) E(eglCreateContext) E(eglMakeCurrent) E(eglChooseConfig)
    E(eglQueryString) E(eglGetProcAddress) E(eglGetCurrentContext) E(eglGetCurrentDisplay) E(eglGetCurrentSurface)
#define X(n) if (!(*(void **)&n = eglGetProcAddress(#n))) { RLOG("[rotate] missing " #n "\n"); return 0; }
    *(void **)&eglGetPlatformDisplayEXT = eglGetProcAddress("eglGetPlatformDisplayEXT");
    X(eglCreateImageKHR) X(eglDestroyImageKHR) X(glEGLImageTargetTexture2DOES)
#define G(n) if (!(*(void **)&n = dlsym(gl, #n))) { RLOG("[rotate] missing " #n "\n"); return 0; }
    G(glCreateShader) G(glShaderSource) G(glCompileShader) G(glGetShaderiv) G(glGetShaderInfoLog) G(glCreateProgram)
    G(glAttachShader) G(glBindAttribLocation) G(glLinkProgram) G(glGetProgramiv) G(glUseProgram) G(glGetUniformLocation)
    G(glUniform1i) G(glGenTextures) G(glDeleteTextures) G(glBindTexture) G(glTexParameteri) G(glActiveTexture)
    G(glGenFramebuffers) G(glDeleteFramebuffers) G(glBindFramebuffer) G(glFramebufferTexture2D) G(glCheckFramebufferStatus)
    G(glViewport) G(glVertexAttribPointer) G(glEnableVertexAttribArray) G(glDrawArrays) G(glFinish) G(glGetError)
    G(glDisable) G(glClear) G(glClearColor) G(glUniform2f)

    /* Mesa's surfaceless platform (a render node) first: no compositor runs while we hold the panels */
    EGLint maj = 0, min = 0;
    dpy = eglGetPlatformDisplayEXT ? eglGetPlatformDisplayEXT(EGL_PLATFORM_SURFACELESS_MESA, 0, 0) : 0;
    if (!dpy || !eglInitialize(dpy, &maj, &min)) {
        dpy = eglGetDisplay(0);
        if (!dpy || !eglInitialize(dpy, &maj, &min)) { RLOG("[rotate] EGL init failed (0x%x)\n", eglGetError()); return 0; }
    }
    const char *ext = eglQueryString(dpy, EGL_EXTENSIONS);
    if (!ext || !strstr(ext, "EGL_EXT_image_dma_buf_import")) { RLOG("[rotate] no dma-buf import\n"); return 0; }
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLConfig cfg = 0;
    if (!strstr(ext, "EGL_KHR_no_config_context")) {
        EGLint want[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE}, n = 0;
        if (!eglChooseConfig(dpy, want, &cfg, 1, &n) || n < 1) { RLOG("[rotate] no EGL config\n"); return 0; }
    }
    EGLint ca[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    ctx = eglCreateContext(dpy, cfg, 0, ca);
    if (!ctx || !eglMakeCurrent(dpy, 0, 0, ctx)) { RLOG("[rotate] no surfaceless GLES2 context\n"); return 0; }
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    if (!v || !f) return 0;
    prog = glCreateProgram();
    glAttachShader(prog, v);
    glAttachShader(prog, f);
    glBindAttribLocation(prog, 0, "a_position");
    glBindAttribLocation(prog, 1, "a_texcoord");
    glLinkProgram(prog);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) { RLOG("[rotate] program link failed\n"); return 0; }
    glUseProgram(prog);
    glUniform1i(glGetUniformLocation(prog, "u_tex"), 0);
    glDisable(GL_BLEND);
    glDisable(GL_DITHER);
    glClearColor(0, 0, 0, 1);
    RLOG("[rotate] GPU pass ready (EGL %d.%d)\n", maj, min);
    return 1;
}

static GLuint link_prog(const char *vsrc, const char *fsrc) {
    GLuint v = compile(GL_VERTEX_SHADER, vsrc), f = compile(GL_FRAGMENT_SHADER, fsrc);
    if (!v || !f) return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "a_position");
    glBindAttribLocation(p, 1, "a_texcoord");
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { RLOG("[rotate] program link failed\n"); return 0; }
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "u_tex"), 0);
    return p;
}

/* with ctx current: the highp program with ku x kv taps (1 x 1: a single bilinear or nearest tap), or 0 */
static GLuint area(int ku, int kv, GLint *foot) {
    if (!area_prog[ku][kv] && !area_failed) {
        char fsrc[1024];
        snprintf(fsrc, sizeof fsrc,
                 "precision highp float;\nvarying highp vec2 v_texcoord;\nuniform sampler2D u_tex;\nuniform vec2 u_foot;\n"
                 "void main() {\n  vec3 c = vec3(0.0);\n"
                 "  for (int i = 0; i < %d; i++)\n    for (int j = 0; j < %d; j++)\n"
                 "      c += texture2D(u_tex, v_texcoord + u_foot * vec2((float(i) + 0.5) / %d.0 - 0.5, (float(j) + 0.5) / %d.0 - 0.5)).rgb;\n"
                 "  gl_FragColor = vec4(c * %.9f, 1.0);\n}\n", ku, kv, ku, kv, 1.0 / (ku * kv));
        GLuint p = link_prog(vs, fsrc);
        if (!p) { area_failed = 1; RLOG("[rotate] the %dx%d area filter didn't build: one tap\n", ku, kv); return 0; }
        area_prog[ku][kv] = p;
        area_foot[ku][kv] = glGetUniformLocation(p, "u_foot");
        RLOG("[rotate] %dx%d-tap area filter (highp) for frames larger than their rectangle\n", ku, kv);
    }
    *foot = area_foot[ku][kv];
    return area_prog[ku][kv];
}

int rot_init(int fd) {
    pthread_mutex_lock(&mu);
    if (!ready) {
        drm_fd = fd;
        EGLContext pc = 0; EGLDisplay pd = 0; EGLSurface pdr = 0, prd = 0;
        /* (libEGL may not be loaded yet: nothing current then) */
        void *h = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD);
        if (h) {
            EGLContext (*gc)(void) = (EGLContext (*)(void))dlsym(h, "eglGetCurrentContext");
            if (gc && (pc = gc())) {
                pd = ((EGLDisplay (*)(void))dlsym(h, "eglGetCurrentDisplay"))();
                pdr = ((EGLSurface (*)(EGLint))dlsym(h, "eglGetCurrentSurface"))(0x3059 /* EGL_DRAW */);
                prd = ((EGLSurface (*)(EGLint))dlsym(h, "eglGetCurrentSurface"))(0x305A /* EGL_READ */);
            }
        }
        ready = setup() ? 1 : -1;
        if (eglMakeCurrent) eglMakeCurrent(pc ? pd : dpy, pc ? pdr : 0, pc ? prd : 0, pc);
    }
    int r = ready > 0;
    pthread_mutex_unlock(&mu);
    return r;
}

static rimg *image(uint32_t fb, uint32_t handle, int w, int h, int pitch, uint32_t fourcc, int target) {
    rimg *free_ = 0;
    for (int i = 0; i < NCACHE; i++) {
        if (cache[i].img && cache[i].fb == fb && cache[i].handle == handle && cache[i].w == w && cache[i].h == h &&
            cache[i].fourcc == fourcc && (!target || cache[i].fbo))
            return &cache[i];
        if (!cache[i].img && !free_) free_ = &cache[i];
    }
    if (!free_) { RLOG("[rotate] image cache full\n"); return 0; }
    rimg *g = free_;
    memset(g, 0, sizeof *g);
    int prime = -1;
    if (drmPrimeHandleToFD(drm_fd, handle, DRM_CLOEXEC | DRM_RDWR, &prime)) { RLOG("[rotate] prime export failed\n"); return 0; }
    EGLint at[] = {EGL_WIDTH, w, EGL_HEIGHT, h, EGL_LINUX_DRM_FOURCC_EXT, (EGLint)fourcc, EGL_DMA_BUF_PLANE0_FD_EXT, prime,
                   EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0, EGL_DMA_BUF_PLANE0_PITCH_EXT, pitch, EGL_NONE};
    g->img = eglCreateImageKHR(dpy, 0, EGL_LINUX_DMA_BUF_EXT, 0, at);
    close(prime);
    if (!g->img) { RLOG("[rotate] eglCreateImage %dx%d failed (0x%x)\n", w, h, eglGetError()); return 0; }
    glGenTextures(1, &g->tex);
    glBindTexture(GL_TEXTURE_2D, g->tex);
    glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, g->img);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (target) {
        glGenFramebuffers(1, &g->fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, g->fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->tex, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            RLOG("[rotate] render target %dx%d incomplete\n", w, h);
            glDeleteFramebuffers(1, &g->fbo); glDeleteTextures(1, &g->tex); eglDestroyImageKHR(dpy, g->img);
            memset(g, 0, sizeof *g);
            return 0;
        }
    }
    g->fb = fb; g->handle = handle; g->w = w; g->h = h; g->pitch = pitch; g->fourcc = fourcc;
    return g;
}

void rot_forget(uint32_t fb) {
    if (ready <= 0 || !fb) return;
    pthread_mutex_lock(&mu);
    EGLContext pc = eglGetCurrentContext();
    EGLDisplay pd = eglGetCurrentDisplay();
    EGLSurface pdr = eglGetCurrentSurface(0x3059), prd = eglGetCurrentSurface(0x305A);
    int cur = 0;
    for (int i = 0; i < NCACHE; i++)
        if (cache[i].img && cache[i].fb == fb) {
            if (!cur) { eglMakeCurrent(dpy, 0, 0, ctx); cur = 1; }
            if (cache[i].fbo) glDeleteFramebuffers(1, &cache[i].fbo);
            glDeleteTextures(1, &cache[i].tex);
            eglDestroyImageKHR(dpy, cache[i].img);
            memset(&cache[i], 0, sizeof cache[i]);
        }
    if (cur) eglMakeCurrent(pc ? pd : dpy, pc ? pdr : 0, pc ? prd : 0, pc);
    pthread_mutex_unlock(&mu);
}

/* where a destination pixel's texture coordinate comes from: the picture is turned clockwise by rot (90 or 270)
 * onto the panel. Buffer row 0 is GL's y = -1 in both, so (u, v) here run right and down in buffer terms. For 90:
 * the panel's (u', v') shows the picture's (v', 1 - u'); for 270: (1 - v', u'). */
int rot_draw(const rot_src *s, const rot_dst *d, int rot, int rx, int ry, int rw, int rh, int nearest) {
    if (ready <= 0) return -1;
    pthread_mutex_lock(&mu);
    EGLContext pc = eglGetCurrentContext();
    EGLDisplay pd = eglGetCurrentDisplay();
    EGLSurface pdr = eglGetCurrentSurface(0x3059), prd = eglGetCurrentSurface(0x305A);
    int ret = -1;
    if (pc != ctx) eglMakeCurrent(dpy, 0, 0, ctx);
    rimg *si = image(s->fb, s->handle, s->w, s->h, s->pitch, s->fourcc, 0);
    rimg *di = image(d->fb, d->handle, d->w, d->h, d->pitch, DRM_FORMAT_XRGB8888, 1);
    if (si && di) {
        glBindFramebuffer(GL_FRAMEBUFFER, di->fbo);
        glViewport(0, 0, d->w, d->h);
        glClear(GL_COLOR_BUFFER_BIT);   /* (black borders; and a tiler then needn't read the old contents back) */
        /* the rectangle in buffer rows (down from the top) is GL's y from -1 */
        glViewport(rx, ry, rw, rh);
        GLuint pg = prog;
        int lin = 0;
        if (s->w > 1024 || s->h > 1024) {
            /* render.scale 5..15: highp, and the area filter where a destination pixel covers more than 2 texels.
             * The pixel's footprint in texture coordinates: one destination pixel along each source axis (turned by
             * 90 or 270 the rectangle's height runs along the source's u) */
            const int turned = rot == 90 || rot == 270;
            const float du = 1.0f / (float)(turned ? rh : rw), dv = 1.0f / (float)(turned ? rw : rh);
            const float tu = (float)s->w * du, tv = (float)s->h * dv;      /* texels a destination pixel covers */
            int ku = tu > 2.0f ? (int)(tu / 2.0f + 0.999f) : 1, kv = tv > 2.0f ? (int)(tv / 2.0f + 0.999f) : 1;
            if (ku > AREA_KMAX) ku = AREA_KMAX;
            if (kv > AREA_KMAX) kv = AREA_KMAX;
            GLint foot = -1;
            const GLuint ap = area(ku, kv, &foot);
            if (ap) {
                pg = ap;
                glUseProgram(pg);
                glUniform2f(foot, du, dv);
                lin = ku > 1 || kv > 1;   /* (the taps average texels: linear, whatever kms.rotate_filter says) */
            }
        }
        glUseProgram(pg);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, si->tex);
        const GLint f = nearest && !lin ? GL_NEAREST : GL_LINEAR;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
        /* the corners in (u', v') order: (0,0) (1,0) (0,1) (1,1) */
        static const GLfloat pos[] = {-1, -1, 1, -1, -1, 1, 1, 1};
        static const GLfloat uv90[] = {0, 1, 0, 0, 1, 1, 1, 0};
        static const GLfloat uv270[] = {1, 0, 1, 1, 0, 0, 0, 1};
        static const GLfloat uv0[] = {0, 0, 1, 0, 0, 1, 1, 1};
        static const GLfloat uv180[] = {1, 1, 0, 1, 1, 0, 0, 0};
        const GLfloat *uv = rot == 90 ? uv90 : rot == 270 ? uv270 : rot == 180 ? uv180 : uv0;
        glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, pos);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(1, 2, GL_FLOAT, 0, 0, uv);
        glEnableVertexAttribArray(1);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glFinish();   /* (the commit follows at once and carries no fence) */
        ret = glGetError() ? -1 : 0;
    }
    if (pc != ctx) eglMakeCurrent(pc ? pd : dpy, pc ? pdr : 0, pc ? prd : 0, pc);
    pthread_mutex_unlock(&mu);
    return ret;
}
