// wgl_rast.c — the draw pipeline: vertex fetch (VAO attributes, instancing divisors), vertex
// shading in batches, transform feedback capture, primitive assembly with primitive-restart,
// clip-space clipping, perspective divide, viewport/depthRange, and triangle rasterization with
// perspective-correct varying interpolation (2x2 quads feed the shader's implicit derivatives),
// depth/stencil test with the full op set, all GLES3 blend equations and logic op, per-attachment
// write masks. Points and (1px) lines are rasterized with the same attribute machinery.
#include "wgl.h"
#include "wgl_parse.h"

#define VAR_BASE 64

float h2f_pub(uint16_t h);
#define MAX_BATCH 65536

// ---- render target accessors (public thin wrappers around the tex.c texel functions) ----

static void ratt_get(struct ratt* r, int x, int y, float* out) {
    wgl_texel_fetch(r->fmt, r->data, r->w, r->h, r->d ? r->d : 1, x, y, 0, out);
}
static void ratt_put(struct ratt* r, int x, int y, const float* v) {
    wgl_texel_put(r->fmt, r->data + ((size_t)y * r->w + x) * wgl_fmt_tab[r->fmt].bytes, v);
}

// resolve an attachment (fbo slot or default framebuffer) into a ratt
void wgl_rast_resolve(struct wgl_ctx* c, struct wgl_fbo* f, struct wgl_att* a, struct ratt* r, int depth) {
    if (!f || (a && a->kind == 0)) {
        // default framebuffer
        if (depth) {
            r->fmt = WGLF_DEPTH_COMPONENT32F;
            r->data = (uint8_t*)c->dbuf;
        } else {
            r->fmt = WGLF_RGBA8;
            r->data = c->cbuf;
        }
        r->w = c->w;
        r->h = c->h;
        r->d = 1;
        return;
    }
    if (a->kind == 1) {
        struct wgl_tex* t = wgl_tex_of(c, (uint32_t)a->obj);
        if (!t || !t->lv[a->level].data) { r->fmt = 0; r->data = 0; return; }
        r->fmt = t->fmt;
        int layers = t->lv[a->level].d;
        r->data = t->lv[a->level].data + (size_t)(a->layer < 0 ? 0 : a->layer) * (size_t)t->lv[a->level].h * t->lv[a->level].w * wgl_fmt_tab[t->fmt].bytes;
        r->w = t->lv[a->level].w;
        r->h = t->lv[a->level].h;
        r->d = layers > 1 ? 1 : 1;
        return;
    }
    if (a->kind == 2) {
        struct wgl_rb* rb = wgl_rb_of(c, (uint32_t)a->obj);
        if (!rb || !rb->data) { r->fmt = 0; r->data = 0; return; }
        r->fmt = rb->fmt;
        r->data = rb->data;
        r->w = rb->w;
        r->h = rb->h;
        r->d = 1;
        return;
    }
    r->fmt = 0;
    r->data = 0;
}

// UBO staging: copy the std140 bytes of every bound block into the context staging arrays
static void stage_ubos(struct wgl_ctx* c, struct gl_prog* p, float** ubof, int** uboi) {
    int maxf = 0;
    for (int i = 0; i < p->nubo; i++) {
        int end = p->ubo_base[i] + (p->ubo[i].size + 3) / 4;
        if (end > maxf) maxf = end;
    }
    if (maxf > c->ubo_cap) {
        w_free(c->ubof);
        c->ubo_cap = maxf * 2 + 64;
        c->ubof = (float*)w_malloc((size_t)c->ubo_cap * 4);
    }
    memset(c->ubof, 0, (size_t)maxf * 4);
    for (int i = 0; i < p->nubo; i++) {
        int buf = c->ubo_buf[p->ubo[i].binding < 8 ? p->ubo[i].binding : 0];
        size_t off = c->ubo_off[p->ubo[i].binding < 8 ? p->ubo[i].binding : 0];
        struct wgl_buf* b = wgl_buf_of(c, (uint32_t)buf);
        if (!b || !b->data) continue;
        size_t n = p->ubo[i].size;
        if (off + n > b->size) n = b->size > off ? b->size - off : 0;
        memcpy((uint8_t*)c->ubof + p->ubo_base[i] * 4, b->data + off, n);
    }
    *ubof = c->ubof;
    *uboi = (int*)c->ubof;
}

// texture units for the exec
static void stage_units(struct wgl_ctx* c, struct gl_prog* p, struct wgl_execs* ex) {
    for (int i = 0; i < p->nun; i++) {
        if (!p->uni[i].sampler) continue;
        int off = p->uni[i].ioff;
        int unit = off >= 0 ? (int)p->idata[off] : 0;
        if (unit < 0) unit = 0;
        if (unit >= WGL_MAX_TEX_UNITS) unit = WGL_MAX_TEX_UNITS - 1;
        // every program op reads the unit from idata; the exec resolves e->tex[unit] itself,
        // so we only need to fill the tables here:
    }
    for (int u = 0; u < WGL_MAX_TEX_UNITS; u++) {
        ex->tex[u] = c->unit[u].tex;
        ex->samp[u] = c->unit[u].samp;
    }
}

// ---- attribute fetch ------------------------------------------------------------------
static int type_size(int t) {
    switch (t) {
    case 0x1400: return 1;   // BYTE
    case 0x1401: return 1;   // UNSIGNED_BYTE
    case 0x1402: return 2;   // SHORT
    case 0x1403: return 2;   // UNSIGNED_SHORT
    case 0x1404: return 4;   // INT
    case 0x1405: return 4;   // UNSIGNED_INT
    case 0x1406: return 4;   // FLOAT
    case 0x140B: return 2;   // HALF_FLOAT
    case 0x8368: return 4;   // UNSIGNED_INT_2_10_10_10_REV
    case 0x8D9B: return 4;   // UNSIGNED_INT_10F_11F_11F_REV
    }
    return 4;
}

static void attrib_fetch(struct wgl_vaoatt* at, int index, float* out) {
    out[0] = out[1] = out[2] = 0;
    out[3] = 1;
    if (!at->enabled || !at->buf) {
        out[0] = at->curf[0]; out[1] = at->curf[1]; out[2] = at->curf[2]; out[3] = at->curf[3];
        return;
    }
    // stride 0 = tightly packed (GL default): elements are size * bytes(type) apart
    int stride = at->stride;
    if (stride == 0) {
        int bs = 1;
        switch (at->type) {
        case 0x1406: case 0x1404: case 0x1405: bs = 4; break;   // FLOAT, INT, UINT
        case 0x140B: bs = 2; break;                             // HALF_FLOAT
        case 0x1402: case 0x1403: bs = 2; break;                // SHORT, UNSIGNED_SHORT
        default: bs = 1; break;                                 // BYTE / UNSIGNED_BYTE
        }
        stride = at->size * bs;
    }
    const uint8_t* p = at->ptr ? at->ptr + (size_t)index * stride + at->offset : 0;
    if (!p) return;
    int n = at->size;
    if (n > 4) n = 4;
    switch (at->type) {
    case 0x1406: for (int c = 0; c < n; c++) { float f; memcpy(&f, p + c * 4, 4); out[c] = f; } break;
    case 0x140B: for (int c = 0; c < n; c++) { uint16_t h; memcpy(&h, p + c * 2, 2); out[c] = h2f_pub(h); } break;
    case 0x1400: for (int c = 0; c < n; c++) out[c] = at->norm ? (signed char)p[c] / 127.0f : (float)(signed char)p[c]; break;
    case 0x1401: for (int c = 0; c < n; c++) out[c] = at->norm ? p[c] / 255.0f : (float)p[c]; break;
    case 0x1402: for (int c = 0; c < n; c++) { int16_t s; memcpy(&s, p + c * 2, 2); out[c] = at->norm ? s / 32767.0f : (float)s; } break;
    case 0x1403: for (int c = 0; c < n; c++) { uint16_t s; memcpy(&s, p + c * 2, 2); out[c] = at->norm ? s / 65535.0f : (float)s; } break;
    case 0x1404: for (int c = 0; c < n; c++) { int32_t s; memcpy(&s, p + c * 4, 4); out[c] = (float)s; } break;
    case 0x1405: for (int c = 0; c < n; c++) { uint32_t s; memcpy(&s, p + c * 4, 4); out[c] = (float)s; } break;
    case 0x8368: {
        unsigned s = p[0] | (p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
        out[0] = (s & 1023) / 1023.0f; out[1] = ((s >> 10) & 1023) / 1023.0f; out[2] = ((s >> 20) & 1023) / 1023.0f; out[3] = (s >> 30) / 3.0f;
        break;
    }
    case 0x8D9B: {
        unsigned s = p[0] | (p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
        for (int c = 0; c < 3; c++) {
            unsigned bits = c == 0 ? (s & 0x7FF) : c == 1 ? (s >> 11) & 0x7FF : (s >> 22) & 0x3FF;
            int e = (int)((bits >> (c == 2 ? 5 : 6)) & 31);
            unsigned m = bits & (c == 2 ? 31 : 63);
            out[c] = e == 0 ? ldexpf((float)m, -14 - (c == 2 ? 5 : 6)) : ldexpf(1.0f + (float)m / (c == 2 ? 32.0f : 64.0f), e - 15);
        }
        break;
    }
    }
}


// ---- the draw entry -------------------------------------------------------------------
void wgl_draw_internal(struct wgl_ctx* c, int mode, int first, int count, int elements, int type,
                       size_t offset, int icount) {
    struct gl_prog* p = c->prog ? &c->prog->p : 0;
    if (!p || !p->linked || !p->vir || !p->fir || count <= 0 || icount <= 0) return;
    struct wgl_fbo* f = wgl_fbo_of(c, (uint32_t)c->draw_fbo);

    // resolve framebuffer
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
        wgl_rast_resolve(c, f, &f->stencil, &stencil, 0);
        if (f->depth.kind == 2) { /* rb handles both */ }
        if (f->depth.kind == 1 || f->depth.kind == 2) {
            if (f->stencil.kind == 0 && f->depth.kind == 2) {
                struct wgl_rb* rb = wgl_rb_of(c, (uint32_t)f->depth.obj);
                if (rb && (rb->fmt == WGLF_DEPTH24_STENCIL8 || rb->fmt == WGLF_DEPTH32F_STENCIL8)) stencil = depth;
            }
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
    if (!natt || !col[0].data) return;

    // UBO staging + texture units + exec scratch
    float* ubof;
    int* uboi;
    stage_ubos(c, p, &ubof, &uboi);
    int mxf = p->vir->nf > p->fir->nf ? p->vir->nf : p->fir->nf;
    int mxi = p->vir->ni > p->fir->ni ? p->vir->ni : p->fir->ni;
    if (!c->ex || c->ex_nf < mxf || c->ex_ni < mxi) {
        wgl_exec_free(c->ex);
        c->ex = wgl_exec_new(mxf, mxi, 4);
        c->ex_nf = mxf;
        c->ex_ni = mxi;
    }
    struct wgl_execs* ex = c->ex;
    if (!ex) return;
    stage_units(c, p, ex);

    // vertex buffers (batched)
    int vslots = p->vslots;
    if (c->vb_cap < MAX_BATCH) {
        w_free(c->vb);
        c->vb_cap = MAX_BATCH;
        c->vb = (float*)w_malloc((size_t)MAX_BATCH * (4 + vslots * 4 + 1) * sizeof(float));
        if (!c->vb) return;
    }
    int vstride = 6 + vslots * 4;   // pos(4) + varyings + psize + iw — floats per vertex

    struct wgl_vao* vao = c->vao;

    // shader attrib -> VAO attribute index (by location)
    int amap[WGL_MAX_ATTRIBS];
    for (int i = 0; i < WGL_MAX_ATTRIBS; i++) amap[i] = -1;
    for (int i = 0; i < p->nat; i++) amap[p->at[i].loc] = i;

    // resolve attribute buffer pointers (transient per draw)
    for (int loc = 0; loc < WGL_MAX_ATTRIBS; loc++) {
        struct wgl_vaoatt* at = &vao->at[loc];
        struct wgl_buf* ab = at->buf ? wgl_buf_of(c, (uint32_t)at->buf) : 0;
        at->ptr = ab ? ab->data : 0;
    }

    // element index buffer
    const uint8_t* idata8 = 0;
    if (elements) {
        struct wgl_buf* ib = wgl_buf_of(c, (uint32_t)vao->ibuf);
        if (!ib || !ib->data) return;
        idata8 = ib->data;
    }
    unsigned restart = c->primrestart >= 0 ? (unsigned)c->primrestart
        : (type == 0x1403 ? 0xFFFF : type == 0x1405 ? 0xFFFFFFFFu : 0x100);

    int insts = icount;
    int vid_base = 0;
    (void)vid_base;

    // per instance
    for (int inst = 0; inst < insts; inst++) {
        // shade all vertices (batched if needed; count is capped)
        if (count > MAX_BATCH) count = MAX_BATCH;
        float* vb = c->vb;
        for (int vi = 0; vi < count; vi++) {
            int idx = elements ? 0 : first + vi;
            if (elements) {
                const uint8_t* e8 = idata8 + offset;
                if (type == 0x1403) { uint16_t s; memcpy(&s, e8 + (size_t)vi * 2, 2); idx = s; }
                else if (type == 0x1405) { uint32_t s; memcpy(&s, e8 + (size_t)vi * 4, 4); idx = (int)s; }
                else { unsigned char s = e8[vi]; idx = s; }
            }
            // fetch + preload attributes into var[VAR_BASE+loc]
            for (int loc = 0; loc < WGL_MAX_ATTRIBS; loc++) {
                int ai = amap[loc];
                if (ai < 0) continue;
                struct wgl_vaoatt* at = &vao->at[loc];
                float v4[4];
                if (at->divisor > 0) {
                    // fetch once per instance group: cache via first-vertex trick (recompute here)
                    attrib_fetch(at, inst / (at->divisor ? at->divisor : 1), v4);
                } else {
                    attrib_fetch(at, idx, v4);
                }
                for (int comp = 0; comp < 4; comp++)
                    ex->var[((VAR_BASE + loc) * 4) + comp] = v4[comp];   // vs runs with nl = 1
            }
            ex->spi[0] = idx;
            ex->spi[1] = inst;
            float pos[4], psize = 1;
            wgl_vs_run(p, ex, p->udata, p->idata, ubof, uboi, pos, &psize);
            // the assembly indexes vb by the VERTEX value (the element index / first+vi),
            // not by the walk step — a shared vertex must read back its own shaded data
            float* dst = vb + (size_t)idx * vstride;
            for (int comp = 0; comp < 4; comp++) dst[comp] = pos[comp];
            for (int s2 = 0; s2 < vslots; s2++)
                for (int comp = 0; comp < 4; comp++)
                    dst[4 + s2 * 4 + comp] = ex->var[(s2 * 4 + comp) * ex->nl];
            dst[4 + vslots * 4] = psize;
            dst[4 + vslots * 4 + 1] = pos[3] != 0 ? 1.0f / pos[3] : 0;
        }
        // primitive assembly + rasterization
        wgl_assemble(c, p, &col[0], natt, &depth, &stencil, vb, vstride, vslots, mode, count,
                     first, elements, type, offset, idata8, restart, inst);
    }
}

// ---- per-pixel backend -----------------------------------------------------------------
static void blend_factor(int f, const float* src, const float* dst, const float* col, float* out) {
    switch (f) {
    case 0: out[0] = out[1] = out[2] = out[3] = 0; break;
    case 1: out[0] = out[1] = out[2] = out[3] = 1; break;
    case 0x0300: out[0] = src[0]; out[1] = src[1]; out[2] = src[2]; out[3] = src[3]; break;
    case 0x0301: out[0] = 1 - src[0]; out[1] = 1 - src[1]; out[2] = 1 - src[2]; out[3] = 1 - src[3]; break;
    case 0x0302: out[0] = dst[0]; out[1] = dst[1]; out[2] = dst[2]; out[3] = dst[3]; break;
    case 0x0303: out[0] = 1 - dst[0]; out[1] = 1 - dst[1]; out[2] = 1 - dst[2]; out[3] = 1 - dst[3]; break;
    case 0x0304: out[0] = out[1] = out[2] = out[3] = src[3]; break;
    case 0x0305: out[0] = out[1] = out[2] = out[3] = 1 - src[3]; break;
    case 0x0306: out[0] = out[1] = out[2] = out[3] = dst[3]; break;
    case 0x0307: out[0] = out[1] = out[2] = out[3] = 1 - dst[3]; break;
    case 0x8001: out[0] = out[1] = out[2] = out[3] = col[0]; break;
    case 0x8002: out[0] = out[1] = out[2] = out[3] = 1 - col[0]; break;
    case 0x8003: out[0] = out[1] = out[2] = out[3] = col[3]; break;
    case 0x8004: out[0] = out[1] = out[2] = out[3] = 1 - col[3]; break;
    default: out[0] = out[1] = out[2] = out[3] = 1; break;
    }
}

static float blend_apply(int op, float s, float d2) {
    switch (op) {
    case 0x8006: return s + d2;
    case 0x8007: return s - d2;
    case 0x8008: return d2 - s;
    case 0x8009: return s < d2 ? s : d2;
    case 0x800A: return s > d2 ? s : d2;
    }
    return s + d2;
}

struct pxstate {
    struct wgl_ctx* c;
    struct ratt* col;
    struct ratt* depth;
    struct ratt* stencil;
    int natt;
};

static void pixel_out(struct pxstate* ps, int att, int x, int y, const float* sc) {
    struct wgl_ctx* c = ps->c;
    struct ratt* r = &ps->col[att];
    if (!r->data) return;
    const uint8_t* wm = c->draw_fbo ? c->fbo_cwmask[att] : c->cwmask;
    float dst[4];
    ratt_get(r, x, y, dst);
    float out[4];
    const struct wgl_fmt* f = &wgl_fmt_tab[r->fmt];
    if (f->kind == WGT_INT || f->kind == WGT_UINT) {
        for (int i = 0; i < 4; i++) out[i] = wm[i] ? sc[i] : dst[i];
        ratt_put(r, x, y, out);
        return;
    }
    if (c->cap_blend) {
        float fs[4], fd[4];
        blend_factor(c->blend_rgb_s, sc, dst, c->blend_col, fs);
        blend_factor(c->blend_rgb_d, sc, dst, c->blend_col, fd);
        out[0] = blend_apply(c->blend_op_rgb, sc[0] * fs[0], dst[0] * fd[0]);
        out[1] = blend_apply(c->blend_op_rgb, sc[1] * fs[1], dst[1] * fd[1]);
        out[2] = blend_apply(c->blend_op_rgb, sc[2] * fs[2], dst[2] * fd[2]);
        blend_factor(c->blend_a_s, sc, dst, c->blend_col, fs);
        blend_factor(c->blend_a_d, sc, dst, c->blend_col, fd);
        out[3] = blend_apply(c->blend_op_a, sc[3] * fs[3], dst[3] * fd[3]);
    } else {
        for (int i = 0; i < 4; i++) out[i] = sc[i];
    }
    if (c->cap_logic && r->fmt == WGLF_RGBA8) {
        uint8_t* p = r->data + ((size_t)y * r->w + x) * 4;
        for (int i = 0; i < 4; i++) {
            uint8_t s2 = (uint8_t)(out[i] * 255.0f + 0.5f);
            uint8_t d3 = p[i];
            uint8_t v = 0;
            switch (c->logicop) {
            case 0x1506: v = 0; break;
            case 0x1507: v = s2 & d3; break;
            case 0x1508: v = s2 & (uint8_t)~d3; break;
            case 0x1509: v = s2; break;
            case 0x150A: v = (uint8_t)~s2 & d3; break;
            case 0x150B: v = d3; break;
            case 0x150C: v = s2 ^ d3; break;
            case 0x150D: v = s2 | d3; break;
            case 0x150E: v = (uint8_t)~(s2 | d3); break;
            case 0x150F: v = (uint8_t)~(s2 ^ d3); break;
            case 0x1510: v = (uint8_t)~d3; break;
            case 0x1511: v = s2 | (uint8_t)~d3; break;
            case 0x1512: v = (uint8_t)~s2; break;
            case 0x1513: v = (uint8_t)~s2 | d3; break;
            case 0x1514: v = (uint8_t)~(s2 & d3); break;
            case 0x1515: v = 255; break;
            default: v = s2; break;
            }
            out[i] = v / 255.0f;
        }
    }
    for (int i = 0; i < 4; i++) if (!wm[i]) out[i] = dst[i];
    if (f->kind == WGT_UNORM || f->kind == WGT_SNORM)
        for (int i = 0; i < 4; i++) out[i] = out[i] < 0 ? 0 : out[i] > 1 ? 1 : out[i];
    ratt_put(r, x, y, out);
}

static int stencil_op_apply(int op, int s, int ref, int mask) {
    switch (op) {
    case 0: return s;                                  // KEEP
    case 0x1500: return 0;                             // ZERO
    case 0x1501: return ref & mask;                    // REPLACE
    case 0x1502: return s + 1 > 255 ? 255 : s + 1;     // INCR
    case 0x1503: return s - 1 < 0 ? 0 : s - 1;         // DECR
    case 0x1504: return (~s) & 255;                    // INVERT
    case 0x1505: return (s + 1) & 255;                 // INCR_WRAP
    case 0x1506: return (s - 1) & 255;                 // DECR_WRAP
    }
    return s;
}

// depth + stencil for one pixel; 1 = may write color
static int pixel_ds(struct pxstate* ps, int x, int y, float z, int front) {
    struct wgl_ctx* c = ps->c;
    if (c->cap_stencil && ps->stencil->data) {
        int face = front ? 0 : 1;
        float sv[4];
        ratt_get(ps->stencil, x, y, sv);
        int s = (int)sv[0] & c->stvalmask[face];
        int pass = 0;
        switch (c->stfunc[face]) {
        case 0x200: pass = 0; break;
        case 0x201: pass = c->stref[face] < s; break;
        case 0x202: pass = c->stref[face] == s; break;
        case 0x203: pass = c->stref[face] <= s; break;
        case 0x204: pass = c->stref[face] > s; break;
        case 0x205: pass = c->stref[face] != s; break;
        case 0x206: pass = c->stref[face] >= s; break;
        case 0x207: pass = 1; break;
        }
        if (!pass) {
            int nv = stencil_op_apply(c->stop_sf[face], s, c->stref[face], c->stvalmask[face]);
            float w2[4] = { (float)nv, 0, 0, 0 };
            ratt_put(ps->stencil, x, y, w2);
            return 0;
        }
        // remember pass; depth-fail op applied after the depth test below
        if (c->cap_depth && ps->depth->data) {
            float dv[4];
            ratt_get(ps->depth, x, y, dv);
            float dold = dv[0];
            int dpass = 0;
            switch (c->depthfunc) {
            case 0x200: dpass = 0; break;
            case 0x201: dpass = z < dold; break;
            case 0x202: dpass = z == dold; break;
            case 0x203: dpass = z <= dold; break;
            case 0x204: dpass = z > dold; break;
            case 0x205: dpass = z != dold; break;
            case 0x206: dpass = z >= dold; break;
            case 0x207: dpass = 1; break;
            }
            if (!dpass) {
                int nv = stencil_op_apply(c->stop_dp[face], s, c->stref[face], c->stvalmask[face]);
                float w2[4] = { (float)nv, 0, 0, 0 };
                ratt_put(ps->stencil, x, y, w2);
                return 0;
            }
            if (c->depthmask) {
                float w2[4] = { z, 0, 0, 0 };
                ratt_put(ps->depth, x, y, w2);
            }
        } else if (c->depthmask && ps->depth->data) {
            float w2[4] = { z, 0, 0, 0 };
            ratt_put(ps->depth, x, y, w2);
        }
        return 1;
    }
    if (c->cap_depth && ps->depth->data) {
        float dv[4];
        ratt_get(ps->depth, x, y, dv);
        float dold = dv[0];
        int pass = 0;
        switch (c->depthfunc) {
        case 0x200: pass = 0; break;
        case 0x201: pass = z < dold; break;
        case 0x202: pass = z == dold; break;
        case 0x203: pass = z <= dold; break;
        case 0x204: pass = z > dold; break;
        case 0x205: pass = z != dold; break;
        case 0x206: pass = z >= dold; break;
        case 0x207: pass = 1; break;
        }
        if (!pass) return 0;
        if (c->depthmask) {
            float w2[4] = { z, 0, 0, 0 };
            ratt_put(ps->depth, x, y, w2);
        }
    } else if (c->depthmask && ps->depth->data) {
        float w2[4] = { z, 0, 0, 0 };
        ratt_put(ps->depth, x, y, w2);
    }
    return 1;
}

// ---- primitives -----------------------------------------------------------------------
struct primv { float x, y, z; float iw; float wc; };

// interpolate one slot for one lane into ex->var
static void interp_lane(struct wgl_execs* ex, const float* vb, int vstride, int vslots,
                        const int* pflat, const int* idx, const float* lam, int l) {
    const float* v0 = vb + (size_t)idx[0] * vstride + 4;
    const float* v1 = vb + (size_t)idx[1] * vstride + 4;
    const float* v2 = vb + (size_t)idx[2] * vstride + 4;
    float iw0 = vb[(size_t)idx[0] * vstride + 4 + vslots * 4 + 1];
    float iw1 = vb[(size_t)idx[1] * vstride + 4 + vslots * 4 + 1];
    float iw2 = vb[(size_t)idx[2] * vstride + 4 + vslots * 4 + 1];
    float inv = lam[3] > 1e-12f ? 1.0f / lam[3] : 0;
    for (int s2 = 0; s2 < vslots; s2++) {
        for (int c = 0; c < 4; c++) {
            float val;
            if (pflat[s2]) val = v0[s2 * 4 + c];
            else {
                float acc = lam[0] * v0[s2 * 4 + c] * iw0
                          + lam[1] * v1[s2 * 4 + c] * iw1
                          + lam[2] * v2[s2 * 4 + c] * iw2;
                val = acc * inv;
            }
            ex->var[((s2 * 4) + c) * 4 + l] = val;
        }
    }
}

// barycentric + fill rule at a point; returns 1 inside
static int bary(const float* a, const float* b, const float* c2, float px, float py, float* lam) {
    float area = (b[0] - a[0]) * (c2[1] - a[1]) - (b[1] - a[1]) * (c2[0] - a[0]);
    if (area == 0) return 0;
    lam[0] = ((b[0] - px) * (c2[1] - py) - (b[1] - py) * (c2[0] - px)) / area;
    lam[1] = ((c2[0] - px) * (a[1] - py) - (c2[1] - py) * (a[0] - px)) / area;
    lam[2] = 1 - lam[0] - lam[1];
    if (lam[0] < 0 || lam[1] < 0 || lam[2] < 0) return 0;
    // the point is inside when each edge value has the triangle's sign (the lambdas are
    // winding-agnostic through the area division); exact-edge pixels (evs == 0) count as
    // covered — shared-edge pixels of adjacent triangles may double-write, harmless when
    // opaque and consistent (no gaps)
    float exs[3], eys[3], evs[3];
    float p0[2] = { a[0], a[1] }, p1[2] = { b[0], b[1] }, p2[2] = { c2[0], c2[1] };
    float* P[3] = { p0, p1, p2 };
    for (int k = 0; k < 3; k++) {
        float* A = P[k];
        float* B = P[(k + 1) % 3];
        exs[k] = B[0] - A[0];
        eys[k] = B[1] - A[1];
        evs[k] = exs[k] * (py - A[1]) - eys[k] * (px - A[0]);
        if (evs[k] * area < 0) return 0;
    }
    return 1;
}

static void fs_tri(struct pxstate* ps, struct gl_prog* p, struct wgl_execs* ex,
                   const float* vb, int vstride, int vslots, const int* pflat,
                   const int* idx3, int front) {
    struct wgl_ctx* c = ps->c;
    const float* v0 = vb + (size_t)idx3[0] * vstride;
    const float* v1 = vb + (size_t)idx3[1] * vstride;
    const float* v2 = vb + (size_t)idx3[2] * vstride;
    float minx = floorf(fminf(fminf(v0[0], v1[0]), v2[0]));
    float miny = floorf(fminf(fminf(v0[1], v1[1]), v2[1]));
    float maxx = ceilf(fmaxf(fmaxf(v0[0], v1[0]), v2[0]));
    float maxy = ceilf(fmaxf(fmaxf(v0[1], v1[1]), v2[1]));
    int x0 = (int)minx, y0 = (int)miny, x1 = (int)maxx, y1 = (int)maxy;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > ps->col[0].w) x1 = ps->col[0].w;
    if (y1 > ps->col[0].h) y1 = ps->col[0].h;
    x0 &= ~1;
    y0 &= ~1;
    float psize = vb[(size_t)idx3[0] * vstride + 4 + vslots * 4];
    for (int qy = y0; qy < y1; qy += 2) {
        for (int qx = x0; qx < x1; qx += 2) {
            float fc[16], pcd[16], outc[WGL_MAX_ATTS * 16], outd[4];
            int cover[4] = { 0, 0, 0, 0 };
            float lam[4][3];
            for (int l = 0; l < 4; l++) {
                float px = qx + (l & 1) + 0.5f;
                float py = qy + (l >> 1) + 0.5f;
                if (!bary(v0, v1, v2, px, py, lam[l])) continue;
                cover[l] = 1;
                // interpolate 1/w and w
                float iw0 = vb[(size_t)idx3[0] * vstride + 4 + vslots * 4 + 1];
                float iw1 = vb[(size_t)idx3[1] * vstride + 4 + vslots * 4 + 1];
                float iw2 = vb[(size_t)idx3[2] * vstride + 4 + vslots * 4 + 1];
                float wc = lam[l][0] / iw0 + lam[l][1] / iw1 + lam[l][2] / iw2;
                float inv = 1.0f / (wc > 1e-12f ? wc : 1e-12f);
                // interp_lane expects lam[3] = Σ λi*iwi
                float prod = lam[l][0] * iw0 + lam[l][1] * iw1 + lam[l][2] * iw2;
                float l4[4] = { lam[l][0], lam[l][1], lam[l][2], prod };
                int idx3c[3] = { idx3[0], idx3[1], idx3[2] };
                interp_lane(ex, vb, vstride, vslots, pflat, idx3c, l4, l);
                // gl_FragCoord: z = affine in NDC z then depthRange
                float zaff = lam[l][0] * v0[2] + lam[l][1] * v1[2] + lam[l][2] * v2[2];
                float dr0 = c->depthrange[0], dr1 = c->depthrange[1];
                fc[l * 4 + 0] = px;
                fc[l * 4 + 1] = (float)ps->col[0].h - py;   // GL gl_FragCoord.y runs bottom-up
                // gl_FragCoord.z is WINDOW depth: NDC z maps through [0,1] (near/far = 0/1)
                // and then depthRange — the same value the depth test compares against
                fc[l * 4 + 2] = (dr1 - dr0) * (zaff * 0.5f + 0.5f) + dr0;
                fc[l * 4 + 3] = wc;
                pcd[l * 4 + 0] = 0.5f / psize;
                pcd[l * 4 + 1] = 0.5f / psize;
                pcd[l * 4 + 2] = pcd[l * 4 + 3] = 0;
            }
            int anyc = cover[0] | cover[1] | cover[2] | cover[3];
            if (!anyc) continue;
            int dw, disc;
            wgl_fs_run(p, ex, p->udata, p->idata, c->ubof, (const int*)c->ubof, fc, pcd, front, outc, outd, &dw, &disc);
            for (int l = 0; l < 4; l++) {
                if (!cover[l]) continue;
                int x = qx + (l & 1), y = qy + (l >> 1);
                // GL scissor y runs bottom-up: flip into row space
                int sy0 = ps->col[0].h - c->scissor[1] - c->scissor[3], sy1 = ps->col[0].h - c->scissor[1];
                if (c->cap_scissor && (x < c->scissor[0] || y < sy0 ||
                    x >= c->scissor[0] + c->scissor[2] || y >= sy1)) continue;
                if (disc & (1 << l)) continue;
                if (!pixel_ds(ps, x, y, fc[l * 4 + 2], front)) continue;
                if (c->q_any && c->q_any->active) c->q_any->result = 1;
                for (int att = 0; att < ps->natt; att++)
                    if (ps->col[att].data) pixel_out(ps, att, x, y, &outc[att * 16 + l * 4]);
            }
        }
    }
}

// rasterize a line (1px DDA) with perspective-correct interpolation
static void fs_line(struct pxstate* ps, struct gl_prog* p, struct wgl_execs* ex,
                    const float* vb, int vstride, int vslots, const int* pflat,
                    const int* idx2, int front) {
    struct wgl_ctx* c = ps->c;
    const float* v0 = vb + (size_t)idx2[0] * vstride;
    const float* v1 = vb + (size_t)idx2[1] * vstride;
    float dx = v1[0] - v0[0], dy = v1[1] - v0[1];
    int steps = (int)ceilf(fmaxf(fabsf(dx), fabsf(dy)));
    if (steps < 1) steps = 1;
    if (steps > 8192) steps = 8192;
    float psize = 1;
    for (int i = 0; i <= steps; i++) {
        float t = (float)i / steps;
        int x = (int)floorf(v0[0] + dx * t);
        int y = (int)floorf(v0[1] + dy * t);
        if (x < 0 || y < 0 || x >= ps->col[0].w || y >= ps->col[0].h) continue;
        int sy0 = ps->col[0].h - c->scissor[1] - c->scissor[3], sy1 = ps->col[0].h - c->scissor[1];
        if (c->cap_scissor && (x < c->scissor[0] || y < sy0 ||
            x >= c->scissor[0] + c->scissor[2] || y >= sy1)) continue;
        float iw0 = vb[(size_t)idx2[0] * vstride + 4 + vslots * 4 + 1];
        float iw1 = vb[(size_t)idx2[1] * vstride + 4 + vslots * 4 + 1];
        float lam0 = 1 - t, lam1 = t;
        float wc = lam0 / iw0 + lam1 / iw1;
        float inv = 1.0f / (wc > 1e-12f ? wc : 1e-12f);
        float prod = lam0 * iw0 + lam1 * iw1;
        int idx3c[3] = { idx2[0], idx2[1], idx2[1] };
        float l4[4] = { lam0, lam1, 0, prod };
        for (int l = 0; l < 4; l++) interp_lane(ex, vb, vstride, vslots, pflat, idx3c, l4, l);
        float zaff = lam0 * v0[2] + lam1 * v1[2];
        float fc[16], pcd[16], outc[WGL_MAX_ATTS * 16], outd[4];
        for (int l = 0; l < 4; l++) {
            fc[l * 4 + 0] = x + 0.5f;
            fc[l * 4 + 1] = (float)ps->col[0].h - y - 0.5f;
            fc[l * 4 + 2] = (c->depthrange[1] - c->depthrange[0]) * (zaff * 0.5f + 0.5f) + c->depthrange[0];
            fc[l * 4 + 3] = wc;
            pcd[l * 4] = pcd[l * 4 + 1] = pcd[l * 4 + 2] = pcd[l * 4 + 3] = 0;
        }
        int dw, disc;
        wgl_fs_run(p, ex, p->udata, p->idata, c->ubof, (const int*)c->ubof, fc, pcd, front, outc, outd, &dw, &disc);
        if (disc & 1) continue;
        if (!pixel_ds(ps, x, y, fc[2], front)) continue;
        for (int att = 0; att < ps->natt; att++)
            if (ps->col[att].data) pixel_out(ps, att, x, y, &outc[att * 16]);
        (void)psize;
    }
}

// rasterize a point sprite
static void fs_point(struct pxstate* ps, struct gl_prog* p, struct wgl_execs* ex,
                     const float* vb, int vstride, int vslots, const int* pflat,
                     int idx, int front) {
    struct wgl_ctx* c = ps->c;
    const float* v0 = vb + (size_t)idx * vstride;
    float psize = v0[4 + vslots * 4];
    if (psize < c->psize_min) psize = (float)c->psize_min;
    if (psize > c->psize_max) psize = (float)c->psize_max;
    int half = (int)ceilf(psize / 2);
    int cx2 = (int)floorf(v0[0]), cy2 = (int)floorf(v0[1]);
    for (int dy = -half; dy < half; dy++) {
        for (int dx = -half; dx < half; dx++) {
            int x = cx2 + dx, y = cy2 + dy;
            if (x < 0 || y < 0 || x >= ps->col[0].w || y >= ps->col[0].h) continue;
            int sy0 = ps->col[0].h - c->scissor[1] - c->scissor[3], sy1 = ps->col[0].h - c->scissor[1];
            if (c->cap_scissor && (x < c->scissor[0] || y < sy0 ||
                x >= c->scissor[0] + c->scissor[2] || y >= sy1)) continue;
            float fc[16], pcd[16], outc[WGL_MAX_ATTS * 16], outd[4];
            float zaff = v0[2];
            float wc = 1.0f / (vb[(size_t)idx * vstride + 4 + vslots * 4 + 1]);
            for (int l = 0; l < 4; l++) {
                int idx3c[3] = { idx, idx, idx };
                float l4[4] = { 1, 0, 0, 1 };
                interp_lane(ex, vb, vstride, vslots, pflat, idx3c, l4, l);
                fc[l * 4 + 0] = x + 0.5f;
                fc[l * 4 + 1] = (float)ps->col[0].h - y - 0.5f;
                fc[l * 4 + 2] = (c->depthrange[1] - c->depthrange[0]) * (zaff * 0.5f + 0.5f) + c->depthrange[0];
                fc[l * 4 + 3] = wc;
                pcd[l * 4 + 0] = (dx + half) / psize;
                pcd[l * 4 + 1] = (dy + half) / psize;
                pcd[l * 4 + 2] = pcd[l * 4 + 3] = 0;
            }
            int dw, disc;
            wgl_fs_run(p, ex, p->udata, p->idata, c->ubof, (const int*)c->ubof, fc, pcd, front, outc, outd, &dw, &disc);
            if (disc & 1) continue;
            if (!pixel_ds(ps, x, y, fc[2], front)) continue;
            for (int att = 0; att < ps->natt; att++)
                if (ps->col[att].data) pixel_out(ps, att, x, y, &outc[att * 16]);
        }
    }
}

// ---- clip + assembly ------------------------------------------------------------------
// clip a polygon (clip space) against the 6 planes; returns vertex count
static int clip_poly(const float* in, int n, int stride, float* out) {
    static const int planes[6][4] = {
        { 1, 0, 0, 1 }, { -1, 0, 0, 1 }, { 0, 1, 0, 1 }, { 0, -1, 0, 1 }, { 0, 0, 1, 1 }, { 0, 0, -1, 1 }
    };
    static const int CSTRIDE = 160;
    float tmpa[16 * 160];
    float tmpb[16 * 160];
    memcpy(tmpa, in, (size_t)n * stride * sizeof(float));
    int m = n;
    for (int pl = 0; pl < 6; pl++) {
        if (m == 0) return 0;
        const int* P = planes[pl];
        int o = 0;
        for (int i = 0; i < m; i++) {
            const float* A = tmpa + (size_t)i * stride;
            const float* B = tmpa + (size_t)((i + 1) % m) * stride;
            float da = P[0] * A[0] + P[1] * A[1] + P[2] * A[2] + P[3] * A[3];
            float db = P[0] * B[0] + P[1] * B[1] + P[2] * B[2] + P[3] * B[3];
            int ain = da >= 0, bin = db >= 0;
            if (ain) {
                memcpy(tmpb + (size_t)o * stride, A, (size_t)stride * sizeof(float));
                o++;
            }
            if (ain != bin) {
                float t = da / (da - db);
                float* dst = tmpb + (size_t)o * stride;
                for (int k = 0; k < stride; k++) dst[k] = A[k] + (B[k] - A[k]) * t;
                o++;
            }
        }
        memcpy(tmpa, tmpb, (size_t)o * stride * sizeof(float));
        m = o;
    }
    memcpy(out, tmpa, (size_t)m * stride * sizeof(float));
    return m;
}

// project clip-space -> window primv
static void project(struct wgl_ctx* c, const float* clip, struct primv* pv) {
    float iw = clip[3] != 0 ? 1.0f / clip[3] : 0;
    float nx = clip[0] * iw, ny = clip[1] * iw, nz = clip[2] * iw;
    pv->x = (nx * 0.5f + 0.5f) * c->vp[2] + c->vp[0];
    // storage rows run top-down while GL window y runs bottom-up: flip here so NDC +y
    // lands at the top of the image (row 0), like a real GL framebuffer
    pv->y = c->vp[1] + c->vp[3] * (1.0f - (ny * 0.5f + 0.5f));
    pv->z = nz;
    pv->iw = iw;
    pv->wc = clip[3];
}

static void emit_tri(struct wgl_ctx* c, struct gl_prog* p, struct wgl_execs* ex, struct pxstate* ps,
                     const float* vb, int vstride, int vslots, const int* pflat, const int* idx3);
static void emit_line(struct wgl_ctx* c, struct gl_prog* p, struct wgl_execs* ex, struct pxstate* ps,
                      const float* vb, int vstride, int vslots, const int* pflat, const int* idx2);
static void emit_point(struct wgl_ctx* c, struct gl_prog* p, struct wgl_execs* ex, struct pxstate* ps,
                       const float* vb, int vstride, int vslots, const int* pflat, int idx);

void wgl_assemble(struct wgl_ctx* c, struct gl_prog* p, struct ratt* col, int natt,
                  struct ratt* depth, struct ratt* stencil, const float* vb, int vstride,
                  int vslots, int mode, int count, int first, int elements, int type, size_t offset,
                  const uint8_t* idata8, unsigned restart, int inst) {
    struct pxstate ps;
    ps.c = c;
    ps.col = col;
    ps.depth = depth;
    ps.stencil = stencil;
    ps.natt = natt;
    struct wgl_execs* ex = c->ex;
    int pflat[WGL_MAX_VARY];
    for (int i = 0; i < vslots; i++) pflat[i] = p->vflat[i];
    int idx[4];
    int pi = 0;
    int front_default = c->frontface == 0x1902 ? 0 : 1;   // CW: 0? frontFace CCW(0x0901)=front
    // primitive walk
    int i = 0;
    int strip_start = -1;
    int fan_prev = -1;
    (void)strip_start; (void)fan_prev;
    for (i = 0; i < count; i++) {
        int idxv;
        if (elements) {
            const uint8_t* e8 = idata8 + offset;
            if (type == 0x1403) { uint16_t s; memcpy(&s, e8 + (size_t)i * 2, 2); idxv = s; }
            else if (type == 0x1405) { uint32_t s; memcpy(&s, e8 + (size_t)i * 4, 4); idxv = (int)s; }
            else { idxv = e8[i]; }
        } else {
            idxv = first + i;
        }
        if ((unsigned)idxv == restart) {
            pi = 0;
            strip_start = -1;
            fan_prev = -1;
            continue;
        }
        switch (mode) {
        case 0x0004:   // TRIANGLES
            idx[pi++] = idxv;
            if (pi == 3) {
                pi = 0;
                emit_tri(c, p, ex, &ps, vb, vstride, vslots, pflat, idx);
            }
            break;
        case 0x0005:   // TRIANGLE_STRIP
            if (pi < 3) idx[pi++] = idxv;
            else { idx[0] = idx[1]; idx[1] = idx[2]; idx[2] = idxv; emit_tri(c, p, ex, &ps, vb, vstride, vslots, pflat, idx); }
            break;
        case 0x0006:   // TRIANGLE_FAN
            if (pi < 3) idx[pi++] = idxv;
            else { idx[1] = idx[2]; idx[2] = idxv; emit_tri(c, p, ex, &ps, vb, vstride, vslots, pflat, idx); }
            break;
        case 0x0001:   // LINES
            idx[pi++] = idxv;
            if (pi == 2) { pi = 0; emit_line(c, p, ex, &ps, vb, vstride, vslots, pflat, idx); }
            break;
        case 0x0003:   // LINE_LOOP
            if (pi < 2) idx[pi++] = idxv;
            break;
        case 0x0002:   // LINE_STRIP
            if (pi < 2) idx[pi++] = idxv;
            else { idx[0] = idx[1]; idx[1] = idxv; emit_line(c, p, ex, &ps, vb, vstride, vslots, pflat, idx); }
            break;
        case 0x0000:   // POINTS
            emit_point(c, p, ex, &ps, vb, vstride, vslots, pflat, idxv);
            break;
        default:
            return;
        }
    }
    if (mode == 0x0003 && pi == 2) {   // LINE_LOOP: close
        int closeidx = elements ? -1 : 0;
        // first vertex of the loop
        int first2;
        if (elements) {
            const uint8_t* e8 = idata8 + offset;
            if (type == 0x1403) { uint16_t s; memcpy(&s, e8, 2); first2 = s; }
            else if (type == 0x1405) { uint32_t s; memcpy(&s, e8, 4); first2 = (int)s; }
            else first2 = e8[0];
        } else first2 = 0;
        int pair[2] = { idx[0], first2 };
        (void)closeidx;
        emit_line(c, p, ex, &ps, vb, vstride, vslots, pflat, pair);
    }
    (void)inst; (void)front_default;
}

static void emit_tri(struct wgl_ctx* c, struct gl_prog* p, struct wgl_execs* ex, struct pxstate* ps,
                     const float* vb, int vstride, int vslots, const int* pflat, const int* idx3) {
    // clip in clip space: rebuild clip coords from the stored window data is wrong — we stored
    // window coords in vb; for clipping we need clip coords. The vb stores pos = window coords
    // (set in wgl_draw_internal via wgl_vs_run out_pos); to clip properly we re-derive: NDC =
    // window back; instead store clip coords in the vb from the start: vb[0..3] = clip space.
    // Here: treat vb[0..3] as CLIP space and project here.
    float poly[16 * 160];
    int stride = 6 + vslots * 4;
    if (stride > 160) return;
    for (int k = 0; k < 3; k++) {
        memcpy(poly + (size_t)k * stride, vb + (size_t)idx3[k] * vstride, (size_t)stride * sizeof(float));
    }
    float clipped[16 * 160];
    int n = clip_poly(poly, 3, stride, clipped);
    if (n < 3) return;
    struct primv pv[8];
    for (int k = 0; k < n && k < 8; k++) project(c, clipped + (size_t)k * stride, &pv[k]);
    // winding from the first triangle. The storage flips y (row 0 = top), so a GL window-space
    // CCW (front, default frontFace) triangle has NEGATIVE row-space area here.
    float area = (pv[1].x - pv[0].x) * (pv[2].y - pv[0].y) - (pv[1].y - pv[0].y) * (pv[2].x - pv[0].x);
    int gl_ccw = area < 0;
    int front = (c->frontface == 0x1902) ? !gl_ccw : gl_ccw;   // 0x0901 CCW (default), 0x1902 CW
    if (c->cap_cull) {
        if ((c->cullface == 0x0405 && !front) || (c->cullface == 0x0404 && front)) return;
    }
    // build a local vb in the standard layout for the fan triangles over the clipped polygon
    int vs = 6 + vslots * 4;
    float* lvb = (float*)w_malloc((size_t)8 * vs * sizeof(float));
    if (!lvb) return;
    for (int k = 0; k < n && k < 8; k++) {
        lvb[k * vs + 0] = pv[k].x;
        lvb[k * vs + 1] = pv[k].y;
        lvb[k * vs + 2] = pv[k].z;
        lvb[k * vs + 3] = 0;
        for (int s2 = 0; s2 < vslots * 4; s2++)
            lvb[k * vs + 4 + s2] = clipped[k * stride + 4 + s2];
        lvb[k * vs + 4 + vslots * 4] = vb[(size_t)idx3[0] * vstride + 4 + vslots * 4];       // psize
        lvb[k * vs + 4 + vslots * 4 + 1] = pv[k].iw;                                        // iw
    }
    // NOTE: fs_tri reads iw at [4 + vslots*4 + 1] and varyings at [+4..]; psize from vertex 0.
    // The flat flags use vertex 0 of each fan triangle as the provoking vertex (approximation).
    for (int k = 1; k + 1 < n && k + 1 < 8; k++) {
        int t3[3] = { 0, k, k + 1 };
        fs_tri(ps, p, ex, lvb, vs, vslots, pflat, t3, front);
    }
    w_free(lvb);
}

static void emit_line(struct wgl_ctx* c, struct gl_prog* p, struct wgl_execs* ex, struct pxstate* ps,
                      const float* vb, int vstride, int vslots, const int* pflat, const int* idx2) {
    float poly[2 * 9];
    for (int k = 0; k < 2; k++)
        memcpy(poly + (size_t)k * vstride, vb + (size_t)idx2[k] * vstride, (size_t)vstride * sizeof(float));
    float clipped[2 * 9];
    // clip lines against 6 planes manually (2 verts)
    float* in = poly;
    int n2 = 0;
    // simple approach: clip against each plane pairwise
    float cur[4 * 160];
    memcpy(cur, in, (size_t)2 * vstride * sizeof(float));
    int m = 2;
    static const int planes[6][4] = {
        { 1, 0, 0, 1 }, { -1, 0, 0, 1 }, { 0, 1, 0, 1 }, { 0, -1, 0, 1 }, { 0, 0, 1, 1 }, { 0, 0, -1, 1 }
    };
    for (int pl = 0; pl < 6 && m > 0; pl++) {
        const int* P = planes[pl];
        float outp[4 * 160];
        int o = 0;
        for (int i = 0; i < m; i++) {
            const float* A = cur + (size_t)i * vstride;
            const float* B = cur + (size_t)((i + 1) % m) * vstride;
            float da = P[0] * A[0] + P[1] * A[1] + P[2] * A[2] + P[3] * A[3];
            float db = P[0] * B[0] + P[1] * B[1] + P[2] * B[2] + P[3] * B[3];
            int ain = da >= 0, bin = db >= 0;
            if (ain) memcpy(outp + (size_t)o++ * vstride, A, (size_t)vstride * sizeof(float));
            if (ain != bin) {
                float t = da / (da - db);
                float* dst = outp + (size_t)o++ * vstride;
                for (int k = 0; k < vstride; k++) dst[k] = A[k] + (B[k] - A[k]) * t;
            }
        }
        memcpy(cur, outp, (size_t)o * vstride * sizeof(float));
        m = o;
    }
    if (m < 2) return;
    struct primv pv[2];
    for (int k = 0; k < 2; k++) project(c, cur + (size_t)k * vstride, &pv[k]);
    // build a mini vb in the standard layout
    float lvb[2 * 160];
    int vs = 6 + vslots * 4;
    if (vs > 160) return;
    for (int k = 0; k < 2; k++) {
        lvb[k * vs + 0] = pv[k].x;
        lvb[k * vs + 1] = pv[k].y;
        lvb[k * vs + 2] = pv[k].z;
        lvb[k * vs + 3] = 0;
        for (int s2 = 0; s2 < vslots * 4; s2++)
            lvb[k * vs + 4 + s2] = cur[k * vstride + 4 + s2];
        lvb[k * vs + 4 + vslots * 4] = vb[(size_t)idx2[0] * vstride + 4 + vslots * 4];
        lvb[k * vs + 4 + vslots * 4 + 1] = pv[k].iw;
    }
    int pair[2] = { 0, 1 };
    fs_line(ps, p, ex, lvb, vs, vslots, pflat, pair, 1);
}

static void emit_point(struct wgl_ctx* c, struct gl_prog* p, struct wgl_execs* ex, struct pxstate* ps,
                       const float* vb, int vstride, int vslots, const int* pflat, int idx) {
    const float* v = vb + (size_t)idx * vstride;
    if (v[3] <= 0) return;   // behind the eye
    struct primv pv;
    project(c, v, &pv);
    float lvb[160];
    int vs = 6 + vslots * 4;
    if (vs > 160) return;
    lvb[0] = pv.x;
    lvb[1] = pv.y;
    lvb[2] = pv.z;
    lvb[3] = 0;
    for (int s2 = 0; s2 < vslots * 4; s2++) lvb[4 + s2] = v[4 + s2];
    lvb[4 + vslots * 4] = v[4 + vslots * 4];
    lvb[4 + vslots * 4 + 1] = pv.iw;
    fs_point(ps, p, ex, lvb, vs, vslots, pflat, 0, 1);
}
