/* GL objects and state for the software renderer, and the window's frame.
 * Only what the port calls exists. A program carries no code: its fragment
 * source says whether its draws are GX draws (rasterised from g_gx) or one
 * of the port's textured 2D quads (overlay text, NES screen). */
#include "softgl_internal.h"
#include <pthread.h>

#define MAX_BUF 64
#define MAX_VAO 16
#define MAX_FBO 16
#define MAX_PROG 1024
#define MAX_SHADER 1024
#define MAX_2D_VERTS 4096

enum { KIND_GX = 1, KIND_FONT = 2 };
/* the one uniform that is read: the overlay's "texture is RGBA, not font" */
#define LOC_RGBA 1

typedef struct { u8* data; size_t size; int used; } Buf;
typedef struct { int on, size, stride; size_t off; GLuint buf; } Attr;
typedef struct { Attr a[4]; GLuint ebo; int used; } Vao;
typedef struct { GLuint tex; uint32_t* depth; int dw, dh; int used; } Fbo;
typedef struct { u8 used, kind, rgba; } Prog;
typedef struct { u8 used, kind; } Shader;

static SglTex** texs;
static int ntexs;
static Buf bufs[MAX_BUF];
static Vao vaos[MAX_VAO];
static Fbo fbos[MAX_FBO];
static Prog progs[MAX_PROG];
static Shader shaders[MAX_SHADER];

static SglState gs = {
    .zn = 0.0f, .zf = 1.0f, .bsrc = GL_ONE, .bdst = GL_ZERO, .beq = GL_FUNC_ADD,
    .zfunc = GL_LESS, .zmask = 1, .cull_face = GL_BACK, .cmask_rgb = 1, .cmask_a = 1,
};
static float clear_color[4];
static float clear_depth = 1.0f;
static int unit;
static GLuint bound_tex[8];
static GLuint cur_abuf, cur_vao, cur_prog, draw_fbo, read_fbo;
static int unpack_align = 4;
static GLenum pending_error;

/* The window's frame, top row first, is rasterised straight into a
 * streaming texture's pixels: no copy on the way to the panel. A
 * texture is locked from a frame's first draw until that frame is taken. */
static SDL_Renderer* ren;
static SDL_Texture* frame_tex[2];
static uint32_t* frame_pix[2];   /* locked pixels, or NULL */
static int frame_pitch;          /* pixels a row */
static int rec_ix;               /* the texture this frame's draws go to */
static int fly_ix;               /* the kicked frame's */
static int taken_ix;             /* the one show() puts on the panel */
static uint32_t* frame_depth;
static int FW = 320, FH = 240;

/* a kicked frame is in frame_tex[fly_ix], or on its way there, and not yet shown */
static int shown_pending;
/* pixels of replaced textures that a frame not yet rasterised may still read */
static struct { uint32_t* pix; unsigned serial; }* retired;
static int nretired, cap_retired;

static int stats;
static Uint64 stat_ticks;
static unsigned stat_frames;
static Uint32 stat_start;
static unsigned stat_reports;
static unsigned stat_direct, stat_via_gl;   /* GX draws from softgl_gx_flush, and through glDraw* */

SDL_GLContext softgl_create_context(SDL_Window* win)
{
    const char* e = getenv("PC_SOFT_SIZE");
    int w, h;
    if (e && sscanf(e, "%dx%d", &w, &h) == 2 && w >= 64 && h >= 64 && w <= 1920 && h <= 1080) {
        FW = w;
        FH = h;
    }
    stats = getenv("PC_SOFT_STATS") != NULL;
    sgl_census_on = stats;
    sgl_no_fast = getenv("PC_SOFT_NOFAST") != NULL;
    sgl_exact = getenv("PC_SOFT_EXACT") != NULL;
    sgl_onecore = getenv("PC_SOFT_ONECORE") != NULL;
    sgl_oldrows = getenv("PC_SOFT_OLDROWS") != NULL;
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    ren = SDL_CreateRenderer(win, -1, 0);
    if (!ren) return NULL;
    frame_tex[0] = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XBGR8888, SDL_TEXTUREACCESS_STREAMING, FW, FH);
    frame_tex[1] = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XBGR8888, SDL_TEXTUREACCESS_STREAMING, FW, FH);
    frame_depth = malloc((size_t)FW * FH * 4);
    if (!frame_tex[0] || !frame_tex[1] || !frame_depth) return NULL;
    frame_pitch = FW;
    gs.vp[2] = gs.sc[2] = FW;
    gs.vp[3] = gs.sc[3] = FH;
    fprintf(stderr, "[softgl] %dx%d on SDL renderer, %s\n", FW, FH, sgl_onecore ? "one thread" : "two threads");
    return (SDL_GLContext)ren;
}

/* the recording frame's pixels, its texture locked on first use; NULL on failure */
static uint32_t* frame_lock(void)
{
    if (!frame_pix[rec_ix]) {
        void* p;
        int pitch;
        if (SDL_LockTexture(frame_tex[rec_ix], NULL, &p, &pitch) != 0) return NULL;
        frame_pix[rec_ix] = p;
        frame_pitch = pitch / 4;
    }
    return frame_pix[rec_ix];
}

/* The kicked frame is finished: its texture is handed back for showing. */
static void take(void)
{
    taken_ix = fly_ix;
    if (!frame_pix[fly_ix]) return;
    SDL_UnlockTexture(frame_tex[fly_ix]);
    frame_pix[fly_ix] = NULL;
}

static void show(void)
{
    int ow = FW, oh = FH;
    SDL_Rect dst;
    SDL_GetRendererOutputSize(ren, &ow, &oh);
    /* largest rectangle of the frame's shape, centred */
    if (ow * FH > oh * FW) { dst.h = oh; dst.w = oh * FW / FH; }
    else { dst.w = ow; dst.h = ow * FH / FW; }
    dst.x = (ow - dst.w) / 2;
    dst.y = (oh - dst.h) / 2;
    if (dst.w != ow || dst.h != oh) SDL_RenderClear(ren);
    SDL_RenderCopy(ren, frame_tex[taken_ix], NULL, &dst);
    SDL_RenderPresent(ren);
}

static void turn(void)
{
    fly_ix = rec_ix;
    rec_ix ^= 1;
}

static void reap(void)
{
    int i, n = 0;
    for (i = 0; i < nretired; i++) {
        if (sgl_serial_live(retired[i].serial)) retired[n++] = retired[i];
        else free(retired[i].pix);
    }
    nretired = n;
}

/* the kicked frame is complete and on the panel */
static void settle(void)
{
    if (!shown_pending) return;
    sgl_finish();
    take();
    if (ren) show();
    shown_pending = 0;
    reap();
}

/* Every recorded draw is in its target: for whatever reads a target or
 * writes one outside the records. */
static void sync_all(void)
{
    settle();
    sgl_flush();
}

/* frees a texture's pixels once no recorded draw can read them */
static void retire(SglTex* t)
{
    if (t->pix && sgl_serial_live(t->used)) {
        if (nretired == cap_retired) {
            cap_retired = cap_retired ? cap_retired * 2 : 64;
            retired = realloc(retired, (size_t)cap_retired * sizeof(*retired));
        }
        retired[nretired].pix = t->pix;
        retired[nretired++].serial = t->used;
    } else {
        free(t->pix);
    }
    t->pix = NULL;
}

void softgl_delete_context(SDL_GLContext ctx)
{
    (void)ctx;
    sync_all();
    if (frame_tex[0]) SDL_DestroyTexture(frame_tex[0]);
    if (frame_tex[1]) SDL_DestroyTexture(frame_tex[1]);
    if (ren) SDL_DestroyRenderer(ren);
    frame_tex[0] = frame_tex[1] = NULL;
    frame_pix[0] = frame_pix[1] = NULL;
    ren = NULL;
}

void softgl_get_drawable_size(SDL_Window* win, int* w, int* h)
{
    (void)win;
    *w = FW;
    *h = FH;
}

/* Shows the frame kicked at the last swap and kicks this one: it is
 * rasterised while the game runs its next frame. */
void softgl_swap_window(SDL_Window* win)
{
    int taken = 0;
    (void)win;
    if (!ren) return;
    if (shown_pending) {
        sgl_finish();
        take();
        shown_pending = 0;
        reap();
        taken = 1;
    }
    if (!frame_pix[rec_ix]) {
        /* nothing was drawn since the last swap: the picture stays */
        if (taken) show();
    } else if (stats && stat_frames == 59 && (stat_reports + 1) % 5 == 0) {
        /* the census is read with no frame in flight */
        if (taken) show();
        sgl_flush();
        turn();
        take();
        show();
    } else {
        /* the second thread starts on this frame while the last one is shown */
        sgl_kick();
        turn();
        shown_pending = 1;
        if (taken) show();
    }

    if (stats && ++stat_frames == 60) {
        Uint32 now = SDL_GetTicks();
        double f = 1000.0 / (double)SDL_GetPerformanceFrequency() / 60.0;
        pthread_mutex_lock(&sgl_stat_mu);
        fprintf(stderr, "[softgl] %.1f fps, per frame: %.2f ms record, %.2f + %.2f ms raster, %u tris, %u px, "
                "%u draws direct, %u through GL\n",
                60000.0 / (double)(now - stat_start + 1), (double)stat_ticks * f,
                (double)sgl_stat_ns[0] / 60e6, (double)sgl_stat_ns[1] / 60e6, sgl_stat_tris / 60, sgl_stat_pixels / 60,
                stat_direct / 60, stat_via_gl / 60);
        sgl_stat_tris = sgl_stat_pixels = 0;
        stat_direct = stat_via_gl = 0;
        sgl_stat_ns[0] = sgl_stat_ns[1] = 0;
        pthread_mutex_unlock(&sgl_stat_mu);
        stat_start = now;
        stat_frames = 0;
        if (++stat_reports % 5 == 0) sgl_census_report(300);
        stat_ticks = 0;
    }
}

const SglTex* sgl_tex(GLuint id)
{
    return (id && (int)id < ntexs) ? texs[id] : NULL;
}

static SglTex* cur_tex(void)
{
    GLuint id = bound_tex[unit];
    return (id && (int)id < ntexs) ? texs[id] : NULL;
}

void glGenTextures(GLsizei n, GLuint* ids)
{
    int i, id = 1;
    for (i = 0; i < n; i++) {
        while (id < ntexs && texs[id]) id++;
        if (id >= ntexs) {
            int grow = ntexs ? ntexs * 2 : 256;
            texs = realloc(texs, (size_t)grow * sizeof(*texs));
            memset(texs + ntexs, 0, (size_t)(grow - ntexs) * sizeof(*texs));
            ntexs = grow;
        }
        texs[id] = calloc(1, sizeof(SglTex));
        texs[id]->wrap_s = texs[id]->wrap_t = GL_REPEAT;
        ids[i] = (GLuint)id;
    }
}

void glDeleteTextures(GLsizei n, const GLuint* ids)
{
    int i, k;
    for (i = 0; i < n; i++) {
        GLuint id = ids[i];
        if (!id || (int)id >= ntexs || !texs[id]) continue;
        retire(texs[id]);
        free(texs[id]);
        texs[id] = NULL;
        for (k = 0; k < 8; k++)
            if (bound_tex[k] == id) bound_tex[k] = 0;
    }
}

void glBindTexture(GLenum target, GLuint id) { (void)target; bound_tex[unit] = id; }

void glActiveTexture(GLenum u)
{
    if (u >= GL_TEXTURE0 && u < GL_TEXTURE0 + 8) unit = (int)(u - GL_TEXTURE0);
}

void glTexParameteri(GLenum target, GLenum pname, GLint v)
{
    SglTex* t = cur_tex();
    (void)target;
    if (!t) return;
    if (pname == GL_TEXTURE_WRAP_S) t->wrap_s = v;
    else if (pname == GL_TEXTURE_WRAP_T) t->wrap_t = v;
    else if (pname == GL_TEXTURE_MAG_FILTER) t->linear = v == GL_LINEAR;
}

void glTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint border,
                  GLenum fmt, GLenum type, const void* data)
{
    SglTex* t = cur_tex();
    int x, y;
    (void)target; (void)ifmt; (void)border;
    if (!t || level != 0 || w <= 0 || h <= 0) return;
    if (t->w != w || t->h != h || !t->pix || sgl_serial_live(t->used)) {
        retire(t);
        t->used = 0;
        t->pix = calloc((size_t)w * h, 4);
        t->w = w;
        t->h = h;
        if (!t->pix) { t->w = t->h = 0; return; }
    }
    if (!data) return;
    if (fmt == GL_RGBA && type == GL_UNSIGNED_BYTE) {
        memcpy(t->pix, data, (size_t)w * h * 4);
    } else if (fmt == GL_RGB && type == GL_UNSIGNED_SHORT_5_6_5) {
        const u16* s = data;
        for (x = 0; x < w * h; x++) {
            unsigned p = s[x], r = p >> 11, g = (p >> 5) & 63, b = p & 31;
            t->pix[x] = (r << 3 | r >> 2) | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2) << 16 | 0xFF000000u;
        }
    } else if (type == GL_UNSIGNED_BYTE && (fmt == GL_RED || fmt == GL_RGB)) {
        int bpp = fmt == GL_RED ? 1 : 3;
        size_t row = ((size_t)w * bpp + unpack_align - 1) / unpack_align * unpack_align;
        for (y = 0; y < h; y++) {
            const u8* s = (const u8*)data + y * row;
            for (x = 0; x < w; x++, s += bpp)
                t->pix[y * w + x] = bpp == 1 ? (s[0] | 0xFF000000u)
                                             : (s[0] | (uint32_t)s[1] << 8 | (uint32_t)s[2] << 16 | 0xFF000000u);
        }
    }
}

void glCompressedTexImage2D(GLenum target, GLint level, GLenum ifmt, GLsizei w, GLsizei h,
                            GLint border, GLsizei size, const void* data)
{
    (void)target; (void)level; (void)ifmt; (void)w; (void)h; (void)border; (void)size; (void)data;
    pending_error = GL_INVALID_ENUM;
}

void glGenBuffers(GLsizei n, GLuint* ids)
{
    int i;
    for (i = 0; i < n; i++) {
        int id;
        for (id = 1; id < MAX_BUF && bufs[id].used; id++) {}
        if (id == MAX_BUF) { ids[i] = 0; continue; }
        bufs[id].used = 1;
        ids[i] = (GLuint)id;
    }
}

void glDeleteBuffers(GLsizei n, const GLuint* ids)
{
    int i;
    for (i = 0; i < n; i++) {
        if (!ids[i] || ids[i] >= MAX_BUF) continue;
        free(bufs[ids[i]].data);
        memset(&bufs[ids[i]], 0, sizeof(Buf));
    }
}

static Buf* target_buf(GLenum target)
{
    GLuint id = target == GL_ELEMENT_ARRAY_BUFFER ? vaos[cur_vao].ebo : cur_abuf;
    return (id && id < MAX_BUF) ? &bufs[id] : NULL;
}

void glBindBuffer(GLenum target, GLuint id)
{
    if (id >= MAX_BUF) id = 0;
    if (target == GL_ELEMENT_ARRAY_BUFFER) vaos[cur_vao].ebo = id;
    else cur_abuf = id;
}

/* GX draws read g_gx.vertex_buffer itself, so its copies into a buffer are
 * dropped; storage for other buffers appears on the first write. */
void glBufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage)
{
    Buf* b = target_buf(target);
    (void)usage;
    if (!b || data == (const void*)g_gx.vertex_buffer) return;
    free(b->data);
    b->data = NULL;
    b->size = (size_t)size;
    if (data && size > 0) {
        b->data = malloc((size_t)size);
        if (b->data) memcpy(b->data, data, (size_t)size);
    }
}

void glBufferSubData(GLenum target, GLintptr off, GLsizeiptr size, const void* data)
{
    Buf* b = target_buf(target);
    if (!b || data == (const void*)g_gx.vertex_buffer) return;
    if (off < 0 || size < 0 || (size_t)off + (size_t)size > b->size) return;
    if (!b->data) b->data = calloc(1, b->size);
    if (b->data) memcpy(b->data + off, data, (size_t)size);
}

void* glMapBufferRange(GLenum target, GLintptr off, GLsizeiptr len, GLbitfield access)
{
    (void)target; (void)off; (void)len; (void)access;
    return NULL;
}

GLboolean glUnmapBuffer(GLenum target) { (void)target; return GL_TRUE; }

void glGenVertexArrays(GLsizei n, GLuint* ids)
{
    int i;
    for (i = 0; i < n; i++) {
        int id;
        for (id = 1; id < MAX_VAO && vaos[id].used; id++) {}
        if (id == MAX_VAO) { ids[i] = 0; continue; }
        vaos[id].used = 1;
        ids[i] = (GLuint)id;
    }
}

void glDeleteVertexArrays(GLsizei n, const GLuint* ids)
{
    int i;
    for (i = 0; i < n; i++) {
        if (!ids[i] || ids[i] >= MAX_VAO) continue;
        memset(&vaos[ids[i]], 0, sizeof(Vao));
        if (cur_vao == ids[i]) cur_vao = 0;
    }
}

void glBindVertexArray(GLuint id) { cur_vao = id < MAX_VAO ? id : 0; }

void glEnableVertexAttribArray(GLuint index)
{
    if (index < 4) vaos[cur_vao].a[index].on = 1;
}

void glVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean norm, GLsizei stride,
                           const void* off)
{
    Attr* a;
    (void)norm;
    if (index >= 4) return;
    a = &vaos[cur_vao].a[index];
    a->size = type == GL_FLOAT ? size : 0;
    a->stride = stride ? stride : size * 4;
    a->off = (size_t)off;
    a->buf = cur_abuf;
}

void glGenFramebuffers(GLsizei n, GLuint* ids)
{
    int i;
    for (i = 0; i < n; i++) {
        int id;
        for (id = 1; id < MAX_FBO && fbos[id].used; id++) {}
        if (id == MAX_FBO) { ids[i] = 0; continue; }
        fbos[id].used = 1;
        ids[i] = (GLuint)id;
    }
}

void glDeleteFramebuffers(GLsizei n, const GLuint* ids)
{
    int i;
    for (i = 0; i < n; i++) {
        if (!ids[i] || ids[i] >= MAX_FBO) continue;
        sync_all();
        free(fbos[ids[i]].depth);
        memset(&fbos[ids[i]], 0, sizeof(Fbo));
        if (draw_fbo == ids[i]) draw_fbo = 0;
        if (read_fbo == ids[i]) read_fbo = 0;
    }
}

void glBindFramebuffer(GLenum target, GLuint id)
{
    if (id >= MAX_FBO) id = 0;
    if (target != GL_READ_FRAMEBUFFER) draw_fbo = id;
    if (target != GL_DRAW_FRAMEBUFFER) read_fbo = id;
}

void glFramebufferTexture2D(GLenum target, GLenum attach, GLenum textarget, GLuint tex, GLint level)
{
    GLuint id = target == GL_READ_FRAMEBUFFER ? read_fbo : draw_fbo;
    (void)textarget; (void)level;
    if (id && attach == GL_COLOR_ATTACHMENT0) fbos[id].tex = tex;
}

/* depth comes with the framebuffer, sized to its colour texture */
void glGenRenderbuffers(GLsizei n, GLuint* ids) { int i; for (i = 0; i < n; i++) ids[i] = 1; }
void glDeleteRenderbuffers(GLsizei n, const GLuint* ids) { (void)n; (void)ids; }
void glBindRenderbuffer(GLenum target, GLuint id) { (void)target; (void)id; }
void glRenderbufferStorage(GLenum target, GLenum ifmt, GLsizei w, GLsizei h) { (void)target; (void)ifmt; (void)w; (void)h; }
void glFramebufferRenderbuffer(GLenum target, GLenum attach, GLenum rbtarget, GLuint rb) { (void)target; (void)attach; (void)rbtarget; (void)rb; }

static int get_target(GLuint fbo, int need_depth, SglTarget* out)
{
    Fbo* f;
    SglTex* t;
    if (!fbo) {
        uint32_t* frame = frame_lock();
        if (!frame) return 0;
        out->row0 = frame + (size_t)(FH - 1) * frame_pitch;
        out->stride = -frame_pitch;
        out->w = FW;
        out->h = FH;
        out->depth = frame_depth;
        return 1;
    }
    f = &fbos[fbo];
    t = (f->tex && (int)f->tex < ntexs) ? texs[f->tex] : NULL;
    if (!t || !t->pix) return 0;
    if (need_depth && (!f->depth || f->dw != t->w || f->dh != t->h)) {
        int i, n = t->w * t->h;
        free(f->depth);
        f->depth = malloc((size_t)n * 4);
        f->dw = t->w;
        f->dh = t->h;
        for (i = 0; f->depth && i < n; i++) f->depth[i] = (uint32_t)SGL_ZSCALE;
    }
    out->row0 = t->pix;
    out->stride = t->w;
    out->w = t->w;
    out->h = t->h;
    out->depth = (f->dw == t->w && f->dh == t->h) ? f->depth : NULL;
    return 1;
}

GLuint glCreateShader(GLenum type)
{
    int id;
    (void)type;
    for (id = 1; id < MAX_SHADER && shaders[id].used; id++) {}
    if (id == MAX_SHADER) return 0;
    shaders[id].used = 1;
    shaders[id].kind = 0;
    return (GLuint)id;
}

void glShaderSource(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lens)
{
    int i;
    (void)lens;
    if (!shader || shader >= MAX_SHADER) return;
    for (i = 0; i < count; i++) {
        if (strstr(strings[i], "u_tev_prev")) shaders[shader].kind |= KIND_GX;
        if (strstr(strings[i], "u_font")) shaders[shader].kind |= KIND_FONT;
    }
}

void glCompileShader(GLuint shader) { (void)shader; }
void glGetShaderiv(GLuint shader, GLenum pname, GLint* out) { (void)shader; (void)pname; *out = 1; }

void glGetShaderInfoLog(GLuint shader, GLsizei max, GLsizei* len, GLchar* log)
{
    (void)shader;
    if (max > 0) log[0] = 0;
    if (len) *len = 0;
}

void glDeleteShader(GLuint shader)
{
    if (shader && shader < MAX_SHADER) shaders[shader].used = 0;
}

GLuint glCreateProgram(void)
{
    int id;
    for (id = 1; id < MAX_PROG && progs[id].used; id++) {}
    if (id == MAX_PROG) return 0;
    progs[id].used = 1;
    progs[id].kind = 0;
    progs[id].rgba = 0;
    return (GLuint)id;
}

void glAttachShader(GLuint prog, GLuint shader)
{
    if (prog && prog < MAX_PROG && shader && shader < MAX_SHADER) progs[prog].kind |= shaders[shader].kind;
}

void glBindAttribLocation(GLuint prog, GLuint index, const GLchar* name) { (void)prog; (void)index; (void)name; }
void glLinkProgram(GLuint prog) { (void)prog; }
void glGetProgramiv(GLuint prog, GLenum pname, GLint* out) { (void)prog; (void)pname; *out = 1; }

void glGetProgramInfoLog(GLuint prog, GLsizei max, GLsizei* len, GLchar* log)
{
    (void)prog;
    if (max > 0) log[0] = 0;
    if (len) *len = 0;
}

void glDeleteProgram(GLuint prog)
{
    if (prog && prog < MAX_PROG) progs[prog].used = 0;
}

void glUseProgram(GLuint prog) { cur_prog = prog < MAX_PROG ? prog : 0; }

GLint glGetUniformLocation(GLuint prog, const GLchar* name)
{
    (void)prog;
    return strcmp(name, "u_rgba") == 0 ? LOC_RGBA : -1;
}

void glUniform1i(GLint loc, GLint v)
{
    if (loc == LOC_RGBA) progs[cur_prog].rgba = v != 0;
}

void glUniform1f(GLint loc, GLfloat v) { (void)loc; (void)v; }
void glUniform2i(GLint loc, GLint a, GLint b) { (void)loc; (void)a; (void)b; }
void glUniform4i(GLint loc, GLint a, GLint b, GLint c, GLint d) { (void)loc; (void)a; (void)b; (void)c; (void)d; }
void glUniform4f(GLint loc, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { (void)loc; (void)a; (void)b; (void)c; (void)d; }
void glUniform3iv(GLint loc, GLsizei n, const GLint* v) { (void)loc; (void)n; (void)v; }
void glUniform4iv(GLint loc, GLsizei n, const GLint* v) { (void)loc; (void)n; (void)v; }
void glUniform3fv(GLint loc, GLsizei n, const GLfloat* v) { (void)loc; (void)n; (void)v; }
void glUniform4fv(GLint loc, GLsizei n, const GLfloat* v) { (void)loc; (void)n; (void)v; }
void glUniformMatrix3fv(GLint loc, GLsizei n, GLboolean t, const GLfloat* v) { (void)loc; (void)n; (void)t; (void)v; }
void glUniformMatrix4fv(GLint loc, GLsizei n, GLboolean t, const GLfloat* v) { (void)loc; (void)n; (void)t; (void)v; }

static int* cap(GLenum c)
{
    switch (c) {
    case GL_BLEND: return &gs.blend;
    case GL_DEPTH_TEST: return &gs.ztest;
    case GL_SCISSOR_TEST: return &gs.sc_on;
    case GL_CULL_FACE: return &gs.cull;
    default: return NULL;
    }
}

void glEnable(GLenum c) { int* p = cap(c); if (p) *p = 1; }
void glDisable(GLenum c) { int* p = cap(c); if (p) *p = 0; }
GLboolean glIsEnabled(GLenum c) { int* p = cap(c); return p && *p; }

void glGetIntegerv(GLenum pname, GLint* out)
{
    switch (pname) {
    case GL_VIEWPORT: memcpy(out, gs.vp, sizeof(gs.vp)); break;
    case GL_CURRENT_PROGRAM: *out = (GLint)cur_prog; break;
    case GL_VERTEX_ARRAY_BINDING: *out = (GLint)cur_vao; break;
    case GL_ARRAY_BUFFER_BINDING: *out = (GLint)cur_abuf; break;
    case GL_ACTIVE_TEXTURE: *out = GL_TEXTURE0 + unit; break;
    case GL_TEXTURE_BINDING_2D: *out = (GLint)bound_tex[unit]; break;
    case GL_FRAMEBUFFER_BINDING: *out = (GLint)draw_fbo; break;
    case GL_BLEND_SRC_RGB: *out = gs.bsrc; break;
    case GL_BLEND_DST_RGB: *out = gs.bdst; break;
    default: *out = 0; break;
    }
}

const GLubyte* glGetString(GLenum name)
{
    switch (name) {
    case GL_RENDERER: return (const GLubyte*)"softgl";
    case GL_VERSION: return (const GLubyte*)"software GX rasteriser";
    case GL_VENDOR: return (const GLubyte*)"softgl";
    default: return (const GLubyte*)"";
    }
}

const GLubyte* glGetStringi(GLenum name, GLuint index) { (void)name; (void)index; return (const GLubyte*)""; }

GLenum glGetError(void)
{
    GLenum e = pending_error;
    pending_error = GL_NO_ERROR;
    return e;
}

void glViewport(GLint x, GLint y, GLsizei w, GLsizei h) { gs.vp[0] = x; gs.vp[1] = y; gs.vp[2] = w; gs.vp[3] = h; }
void glScissor(GLint x, GLint y, GLsizei w, GLsizei h) { gs.sc[0] = x; gs.sc[1] = y; gs.sc[2] = w; gs.sc[3] = h; }
void glDepthRange(GLdouble n, GLdouble f) { gs.zn = (float)n; gs.zf = (float)f; }
void glDepthFunc(GLenum func) { gs.zfunc = (int)func; }
void glDepthMask(GLboolean on) { gs.zmask = on != 0; }
void glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) { (void)g; (void)b; gs.cmask_rgb = r != 0; gs.cmask_a = a != 0; }
void glCullFace(GLenum face) { gs.cull_face = (int)face; }
void glBlendFunc(GLenum src, GLenum dst) { gs.bsrc = (int)src; gs.bdst = (int)dst; }
void glBlendEquation(GLenum eq) { gs.beq = (int)eq; }
void glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { clear_color[0] = r; clear_color[1] = g; clear_color[2] = b; clear_color[3] = a; }
void glClearDepth(GLdouble d) { clear_depth = (float)d; }
void glPointSize(GLfloat s) { (void)s; }
void glLineWidth(GLfloat w) { (void)w; }
void glFlush(void) {}

void glPixelStorei(GLenum pname, GLint v)
{
    if (pname == GL_UNPACK_ALIGNMENT && v > 0) unpack_align = v;
}

static int to8(float f)
{
    int v = (int)(f * 255.0f + 0.5f);
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

/* Draws to the window are recorded. A texture target is drawn at once, with
 * everything recorded before it done first: later draws may sample it. */
void glClear(GLbitfield mask)
{
    SglTarget tg;
    int x0 = 0, y0 = 0, x1, y1, flags = 0;
    uint32_t c, z;
    float d = clear_depth < 0 ? 0 : clear_depth > 1 ? 1 : clear_depth;
    if (draw_fbo) sync_all();
    if (!get_target(draw_fbo, (mask & GL_DEPTH_BUFFER_BIT) != 0, &tg)) return;
    x1 = tg.w;
    y1 = tg.h;
    if (gs.sc_on) {
        if (gs.sc[0] > x0) x0 = gs.sc[0];
        if (gs.sc[1] > y0) y0 = gs.sc[1];
        if (gs.sc[0] + gs.sc[2] < x1) x1 = gs.sc[0] + gs.sc[2];
        if (gs.sc[1] + gs.sc[3] < y1) y1 = gs.sc[1] + gs.sc[3];
    }
    if (x0 >= x1 || y0 >= y1) return;
    if ((mask & GL_COLOR_BUFFER_BIT) && gs.cmask_rgb) flags |= 1;
    if ((mask & GL_DEPTH_BUFFER_BIT) && gs.zmask && tg.depth) flags |= 2;
    if (!flags) return;
    c = (uint32_t)to8(clear_color[0]) | (uint32_t)to8(clear_color[1]) << 8 |
        (uint32_t)to8(clear_color[2]) << 16 | (uint32_t)to8(clear_color[3]) << 24;
    z = (uint32_t)(d * SGL_ZSCALE);
    sgl_clear(&tg, x0, y0, x1, y1, flags, c, z);
    if (draw_fbo) sgl_flush();
}

/* nearest neighbour; either rectangle may run backwards to flip */
void glBlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1,
                       GLint dy1, GLbitfield mask, GLenum filter)
{
    SglTarget s, d;
    int xa, xb, ya, yb, x, y;
    float kx, ky;
    (void)filter;
    if (!(mask & GL_COLOR_BUFFER_BIT) || dx0 == dx1 || dy0 == dy1) return;
    sync_all();
    if (!get_target(read_fbo, 0, &s) || !get_target(draw_fbo, 0, &d)) return;
    kx = (float)(sx1 - sx0) / (float)(dx1 - dx0);
    ky = (float)(sy1 - sy0) / (float)(dy1 - dy0);
    xa = dx0 < dx1 ? dx0 : dx1; xb = dx0 < dx1 ? dx1 : dx0;
    ya = dy0 < dy1 ? dy0 : dy1; yb = dy0 < dy1 ? dy1 : dy0;
    if (xa < 0) xa = 0;
    if (ya < 0) ya = 0;
    if (xb > d.w) xb = d.w;
    if (yb > d.h) yb = d.h;
    for (y = ya; y < yb; y++) {
        int sy = (int)floorf((float)sy0 + ((float)(y - dy0) + 0.5f) * ky);
        uint32_t* drow = d.row0 + y * d.stride;
        const uint32_t* srow;
        if (sy < 0 || sy >= s.h) continue;
        srow = s.row0 + sy * s.stride;
        for (x = xa; x < xb; x++) {
            int sx = (int)floorf((float)sx0 + ((float)(x - dx0) + 0.5f) * kx);
            if (sx >= 0 && sx < s.w) drow[x] = srow[sx];
        }
    }
}

void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, void* out)
{
    SglTarget s;
    int j;
    sync_all();
    if (fmt != GL_RGBA || type != GL_UNSIGNED_BYTE || !get_target(read_fbo, 0, &s)) return;
    if (x < 0 || y < 0 || x + w > s.w || y + h > s.h) return;
    for (j = 0; j < h; j++)
        memcpy((uint32_t*)out + (size_t)j * w, s.row0 + (y + j) * s.stride + x, (size_t)w * 4);
}

static const float* attr_at(const Attr* a, int i)
{
    const Buf* b = &bufs[a->buf];
    size_t at = a->off + (size_t)i * a->stride;
    if (!a->on || !a->size || !b->data || at + (size_t)a->size * 4 > b->size) return NULL;
    return (const float*)(b->data + at);
}

/* The port's quad programs: position already in clip space, one texture,
 * optional vertex colour. Font textures carry coverage in red. */
static void draw_2d(SglTarget* tg, const Prog* p, GLenum mode, int first, int count)
{
    static SglVert v[MAX_2D_VERTS];
    const Vao* vao = &vaos[cur_vao];
    SglDraw d;
    SglStage* st = &d.st[0];
    int font = (p->kind & KIND_FONT) && !p->rgba, i, k;

    if (count > MAX_2D_VERTS) count = MAX_2D_VERTS;
    for (i = 0; i < count; i++) {
        const float* pos = attr_at(&vao->a[0], first + i);
        const float* uv = attr_at(&vao->a[1], first + i);
        const float* col = attr_at(&vao->a[2], first + i);
        if (!pos) return;
        memset(&v[i], 0, sizeof(v[i]));
        v[i].x = pos[0];
        v[i].y = pos[1];
        v[i].w = 1.0f;
        if (uv) { v[i].uv[0][0] = uv[0]; v[i].uv[0][1] = uv[1]; }
        for (k = 0; k < 4; k++) v[i].c[k] = col ? col[k] * 255.0f : 255.0f;
    }

    memset(&d, 0, sizeof(d));
    d.nstages = 1;
    d.acomp0 = d.acomp1 = 7;
    st->tex = sgl_tex(bound_tex[0]);
    for (k = 0; k < 4; k++) { st->tswap[k] = font ? 0 : k; st->rswap[k] = k; }
    st->cclamp = st->aclamp = 1;
    /* inputs default to 0 = PREV; 15 and 7 are the constant zero */
    st->cin[0] = st->cin[1] = st->cin[2] = st->cin[3] = 15;
    st->ain[0] = st->ain[1] = st->ain[2] = st->ain[3] = 7;
    if (font) {
        st->cin[3] = 10;                 /* colour = vertex colour */
    } else {
        st->cin[1] = 8; st->cin[2] = 10; /* colour = texture * vertex colour */
    }
    st->ain[1] = 4; st->ain[2] = 5;      /* alpha = texture alpha * vertex alpha */
    sgl_draw(tg, &gs, &d, v, count, mode, NULL, 0);
}

static void draw(GLenum mode, int first, int count, int indexed)
{
    const Prog* p = &progs[cur_prog];
    SglTarget tg;
    Uint64 t0 = 0;
    if (!cur_prog) return;
    if (draw_fbo) sync_all();
    if (!get_target(draw_fbo, 1, &tg)) return;
    if (stats) t0 = SDL_GetPerformanceCounter();
    if (p->kind & KIND_GX) {
        const Buf* eb = &bufs[vaos[cur_vao].ebo];
        const GLushort* idx = NULL;
        if (indexed) {
            if (!eb->data || (size_t)count * 2 > eb->size) return;
            idx = (const GLushort*)eb->data;
        }
        stat_via_gl++;
        sgl_gx_draw(&tg, &gs, mode, g_gx.current_vertex_idx, idx, count);
    } else if (!indexed) {
        draw_2d(&tg, p, mode, first, count);
    }
    if (stats) stat_ticks += SDL_GetPerformanceCounter() - t0;
    if (draw_fbo) sgl_flush();
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count) { draw(mode, first, count, 0); }

/* GX's depth, mask, cull and blend settings, as the GL state the port's
 * glEnable/glDepthFunc/glBlendFunc calls would leave. */
static void gx_state(void)
{
    static const int zf[8] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };
    static const int bs[8] = { GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA,
                               GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };
    static const int bd[8] = { GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA,
                               GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };
    unsigned f = (unsigned)g_gx.z_compare_func, src = (unsigned)g_gx.blend_src, dst = (unsigned)g_gx.blend_dst;

    gs.ztest = g_gx.z_compare_enable != 0;
    if (gs.ztest) gs.zfunc = f < 8 ? zf[f] : GL_LEQUAL;
    gs.zmask = g_gx.z_update_enable != 0;
    gs.cmask_rgb = g_gx.color_update_enable != 0;
    gs.cmask_a = g_gx.alpha_update_enable != 0;
    gs.cull = g_gx.cull_mode != 0;   /* GX_CULL_NONE, FRONT, BACK, ALL */
    if (gs.cull) gs.cull_face = g_gx.cull_mode == 1 ? GL_FRONT : g_gx.cull_mode == 2 ? GL_BACK : GL_FRONT_AND_BACK;
    gs.blend = g_gx.blend_mode == 1 || g_gx.blend_mode == 3;   /* GX_BM_BLEND, GX_BM_SUBTRACT */
    gs.beq = GL_FUNC_ADD;
    if (g_gx.blend_mode == 3) {
        gs.beq = GL_FUNC_REVERSE_SUBTRACT;
        gs.bsrc = gs.bdst = GL_ONE;
    } else if (g_gx.blend_mode == 1) {
        gs.bsrc = src < 8 ? bs[src] : GL_ONE;
        gs.bdst = dst < 8 ? bd[dst] : GL_ZERO;
        /* the EFB's alpha is not GL's: destination alpha stands for the source's */
        if (src == 6 && dst == 7) { gs.bsrc = GL_SRC_ALPHA; gs.bdst = GL_ONE_MINUS_SRC_ALPHA; }
    }
}

/* pc_gx_flush_vertices' draw: count vertices in g_gx.vertex_buffer under
 * g_gx's state. quad_idx turns each four vertices into two triangles. */
void softgl_gx_flush(int prim, int count, const unsigned short* quad_idx)
{
    SglTarget tg;
    Uint64 t0 = 0;
    GLenum mode;
    switch (prim) {
    case 0x98: mode = GL_TRIANGLE_STRIP; break;
    case 0xA0: mode = GL_TRIANGLE_FAN; break;
    case 0xA8: mode = GL_LINES; break;
    case 0xB0: mode = GL_LINE_STRIP; break;
    case 0xB8: mode = GL_POINTS; break;
    default: mode = GL_TRIANGLES; break;
    }
    gx_state();
    if (draw_fbo) sync_all();
    if (!get_target(draw_fbo, 1, &tg)) return;
    if (stats) t0 = SDL_GetPerformanceCounter();
    stat_direct++;
    if (prim == 0x80) sgl_gx_draw(&tg, &gs, GL_TRIANGLES, count, quad_idx, count / 4 * 6);   /* GX_QUADS */
    else sgl_gx_draw(&tg, &gs, mode, count, NULL, count);
    gs.beq = GL_FUNC_ADD;
    if (stats) stat_ticks += SDL_GetPerformanceCounter() - t0;
    if (draw_fbo) sgl_flush();
}

void glDrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices)
{
    (void)indices;
    if (type == GL_UNSIGNED_SHORT) draw(mode, 0, count, 1);
}

void glDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void* indices, GLint base)
{
    (void)base;
    glDrawElements(mode, count, type, indices);
}
