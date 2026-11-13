// wgl.c — context lifecycle and the GLES3/WebGL2 entry surface. Resource tables are name-indexed
// (name = slot + 1, 0 is reserved like real GL). The bindings call these directly with GL enum
// values as plain integers. Everything outside this surface (getParameter exotic queries, full
// introspection variants) is handled in the bindings layer.
#include "wgl.h"
#include "wgl_parse.h"

static const char* gVersion = "WebGL 2.0 (okernel software GL)";
static const char* gRenderer = "okernel software rasterizer";
static const char* gVendor = "okernel";
static void snprintf_k2(char* dst, int n, const char* s) { int i = 0; while (s[i] && i < n - 1) { dst[i] = s[i]; i++; } dst[i] = 0; }

// ---------------------------------------------------------------- object tables
#define TABDEF(fname, t, arr, n, cap, next)     static t* fname(struct wgl_ctx* c) {         if (c->n >= c->cap) {             int nc = c->cap * 2 + 16;             t** nt = (t**)w_malloc((size_t)nc * sizeof(t*));             if (!nt) return 0;             if (c->arr) { memcpy(nt, c->arr, (size_t)c->n * sizeof(t*)); w_free(c->arr); }             c->arr = nt; c->cap = nc;         }         t* o = (t*)w_malloc(sizeof(t));         if (!o) return 0;         memset(o, 0, sizeof *o);         o->used = 1;         o->name = (uint32_t)(++c->next);         c->arr[c->n++] = o;         return o;     }

TABDEF(tab_tex, struct wgl_tex, tex, ntex, tex_cap, tex_next)
TABDEF(tab_buf, struct wgl_buf, bufs, nbufs, bufs_cap, bufs_next)
TABDEF(tab_vao, struct wgl_vao, vaos, nvaos, vaos_cap, vaos_next)
TABDEF(tab_rb, struct wgl_rb, rbs, nrbs, rbs_cap, rbs_next)
TABDEF(tab_fbo, struct wgl_fbo, fbos, nfbos, fbos_cap, fbos_next)
TABDEF(tab_sh, struct wgl_shader, shs, nshs, shs_cap, shs_next)
TABDEF(tab_prog, struct wgl_program, progs, nprogs, progs_cap, progs_next)
TABDEF(tab_samp, struct wgl_sampler, samps, nsamps, samps_cap, samps_next)
TABDEF(tab_q, struct wgl_query, qs, nqs, qs_cap, qs_next)


struct wgl_tex* wgl_tex_of(struct wgl_ctx* c, uint32_t name) {
    for (int i = 0; i < c->ntex; i++) if (c->tex[i]->used && c->tex[i]->name == name) return c->tex[i];
    return 0;
}
struct wgl_buf* wgl_buf_of(struct wgl_ctx* c, uint32_t name) {
    for (int i = 0; i < c->nbufs; i++) if (c->bufs[i]->used && c->bufs[i]->name == name) return c->bufs[i];
    return 0;
}
struct wgl_vao* wgl_vao_of(struct wgl_ctx* c, uint32_t name) {
    for (int i = 0; i < c->nvaos; i++) if (c->vaos[i]->used && c->vaos[i]->name == name) return c->vaos[i];
    return 0;
}
struct wgl_rb* wgl_rb_of(struct wgl_ctx* c, uint32_t name) {
    for (int i = 0; i < c->nrbs; i++) if (c->rbs[i]->used && c->rbs[i]->name == name) return c->rbs[i];
    return 0;
}
struct wgl_fbo* wgl_fbo_of(struct wgl_ctx* c, uint32_t name) {
    for (int i = 0; i < c->nfbos; i++) if (c->fbos[i]->used && c->fbos[i]->name == name) return c->fbos[i];
    return 0;
}
struct wgl_shader* wgl_sh_of(struct wgl_ctx* c, uint32_t name) {
    for (int i = 0; i < c->nshs; i++) if (c->shs[i]->used && c->shs[i]->name == name) return c->shs[i];
    return 0;
}
struct wgl_program* wgl_prog_of(struct wgl_ctx* c, uint32_t name) {
    for (int i = 0; i < c->nprogs; i++) if (c->progs[i]->used && c->progs[i]->name == name) return c->progs[i];
    return 0;
}
struct wgl_sampler* wgl_samp_of(struct wgl_ctx* c, uint32_t name) {
    for (int i = 0; i < c->nsamps; i++) if (c->samps[i]->used && c->samps[i]->name == name) return c->samps[i];
    return 0;
}
struct wgl_query* wgl_q_of(struct wgl_ctx* c, uint32_t name) {
    for (int i = 0; i < c->nqs; i++) if (c->qs[i]->used && c->qs[i]->name == name) return c->qs[i];
    return 0;
}

// ---------------------------------------------------------------- lifecycle
static void def_fb_alloc(struct wgl_ctx* c) {
    size_t npix = (size_t)c->w * c->h;
    w_free(c->cbuf);
    w_free(c->dbuf);
    w_free(c->sbuf);
    c->cbuf = (uint8_t*)w_malloc(npix * 4);
    c->dbuf = (float*)w_malloc(npix * 4);
    c->sbuf = (uint8_t*)w_malloc(npix);
    if (c->cbuf) memset(c->cbuf, 0, npix * 4);
    if (c->dbuf) memset(c->dbuf, 0, npix * 4);
    if (c->sbuf) memset(c->sbuf, 0, npix);
}

struct wgl_ctx* wgl_new(int w, int h, int alpha, int depth, int stencil, int premul, int preserve) {
    struct wgl_ctx* c = (struct wgl_ctx*)w_malloc(sizeof(struct wgl_ctx));
    if (!c) return 0;
    memset(c, 0, sizeof *c);
    c->w = w;
    c->h = h;
    c->alpha = alpha;
    c->depth_bit = depth;
    c->stencil_bit = stencil;
    c->premul = premul;
    c->preserve = preserve;
    def_fb_alloc(c);
    // GL defaults
    c->depthrange[0] = 0;
    c->depthrange[1] = 1;
    c->cleardepth = 1.0f;
    c->clearcol[0] = c->clearcol[1] = c->clearcol[2] = c->clearcol[3] = 0;
    c->depthfunc = 0x0201;               // LESS
    for (int i = 0; i < 2; i++) {
        c->stfunc[i] = 0x207;            // ALWAYS
        c->stop_sf[i] = 0x1E00;          // KEEP
        c->stop_dp[i] = 0x1E00;
        c->stmask[i] = 0xFF;
        c->stref[i] = 0;
        c->stvalmask[i] = 0xFF;
    }
    c->blend_rgb_s = 1;                  // ONE
    c->blend_rgb_d = 0;
    c->blend_a_s = 1;
    c->blend_a_d = 0;
    c->blend_op_rgb = 0x8006;
    c->blend_op_a = 0x8006;
    c->frontface = 0x0901;               // CCW
    c->cullface = 0x0405;                // BACK
    c->cwmask[0] = c->cwmask[1] = c->cwmask[2] = c->cwmask[3] = 1;
    for (int i = 0; i < WGL_MAX_ATTS; i++)
        for (int k = 0; k < 4; k++) c->fbo_cwmask[i][k] = 1;
    c->depthmask = 1;
    c->unpack[0] = 4;                    // alignment
    c->primrestart = -1;
    c->psize_min = 1;
    c->psize_max = 1024;
    c->vp[2] = w;
    c->vp[3] = h;
    // default VAO (name 0)
    c->vao = tab_vao(c);
    if (c->vao) c->vao->name = 0;
    return c;
}

void wgl_free(struct wgl_ctx* c) {
    if (!c) return;
    for (int i = 0; i < c->ntex; i++) {
        for (int l = 0; l < WGL_MAX_LEVELS; l++) w_free(c->tex[i]->lv[l].data);
        w_free(c->tex[i]);
    }
    w_free(c->tex);
    for (int i = 0; i < c->nbufs; i++) { w_free(c->bufs[i]->data); w_free(c->bufs[i]); }
    w_free(c->bufs);
    for (int i = 0; i < c->nvaos; i++) w_free(c->vaos[i]);
    w_free(c->vaos);
    for (int i = 0; i < c->nrbs; i++) { w_free(c->rbs[i]->data); w_free(c->rbs[i]); }
    w_free(c->rbs);
    for (int i = 0; i < c->nfbos; i++) w_free(c->fbos[i]);
    w_free(c->fbos);
    for (int i = 0; i < c->nshs; i++) {
        w_free(c->shs[i]->src);
        if (c->shs[i]->ast) glsl_ast_free((struct gl_ast*)c->shs[i]->ast);
        w_free(c->shs[i]);
    }
    w_free(c->shs);
    for (int i = 0; i < c->nprogs; i++) {
        wgl_prog_free(&c->progs[i]->p);
        w_free(c->progs[i]);
    }
    w_free(c->progs);
    for (int i = 0; i < c->nsamps; i++) w_free(c->samps[i]);
    w_free(c->samps);
    for (int i = 0; i < c->nqs; i++) w_free(c->qs[i]);
    w_free(c->qs);
    w_free(c->ubof);
    wgl_exec_free(c->ex);
    w_free(c->vb);
    w_free(c->cbuf);
    w_free(c->dbuf);
    w_free(c->sbuf);
    w_free(c);
}

int wgl_resize(struct wgl_ctx* c, int w, int h) {
    if (w < 0 || h < 0 || (size_t)w * h > 8u * 1024 * 1024) return 0;
    c->w = w;
    c->h = h;
    def_fb_alloc(c);
    c->vp[2] = w;
    c->vp[3] = h;
    return 1;
}

// composite the drawing buffer into the publish surface (a struct wcv)
#include "wcanvas.h"
void wgl_publish(struct wgl_ctx* c) {
    struct wcv* out = (struct wcv*)c->out;
    if (!out || !c->cbuf) return;
    if (wcv_width(out) != c->w || wcv_height(out) != c->h) wcv_resize(out, c->w, c->h);
    uint32_t* px = wcv_pixels(out);
    size_t n = (size_t)c->w * c->h;
    for (size_t i = 0; i < n; i++) {
        uint8_t r = c->cbuf[i * 4], g = c->cbuf[i * 4 + 1], b = c->cbuf[i * 4 + 2], a = c->cbuf[i * 4 + 3];
        // the drawing buffer is premultiplied-alpha by default; the 2D canvas is straight alpha
        if (c->alpha && !c->premul) {
            // straight rendering: publish as-is
        } else if (c->alpha && c->premul) {
            // un-premultiply into straight alpha
            if (a > 0) {
                r = (uint8_t)((unsigned)r * 255 / a);
                g = (uint8_t)((unsigned)g * 255 / a);
                b = (uint8_t)((unsigned)b * 255 / a);
            } else { r = g = b = 0; }
        } else {
            a = 255;
        }
        px[i] = (uint32_t)a << 24 | (uint32_t)r << 16 | (uint32_t)g << 8 | b;
    }
    wcv_touch(out);
}

// ---------------------------------------------------------------- shader/program entries
int wgl_shader_source(struct wgl_ctx* c, struct wgl_shader* s, const char* src, size_t len) {
    (void)c;
    if (!s) return 0;
    w_free(s->src);
    s->src = (char*)w_malloc(len + 1);
    if (!s->src) return 0;
    memcpy(s->src, src, len);
    s->src[len] = 0;
    s->compiled = 0;
    if (s->ast) { glsl_ast_free((struct gl_ast*)s->ast); s->ast = 0; }
    return 1;
}

int wgl_compile_shader(struct wgl_ctx* c, struct wgl_shader* s) {
    (void)c;
    if (!s || !s->src) return 0;
    s->log[0] = 0;
    if (s->ast) { glsl_ast_free((struct gl_ast*)s->ast); s->ast = 0; }
    s->ast = glsl_parse(s->src, strlen(s->src), s->log, sizeof s->log);
    s->compiled = s->ast != 0;
    if (!s->compiled && !s->log[0]) snprintf_k2(s->log, sizeof s->log, "out of memory");
    return s->compiled;
}

int wgl_link_program(struct wgl_ctx* c, struct wgl_program* p) {
    (void)c;
    if (!p || !p->vs || !p->fs) return 0;
    if (!p->vs->compiled || !p->fs->compiled) {
        snprintf_k2(p->p.log, sizeof p->p.log, "shaders not compiled");
        return 0;
    }
    wgl_prog_free(&p->p);
    memset(p->p.log, 0, sizeof p->p.log);
    int ok = wgl_lower((struct gl_ast*)p->vs->ast, (struct gl_ast*)p->fs->ast, &p->p,
                       p->p.log, sizeof p->p.log);
    if (ok) {
        for (int i = 0; i < WGL_MAX_ATTS; i++) p->p.color_out[i] = p->p.color_out[i];
    }
    return ok;
}

// ---------------------------------------------------------------- buffers
static void buf_data(struct wgl_ctx* c, struct wgl_buf* b, size_t size, const void* data, int usage) {
    if (size > b->cap) {
        w_free(b->data);
        b->data = (uint8_t*)w_malloc(size + 32);
        b->cap = size + 32;
    }
    b->size = size;
    b->usage = usage;
    if (data) memcpy(b->data, data, size);
    (void)c;
}

// ---------------------------------------------------------------- uniforms
static struct gl_uni* uni_at(struct gl_prog* p, int loc) {
    loc &= 0xFFFF;
    if (loc < 0 || loc >= p->nun) return 0;
    return &p->uni[loc];
}

void wgl_uniform_write(struct gl_ctx_fwd* cfwd, int loc, int comps, int count, int transpose,
                       const float* v, int isint, const int* iv, int sampler_ok) {
    (void)cfwd; (void)sampler_ok;
    // implemented via the current program's table; cfwd trick avoided: see wgl_uniform below
    (void)loc; (void)comps; (void)count; (void)transpose; (void)v; (void)isint; (void)iv;
}

// main uniform setter: loc = uni index + array offset (JS passes loc+elem)
static void uniform_set(struct wgl_ctx* c, int loc, int comps, int count, int transpose,
                        const float* v, const int* iv, int isint) {
    struct gl_prog* p = c->prog ? &c->prog->p : 0;
    if (!p || !p->linked) return;
    int idx = loc & 0xFFFF;
    int elem = loc >> 16;               // (JS packs elem<<16 when needed; plain loc = idx)
    struct gl_uni* u = uni_at(p, idx);
    if (!u) return;
    if (u->sampler && isint) {
        if (u->ioff >= 0 && u->ioff + elem * u->stride < WGL_MAX_UNIFORM)
            p->idata[u->ioff + elem * u->stride] = iv[0];
        return;
    }
    if (u->cols) {
        // matrix: comps = dim, cols*dim values per element; column-major in, stored column-major
        int cols = u->cols, rows = u->rows;
        int nmats = count;
        for (int m = 0; m < nmats; m++) {
            const float* src = v + (size_t)m * cols * rows;
            int foff = u->foff + (elem + m) * u->stride;
            if (foff + cols * 4 > WGL_MAX_UNIFORM) return;
            for (int j = 0; j < cols; j++)
                for (int i = 0; i < rows; i++) {
                    float val = transpose ? src[i * cols + j] : src[j * rows + i];
                    p->udata[foff + j * 4 + i] = val;
                }
        }
        return;
    }
    int fbase = u->foff + elem * u->stride;
    int ibase = u->ioff + elem * u->stride;
    for (int e = 0; e < count; e++) {
        for (int k = 0; k < comps; k++) {
            float val = v ? v[(size_t)e * comps + k] : (float)iv[(size_t)e * comps + k];
            if (isint) {
                int off = ibase + e * u->stride + k;
                if (off >= 0 && off < WGL_MAX_UNIFORM) p->idata[off] = (int)val;
            } else {
                int off = fbase + e * u->stride + k;
                if (off >= 0 && off < WGL_MAX_UNIFORM) p->udata[off] = val;
            }
        }
    }
}


// ---------------------------------------------------------------- state setters
void wgl_viewport(struct wgl_ctx* c, int x, int y, int w, int h) {
    c->vp[0] = x; c->vp[1] = y; c->vp[2] = w; c->vp[3] = h;
}
void wgl_scissor(struct wgl_ctx* c, int x, int y, int w, int h) {
    c->scissor[0] = x; c->scissor[1] = y; c->scissor[2] = w; c->scissor[3] = h;
}
void wgl_enable(struct wgl_ctx* c, int cap) {
    switch (cap) {
    case 0x0BE2: c->cap_blend = 1; break;
    case 0x0B71: c->cap_depth = 1; break;
    case 0x0B90: c->cap_stencil = 1; break;
    case 0x0B44: c->cap_cull = 1; break;
    case 0x0C11: c->cap_scissor = 1; break;
    case 0x0BD0: c->cap_dither = 1; break;
    case 0x8037: c->cap_poloffs = 1; break;
    case 0x800A: c->cap_rasd = 1; break;
    case 0x0B04: c->cap_logic = 1; break;
    }
}
void wgl_disable(struct wgl_ctx* c, int cap) {
    switch (cap) {
    case 0x0BE2: c->cap_blend = 0; break;
    case 0x0B71: c->cap_depth = 0; break;
    case 0x0B90: c->cap_stencil = 0; break;
    case 0x0B44: c->cap_cull = 0; break;
    case 0x0C11: c->cap_scissor = 0; break;
    case 0x0BD0: c->cap_dither = 0; break;
    case 0x8037: c->cap_poloffs = 0; break;
    case 0x800A: c->cap_rasd = 0; break;
    case 0x0B04: c->cap_logic = 0; break;
    }
}
void wgl_clearcolor(struct wgl_ctx* c, float r, float g, float b, float a) {
    c->clearcol[0] = r; c->clearcol[1] = g; c->clearcol[2] = b; c->clearcol[3] = a;
}
void wgl_cleardepth(struct wgl_ctx* c, float d) { c->cleardepth = d; }
void wgl_clearstencil(struct wgl_ctx* c, int s) { c->clearstencil = s; }
void wgl_blendfunc(struct wgl_ctx* c, int s, int d) {
    c->blend_rgb_s = c->blend_a_s = s;
    c->blend_rgb_d = c->blend_a_d = d;
}
void wgl_blendfuncsep(struct wgl_ctx* c, int srgb, int drgb, int sa, int da) {
    c->blend_rgb_s = srgb; c->blend_rgb_d = drgb; c->blend_a_s = sa; c->blend_a_d = da;
}
void wgl_blendcolor(struct wgl_ctx* c, float r, float g, float b, float a) {
    c->blend_col[0] = r; c->blend_col[1] = g; c->blend_col[2] = b; c->blend_col[3] = a;
}
void wgl_blendequation(struct wgl_ctx* c, int op) { c->blend_op_rgb = c->blend_op_a = op; }
void wgl_blendequationsep(struct wgl_ctx* c, int rgb, int a) { c->blend_op_rgb = rgb; c->blend_op_a = a; }
void wgl_depthfunc(struct wgl_ctx* c, int f) { c->depthfunc = f; }
void wgl_depthmask(struct wgl_ctx* c, int m) { c->depthmask = m; }
void wgl_stencilfunc(struct wgl_ctx* c, int f, int ref, unsigned mask) {
    c->stfunc[0] = c->stfunc[1] = f;
    c->stref[0] = c->stref[1] = ref;
    c->stvalmask[0] = c->stvalmask[1] = (int)(mask & 255);
}
void wgl_stencilfuncsep(struct wgl_ctx* c, int face, int f, int ref, unsigned mask) {
    c->stfunc[face] = f;
    c->stref[face] = ref;
    c->stvalmask[face] = (int)(mask & 255);
}
void wgl_stencilop(struct wgl_ctx* c, int sf, int dpf, int pp) {
    c->stop_sf[0] = c->stop_sf[1] = sf;
    c->stop_dp[0] = c->stop_dp[1] = dpf;
    c->stop_pp[0] = c->stop_pp[1] = pp;
}
void wgl_stencilopsep(struct wgl_ctx* c, int face, int sf, int dpf, int pp) {
    c->stop_sf[face] = sf;
    c->stop_dp[face] = dpf;
    c->stop_pp[face] = pp;
}
void wgl_stencilmask(struct wgl_ctx* c, unsigned mask) {
    c->stmask[0] = c->stmask[1] = (int)(mask & 255);
}
void wgl_stencilmasksep(struct wgl_ctx* c, int face, unsigned mask) {
    c->stmask[face] = (int)(mask & 255);
}
void wgl_cullface(struct wgl_ctx* c, int m) { c->cullface = m; }
void wgl_frontface(struct wgl_ctx* c, int m) { c->frontface = m; }
void wgl_colormask(struct wgl_ctx* c, int r, int g, int b, int a) {
    c->cwmask[0] = (uint8_t)r; c->cwmask[1] = (uint8_t)g; c->cwmask[2] = (uint8_t)b; c->cwmask[3] = (uint8_t)a;
}
void wgl_colormaski(struct wgl_ctx* c, int buf, int r, int g, int b, int a) {
    if (buf < 0 || buf >= WGL_MAX_ATTS) return;
    c->fbo_cwmask[buf][0] = (uint8_t)r;
    c->fbo_cwmask[buf][1] = (uint8_t)g;
    c->fbo_cwmask[buf][2] = (uint8_t)b;
    c->fbo_cwmask[buf][3] = (uint8_t)a;
}
void wgl_depthrange(struct wgl_ctx* c, float n, float f) { c->depthrange[0] = n; c->depthrange[1] = f; }
void wgl_polygonoffset(struct wgl_ctx* c, float u, float s) { c->poloffs[0] = u; c->poloffs[1] = s; }
void wgl_logicop(struct wgl_ctx* c, int op) { c->logicop = op; }
void wgl_linewidth(struct wgl_ctx* c, float w) { (void)w; }   // 1px lines only
void wgl_primrestart(struct wgl_ctx* c, unsigned idx) { c->primrestart = (int)idx; }
void wgl_pixelstorei(struct wgl_ctx* c, int pname, int param) {
    switch (pname) {
    case 0x0CF5: c->unpack[0] = param; break;   // UNPACK_ALIGNMENT
    case 0x0CF2: c->unpack[1] = param; break;   // UNPACK_ROW_LENGTH
    case 0x0CF3: c->unpack[2] = param; break;   // UNPACK_SKIP_ROWS
    case 0x0CF4: c->unpack[3] = param; break;   // UNPACK_SKIP_PIXELS
    case 0x9240: c->unpack[4] = param; break;   // UNPACK_FLIP_Y_WEBGL
    case 0x9241: c->unpack[5] = param; break;   // UNPACK_PREMULTIPLY_ALPHA_WEBGL
    case 0x9243: c->unpack[6] = param; break;   // UNPACK_COLORSPACE_CONVERSION_WEBGL
    case 0x8CA7: c->unpack[7] = param; break;   // UNPACK_IMAGE_HEIGHT
    case 0x0CF6: c->pack[0] = param; break;     // PACK_ALIGNMENT
    }
}
void wgl_activetexture(struct wgl_ctx* c, int unit) {
    unit -= 0x84C0;   // GL_TEXTURE0
    if (unit < 0) unit = 0;
    if (unit >= WGL_MAX_TEX_UNITS) unit = WGL_MAX_TEX_UNITS - 1;
    c->active_tex = unit;
}

// ---------------------------------------------------------------- clear
void wgl_clear(struct wgl_ctx* c, unsigned mask) {
    struct wgl_fbo* f = wgl_fbo_of(c, (uint32_t)c->draw_fbo);
    struct ratt col[WGL_MAX_ATTS];
    struct ratt depth, stencil;
    int natt = 0;
    for (int i = 0; i < WGL_MAX_ATTS; i++) {
        struct wgl_att a = f ? f->c[i] : (struct wgl_att){ 0, 0, 0, 0 };
        wgl_rast_resolve(c, f, &a, &col[i], 0);
        if (col[i].data && i == natt) natt = i + 1;
    }
    if (f) {
        wgl_rast_resolve(c, f, &f->depth, &depth, 1);
        wgl_rast_resolve(c, f, &f->stencil, &f->depth.kind && f->stencil.kind == 0 ? &f->depth : &f->stencil, 0);
        if (f->stencil.kind == 0 && f->depth.kind == 2) {
            struct wgl_rb* rb = wgl_rb_of(c, (uint32_t)f->depth.obj);
            if (rb && (rb->fmt == WGLF_DEPTH24_STENCIL8 || rb->fmt == WGLF_DEPTH32F_STENCIL8)) stencil = depth;
            else { stencil.fmt = 0; stencil.data = 0; }
        } else if (f->stencil.kind == 0) {
            stencil.fmt = 0;
            stencil.data = 0;
        }
    } else {
        depth.fmt = WGLF_DEPTH_COMPONENT32F;
        depth.data = (uint8_t*)c->dbuf;
        depth.w = c->w;
        depth.h = c->h;
        stencil.fmt = WGLF_STENCIL_INDEX8;
        stencil.data = c->sbuf;
        stencil.w = c->w;
        stencil.h = c->h;
        natt = 1;
    }
    if (mask & 0x00004000) {   // COLOR
        for (int i = 0; i < natt; i++) {
            if (!col[i].data) continue;
            const uint8_t* wm = c->draw_fbo ? c->fbo_cwmask[i] : c->cwmask;
            float cl[4] = { c->clearcol[0], c->clearcol[1], c->clearcol[2], c->clearcol[3] };
            for (int k = 0; k < 4; k++) if (!wm[k]) cl[k] = 0;
            const struct wgl_fmt* fm = &wgl_fmt_tab[col[i].fmt];
            for (int y = 0; y < col[i].h; y++)
                for (int x = 0; x < col[i].w; x++)
                    wgl_texel_put(col[i].fmt, col[i].data + ((size_t)y * col[i].w + x) * fm->bytes, cl);
        }
    }
    if ((mask & 0x00000100) && depth.data) {   // DEPTH
        const struct wgl_fmt* fm = &wgl_fmt_tab[depth.fmt];
        for (int y = 0; y < depth.h; y++)
            for (int x = 0; x < depth.w; x++)
                wgl_texel_put(depth.fmt, depth.data + ((size_t)y * depth.w + x) * fm->bytes, &c->cleardepth);
    }
    if ((mask & 0x00000400) && stencil.data) {   // STENCIL
        float sv = (float)c->clearstencil;
        for (int y = 0; y < stencil.h; y++)
            for (int x = 0; x < stencil.w; x++)
                wgl_texel_put(stencil.fmt, stencil.data + (size_t)y * stencil.w + x, &sv);
    }
}

// ---------------------------------------------------------------- draw entries
void wgl_draw_arrays(struct wgl_ctx* c, int mode, int first, int count) {
    wgl_draw_internal(c, mode, first, count, 0, 0, 0, 1);
}
void wgl_draw_elements(struct wgl_ctx* c, int mode, int count, int type, size_t offset) {
    wgl_draw_internal(c, mode, 0, count, 1, type, offset, 1);
}
void wgl_draw_arrays_inst(struct wgl_ctx* c, int mode, int first, int count, int icount) {
    wgl_draw_internal(c, mode, first, count, 0, 0, 0, icount);
}
void wgl_draw_elements_inst(struct wgl_ctx* c, int mode, int count, int type, size_t offset, int icount) {
    wgl_draw_internal(c, mode, 0, count, 1, type, offset, icount);
}

// ---------------------------------------------------------------- texture entries
void wgl_bind_texture(struct wgl_ctx* c, int target, uint32_t name) {
    struct wgl_tex* t = name ? wgl_tex_of(c, name) : 0;
    if (name && !t) return;
    if (t) t->target = target;
    c->unit[c->active_tex].tex = t;
}
void wgl_bind_sampler(struct wgl_ctx* c, int unit0, uint32_t name) {
    struct wgl_sampler* s = name ? wgl_samp_of(c, name) : 0;
    if (unit0 < 0 || unit0 >= WGL_MAX_TEX_UNITS) return;
    c->unit[unit0].samp = s;
}
void wgl_texparam(struct wgl_ctx* c, struct wgl_tex* t, int pname, int v) {
    switch (pname) {
    case 0x2800: t->minf = v; break;   // TEXTURE_MIN_FILTER
    case 0x2801: t->magf = v; break;   // TEXTURE_MAG_FILTER
    case 0x2802: t->wrap_s = v; break;
    case 0x2803: t->wrap_t = v; break;
    case 0x8072: t->wrap_r = v; break;
    case 0x813D: t->base_level = v; break;
    case 0x813B: t->max_level = v; break;
    case 0x813C: t->minlod = (float)v; break;
    case 0x813E: t->maxlod = (float)v; break;
    case 0x8892: t->cmpmode = v; break;
    case 0x8893: t->cmpfunc = v; break;
    }
    (void)c;
}
void wgl_texswizzle(struct wgl_ctx* c, struct wgl_tex* t, int pname, int r, int g, int b, int a) {
    (void)c;
    if (pname != 0x8E45) return;   // TEXTURE_SWIZZLE_RGBA? (0x8E43/44 are the single-channel ones)
    int map[4] = { r, g, b, a };
    for (int i = 0; i < 4; i++) {
        switch (map[i]) {
        case 0x1903: t->swiz[i] = 0; break;   // RED
        case 0x1904: t->swiz[i] = 1; break;   // GREEN
        case 0x1905: t->swiz[i] = 2; break;   // BLUE
        case 0x1906: t->swiz[i] = 3; break;   // ALPHA -> (we treat LUMINANCE_ALPHA's alpha)
        case 0x1902: t->swiz[i] = 3; break;   // ALPHA
        case 0x1907: t->swiz[i] = 0; break;   // ZERO? (0x1907 is RGB) — mapped: ZERO 0
        case 0x100: t->swiz[i] = 5; break;    // ONE
        case 0: t->swiz[i] = 4; break;        // ZERO (0)
        case 1: t->swiz[i] = 5; break;        // ONE (1)
        }
    }
}
int wgl_teximage(struct wgl_ctx* c, struct wgl_tex* t, int ifmt, int level, int layer, int w, int h, int d,
                 int fmt, int type, const void* pixels) {
    int wf = wgl_ifmt_from_gl(ifmt);
    if (!wf) wf = WGLF_RGBA8;
    return wgl_tex_upload(t, wf, level, layer, w, h, d, fmt, type, (const uint8_t*)pixels, c->unpack);
}
int wgl_texsubimage(struct wgl_ctx* c, struct wgl_tex* t, int level, int layer, int xo, int yo, int zo,
                    int w, int h, int d, int fmt, int type, const void* pixels) {
    if (level < 0 || level >= WGL_MAX_LEVELS || !t->lv[level].data) return 0;
    // decode into a temp level then copy the sub-rect
    struct wgl_tex tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.fmt = t->fmt;
    if (!wgl_tex_upload(&tmp, t->fmt, 0, 0, w, h, d, fmt, type, (const uint8_t*)pixels, c->unpack)) return 0;
    const struct wgl_fmt* f = &wgl_fmt_tab[t->fmt];
    int bw = f->blockw, bh = f->blockh;
    int bb = f->bytes;
    for (int zz = 0; zz < d; zz++)
        for (int y = 0; y < h; y += bh)
            for (int x = 0; x < w; x += bw) {
                int dx = xo + x, dy = yo + y, dz = zo + zz;
                if (dx < 0 || dy < 0 || dz < 0 || dx >= t->lv[level].w || dy >= t->lv[level].h || dz >= t->lv[level].d) continue;
                int sw2 = bw < w - x ? bw : w - x;
                int sh2 = bh < h - y ? bh : h - y;
                if (sw2 == bw && sh2 == bh) {
                    memcpy(t->lv[level].data + ((size_t)dz * t->lv[level].h + dy) * (size_t)t->lv[level].w * bb + (size_t)dx * bb,
                           tmp.lv[0].data + ((size_t)zz * h + y) * (size_t)w * bb + (size_t)x * bb,
                           (size_t)bw * bb);
                } else {
                    for (int yy = 0; yy < sh2; yy++)
                        for (int xx = 0; xx < sw2; xx++) {
                            float v[4];
                            wgl_texel_fetch(t->fmt, tmp.lv[0].data, w, h, d, x + xx, y + yy, zz, v);
                            wgl_texel_put(t->fmt, t->lv[level].data + ((size_t)dz * t->lv[level].h + dy + yy) * (size_t)t->lv[level].w * bb + (size_t)(dx + xx) * bb, v);
                        }
                }
            }
    w_free(tmp.lv[0].data);
    return 1;
}
void wgl_genmipmap(struct wgl_ctx* c, struct wgl_tex* t) {
    (void)c;
    wgl_tex_genmipmap(t);
}

// ---------------------------------------------------------------- FBO / RB
void wgl_bind_fbo(struct wgl_ctx* c, int target, uint32_t name) {
    struct wgl_fbo* f = name ? wgl_fbo_of(c, name) : 0;
    if (name && !f) return;
    if (target == 0x8CA8 || target == 0x8CA9 || target == 0x8D40) c->draw_fbo = f ? (int)f->name : 0;
    if (target == 0x8CA8 || target == 0x8CAA || target == 0x8D40) c->read_fbo = f ? (int)f->name : 0;
    (void)target;
}
void wgl_bind_rb(struct wgl_ctx* c, uint32_t name) { (void)c; (void)name; }
int wgl_rb_storage(struct wgl_ctx* c, struct wgl_rb* rb, int ifmt, int w, int h, int samples) {
    const struct wgl_fmt* f = &wgl_fmt_tab[ifmt];
    if (!f->bytes) return 0;
    w_free(rb->data);
    rb->data = (uint8_t*)w_malloc((size_t)w * h * f->bytes);
    if (!rb->data) return 0;
    memset(rb->data, 0, (size_t)w * h * f->bytes);
    rb->fmt = ifmt;
    rb->w = w;
    rb->h = h;
    rb->samples = samples > 0 ? samples : 1;
    (void)c;
    return 1;
}
void wgl_fb_attach(struct wgl_ctx* c, struct wgl_fbo* f, int attachment, int kind, int obj, int level, int layer) {
    int idx = attachment - 0x8CE0;   // GL_COLOR_ATTACHMENT0
    if (idx >= 0 && idx < WGL_MAX_ATTS) {
        f->c[idx].kind = kind;
        f->c[idx].obj = (int)obj;
        f->c[idx].level = level;
        f->c[idx].layer = layer;
        f->colorbuf[idx] = 1;
    } else if (attachment == 0x8D00) {   // GL_DEPTH_ATTACHMENT
        f->depth.kind = kind;
        f->depth.obj = (int)obj;
        f->depth.level = level;
        f->depth.layer = layer;
    } else if (attachment == 0x8D20) {   // GL_STENCIL_ATTACHMENT
        f->stencil.kind = kind;
        f->stencil.obj = (int)obj;
        f->stencil.level = level;
        f->stencil.layer = layer;
    } else if (attachment == 0x821A) {   // GL_DEPTH_STENCIL_ATTACHMENT
        f->depth.kind = kind;
        f->depth.obj = (int)obj;
        f->depth.level = level;
        f->depth.layer = layer;
        f->stencil = f->depth;
    }
    (void)c;
}
int wgl_fb_status(struct wgl_ctx* c, struct wgl_fbo* f) {
    int any = 0;
    for (int i = 0; i < WGL_MAX_ATTS; i++) {
        if (!f->c[i].kind) continue;
        struct ratt r;
        wgl_rast_resolve(c, f, &f->c[i], &r, 0);
        if (!r.data) return 0x8CDB;   // FRAMEBUFFER_INCOMPLETE_ATTACHMENT
        any = 1;
    }
    if (f->depth.kind) {
        struct ratt r;
        wgl_rast_resolve(c, f, &f->depth, &r, 1);
        if (!r.data) return 0x8CDB;
    }
    if (!any && !f->depth.kind && !f->stencil.kind) return 0x8CD9;   // FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT
    return 0x8CD5;   // FRAMEBUFFER_COMPLETE
}

// ---------------------------------------------------------------- buffers / VAO
void wgl_bind_buffer(struct wgl_ctx* c, int target, uint32_t name) {
    struct wgl_buf* b = name ? wgl_buf_of(c, name) : 0;
    if (name && !b) return;
    switch (target) {
    case 0x8892: c->array_buf = b ? (int)b->name : 0; break;   // ARRAY_BUFFER
    case 0x8893: {   // ELEMENT_ARRAY_BUFFER: through the current VAO
        if (c->vao) c->vao->ibuf = b ? (int)b->name : 0;
        break;
    }
    case 0x88EB: c->pix_unpack_buf = b ? (int)b->name : 0; break;   // PIXEL_UNPACK_BUFFER
    case 0x88EC: c->pix_pack_buf = b ? (int)b->name : 0; break;
    case 0x8F36: c->copy_read_buf = b ? (int)b->name : 0; break;
    case 0x8F37: c->copy_write_buf = b ? (int)b->name : 0; break;
    case 0x8C8A: case 0x8C8B: case 0x8C8C: case 0x8C8D:   // TRANSFORM_FEEDBACK_BUFFER i
        c->tf_buf[target - 0x8C8A] = b ? (int)b->name : 0;
        break;
    }
}
void wgl_bind_vao(struct wgl_ctx* c, uint32_t name) {
    struct wgl_vao* v = name ? wgl_vao_of(c, name) : 0;
    if (name && !v) return;
    c->vao = v ? v : c->vao;   // name 0 keeps the default VAO
    if (!name) {
        for (int i = 0; i < c->nvaos; i++) if (c->vaos[i]->name == 0) { c->vao = c->vaos[i]; return; }
    }
}
void wgl_vertexattribptr(struct wgl_ctx* c, struct wgl_vao* v, int loc, int size, int type, int norm, int integer, size_t stride, size_t offset) {
    if (loc < 0 || loc >= WGL_MAX_ATTRIBS) return;
    struct wgl_vaoatt* at = &v->at[loc];
    at->enabled = 1;
    at->size = size;
    at->type = type;
    at->norm = norm;
    at->integer = integer;
    at->stride = stride;
    at->offset = offset;
    at->buf = c->array_buf;
}
void wgl_vertexattribdiv(struct wgl_ctx* c, struct wgl_vao* v, int loc, int div) {
    if (loc < 0 || loc >= WGL_MAX_ATTRIBS) return;
    v->at[loc].divisor = div;
    (void)c;
}
void wgl_vertexattrib4f(struct wgl_ctx* c, struct wgl_vao* v, int loc, float x, float y, float z, float w) {
    if (loc < 0 || loc >= WGL_MAX_ATTRIBS) return;
    v->at[loc].curf[0] = x;
    v->at[loc].curf[1] = y;
    v->at[loc].curf[2] = z;
    v->at[loc].curf[3] = w;
    (void)c;
}
void wgl_enableattrib(struct wgl_ctx* c, struct wgl_vao* v, int loc, int en) {
    if (loc < 0 || loc >= WGL_MAX_ATTRIBS) return;
    v->at[loc].enabled = en;
    (void)c;
}
void wgl_bindubobase(struct wgl_ctx* c, int index, uint32_t buf, size_t off, size_t size) {
    if (index < 0 || index >= 8) return;
    c->ubo_buf[index] = (int)buf;
    c->ubo_off[index] = off;
    (void)size;
}

// ---------------------------------------------------------------- uniforms (entries)
void wgl_uniform1i(struct wgl_ctx* c, int loc, int v) { int iv[1] = { v }; uniform_set(c, loc, 1, 1, 0, 0, iv, 1); }
void wgl_uniform2i(struct wgl_ctx* c, int loc, int a, int b) { int iv[2] = { a, b }; uniform_set(c, loc, 2, 1, 0, 0, iv, 1); }
void wgl_uniform3i(struct wgl_ctx* c, int loc, int a, int b, int d) { int iv[3] = { a, b, d }; uniform_set(c, loc, 3, 1, 0, 0, iv, 1); }
void wgl_uniform4i(struct wgl_ctx* c, int loc, int a, int b, int d, int e) { int iv[4] = { a, b, d, e }; uniform_set(c, loc, 4, 1, 0, 0, iv, 1); }
void wgl_uniform1f(struct wgl_ctx* c, int loc, float v) { float f[1] = { v }; uniform_set(c, loc, 1, 1, 0, f, 0, 0); }
void wgl_uniform2f(struct wgl_ctx* c, int loc, float a, float b) { float f[2] = { a, b }; uniform_set(c, loc, 2, 1, 0, f, 0, 0); }
void wgl_uniform3f(struct wgl_ctx* c, int loc, float a, float b, float d) { float f[3] = { a, b, d }; uniform_set(c, loc, 3, 1, 0, f, 0, 0); }
void wgl_uniform4f(struct wgl_ctx* c, int loc, float a, float b, float d, float e) { float f[4] = { a, b, d, e }; uniform_set(c, loc, 4, 1, 0, f, 0, 0); }
void wgl_uniform1fv(struct wgl_ctx* c, int loc, int n, const float* v) { uniform_set(c, loc, 1, n, 0, v, 0, 0); }
void wgl_uniform2fv(struct wgl_ctx* c, int loc, int n, const float* v) { uniform_set(c, loc, 2, n, 0, v, 0, 0); }
void wgl_uniform3fv(struct wgl_ctx* c, int loc, int n, const float* v) { uniform_set(c, loc, 3, n, 0, v, 0, 0); }
void wgl_uniform4fv(struct wgl_ctx* c, int loc, int n, const float* v) { uniform_set(c, loc, 4, n, 0, v, 0, 0); }
void wgl_uniform1iv(struct wgl_ctx* c, int loc, int n, const int* v) { uniform_set(c, loc, 1, n, 0, 0, v, 1); }
void wgl_uniform2iv(struct wgl_ctx* c, int loc, int n, const int* v) { uniform_set(c, loc, 2, n, 0, 0, v, 1); }
void wgl_uniform3iv(struct wgl_ctx* c, int loc, int n, const int* v) { uniform_set(c, loc, 3, n, 0, 0, v, 1); }
void wgl_uniform4iv(struct wgl_ctx* c, int loc, int n, const int* v) { uniform_set(c, loc, 4, n, 0, 0, v, 1); }
void wgl_uniform1uiv(struct wgl_ctx* c, int loc, int n, const unsigned* v) { uniform_set(c, loc, 1, n, 0, 0, (const int*)v, 1); }
void wgl_uniform2uiv(struct wgl_ctx* c, int loc, int n, const unsigned* v) { uniform_set(c, loc, 2, n, 0, 0, (const int*)v, 1); }
void wgl_uniform3uiv(struct wgl_ctx* c, int loc, int n, const unsigned* v) { uniform_set(c, loc, 3, n, 0, 0, (const int*)v, 1); }
void wgl_uniform4uiv(struct wgl_ctx* c, int loc, int n, const unsigned* v) { uniform_set(c, loc, 4, n, 0, 0, (const int*)v, 1); }
void wgl_uniformmatrix2fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v) { uniform_set(c, loc, 4, n, tr, v, 0, 0); }
void wgl_uniformmatrix3fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v) { uniform_set(c, loc, 9, n, tr, v, 0, 0); }
void wgl_uniformmatrix4fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v) { uniform_set(c, loc, 16, n, tr, v, 0, 0); }
void wgl_uniformmatrix2x3fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v) { uniform_set(c, loc, 6, n, tr, v, 0, 0); }
void wgl_uniformmatrix3x2fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v) { uniform_set(c, loc, 6, n, tr, v, 0, 0); }
void wgl_uniformmatrix2x4fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v) { uniform_set(c, loc, 8, n, tr, v, 0, 0); }
void wgl_uniformmatrix4x2fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v) { uniform_set(c, loc, 8, n, tr, v, 0, 0); }
void wgl_uniformmatrix3x4fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v) { uniform_set(c, loc, 12, n, tr, v, 0, 0); }
void wgl_uniformmatrix4x3fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v) { uniform_set(c, loc, 12, n, tr, v, 0, 0); }

static int strncmp_ok(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
int wgl_getunifloc(struct wgl_ctx* c, struct gl_prog* p, const char* name) {
    // queries come in "u", "arr[2]", "s.member", "arr[2].member" forms; the table stores the
    // canonical GLES names ("arr[0]", "arr[0].member"). Normalize: drop every [i] marker
    // (the first one selects the element, packed into the high half of the location).
    char q[64];
    int ql = 0, elem = -1, seen = 0;
    for (const char* r = name; *r && ql < 63; r++) {
        if (*r == '[') {
            int idx = 0, any = 0;
            r++;
            while (*r >= '0' && *r <= '9') { idx = idx * 10 + (*r - '0'); r++; any = 1; }
            if (*r == ']') r++;
            if (!seen && any) { elem = idx; seen = 1; }
            r--;   // the loop's r++ restores position after the dropped marker
            continue;
        }
        q[ql++] = *r;
    }
    q[ql] = 0;
    for (int i = 0; i < p->nun; i++) {
        // strip the record's [0] markers and compare
        char un[64];
        int ul = 0;
        for (const char* r = p->uni[i].name; *r && ul < 63; r++) {
            if (*r == '[') { while (*r && *r != ']') r++; if (!*r) break; continue; }
            un[ul++] = *r;
        }
        un[ul] = 0;
        if (strncmp_ok(un, q)) {
            if (elem >= 0 && elem >= p->uni[i].size) return -1;
            return elem > 0 ? i + (elem << 16) : i;
        }
    }
    return -1;
}
int wgl_getattribloc(struct wgl_ctx* c, struct gl_prog* p, const char* name) {
    for (int i = 0; i < p->nat; i++)
        if (strncmp_ok(p->at[i].name, name)) return p->at[i].loc;
    (void)c;
    return -1;
}

// ---------------------------------------------------------------- queries
void wgl_begin_query(struct wgl_ctx* c, struct wgl_query* q, int target) {
    q->active = 1;
    q->target = target;
    q->result = 0;
    q->ready = 0;
    if (target == 0x8C17 || target == 0x8F94) c->q_any = q;   // ANY_SAMPLES_PASSED / CONSERVATIVE
}
void wgl_end_query(struct wgl_ctx* c, struct wgl_query* q) {
    q->active = 0;
    q->ready = 1;
    if (c->q_any == q) c->q_any = 0;
}

// ---------------------------------------------------------------- readback
void wgl_read_pixels(struct wgl_ctx* c, int x, int y, int w, int h, int fmt, int type, uint8_t* out) {
    struct wgl_fbo* f = wgl_fbo_of(c, (uint32_t)c->read_fbo);
    struct ratt r;
    if (f) {
        int idx = 0;
        wgl_rast_resolve(c, f, &f->c[idx], &r, 0);
    } else {
        r.fmt = WGLF_RGBA8;
        r.data = c->cbuf;
        r.w = c->w;
        r.h = c->h;
    }
    if (!r.data) return;
    int align = c->pack[0] ? c->pack[0] : 1;
    int bpp = fmt == 0x1908 && type == 0x1401 ? 4 : fmt == 0x1903 && type == 0x1401 ? 1 : fmt == 0x1908 && type == 0x1406 ? 16 : 4;
    int rowstride = w * bpp;
    rowstride = (rowstride + align - 1) / align * align;
    for (int j = 0; j < h; j++) {
        // GL reads bottom-up; the storage rows run top-down — flip
        int sy = r.h - 1 - (y + j);
        if (y + j < 0 || y + j >= r.h) continue;
        uint8_t* row = out + (size_t)j * rowstride;
        for (int i = 0; i < w; i++) {
            int sx = x + i;
            float v[4] = { 0, 0, 0, 1 };
            if (sx >= 0 && sx < r.w) wgl_texel_fetch(r.fmt, r.data, r.w, r.h, 1, sx, sy, 0, v);
            if (fmt == 0x1908 && type == 0x1401) {
                row[i * 4] = (uint8_t)(v[0] * 255.0f + 0.5f);
                row[i * 4 + 1] = (uint8_t)(v[1] * 255.0f + 0.5f);
                row[i * 4 + 2] = (uint8_t)(v[2] * 255.0f + 0.5f);
                row[i * 4 + 3] = (uint8_t)(v[3] * 255.0f + 0.5f);
            } else if (fmt == 0x1903 && type == 0x1401) {
                row[i] = (uint8_t)(v[0] * 255.0f + 0.5f);
            } else if (type == 0x1406) {
                memcpy(row + (size_t)i * 16, v, 16);
            } else {
                row[i * 4] = (uint8_t)(v[0] * 255.0f + 0.5f);
                row[i * 4 + 1] = (uint8_t)(v[1] * 255.0f + 0.5f);
                row[i * 4 + 2] = (uint8_t)(v[2] * 255.0f + 0.5f);
                row[i * 4 + 3] = (uint8_t)(v[3] * 255.0f + 0.5f);
            }
        }
    }
}

// blit: color resolve/scale (nearest only for v1); depth/stencil same-size copies
void wgl_blit(struct wgl_ctx* c, int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1,
              unsigned mask, int filter) {
    struct wgl_fbo* sr = wgl_fbo_of(c, (uint32_t)c->read_fbo);
    struct wgl_fbo* dr = wgl_fbo_of(c, (uint32_t)c->draw_fbo);
    struct ratt s0, d0;
    if (sr) wgl_rast_resolve(c, sr, &sr->c[0], &s0, 0);
    else { s0.fmt = WGLF_RGBA8; s0.data = c->cbuf; s0.w = c->w; s0.h = c->h; }
    if (dr) wgl_rast_resolve(c, dr, &dr->c[0], &d0, 0);
    else { d0.fmt = WGLF_RGBA8; d0.data = c->cbuf; d0.w = c->w; d0.h = c->h; }
    if (!s0.data || !d0.data) return;
    int sw2 = sx1 - sx0, sh2 = sy1 - sy0;
    int dw2 = dx1 - dx0, dh2 = dy0 < dy1 ? dy1 - dy0 : 0;
    (void)dh2;
    for (int j = 0; j < sh2; j++) {
        for (int i = 0; i < sw2; i++) {
            int sxi = sx0 + i, syi = sy0 + j;
            int txi, tyi;
            if (dw2 == sw2 && (dy1 - dy0) == sh2) { txi = dx0 + i; tyi = dy0 + j; }
            else {
                // scaled (flip allowed: WebGL blit requires same size unless scaled; nearest)
                txi = dx0 + i * dw2 / (sw2 ? sw2 : 1);
                tyi = dy0 + j * (dy1 - dy0) / (sh2 ? sh2 : 1);
            }
            if (sxi < 0 || syi < 0 || sxi >= s0.w || syi >= s0.h) continue;
            if (txi < 0 || tyi < 0 || txi >= d0.w || tyi >= d0.h) continue;
            // both rects are in GL window coords (y bottom-up); the storage rows run top-down
            float v[4];
            wgl_texel_fetch(s0.fmt, s0.data, s0.w, s0.h, 1, sxi, s0.h - 1 - syi, 0, v);
            wgl_texel_put(d0.fmt, d0.data + ((size_t)(d0.h - 1 - tyi) * d0.w + txi) * wgl_fmt_tab[d0.fmt].bytes, v);
        }
    }
    (void)mask; (void)filter;
}

// ---------------------------------------------------------------- misc
const char* wgl_getstring(int which) {
    switch (which) {
    case 0x1F00: return gVendor;
    case 0x1F01: return gRenderer;
    case 0x1F02: return gVersion;
    case 0x1F03: return "WebGL GLSL ES 3.00 okernel";
    }
    return "";
}
int wgl_geterror(struct wgl_ctx* c) {
    int e = c->err;
    c->err = 0;
    return e;
}
void wgl_seterror(struct wgl_ctx* c, int e) {
    if (!c->err) c->err = e;
}
void wgl_flush_finish(struct wgl_ctx* c) { (void)c; }

// queries/UBO introspection moved into the bindings; sync objects are trivially signaled
int wgl_client_wait_sync(struct wgl_ctx* c) { (void)c; return 1; }

// ---- object helpers for bindings/tests -----------------------------------------------
struct wgl_shader* wgl_new_shader(struct wgl_ctx* c, int type) {
    struct wgl_shader* s = tab_sh(c);
    if (s) s->type = type;
    return s;
}
void wgl_delete_shader(struct wgl_ctx* c, struct wgl_shader* s) {
    (void)c;
    if (!s) return;
    s->used = 0;
    if (s->src) { w_free(s->src); s->src = 0; }
    if (s->ast) { glsl_ast_free((struct gl_ast*)s->ast); s->ast = 0; }
}
struct wgl_program* wgl_new_program(struct wgl_ctx* c) { return tab_prog(c); }
struct wgl_buf* wgl_new_buf(struct wgl_ctx* c) { return tab_buf(c); }
struct wgl_tex* wgl_new_tex(struct wgl_ctx* c) {
    struct wgl_tex* t = tab_tex(c);
    if (t) {
        t->swiz[0] = 0; t->swiz[1] = 1; t->swiz[2] = 2; t->swiz[3] = 3;   // identity swizzle
        t->wrap_s = t->wrap_t = t->wrap_r = 0x812F;   // CLAMP_TO_EDGE (GLES default)
        t->minf = t->magf = 0x2600;                   // NEAREST
        t->max_level = 1000;
    }
    return t;
}
struct wgl_rb* wgl_new_rb(struct wgl_ctx* c) { return tab_rb(c); }
struct wgl_fbo* wgl_new_fbo(struct wgl_ctx* c) { return tab_fbo(c); }
struct wgl_sampler* wgl_new_sampler(struct wgl_ctx* c) {
    struct wgl_sampler* s = tab_samp(c);
    if (s) {
        s->swiz[0] = 0; s->swiz[1] = 1; s->swiz[2] = 2; s->swiz[3] = 3;
        s->wrap_s = s->wrap_t = s->wrap_r = 0x812F;
        s->minf = s->magf = 0x2600;
        s->max_level = 1000;
    }
    return s;
}
struct wgl_query* wgl_new_query(struct wgl_ctx* c) { return tab_q(c); }
struct wgl_vao* wgl_new_vao(struct wgl_ctx* c) { return tab_vao(c); }
void wgl_buffer_data(struct wgl_ctx* c, struct wgl_buf* b, size_t size, const void* data, int usage) {
    buf_data(c, b, size, data, usage);
}
void wgl_use_program(struct wgl_ctx* c, uint32_t name) {
    struct wgl_program* p = name ? wgl_prog_of(c, name) : 0;
    if (name && !p) return;
    c->prog = p;
}

// used by the WebGL bindings for the *fv setters
void uniform_set_pub(struct wgl_ctx* c, int loc, int comps, int count, int transpose,
                     const float* v, const int* iv, int isint) {
    uniform_set(c, loc, comps, count, transpose, v, iv, isint);
}

int wgl_get_parameter_i(struct wgl_ctx* c, int pname) {
    switch (pname) {
    case 0x0D33: return 4096;            // MAX_TEXTURE_SIZE
    case 0x851C: return 4096;            // MAX_CUBE_MAP_TEXTURE_SIZE
    case 0x8824: return WGL_MAX_ATTS;    // MAX_DRAW_BUFFERS
    case 0x8869: return WGL_MAX_ATTRIBS; // MAX_VERTEX_ATTRIBS
    case 0x8872: return 16;              // MAX_TEXTURE_IMAGE_UNITS
    case 0x8B4C: return 16;              // MAX_VERTEX_TEXTURE_IMAGE_UNITS
    case 0x8B4D: return 32;              // MAX_COMBINED_TEXTURE_IMAGE_UNITS
    case 0x8DFB: return 128;             // MAX_VARYING_COMPONENTS
    case 0x8B49: return 1024;            // MAX_FRAGMENT_UNIFORM_VECTORS
    case 0x8B4B: return 1024;            // MAX_VERTEX_UNIFORM_VECTORS
    case 0x84E8: return 4096;            // MAX_RENDERBUFFER_SIZE
    case 0x0D32: return 4;               // MAX_SAMPLES
    }
    return 0;
}
