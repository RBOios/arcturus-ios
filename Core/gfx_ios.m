/* iOS renderer: the Android GLES3 renderer (gfx_android.c.txt) with EGL/AHardwareBuffer
   replaced by EAGLContext + shared-group textures. Shaders, textures, the command list,
   readback, flip and vblank logic are unchanged.
   The emulation thread owns a private EAGLContext; finished frames are blitted into slot
   textures in the sharegroup shared with the user interface, which samples them directly. */
#include "gfx.h"
#include "api.h"
#include "speech.h"
static int speech_count;
static SpeechLetter letters[SPEECH_LIMIT];
#include "ArctGlue.h"
#include <stdlib.h>
#include <pthread.h>
#include <math.h>
#import <Foundation/Foundation.h>
#import <OpenGLES/EAGL.h>
#import <OpenGLES/ES3/gl.h>
#import <OpenGLES/ES3/glext.h>

static EAGLContext *ctx; static int up, failed;
static EAGLSharegroup *g_share; static EAGLContext *g_seed;   /* seed keeps a sharegroup alive before either side creates its context */
static pthread_mutex_t gmx = PTHREAD_MUTEX_INITIALIZER;

/* The UI passes its sharegroup before starting the core; if it does not, the core makes its
   own group and the UI picks it up through the getter. Either order ends in one group. */
void ios_gfx_set_sharegroup(void *sharegroup) {
    if (!sharegroup) return;
    pthread_mutex_lock(&gmx);
    if (!g_share) g_share = (__bridge EAGLSharegroup *)sharegroup;
    else if (g_share != (__bridge EAGLSharegroup *)sharegroup) emu_log("gfx: sharegroup already set, ignoring another");
    pthread_mutex_unlock(&gmx);
}
void *ios_gfx_sharegroup(void) {
    pthread_mutex_lock(&gmx);
    if (!g_share) {
        if (ctx) g_share = ctx.sharegroup;
        else { g_seed = [[EAGLContext alloc] initWithAPI:kEAGLRenderingAPIOpenGLES3]; g_share = g_seed.sharegroup; }
    }
    void *p = (__bridge void *)g_share;
    pthread_mutex_unlock(&gmx);
    return p;
}

/* ---------------- targets ---------------- */
static volatile int scale_req = 1;   /* Android default; Prefs overrides at start */ static int S; static GLuint fbo, ctex, dtex, sfbo, stex, tfbo, ttex;       /* sfbo: GWxGH for read back, tfbo: 640x480 for thumbnails */
#define NSLOT 4
typedef struct { GLuint tex, fbo; int w, h; int speech_gen; GLsync fence; FieldTag field; } Slot;   /* plain texture in the shared group; the UI samples it as-is.
   speech_gen: speech config generation the dialogue in this slot was
   redrawn with, 0 = not redrawn (original frame, or no dialogue).
   fence: signalled when the blit into the slot has finished on the GPU. The UI
   glWaitSyncs it before sampling (GPU-side wait, no CPU stall either side),
   which replaces the old glFinish() that blocked the emulation thread every
   flip until the whole frame was rendered. */
static Slot slot[NSLOT]; static pthread_mutex_t smx = PTHREAD_MUTEX_INITIALIZER;
static SpeechConfig reading;
static int speech_generation;   /* bumped when count/boxes change, never 0 once bumped; percent alone does not bump it (1.3.28) */
void gfx_speech_size(int percent, const int *bounds, int count) {
    if (count < 0 || count > 32) return;
    pthread_mutex_lock(&smx);
    if (count == reading.count &&
        (!count || !memcmp(reading.boxes, bounds, (size_t)count * sizeof reading.boxes[0]))) {
        reading.percent = percent;
    } else {
        reading.percent = percent;
        reading.count = count;
        if (count) memcpy(reading.boxes, bounds, (size_t)count * sizeof reading.boxes[0]);
        speech_generation = speech_generation == 2147483647 ? 1 : speech_generation + 1;
        if (!speech_generation) speech_generation = 1;   /* 0 stays reserved for "not redrawn" */
    }
    pthread_mutex_unlock(&smx);
}
static int latest = -1, held = -1, held_prev = -1; static u32 frame_no;
static GLuint mktex(int w, int h, GLenum ifmt) { GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); glTexStorage2D(GL_TEXTURE_2D, 1, ifmt, w, h); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE); return t; }
static void make_targets(void) {
    S = scale_req; if (S < 1) S = 1; if (S > 4) S = 4; int w = GW * S, h = GH * S;
    if (fbo) { glDeleteFramebuffers(1, &fbo); glDeleteTextures(1, &ctex); glDeleteTextures(1, &dtex); }
    ctex = mktex(w, h, GL_RGBA8); dtex = mktex(w, h, GL_DEPTH_COMPONENT24);
    glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ctex, 0); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, dtex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) emu_log("gfx: target incomplete");
    glDisable(GL_SCISSOR_TEST); glDepthMask(1); glClearColor(0, 0, 0, 1); glClearDepthf(1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (!sfbo) { stex = mktex(GW, GH, GL_RGBA8); glGenFramebuffers(1, &sfbo); glBindFramebuffer(GL_FRAMEBUFFER, sfbo); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, stex, 0); }
    if (!tfbo) { ttex = mktex(640, 480, GL_RGBA8); glGenFramebuffers(1, &tfbo); glBindFramebuffer(GL_FRAMEBUFFER, tfbo); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ttex, 0); }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
}
static int slot_size(Slot *s, int w, int h) {
    if (s->tex && s->w == w && s->h == h) return 1;
    if (s->tex) { if (s->fence) { glClientWaitSync(s->fence, GL_SYNC_FLUSH_COMMANDS_BIT, 100000000); glDeleteSync(s->fence); s->fence = NULL; }
                  glDeleteFramebuffers(1, &s->fbo); glDeleteTextures(1, &s->tex); s->tex = s->fbo = 0; }
    s->tex = mktex(w, h, GL_RGBA8);
    glGenFramebuffers(1, &s->fbo); glBindFramebuffer(GL_FRAMEBUFFER, s->fbo); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s->tex, 0);
    int ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE; if (!ok) emu_log("gfx: slot target incomplete"); s->w = w; s->h = h; return ok;
}

/* ---------------- program ---------------- */
static GLuint prog, vbo, vao, smp[2][2][2][2], white; static GLint u_a, u_b, u_c, u_fog, u_fogc, u_tf, u_hs;
static const char *VS = "#version 300 es\n"
    "layout(location=0) in vec4 p; layout(location=1) in vec4 d; layout(location=2) in vec4 s; layout(location=3) in vec2 t; out vec4 vd; out vec4 vs; out vec2 vt; out highp vec2 vz; uniform vec2 HS;\n"
    "void main(){ float w = p.w > 1e-9 ? 1.0/p.w : 1.0; gl_Position = vec4(p.x/HS.x-1.0, 1.0-p.y/HS.y, p.z*2.0-1.0, 1.0)*w; vd=d.bgra; vs=s.bgra; vt=t; vz=vec2(p.z*w,w); }\n";
static const char *FS = "#version 300 es\n"
    "precision highp float; precision highp int; in vec4 vd; in vec4 vs; in vec2 vt; in vec2 vz; out vec4 o; uniform sampler2D tx;\n"
    "uniform ivec4 A; uniform ivec4 B; uniform ivec4 C; uniform vec4 F; uniform vec4 K; uniform vec4 T;\n"   /* A: cop,carg1,carg2,aop  B: aarg1,aarg2,afunc,ckey  C: texalpha,specular,fogmode,wfog  F: aref,start,end,density */
    "vec4 src(int a, vec4 t){ int k=a&15; vec4 v = k==2 ? t : k==3 ? T : k==4 ? vs : vd; if((a&16)!=0) v=vec4(1.0)-v; if((a&32)!=0) v=v.aaaa; return v; }\n"
    "vec4 op(int f, vec4 a, vec4 b, vec4 t){ if(f==2) return a; if(f==3) return b; if(f==4) return a*b; if(f==5) return a*b*2.0; if(f==6) return a*b*4.0; if(f==7) return a+b; if(f==8) return a+b-0.5; if(f==9) return (a+b-0.5)*2.0; if(f==10) return a-b; if(f==11) return a+b-a*b;\n"
    " if(f==12) return mix(b,a,vd.a); if(f==13) return mix(b,a,t.a); if(f==14) return mix(b,a,T.a); if(f==15) return a+b*(1.0-t.a); return vd; }\n"
    "void main(){ vec4 t=texture(tx,vt); if(B.w!=0 && t.a<0.5) discard; if(C.x==0) t.a=1.0;\n"
    " vec4 c; if(A.x<=1) c=vd; else { c.rgb=op(A.x,src(A.y,t),src(A.z,t),t).rgb; c.a = A.w<=1 ? vd.a : op(A.w,src(B.x,t),src(B.y,t),t).a; } c=clamp(c,0.0,1.0);\n"
    " if(B.z!=0){ int a=int(c.a*255.0+0.5), r=int(F.x); bool k = B.z==8||(B.z==2&&a<r)||(B.z==3&&a==r)||(B.z==4&&a<=r)||(B.z==5&&a>r)||(B.z==6&&a!=r)||(B.z==7&&a>=r); if(!k) discard; }\n"
    " if(C.y!=0) c.rgb=min(c.rgb+vs.rgb,1.0);\n"
    " if(C.z!=0){ float f, z = C.w!=0 ? vz.y : vz.x/vz.y; if(C.z==1) f=vs.a; else if(C.z==2) f=(F.z-z)/(F.z-F.y); else if(C.z==3) f=exp(-F.w*z); else f=exp(-F.w*F.w*z*z); c.rgb=mix(K.rgb,c.rgb,clamp(f,0.0,1.0)); }\n"
    " o=c; }\n";
static GLuint sh(GLenum t, const char *s) { GLuint h = glCreateShader(t); glShaderSource(h, 1, &s, NULL); glCompileShader(h); GLint ok; glGetShaderiv(h, GL_COMPILE_STATUS, &ok); if (!ok) { char b[800]; glGetShaderInfoLog(h, sizeof b, NULL, b); emu_log("gfx shader: %s", b); } return h; }

int gfx_ready(void) {
    if (up) return 1; if (failed) return 0; failed = 1;
    emu_log("[boot] gfx_ready: creating EAGLContext on emu thread");
    EAGLSharegroup *sg = (__bridge EAGLSharegroup *)ios_gfx_sharegroup();
    ctx = sg ? [[EAGLContext alloc] initWithAPI:kEAGLRenderingAPIOpenGLES3 sharegroup:sg]
             : [[EAGLContext alloc] initWithAPI:kEAGLRenderingAPIOpenGLES3];
    if (!ctx || ![EAGLContext setCurrentContext:ctx]) { emu_log("gfx: no EAGLContext (OpenGL ES 3)"); return 0; }
    emu_log("gfx: %s, %s", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
    prog = glCreateProgram(); glAttachShader(prog, sh(GL_VERTEX_SHADER, VS)); glAttachShader(prog, sh(GL_FRAGMENT_SHADER, FS)); glLinkProgram(prog); GLint ok; glGetProgramiv(prog, GL_LINK_STATUS, &ok); if (!ok) { emu_log("gfx: link failed"); return 0; }
    u_a = glGetUniformLocation(prog, "A"); u_b = glGetUniformLocation(prog, "B"); u_c = glGetUniformLocation(prog, "C"); u_fog = glGetUniformLocation(prog, "F"); u_fogc = glGetUniformLocation(prog, "K"); u_tf = glGetUniformLocation(prog, "T"); u_hs = glGetUniformLocation(prog, "HS");
    glGenVertexArrays(1, &vao); glBindVertexArray(vao); glGenBuffers(1, &vbo); glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glVertexAttribPointer(0, 4, GL_FLOAT, 0, 32, (void *)0); glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, 1, 32, (void *)16); glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, 1, 32, (void *)20); glVertexAttribPointer(3, 2, GL_FLOAT, 0, 32, (void *)24); for (int i = 0; i < 4; i++) glEnableVertexAttribArray((GLuint)i);
    for (int a = 0; a < 2; a++) for (int b = 0; b < 2; b++) for (int c = 0; c < 2; c++) for (int d = 0; d < 2; d++) {
        GLuint q; glGenSamplers(1, &q); smp[a][b][c][d] = q; glSamplerParameteri(q, GL_TEXTURE_MAG_FILTER, a ? GL_LINEAR : GL_NEAREST); glSamplerParameteri(q, GL_TEXTURE_MIN_FILTER, b ? GL_LINEAR : GL_NEAREST);
        glSamplerParameteri(q, GL_TEXTURE_WRAP_S, c ? GL_CLAMP_TO_EDGE : GL_REPEAT); glSamplerParameteri(q, GL_TEXTURE_WRAP_T, d ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    }
    u32 wh = 0xffffffffu; glGenTextures(1, &white); glBindTexture(GL_TEXTURE_2D, white); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &wh);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4); glPixelStorei(GL_PACK_ALIGNMENT, 4);
    make_targets(); failed = 0; up = 1; emu_log("[boot] gfx_ready ok"); return 1;
}
void gfx_set_scale(int s) { scale_req = s; }
int  gfx_scale(void) { return S ? S : 1; }

/* ---------------- textures ---------------- */
typedef struct { GLuint id; u16 w, h; u8 dirty; u32 used; } Tex;      /* used: serial of the command list that refers to it */
#define NIMG 256
static Tex tx[MAX_SURF + 1 + NIMG];      /* then: the glyphs of the menus, small pictures of the menus */
#define GLYPHS (MAX_SURF + 1)
 static u32 serial = 1;
static void flush(void);
void gfx_tex_dirty(int i) { tx[i].dirty = 1; }
void gfx_tex_free(int i) { Tex *t = &tx[i]; if (t->id) { if (t->used == serial) flush(); glDeleteTextures(1, &t->id); } memset(t, 0, sizeof *t); }
void gfx_reset(void) { speech_count = 0; if (!up) return; flush(); for (int i = 0; i < MAX_SURF; i++) if (tx[i].id) { glDeleteTextures(1, &tx[i].id); memset(&tx[i], 0, sizeof tx[i]); } }
static void tex_ready(int i) {
    Tex *t = &tx[i]; if (t->id && !t->dirty) { t->used = serial; return; }
    if (t->used == serial) flush();
    u32 *p; int w, h; if (!d3d_surface_rgba(i, &p, &w, &h)) { t->used = serial; return; }
    if (t->id && (t->w != w || t->h != h)) { glDeleteTextures(1, &t->id); t->id = 0; }
    if (!t->id) { glGenTextures(1, &t->id); glBindTexture(GL_TEXTURE_2D, t->id); glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h); t->w = (u16)w; t->h = (u16)h; } else glBindTexture(GL_TEXTURE_2D, t->id);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, p); t->dirty = 0; t->used = serial;
}

/* ---------------- command list ---------------- */
#define MAXV 200000
#define MAXC 16384
typedef struct { GState s; int first, n; } Cmd;
static GVert *vb; static Cmd *cmd; static int nv, nc; u32 gfx_stat_draw, gfx_stat_batch, gfx_stat_vert;
static const GLenum BF[] = { GL_ONE, GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA_SATURATE };
static GLenum bf(int b) { return b < 12 ? BF[b] : GL_ONE; }
static GLenum zf(int f) { return f >= 1 && f <= 8 ? GL_NEVER + (GLenum)(f - 1) : GL_LEQUAL; }       /* same order in both */
static void use(const GState *s) {
    glBindTexture(GL_TEXTURE_2D, s->tex && tx[s->tex - 1].id ? tx[s->tex - 1].id : white); glBindSampler(0, smp[s->magf > 1][s->minf > 1][s->addru == 3][s->addrv == 3]);
    int sb = s->sblend, db = s->dblend; if (sb == 12) { sb = 5; db = 6; } else if (sb == 13) { sb = 6; db = 5; }
    /* the target has no alpha: keep its alpha at 1 */
    if (s->blend) { glEnable(GL_BLEND); glBlendFuncSeparate(bf(sb), bf(db), GL_ZERO, GL_ONE); } else glDisable(GL_BLEND);
    glColorMask(1, 1, 1, 0);
    if (s->ztest) { glEnable(GL_DEPTH_TEST); glDepthFunc(zf(s->zfunc)); glDepthMask(s->zwrite); } else glDisable(GL_DEPTH_TEST);
    if (s->zbias) { glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(-(float)s->zbias, -(float)s->zbias * 256); } else glDisable(GL_POLYGON_OFFSET_FILL);
    if (s->cull > 1) { glEnable(GL_CULL_FACE); glCullFace(GL_BACK); glFrontFace(s->cull == 2 ? GL_CCW : GL_CW); } else glDisable(GL_CULL_FACE);
    glUniform4i(u_a, s->tex ? s->cop : s->cop > 1 ? 4 : 1, s->carg1, s->carg2, s->aop); glUniform4i(u_b, s->aarg1, s->aarg2, s->atest ? s->afunc : 0, s->ckey && s->tex); glUniform4i(u_c, s->texalpha || !s->tex, s->specular, s->fog, s->wfog);
    glUniform4f(u_fog, s->aref, s->fogstart, s->fogend, s->fogdens); glUniform4f(u_fogc, (s->fogcolor >> 16 & 255) / 255.0f, (s->fogcolor >> 8 & 255) / 255.0f, (s->fogcolor & 255) / 255.0f, 1);
    glUniform4f(u_tf, (s->tfactor >> 16 & 255) / 255.0f, (s->tfactor >> 8 & 255) / 255.0f, (s->tfactor & 255) / 255.0f, (s->tfactor >> 24) / 255.0f);
}
static void flush(void) {
    if (!nc) { serial++; return; }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo); glViewport(0, 0, GW * S, GH * S); glDisable(GL_SCISSOR_TEST); glUseProgram(prog); glUniform2f(u_hs, GW / 2.0f, GH / 2.0f); glBindVertexArray(vao); glBindBuffer(GL_ARRAY_BUFFER, vbo); glActiveTexture(GL_TEXTURE0);
    glBufferData(GL_ARRAY_BUFFER, nv * 32, vb, GL_STREAM_DRAW);
    for (int i = 0; i < nc; i++) { use(&cmd[i].s); glDrawArrays(GL_TRIANGLES, cmd[i].first, cmd[i].n); }
    glDisable(GL_CULL_FACE); glDisable(GL_POLYGON_OFFSET_FILL); glBindSampler(0, 0); glColorMask(1, 1, 1, 1); gfx_stat_batch += (u32)nc; gfx_stat_vert += (u32)nv; nv = nc = 0; serial++;
}
void gfx_draw(const GState *s, const GVert *v, int n) {
    if (!gfx_ready() || n <= 0) return; if (!vb) { vb = malloc(MAXV * sizeof(GVert)); cmd = malloc(MAXC * sizeof(Cmd)); }
    if (nv + n > MAXV || nc == MAXC) flush(); if (n > MAXV) return; gfx_stat_draw++;
    if (s->tex) tex_ready((int)s->tex - 1);
    if (!nc || memcmp(&cmd[nc - 1].s, s, sizeof *s)) { cmd[nc].s = *s; cmd[nc].first = nv; cmd[nc].n = 0; nc++; }
    memcpy(vb + nv, v, (size_t)n * sizeof(GVert)); cmd[nc - 1].n += n; nv += n;
}
void gfx_clear(int color, int depth, float r, float g, float b, float z, int x0, int y0, int x1, int y1) {
    if (!gfx_ready()) return; flush(); glBindFramebuffer(GL_FRAMEBUFFER, fbo); if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > GW) x1 = GW; if (y1 > GH) y1 = GH; if (x1 <= x0 || y1 <= y0) return;
    if (x0 || y0 || x1 < GW || y1 < GH) { glEnable(GL_SCISSOR_TEST); glScissor(x0 * S, (GH - y1) * S, (x1 - x0) * S, (y1 - y0) * S); } else glDisable(GL_SCISSOR_TEST);
    GLbitfield m = 0; if (color) { glClearColor(r, g, b, 1); m |= GL_COLOR_BUFFER_BIT; } if (depth) { glDepthMask(1); glClearDepthf(z); m |= GL_DEPTH_BUFFER_BIT; } glClear(m); glDisable(GL_SCISSOR_TEST);
}

/* ---------------- read back ---------------- */
static u32 rb_[1600 * 1200]; static u32 *const rb = rb_;
static void read_to(GLuint from, int w, int h, GLuint to, int ow, int oh, u32 *out) {      /* top row first */
    glBindFramebuffer(GL_READ_FRAMEBUFFER, from); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, to); glDisable(GL_SCISSOR_TEST); glBlitFramebuffer(0, 0, w, h, 0, oh, ow, 0, GL_COLOR_BUFFER_BIT, w == ow ? GL_NEAREST : GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, to); glReadPixels(0, 0, ow, oh, GL_RGBA, GL_UNSIGNED_BYTE, out); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
}
static void read_small(GLuint from, int w, int h, u32 *out) { read_to(from, w, h, tfbo, 640, 480, out); }
void gfx_read565(u16 *d, int pitch) {
    if (!gfx_ready()) return; flush(); read_to(fbo, GW * S, GH * S, sfbo, GW, GH, rb);
    for (int y = 0; y < GH; y++) { u16 *o = (u16 *)((u8 *)d + y * pitch); for (int x = 0; x < GW; x++) { u32 c = rb[y * GW + x]; o[x] = (u16)((c & 0xf8) << 8 | (c >> 5 & 0x7e0) | (c >> 19 & 0x1f)); } }
}
void gfx_write565(const u16 *now, const u16 *was, int pitch) {
    if (!gfx_ready()) return; int any = 0, y0 = GH, y1 = 0;
    for (int y = 0; y < GH; y++) { const u16 *a = (const u16 *)((const u8 *)now + y * pitch), *b = was ? was + y * GW : NULL; if (b && !memcmp(a, b, (size_t)GW * 2)) { memset(rb + y * GW, 0, (size_t)GW * 4); continue; } any = 1; if (y < y0) y0 = y; y1 = y + 1;
        for (int x = 0; x < GW; x++) { u32 c = a[x], r = c >> 11, g = c >> 5 & 63, l = c & 31; rb[y * GW + x] = b && a[x] == b[x] ? 0 : 0xff000000u | (r << 3 | r >> 2) | (g << 2 | g >> 4) << 8 | (l << 3 | l >> 2) << 16; } }
    if (!any) return; flush(); static GLuint ov; if (!ov) ov = mktex(GW, GH, GL_RGBA8); glBindTexture(GL_TEXTURE_2D, ov); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, GW, GH, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    GLuint keep = white; white = ov;           /* drawn like an untextured primitive */
    GState s; memset(&s, 0, sizeof s); s.blend = 1; s.sblend = 5; s.dblend = 6; s.magf = s.minf = 1; s.addru = s.addrv = 3; s.cop = 4; s.carg1 = 2; s.aop = 2; s.aarg1 = 2;
    GVert q[6]; static const float c[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 } }; for (int i = 0; i < 6; i++) { memset(&q[i], 0, 32); q[i].x = c[i][0] * GW; q[i].y = c[i][1] * GH; q[i].rhw = 1; q[i].diff = 0xffffffffu; q[i].u = c[i][0]; q[i].v = c[i][1]; }
    gfx_draw(&s, q, 6); flush(); white = keep;
}

/* one rectangle of the surface, opaque */
void gfx_write_rect(const u16 *now, int pitch, int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > GW) x1 = GW; if (y1 > GH) y1 = GH; if (!gfx_ready() || x0 >= x1 || y0 >= y1) return; flush();
    for (int y = y0; y < y1; y++) { const u16 *a = (const u16 *)((const u8 *)now + y * pitch); u32 *o = rb + (y - y0) * (x1 - x0); for (int x = x0; x < x1; x++) { u32 c = a[x], r = c >> 11, g = c >> 5 & 63, l = c & 31; *o++ = 0xff000000u | (r << 3 | r >> 2) | (g << 2 | g >> 4) << 8 | (l << 3 | l >> 2) << 16; } }
    static GLuint ov; if (!ov) ov = mktex(GW, GH, GL_RGBA8); glBindTexture(GL_TEXTURE_2D, ov); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, x1 - x0, y1 - y0, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    GLuint keep = white; white = ov; GState s; memset(&s, 0, sizeof s); s.magf = s.minf = 1; s.addru = s.addrv = 3; s.cop = 4; s.carg1 = 2; s.aop = 2; s.aarg1 = 2;
    GVert q[6]; static const float c[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    for (int i = 0; i < 6; i++) { memset(&q[i], 0, 32); q[i].x = c[i][0] ? x1 : x0; q[i].y = c[i][1] ? y1 : y0; q[i].rhw = 1; q[i].diff = 0xffffffffu; q[i].u = c[i][0] * (x1 - x0) / (float)GW; q[i].v = c[i][1] * (y1 - y0) / (float)GH; }
    gfx_draw(&s, q, 6); flush(); white = keep;
}
void gfx_image(const u32 *rgba, int w, int h, int x, int y) {      /* at most 640x480, drawn with its alpha; kept as a texture */
    static u64 key[NIMG]; static u32 stamp[NIMG], now; if (!gfx_ready() || w <= 0 || h <= 0) return; u64 k = 1469598103934665603ull ^ (u64)w << 32 ^ (u64)h; for (int i = 0; i < w * h; i++) k = (k ^ rgba[i]) * 1099511628211ull; k |= 1;
    int at = -1, old = 0; for (int i = 0; i < NIMG; i++) { if (key[i] == k) { at = i; break; } if (stamp[i] < stamp[old]) old = i; }
    Tex *t; if (at < 0) { at = old; t = &tx[MAX_SURF + 1 + at]; if (t->id) { if (t->used == serial) flush(); glDeleteTextures(1, &t->id); } memset(t, 0, sizeof *t); key[at] = k; glGenTextures(1, &t->id); glBindTexture(GL_TEXTURE_2D, t->id); glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba); t->w = (u16)w; t->h = (u16)h; }
    stamp[at] = ++now; GState s; memset(&s, 0, sizeof s); s.tex = (u32)(MAX_SURF + 2 + at); s.blend = 1; s.sblend = 5; s.dblend = 6; s.magf = s.minf = 1; s.addru = s.addrv = 3; s.cop = 4; s.carg1 = 2; s.aop = 2; s.aarg1 = 2; s.texalpha = 1;
    GVert q[6]; static const float c[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    for (int i = 0; i < 6; i++) { memset(&q[i], 0, 32); q[i].x = (float)x + c[i][0] * w; q[i].y = (float)y + c[i][1] * h; q[i].rhw = 1; q[i].diff = 0xffffffffu; q[i].u = c[i][0]; q[i].v = c[i][1]; }
    gfx_draw(&s, q, 6);
}
/* a letter of one of the game's four alpha fonts, 18 rows, stored column by column */
static void letter(int font, u32 idx, const u8 *a, int cols, float x, float y, int skip, u32 color, float scale) {
    static u16 map[4][8192]; static int used; if (!gfx_ready() || idx >= 8192 || cols <= 0 || skip >= 18) return; if (cols > 18) cols = 18; if (skip < 0) skip = 0;
    Tex *t = &tx[MAX_SURF]; if (!t->id) { glGenTextures(1, &t->id); glBindTexture(GL_TEXTURE_2D, t->id); glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1024, 1024); t->w = t->h = 1024; }
    u32 k = map[font][idx];
    if (!k) {
        if (used == 56 * 56) { flush(); memset(map, 0, sizeof map); used = 0; } else if (t->used == serial) flush();
        k = map[font][idx] = (u16)++used; static u32 px[324]; memset(px, 0, sizeof px); for (int c = 0; c < cols; c++) for (int r = 0; r < 18; r++) px[r * 18 + c] = 0xffffffu | (u32)a[c * 18 + r] << 24;
        glBindTexture(GL_TEXTURE_2D, t->id); glTexSubImage2D(GL_TEXTURE_2D, 0, (int)((k - 1) % 56) * 18, (int)((k - 1) / 56) * 18, 18, 18, GL_RGBA, GL_UNSIGNED_BYTE, px);
    }
    k--; float u = (float)(k % 56 * 18), v = (float)(k / 56 * 18);
    static GState s; s.tex = GLYPHS; s.blend = 1; s.sblend = 5; s.dblend = 6; s.magf = s.minf = 1; s.addru = s.addrv = 3; s.cop = 4; s.carg1 = 2; s.aop = 2; s.aarg1 = 2; s.texalpha = 1;
    GVert q[6]; static const u8 c[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    for (int i = 0; i < 6; i++) { float cx = c[i][0] ? (float)cols : 0, cy = c[i][1] ? 18.0f : (float)skip; memset(&q[i], 0, 32); q[i].x = x + cx * scale; q[i].y = y + cy * scale; q[i].rhw = 1; q[i].diff = 0xff000000u | color; q[i].u = (u + cx) / 1024; q[i].v = (v + cy) / 1024; }
    gfx_draw(&s, q, 6);
}

void gfx_glyph(int font, u32 idx, const u8 *a, int cols, int x, int y, int skip, u32 color) {
    letter(font, idx, a, cols, x, y, skip, color, 1.f);
    /* Only text with the dialogue clipping origin. Exclude menus, HUD and un-clipped labels. */
    if (skip && skip < 18 && y >= GH - 134 && y <= GH - 18 && skip == GH - 117 - y &&
        x >= 0 && x < GW && idx < 8192 && cols > 0 && cols <= 18 && speech_count <= SPEECH_LIMIT) {
        if (speech_count < SPEECH_LIMIT)
            letters[speech_count] = (SpeechLetter){font, cols, x, y, skip, idx, color, a};
        speech_count++;
    }
}

/* Redraw the dialogue into the slot copy; returns the speech generation
   used, or 0 when the original frame is left untouched. At 100% that is
   the common case: redraw only when a letter overlaps a control box
   (1.3.28 "버튼을 피해 다시 그리기"); no boxes means the original box. */
static int present_speech(GLuint output, int n) {
    if (!n || n > SPEECH_LIMIT || !emu_story_text()) return 0;
    pthread_mutex_lock(&smx);
    SpeechConfig config = reading;
    int generation = speech_generation;
    pthread_mutex_unlock(&smx);
    if (config.percent == 100 && !speech_overlaps(letters, n, &config)) return 0;
    SpeechPoint pos[SPEECH_LIMIT];
    int top, percent = speech_fit(letters, n, pos, GW, GH, &config, &top);
    if (!percent) return 0;
    /* Composite only onto the copy going to the UI. Keep DirectDraw reads unchanged. */
    GLuint original = fbo;
    fbo = output;
    gfx_clear(1,0,.40f,.30f,.14f,1,0,top,GW,GH);
    gfx_clear(1,0,.99f,.95f,.78f,1,0,top+2,GW,GH);
    for (int i = 0; i < n; i++) {
        SpeechLetter *g = &letters[i];
        letter(g->font,g->idx,g->alpha,g->cols,pos[i].x,pos[i].y,g->skip,g->color,percent / 100.f);
    }
    flush();
    fbo = original;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    return generation;
}

/* ---------------- presentation ---------------- */
static u32 snap_pix[640 * 480]; static volatile int snap_req; static volatile u32 snap_done;
static u32 fps_n; static u64 fps_t; static double fps_v;
extern double emu_speed; static void view_tick(void);
void gfx_snapshot(u32 *p) { if (!up || latest < 0) { memset(p, 0, 640 * 480 * 4); return; } flush(); Slot *s = &slot[latest]; read_small(s->fbo, s->w, s->h, p); for (int i = 0; i < 640 * 480; i++) p[i] |= 0xff000000u; }
int emu_get_frame(uint32_t *out, int *seq) {       /* test harness: any thread */
    (void)seq; u32 d = snap_done; snap_req = 1; u64 t = host_ms(); while (snap_done == d && host_ms() - t < 1500) host_sleep_us(1000); memcpy(out, snap_pix, sizeof snap_pix); return snap_done != d;
}
void gfx_service(void) { if (snap_req && up) { snap_req = 0; gfx_snapshot(snap_pix); __sync_synchronize(); snap_done++; } }
void gfx_flip(void) {
    int speech = speech_count;
    speech_count = 0;
    if (!gfx_ready()) return; flush(); int w = GW * S, h = GH * S, k; static u64 pub; u64 tn = host_us(); fps_n++; if (tn - fps_t > 1000000) { fps_v = fps_n * 1e6 / (double)(tn - fps_t); fps_n = 0; fps_t = tn; }
    if (emu_speed > 1.01 && tn - pub < 12000) { gfx_service(); return; } pub = tn;
    pthread_mutex_lock(&smx);
    for (k = 0; k < NSLOT; k++) if (k != latest && k != held && k != held_prev) break;
    pthread_mutex_unlock(&smx);
    Slot *s = &slot[k]; if (!slot_size(s, w, h)) return;
    glDisable(GL_SCISSOR_TEST); glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s->fbo); glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    s->speech_gen = 0;
    s->speech_gen = present_speech(s->fbo, speech);
    /* Publish without waiting for the GPU: the slot is never the one the UI
       holds (or held last), and the fence orders the UI's sampling after
       this blit. Only if fences are unavailable do we fall back to finishing. */
    if (s->fence) glDeleteSync(s->fence);
    s->fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (s->fence) glFlush(); else glFinish();
    emu_capture_field(&s->field);
    pthread_mutex_lock(&smx); latest = k; frame_no++;
    pthread_mutex_unlock(&smx);
    gfx_service(); if (scale_req != S) make_targets();
}
double gfx_fps(void) { return fps_v; }
/* Vertical blank: the game's speed often depends on Flip waiting for the display. 60 Hz of virtual time; at normal speed the
   ticks are locked to the display the user is looking at, half a period away from the moment it picks up a frame, so that
   every frame is shown exactly once. */
static volatile u64 view_t; static volatile double view_dt = 16667;
static void view_tick(void) { u64 n = host_us(); double d = (double)(n - view_t); if (d > 3000 && d < 40000) view_dt += (d - view_dt) * 0.02; view_t = n; }
int gfx_vblank_wait(void) {        /* microseconds (real time) left until the next tick; 0 = now */
    static double last_r, last_v; static int mode; double v = vtime_msf() * 1000, r = (double)host_us(); extern int det_mode; if (det_mode) return 0;
    if (emu_speed <= 1.01 && r - (double)view_t < 100000) {
        double P = view_dt, k = floor(16667 / P + 0.5); P *= k < 1 ? 1 : k; if (P > 15000 && P < 18500) {
            if (mode != 1) { mode = 1; last_r = r - P; } double g = (double)view_t + P / 2, t = last_r + P * 0.6; g += ceil((t - g) / P) * P; if (r < g) { double w = g - r; return w > 30000 ? 0 : (int)w + 1; } last_r = r - g > P ? r : g; return 0; }
    }
    if (mode != 2 || last_v > v + 100000 || v - last_v > 50000) { mode = 2; last_v = v - 16667; } double t = last_v + 16666.7; if (v < t) return (int)((t - v) / (emu_speed > 0 ? emu_speed : 1)) + 1; last_v = v - t > 16666.7 ? v : t; return 0;
}

/* called in the GL thread of the user interface: texture with the newest frame, 0 = nothing yet.
   The slot texture lives in the shared group, so its name is valid in the UI context too.
   Framebuffer orientation: v = 1 is the top of the game screen. */
static u32 seen_frame;
void emu_view_reset(void) {   /* the UI context was lost; slot textures belong to the core context, only drop the hold */
    pthread_mutex_lock(&smx); held = held_prev = -1; seen_frame = 0; pthread_mutex_unlock(&smx);
}
int emu_view_minimap(float *out) {
    FieldTag field = {0};
    pthread_mutex_lock(&smx);
    if (held >= 0) field = slot[held].field;
    pthread_mutex_unlock(&smx);
    return field.name[0] && emu_minimap_for_frame(out, &field);
}
int emu_view_frame(int *w, int *h, int *is_new) {
    view_tick();
    pthread_mutex_lock(&smx); if (latest < 0) { pthread_mutex_unlock(&smx); return 0; }
    if (held != latest) { held_prev = held; held = latest; }
    Slot *s = &slot[held];
    /* 1.3.28 bitmask: 1 frame changed, 2 dialogue drawn with a stale
       speech generation, 4 staff_roll credits. */
    *is_new = (seen_frame != frame_no ? 1 : 0)
            | (s->speech_gen && s->speech_gen != speech_generation ? 2 : 0)
            | (s->field.credits ? 4 : 0);
    seen_frame = frame_no;
    *w = s->w; *h = s->h; GLuint t = s->tex; GLsync fence = s->fence; s->fence = NULL; pthread_mutex_unlock(&smx);
    /* Called with the UI context current: make its GPU wait for the blit
       that filled this slot, instead of the emulation thread waiting. */
    if (fence) { glWaitSync(fence, 0, GL_TIMEOUT_IGNORED); glDeleteSync(fence); }
    return (int)t;
}
