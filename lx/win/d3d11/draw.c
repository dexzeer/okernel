// d3d11.dll: input assembly, vertex/pixel shader execution and a software rasterizer for the immediate context.
#include "d3d.h"

struct vs_vertex {
    struct sh_vec o[16];
    float clip[4];
};

struct draw_state {
    struct d3d_context *c;
    struct shader *vs, *ps;
    struct d3d_input_layout *il;
    // render target
    BYTE *rbase;
    UINT rw, rh, rpitch, rfmt, rbpp;
    // depth
    int depth_on;
    BYTE *dbase;
    UINT dw, dh, dpitch, dfmt, dbpp;
    UINT depth_func, depth_write;
    // rasterizer
    UINT cull;
    int front_ccw;
    D3D11_VIEWPORT vp;
    INT clip_l, clip_t, clip_r, clip_b;
    // blend
    int blend_en;
    UINT blend_src, blend_dst, blend_op, blend_src_a, blend_dst_a, blend_op_a, write_mask;
    float blend_factor[4];
    // input layout mapping
    const D3D11_INPUT_ELEMENT_DESC *elems;
    UINT nelems;
    UINT elem_off[64];
    INT elem_map[64];
    UINT elem_stride[32];
    UINT interp_max;
    // scratch
    struct sh_exec vse;
    struct sh_exec pse;
};

static UINT ld32_(const BYTE *p) { UINT u; __builtin_memcpy(&u, p, 4); return u; }
static float f32_(const BYTE *p) { float f; __builtin_memcpy(&f, p, 4); return f; }
static float u2f_(UINT u) { float f; __builtin_memcpy(&f, &u, 4); return f; }
static UINT f2u_(float f) { UINT u; __builtin_memcpy(&u, &f, 4); return u; }
static void zero_v(struct sh_vec *v) { for (int i = 0; i < 4; i++) v->c[i].u = 0; }
static float ffloor_(float x) { int i = (int)x; if ((float)i > x) i--; return (float)i; }
static int name_eq_ci(const char *a, const char *b) {
    if (!a || !b) return 0;
    for (;;) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return 0;
        if (!ca) return 1;
    }
}
static float half2f_(unsigned short h) {
    unsigned s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023;
    float v;
    if (e == 0) v = (float)m * (1.0f / 16777216.0f);
    else if (e == 31) v = m ? __builtin_nanf("") : __builtin_inff();
    else {
        unsigned f = (e + 112) << 23 | (m << 13);
        __builtin_memcpy(&v, &f, 4);
    }
    return s ? -v : v;
}

// ---- vertex attribute decoding ------------------------------------------------------------------------------------------

static void decode_vfmt(UINT fmt, const BYTE *p, struct sh_vec *out, UINT *ncomp) {
    zero_v(out);
    UINT n = 0;
    switch (fmt) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
        for (int i = 0; i < 4; i++) out->c[i].f = f32_(p + i * 4);
        n = 4; break;
    case DXGI_FORMAT_R32G32B32_FLOAT:
        for (int i = 0; i < 3; i++) out->c[i].f = f32_(p + i * 4);
        n = 3; break;
    case DXGI_FORMAT_R32G32_FLOAT:
        for (int i = 0; i < 2; i++) out->c[i].f = f32_(p + i * 4);
        n = 2; break;
    case DXGI_FORMAT_R32_FLOAT:
        out->c[0].f = f32_(p); n = 1; break;
    case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32A32_SINT:
        for (int i = 0; i < 4; i++) out->c[i].u = ld32_(p + i * 4);
        n = 4; break;
    case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R32G32_SINT:
        for (int i = 0; i < 2; i++) out->c[i].u = ld32_(p + i * 4);
        n = 2; break;
    case DXGI_FORMAT_R32_UINT: case DXGI_FORMAT_R32_SINT:
        out->c[0].u = ld32_(p); n = 1; break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: {
        const unsigned short *h = (const unsigned short *)p;
        for (int i = 0; i < 4; i++) out->c[i].f = half2f_(h[i]);
        n = 4; break;
    }
    case DXGI_FORMAT_R16G16B16A16_UNORM: {
        const unsigned short *h = (const unsigned short *)p;
        for (int i = 0; i < 4; i++) out->c[i].f = (float)h[i] / 65535.0f;
        n = 4; break;
    }
    case DXGI_FORMAT_R16G16B16A16_SNORM: {
        const short *h = (const short *)p;
        for (int i = 0; i < 4; i++) out->c[i].f = (float)h[i] / 32767.0f;
        n = 4; break;
    }
    case DXGI_FORMAT_R16G16B16A16_UINT: case DXGI_FORMAT_R16G16B16A16_SINT: {
        const unsigned short *h = (const unsigned short *)p;
        for (int i = 0; i < 4; i++) out->c[i].u = h[i];
        n = 4; break;
    }
    case DXGI_FORMAT_R16G16_FLOAT: {
        const unsigned short *h = (const unsigned short *)p;
        for (int i = 0; i < 2; i++) out->c[i].f = half2f_(h[i]);
        n = 2; break;
    }
    case DXGI_FORMAT_R16G16_UNORM: {
        const unsigned short *h = (const unsigned short *)p;
        for (int i = 0; i < 2; i++) out->c[i].f = (float)h[i] / 65535.0f;
        n = 2; break;
    }
    case DXGI_FORMAT_R16G16_SNORM: {
        const short *h = (const short *)p;
        for (int i = 0; i < 2; i++) out->c[i].f = (float)h[i] / 32767.0f;
        n = 2; break;
    }
    case DXGI_FORMAT_R16G16_UINT: case DXGI_FORMAT_R16G16_SINT: {
        const unsigned short *h = (const unsigned short *)p;
        for (int i = 0; i < 2; i++) out->c[i].u = h[i];
        n = 2; break;
    }
    case DXGI_FORMAT_R16_FLOAT:
        out->c[0].f = half2f_(*(const unsigned short *)p); n = 1; break;
    case DXGI_FORMAT_R16_UNORM:
        out->c[0].f = (float)(*(const unsigned short *)p) / 65535.0f; n = 1; break;
    case DXGI_FORMAT_R16_SNORM:
        out->c[0].f = (float)(*(const short *)p) / 32767.0f; n = 1; break;
    case DXGI_FORMAT_R16_UINT: case DXGI_FORMAT_R16_SINT:
        out->c[0].u = *(const unsigned short *)p; n = 1; break;
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        for (int i = 0; i < 4; i++) out->c[i].f = (float)p[i] / 255.0f;
        n = 4; break;
    case DXGI_FORMAT_R8G8B8A8_SNORM: {
        const signed char *s = (const signed char *)p;
        for (int i = 0; i < 4; i++) out->c[i].f = (float)s[i] / 127.0f;
        n = 4; break;
    }
    case DXGI_FORMAT_R8G8B8A8_UINT: case DXGI_FORMAT_R8G8B8A8_SINT:
        for (int i = 0; i < 4; i++) out->c[i].u = p[i];
        n = 4; break;
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        out->c[0].f = (float)p[2] / 255.0f; out->c[1].f = (float)p[1] / 255.0f;
        out->c[2].f = (float)p[0] / 255.0f; out->c[3].f = (float)p[3] / 255.0f;
        n = 4; break;
    case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        out->c[0].f = (float)p[2] / 255.0f; out->c[1].f = (float)p[1] / 255.0f;
        out->c[2].f = (float)p[0] / 255.0f; out->c[3].f = 1.0f;
        n = 4; break;
    case DXGI_FORMAT_R8G8_UNORM:
        for (int i = 0; i < 2; i++) out->c[i].f = (float)p[i] / 255.0f;
        n = 2; break;
    case DXGI_FORMAT_R8G8_UINT: case DXGI_FORMAT_R8G8_SINT:
        for (int i = 0; i < 2; i++) out->c[i].u = p[i];
        n = 2; break;
    case DXGI_FORMAT_R8_UNORM:
        out->c[0].f = (float)p[0] / 255.0f; n = 1; break;
    case DXGI_FORMAT_R8_UINT: case DXGI_FORMAT_R8_SINT:
        out->c[0].u = p[0]; n = 1; break;
    case DXGI_FORMAT_R10G10B10A2_UNORM: {
        UINT v = ld32_(p);
        out->c[0].f = (float)(v & 1023) / 1023.0f;
        out->c[1].f = (float)((v >> 10) & 1023) / 1023.0f;
        out->c[2].f = (float)((v >> 20) & 1023) / 1023.0f;
        out->c[3].f = (float)((v >> 30) & 3) / 3.0f;
        n = 4; break;
    }
    case DXGI_FORMAT_B5G6R5_UNORM: {
        unsigned short v = *(const unsigned short *)p;
        out->c[0].f = (float)((v >> 11) & 31) / 31.0f;
        out->c[1].f = (float)((v >> 5) & 63) / 63.0f;
        out->c[2].f = (float)(v & 31) / 31.0f;
        out->c[3].f = 1.0f;
        n = 4; break;
    }
    case DXGI_FORMAT_B5G5R5A1_UNORM: {
        unsigned short v = *(const unsigned short *)p;
        out->c[0].f = (float)((v >> 10) & 31) / 31.0f;
        out->c[1].f = (float)((v >> 5) & 31) / 31.0f;
        out->c[2].f = (float)(v & 31) / 31.0f;
        out->c[3].f = (v >> 15) ? 1.0f : 0.0f;
        n = 4; break;
    }
    default:
        for (int i = 0; i < 4; i++) out->c[i].f = (float)p[i] / 255.0f;
        n = 4; break;
    }
    *ncomp = n;
}

// ---- vertex shader ------------------------------------------------------------------------------------------------------

static void run_vs(struct draw_state *st, INT vindex, UINT inst, struct vs_vertex *vo) {
    if (vindex < 0) vindex = 0;
    struct sh_exec *e = &st->vse;
    struct shader *vs = st->vs;
    for (UINT k = 0; k < vs->nisgn; k++) {
        UINT r = vs->isgn[k].reg;
        if (r < 32) zero_v(&e->v[r]);
    }
    for (UINT i = 0; i < st->nelems && i < 64; i++) {
        INT mi = st->elem_map[i];
        if (mi < 0) continue;
        const D3D11_INPUT_ELEMENT_DESC *le = &st->elems[i];
        UINT slot = le->InputSlot;
        if (slot >= 32) continue;
        struct d3d_buffer *vb = st->c->vb[slot];
        if (!vb || !vb->data) continue;
        UINT stride = st->elem_stride[slot];
        if (!stride) continue;
        SIZE_T off;
        if (le->InputSlotClass == D3D11_INPUT_PER_INSTANCE_DATA) {
            UINT rate = le->InstanceDataStepRate ? le->InstanceDataStepRate : 1;
            off = (SIZE_T)st->c->vb_off[slot] + (SIZE_T)(inst / rate) * stride + st->elem_off[i];
        } else {
            off = (SIZE_T)st->c->vb_off[slot] + (SIZE_T)vindex * stride + st->elem_off[i];
        }
        if (off >= vb->desc.ByteWidth) continue;
        struct sh_vec val;
        UINT nc;
        decode_vfmt(le->Format, vb->data + off, &val, &nc);
        struct sh_sig_elem *se = &vs->isgn[mi];
        UINT reg = se->reg;
        if (reg >= 32) continue;
        UINT bits[4], nb = 0;
        for (int cc = 0; cc < 4; cc++) if (se->mask & (1u << cc)) bits[nb++] = cc;
        for (UINT j = 0; j < nb; j++) {
            if (j < nc) e->v[reg].c[bits[j]] = val.c[j];
            else e->v[reg].c[bits[j]].u = 0;
        }
    }
    shader_exec(vs, e, st->c, 0);
    for (int r = 0; r < 16; r++) zero_v(&vo->o[r]);
    UINT orc = vs->max_out_reg + 1;
    if (orc > 16) orc = 16;
    for (UINT r = 0; r < orc; r++) vo->o[r] = e->o[r];
    int pr = vs->pos_reg;
    if (pr < 0 || pr >= 16) pr = 0;
    for (int k = 0; k < 4; k++) vo->clip[k] = vo->o[pr].c[k].f;
}

// ---- blending -----------------------------------------------------------------------------------------------------------

static float blend_fac(UINT f, int ch, const float s[4], const float d[4], const float bf[4]) {
    switch (f) {
    case 1: return 0.0f;                              // ZERO
    case 2: return 1.0f;                              // ONE
    case 3: return s[ch];                             // SRC_COLOR
    case 4: return 1.0f - s[ch];                      // INV_SRC_COLOR
    case 5: return s[3];                              // SRC_ALPHA
    case 6: return 1.0f - s[3];                       // INV_SRC_ALPHA
    case 7: return d[3];                              // DEST_ALPHA
    case 8: return 1.0f - d[3];                       // INV_DEST_ALPHA
    case 9: return d[ch];                             // DEST_COLOR
    case 10: return 1.0f - d[ch];                     // INV_DEST_COLOR
    case 11: {                                        // SRC_ALPHA_SAT
        if (ch == 3) return 1.0f;
        float v = s[3] < (1.0f - d[3]) ? s[3] : (1.0f - d[3]);
        return v < 0.0f ? 0.0f : v;
    }
    case 14: return bf[ch];                           // BLEND_FACTOR
    case 15: return 1.0f - bf[ch];                    // INV_BLEND_FACTOR
    case 16: return s[ch];                            // SRC1_COLOR
    case 17: return 1.0f - s[ch];
    case 18: return s[3];
    case 19: return 1.0f - s[3];
    default: return 1.0f;
    }
}

static float blend_combine(UINT op, float s, float d) {
    switch (op) {
    case 2: return s - d;
    case 3: return d - s;
    case 4: return s < d ? s : d;
    case 5: return s > d ? s : d;
    default: return s + d;
    }
}

static inline BYTE to_u8_(float v) {
    v = v * 255.0f + 0.5f;
    if (v < 0.0f) v = 0.0f;
    if (v > 255.0f) v = 255.0f;
    return (BYTE)(int)v;
}
static inline UINT div255_(UINT x) { return (x + 128u + ((x + 128u) >> 8)) >> 8; }
// s, d are pixels in the destination format's memory layout (channel order does not matter here); amode = alpha_ok of write_pixel
static inline UINT blend_px_(UINT s, UINT d, int amode) {
    UINT s0 = s & 255u, s1 = (s >> 8) & 255u, s2 = (s >> 16) & 255u, sa = s >> 24;
    UINT d0 = d & 255u, d1 = (d >> 8) & 255u, d2 = (d >> 16) & 255u, da = d >> 24;
    UINT inv = 255u - sa;
    UINT o0 = div255_(s0 * sa + d0 * inv), o1 = div255_(s1 * sa + d1 * inv), o2 = div255_(s2 * sa + d2 * inv), oa;
    switch (amode) {
    case 1: oa = div255_(sa * 255u + da * inv); break;
    case 2: oa = div255_(sa * sa + da * inv); break;
    case 3: oa = da; break;
    case 4: oa = div255_(da * inv); break;
    default: oa = sa; break;
    }
    return o0 | (o1 << 8) | (o2 << 16) | (oa << 24);
}

static void write_pixel(struct draw_state *st, UINT x, UINT y, const float src[4]) {
    if (!st->write_mask) return;
    BYTE *p = st->rbase + (SIZE_T)y * st->rpitch + (SIZE_T)x * st->rbpp;
    if (st->write_mask == 0xf && (st->rfmt == DXGI_FORMAT_B8G8R8A8_UNORM || st->rfmt == DXGI_FORMAT_R8G8B8A8_UNORM)) {
        int bgra = st->rfmt == DXGI_FORMAT_B8G8R8A8_UNORM;
        if (!st->blend_en) {
            BYTE r = to_u8_(src[0]), g = to_u8_(src[1]), b = to_u8_(src[2]), a = to_u8_(src[3]);
            if (bgra) { p[0] = b; p[1] = g; p[2] = r; p[3] = a; } else { p[0] = r; p[1] = g; p[2] = b; p[3] = a; }
            return;
        }
        if (st->blend_op == 1 && st->blend_src == 5 && st->blend_dst == 6) {
            int alpha_ok = 0;
            if (st->blend_op_a == 1) {
                if (st->blend_src_a == 2 && st->blend_dst_a == 6) alpha_ok = 1;
                else if (st->blend_src_a == 5 && st->blend_dst_a == 6) alpha_ok = 2;
                else if (st->blend_src_a == 1 && st->blend_dst_a == 2) alpha_ok = 3;
                else if (st->blend_src_a == 1 && st->blend_dst_a == 6) alpha_ok = 4;
                else if (st->blend_src_a == 2 && st->blend_dst_a == 1) alpha_ok = 5;
            }
            if (alpha_ok) {
                const float k = 1.0f / 255.0f;
                float db, dg, dr, da;
                if (bgra) { db = p[0] * k; dg = p[1] * k; dr = p[2] * k; da = p[3] * k; }
                else { dr = p[0] * k; dg = p[1] * k; db = p[2] * k; da = p[3] * k; }
                float sa = src[3], inv = 1.0f - sa;
                float oa;
                switch (alpha_ok) {
                case 1: oa = sa + da * inv; break;
                case 2: oa = sa * sa + da * inv; break;
                case 3: oa = da; break;
                case 4: oa = da * inv; break;
                default: oa = sa; break;
                }
                BYTE r = to_u8_(src[0] * sa + dr * inv), g = to_u8_(src[1] * sa + dg * inv), b = to_u8_(src[2] * sa + db * inv), a = to_u8_(oa);
                if (bgra) { p[0] = b; p[1] = g; p[2] = r; p[3] = a; } else { p[0] = r; p[1] = g; p[2] = b; p[3] = a; }
                return;
            }
        }
    }
    float out[4];
    if (!st->blend_en && st->write_mask == 0xf) {
        for (int i = 0; i < 4; i++) out[i] = src[i];
    } else {
        float dst[4];
        format_to_rgba8(st->rfmt, p, dst);
        for (int i = 0; i < 4; i++) {
            if (!(st->write_mask & (1u << i))) { out[i] = dst[i]; continue; }
            if (!st->blend_en) { out[i] = src[i]; continue; }
            UINT bs = (i == 3) ? st->blend_src_a : st->blend_src;
            UINT bd = (i == 3) ? st->blend_dst_a : st->blend_dst;
            UINT bo = (i == 3) ? st->blend_op_a : st->blend_op;
            if (bo == 4) { out[i] = src[i] < dst[i] ? src[i] : dst[i]; continue; }
            if (bo == 5) { out[i] = src[i] > dst[i] ? src[i] : dst[i]; continue; }
            float sf = blend_fac(bs, i, src, dst, st->blend_factor);
            float df = blend_fac(bd, i, src, dst, st->blend_factor);
            out[i] = blend_combine(bo, src[i] * sf, dst[i] * df);
        }
    }
    format_from_rgba8(st->rfmt, out, p);
}

static int depth_pass(float z, float old, UINT func) {
    switch (func) {
    case 1: return 0;                 // NEVER
    case 2: return z < old;           // LESS
    case 3: return z == old;          // EQUAL
    case 4: return z <= old;          // LESS_EQUAL
    case 5: return z > old;           // GREATER
    case 6: return z != old;          // NOT_EQUAL
    case 7: return z >= old;          // GREATER_EQUAL
    default: return 1;                // ALWAYS
    }
}

static float edge_fn(float ax, float ay, float bx, float by, float px, float py) {
    return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}
// constrain the x range [t0, t1] of a scanline where E + D*t >= 0
static inline void span_edge(float E, float D, INT span, INT *t0, INT *t1) {
    if (D > 0.0f) {
        if (E < 0.0f) {
            float tf = -E / D;
            if (!(tf < (float)span)) { *t0 = span; *t1 = -1; return; }
            INT ti = (INT)ffloor_(tf);
            if (E + D * (float)ti < 0.0f) ti++;
            if (ti > *t0) *t0 = ti;
        }
    } else if (D < 0.0f) {
        if (E < 0.0f) { *t0 = span; *t1 = -1; return; }
        float tf = E / (-D);
        if (tf < (float)span) {
            INT ti = (INT)ffloor_(tf);
            if (ti < *t1) *t1 = ti;
        }
    } else if (E < 0.0f) { *t0 = span; *t1 = -1; }
}

// ---- fast path for the GameMaker pixel shaders -------------------------------------------------------------------------

struct ftex {
    const BYTE *base;
    UINT w, h, rowpitch, fmt;
    UINT ro, go, bo, ao;
    int linear;
    UINT au, av;
    float border[4];
};

static int ftex_init(struct ftex *ft, struct d3d_context *ctx) {
    struct d3d_view *srv = ctx->ps_srv[0];
    if (!srv || !srv->tex || !srv->tex->pixels) return 0;
    struct d3d_texture *t = srv->tex;
    UINT fmt = srv->desc.srv.Format ? srv->desc.srv.Format : t->desc.Format;
    if (fmt == 0) fmt = t->desc.Format;
    if (fmt == DXGI_FORMAT_R8G8B8A8_UNORM) { ft->ro = 0; ft->go = 1; ft->bo = 2; ft->ao = 3; }
    else if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM) { ft->ro = 2; ft->go = 1; ft->bo = 0; ft->ao = 3; }
    else return 0;
    UINT mips = t->desc.MipLevels ? t->desc.MipLevels : 1;
    UINT mip = srv->mip; if (mip >= mips) mip = mips - 1;
    UINT w = t->desc.Width, h = t->desc.Height;
    SIZE_T off = 0;
    for (UINT m = 0; m < mip; m++) { off += (SIZE_T)w * h * 4; if (w > 1) w >>= 1; if (h > 1) h >>= 1; }
    if (!w || !h) return 0;
    ft->base = t->pixels + off; ft->w = w; ft->h = h; ft->rowpitch = w * 4; ft->fmt = fmt;
    struct d3d_sampler *smp = ctx->ps_samp[0];
    UINT filter = smp ? smp->desc.Filter : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    ft->au = smp ? smp->desc.AddressU : D3D11_TEXTURE_ADDRESS_WRAP;
    ft->av = smp ? smp->desc.AddressV : D3D11_TEXTURE_ADDRESS_WRAP;
    for (int i = 0; i < 4; i++) ft->border[i] = smp ? smp->desc.BorderColor[i] : 0.0f;
    ft->linear = (filter & 0x14) != 0;
    return 1;
}

static inline int ftex_addr(INT *i, UINT size, UINT mode) {
    INT v = *i;
    if ((UINT)v < size) { *i = v; return 1; }
    switch (mode) {
    case 2: {
        INT p = (INT)size * 2;
        INT m = v % p; if (m < 0) m += p;
        if (m >= (INT)size) m = p - 1 - m;
        *i = m; return 1;
    }
    case 3:
        if (v < 0) v = 0; else if (v >= (INT)size) v = (INT)size - 1;
        *i = v; return 1;
    case 4:
        *i = v; return 0;
    case 5:
        if (v < 0) v = -v;
        if (v >= (INT)size) v = 2 * (INT)size - 1 - v;
        if (v < 0) v = 0;
        if (v >= (INT)size) v = (INT)size - 1;
        *i = v; return 1;
    default: {
        INT m = v % (INT)size; if (m < 0) m += (INT)size;
        *i = m; return 1;
    }
    }
}

static inline void ftex_fetch(const struct ftex *ft, INT x, INT y, float out[4]) {
    if (!ftex_addr(&x, ft->w, ft->au) || !ftex_addr(&y, ft->h, ft->av)) {
        for (int i = 0; i < 4; i++) out[i] = ft->border[i];
        return;
    }
    const BYTE *p = ft->base + (SIZE_T)y * ft->rowpitch + (SIZE_T)x * 4;
    const float k = 1.0f / 255.0f;
    out[0] = p[ft->ro] * k; out[1] = p[ft->go] * k; out[2] = p[ft->bo] * k; out[3] = p[ft->ao] * k;
}

static inline void ftex_sample(const struct ftex *ft, float u, float v, float out[4]) {
    if (!ft->linear) {
        INT x = (INT)ffloor_(u * (float)ft->w);
        INT y = (INT)ffloor_(v * (float)ft->h);
        ftex_fetch(ft, x, y, out);
        return;
    }
    float fx = u * (float)ft->w - 0.5f;
    float fy = v * (float)ft->h - 0.5f;
    INT x0 = (INT)ffloor_(fx), y0 = (INT)ffloor_(fy);
    float tx = fx - (float)x0, ty = fy - (float)y0;
    float c00[4], c10[4], c01[4], c11[4];
    ftex_fetch(ft, x0, y0, c00);
    ftex_fetch(ft, x0 + 1, y0, c10);
    ftex_fetch(ft, x0, y0 + 1, c01);
    ftex_fetch(ft, x0 + 1, y0 + 1, c11);
    float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty), w01 = (1.0f - tx) * ty, w11 = tx * ty;
    for (int i = 0; i < 4; i++) out[i] = c00[i] * w00 + c10[i] * w10 + c01[i] * w01 + c11[i] * w11;
}

// ---- rasterizer ---------------------------------------------------------------------------------------------------------

static void raster_tri(struct draw_state *st, struct vs_vertex *v0, struct vs_vertex *v1, struct vs_vertex *v2) {
    struct vs_vertex *vs[3] = { v0, v1, v2 };
    float sx[3], sy[3], sz[3], iw[3];
    for (int i = 0; i < 3; i++) {
        float w = vs[i]->clip[3];
        if (!(w > 0.000001f)) return;
        iw[i] = 1.0f / w;
        float nx = vs[i]->clip[0] * iw[i];
        float ny = vs[i]->clip[1] * iw[i];
        float nz = vs[i]->clip[2] * iw[i];
        sx[i] = (nx * 0.5f + 0.5f) * st->vp.Width + st->vp.TopLeftX;
        sy[i] = (0.5f - ny * 0.5f) * st->vp.Height + st->vp.TopLeftY;
        sz[i] = nz * (st->vp.MaxDepth - st->vp.MinDepth) + st->vp.MinDepth;
    }
    float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sy[1] - sy[0]) * (sx[2] - sx[0]);
    if (area == 0.0f) return;
    int front = area > 0.0f;
    if (st->front_ccw) front = !front;
    if (st->cull == D3D11_CULL_FRONT && front) return;
    if (st->cull == D3D11_CULL_BACK && !front) return;
    int i0 = 0, i1 = 1, i2 = 2;
    if (area < 0.0f) { i1 = 2; i2 = 1; area = -area; }
    struct vs_vertex *a = vs[i0], *b = vs[i1], *c = vs[i2];
    float ax = sx[i0], ay = sy[i0], bx = sx[i1], by = sy[i1], cx = sx[i2], cy = sy[i2];
    float z0 = sz[i0], z1 = sz[i1], z2 = sz[i2];
    float w0i = iw[i0], w1i = iw[i1], w2i = iw[i2];

    float minx = ax, maxx = ax, miny = ay, maxy = ay;
    if (bx < minx) minx = bx; if (bx > maxx) maxx = bx;
    if (cx < minx) minx = cx; if (cx > maxx) maxx = cx;
    if (by < miny) miny = by; if (by > maxy) maxy = by;
    if (cy < miny) miny = cy; if (cy > maxy) maxy = cy;
    INT lx = (INT)ffloor_(minx), rx = (INT)ffloor_(maxx) + 1;
    INT ty = (INT)ffloor_(miny), by_ = (INT)ffloor_(maxy) + 1;
    if (lx < st->clip_l) lx = st->clip_l;
    if (ty < st->clip_t) ty = st->clip_t;
    if (rx > st->clip_r + 1) rx = st->clip_r + 1;
    if (by_ > st->clip_b + 1) by_ = st->clip_b + 1;
    if (lx >= rx || ty >= by_) return;

    int tl_bc = (cy < by) || (cy == by && cx > bx);
    int tl_ca = (ay < cy) || (ay == cy && ax > cx);
    int tl_ab = (by < ay) || (by == ay && bx > ax);
    float inv_area = 1.0f / area;
    struct sh_exec *pe = &st->pse;
    struct shader *ps = st->ps;
    UINT interp_max = st->interp_max;
    int vs_pos = st->vs->pos_reg;
    int ps_pos = ps->pos_in_reg;
    UINT tgt = ps->target_reg; if (tgt >= 16) tgt = 0;
    int depth_on = st->depth_on;
    UINT depth_func = st->depth_func;
    int depth_write = st->depth_write;

    UINT psfast = ps->fast;
    struct ftex ft;
    float f_fog_col[3] = { 0, 0, 0 };
    float f_at_ref = 0;
    int f_fog_en = 0, f_at_en = 0;
    if (psfast) {
        if (!ftex_init(&ft, st->c)) psfast = 0;
        else {
            struct d3d_buffer *cb = st->c->ps_cb[0];
            float cbv[8];
            for (int i = 0; i < 8; i++) cbv[i] = 0;
            if (cb && cb->data) {
                for (int i = 0; i < 8 && (UINT)(i + 1) * 4 <= cb->desc.ByteWidth; i++) cbv[i] = ((const float *)cb->data)[i];
            }
            f_fog_en = f2u_(cbv[0]) != 0;
            f_fog_col[0] = cbv[1]; f_fog_col[1] = cbv[2]; f_fog_col[2] = cbv[3];
            f_at_en = f2u_(cbv[4]) != 0;
            f_at_ref = cbv[5];
        }
    }

    float de0dx = -(cy - by), de1dx = -(ay - cy), de2dx = -(by - ay);
    int ortho = (w0i == w1i && w1i == w2i);
    int blend_mode = 0;
    if (st->blend_en) {
        if (st->blend_op == 1 && st->blend_src == 5 && st->blend_dst == 6 && st->blend_op_a == 1) {
            if (st->blend_src_a == 2 && st->blend_dst_a == 6) blend_mode = 1;
            else if (st->blend_src_a == 5 && st->blend_dst_a == 6) blend_mode = 2;
            else if (st->blend_src_a == 1 && st->blend_dst_a == 2) blend_mode = 3;
            else if (st->blend_src_a == 1 && st->blend_dst_a == 6) blend_mode = 4;
            else if (st->blend_src_a == 2 && st->blend_dst_a == 1) blend_mode = 5;
        }
    }
    int blend_ok = !st->blend_en || blend_mode != 0;
    int rfmt_ok = st->write_mask == 0xf && (st->rfmt == DXGI_FORMAT_R8G8B8A8_UNORM || st->rfmt == DXGI_FORMAT_B8G8R8A8_UNORM);
    int colors_equal = 1;
    for (int k = 0; k < 4; k++)
        if (a->o[1].c[k].u != b->o[1].c[k].u || a->o[1].c[k].u != c->o[1].c[k].u) { colors_equal = 0; break; }
    int fast_col = (psfast == 2 && ortho && !depth_on && !f_fog_en && rfmt_ok && blend_ok && colors_equal);
    if (fast_col && f_at_en && f_at_ref >= a->o[1].c[3].f) return;   // alpha test discards the whole constant-colour triangle
    UINT color_word = 0;
    if (fast_col) {
        BYTE rc = to_u8_(a->o[1].c[0].f), gc = to_u8_(a->o[1].c[1].f), bc = to_u8_(a->o[1].c[2].f), ac = to_u8_(a->o[1].c[3].f);
        if (st->rfmt == DXGI_FORMAT_R8G8B8A8_UNORM) color_word = (UINT)rc | ((UINT)gc << 8) | ((UINT)bc << 16) | ((UINT)ac << 24);
        else color_word = (UINT)bc | ((UINT)gc << 8) | ((UINT)rc << 16) | ((UINT)ac << 24);
    }
    int fast_spr = (psfast == 1 && ortho && !depth_on && !f_fog_en && !f_at_en && rfmt_ok && blend_ok && colors_equal &&
                    !ft.linear && ft.au == 3 && ft.av == 3);
    int tex_swz = fast_spr && ((ft.fmt == DXGI_FORMAT_R8G8B8A8_UNORM) != (st->rfmt == DXGI_FORMAT_R8G8B8A8_UNORM));
    UINT tint_word = 0;
    if (fast_spr) {
        BYTE rc = to_u8_(a->o[1].c[0].f), gc = to_u8_(a->o[1].c[1].f), bc = to_u8_(a->o[1].c[2].f), ac = to_u8_(a->o[1].c[3].f);
        if (st->rfmt == DXGI_FORMAT_R8G8B8A8_UNORM) tint_word = (UINT)rc | ((UINT)gc << 8) | ((UINT)bc << 16) | ((UINT)ac << 24);
        else tint_word = (UINT)bc | ((UINT)gc << 8) | ((UINT)rc << 16) | ((UINT)ac << 24);
    }
    float dv1[4], dv2[4];
    UINT nv2 = (psfast == 2) ? 1 : 4;
    if (psfast && ortho) {
        float dk1 = de1dx * inv_area, dk2 = de2dx * inv_area;
        for (int k = 0; k < 4; k++)
            dv1[k] = dk1 * (b->o[1].c[k].f - a->o[1].c[k].f) + dk2 * (c->o[1].c[k].f - a->o[1].c[k].f);
        for (UINT k = 0; k < nv2; k++)
            dv2[k] = dk1 * (b->o[2].c[k].f - a->o[2].c[k].f) + dk2 * (c->o[2].c[k].f - a->o[2].c[k].f);
    }
    const BYTE *fbase = ft.base;
    UINT fw = ft.w, fh = ft.h, frow = ft.rowpitch;

    if (fast_col || fast_spr) {
        float du = 0, dv = 0;
        if (fast_spr) {
            float dk1 = de1dx * inv_area, dk2 = de2dx * inv_area;
            du = dk1 * (b->o[2].c[0].f - a->o[2].c[0].f) + dk2 * (c->o[2].c[0].f - a->o[2].c[0].f);
            dv = dk1 * (b->o[2].c[1].f - a->o[2].c[1].f) + dk2 * (c->o[2].c[1].f - a->o[2].c[1].f);
        }
        int use_tint = fast_spr && tint_word != 0xFFFFFFFFu;
        UINT ti0 = tint_word & 255u, ti1 = (tint_word >> 8) & 255u, ti2 = (tint_word >> 16) & 255u, ti3 = tint_word >> 24;
        for (INT py = ty; py < by_; py++) {
            float fy = (float)py + 0.5f;
            float fx = (float)lx + 0.5f;
            float e0 = edge_fn(bx, by, cx, cy, fx, fy);
            float e1 = edge_fn(cx, cy, ax, ay, fx, fy);
            float e2 = edge_fn(ax, ay, bx, by, fx, fy);
            INT span = rx - lx, t0 = 0, t1 = span - 1;
            span_edge(e0, de0dx, span, &t0, &t1);
            if (t0 <= t1) span_edge(e1, de1dx, span, &t0, &t1);
            if (t0 <= t1) span_edge(e2, de2dx, span, &t0, &t1);
            if (t0 < 0) t0 = 0;
            if (t1 >= span) t1 = span - 1;
            if (t0 > t1) continue;
            while (t0 <= t1) {
                if (e0 + de0dx * (float)t0 >= 0.0f && e1 + de1dx * (float)t0 >= 0.0f && e2 + de2dx * (float)t0 >= 0.0f) break;
                t0++;
            }
            while (t1 >= t0) {
                if (e0 + de0dx * (float)t1 >= 0.0f && e1 + de1dx * (float)t1 >= 0.0f && e2 + de2dx * (float)t1 >= 0.0f) break;
                t1--;
            }
            if (t0 > t1) continue;
            BYTE *drow_base = st->rbase + (SIZE_T)py * st->rpitch;
            if (fast_col) {
                UINT *dp = (UINT *)(drow_base + (SIZE_T)(lx + t0) * 4);
                if (!st->blend_en) {
                    for (INT t = t0; t <= t1; t++) *dp++ = color_word;
                } else {
                    for (INT t = t0; t <= t1; t++) {
                        UINT d; __builtin_memcpy(&d, dp, 4);
                        *dp++ = blend_px_(color_word, d, blend_mode);
                    }
                }
            } else {
                float i0 = e0 * inv_area, i1 = e1 * inv_area, i2 = e2 * inv_area;
                float u = i0 * a->o[2].c[0].f + i1 * b->o[2].c[0].f + i2 * c->o[2].c[0].f;
                float v = i0 * a->o[2].c[1].f + i1 * b->o[2].c[1].f + i2 * c->o[2].c[1].f;
                u += du * (float)t0; v += dv * (float)t0;
                BYTE *dp = drow_base + (SIZE_T)(lx + t0) * 4;
                for (INT t = t0; t <= t1; t++) {
                    INT tx = (INT)ffloor_(u * (float)fw);
                    INT tyy = (INT)ffloor_(v * (float)fh);
                    if (tx < 0) tx = 0; else if (tx >= (INT)fw) tx = (INT)fw - 1;
                    if (tyy < 0) tyy = 0; else if (tyy >= (INT)fh) tyy = (INT)fh - 1;
                    UINT val; __builtin_memcpy(&val, fbase + (SIZE_T)tyy * frow + (SIZE_T)tx * 4, 4);
                    if (tex_swz) val = (val & 0xFF00FF00u) | ((val & 0xFFu) << 16) | ((val >> 16) & 0xFFu);
                    if (use_tint) {
                        UINT b0 = div255_((val & 255u) * ti0), b1 = div255_(((val >> 8) & 255u) * ti1);
                        UINT b2 = div255_(((val >> 16) & 255u) * ti2), b3 = div255_((val >> 24) * ti3);
                        val = b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
                    }
                    if (st->blend_en) {
                        UINT d; __builtin_memcpy(&d, dp, 4);
                        val = blend_px_(val, d, blend_mode);
                    }
                    __builtin_memcpy(dp, &val, 4);
                    dp += 4; u += du; v += dv;
                }
            }
        }
        return;
    }

    for (INT py = ty; py < by_; py++) {
        float fy = (float)py + 0.5f;
        float fx = (float)lx + 0.5f;
        float e0 = edge_fn(bx, by, cx, cy, fx, fy);
        float e1 = edge_fn(cx, cy, ax, ay, fx, fy);
        float e2 = edge_fn(ax, ay, bx, by, fx, fy);
        float v1f[4], v2f[4];
        if (psfast && ortho) {
            float i0 = e0 * inv_area, i1 = e1 * inv_area, i2 = e2 * inv_area;
            for (int k = 0; k < 4; k++)
                v1f[k] = i0 * a->o[1].c[k].f + i1 * b->o[1].c[k].f + i2 * c->o[1].c[k].f;
            for (UINT k = 0; k < nv2; k++)
                v2f[k] = i0 * a->o[2].c[k].f + i1 * b->o[2].c[k].f + i2 * c->o[2].c[k].f;
        }
        BYTE *drow_base = st->rbase + (SIZE_T)py * st->rpitch;
        for (INT px = lx; px < rx; px++) {
            if (e0 < 0.0f || (e0 == 0.0f && !tl_bc)) goto advance;
            if (e1 < 0.0f || (e1 == 0.0f && !tl_ca)) goto advance;
            if (e2 < 0.0f || (e2 == 0.0f && !tl_ab)) goto advance;
            float bb0 = 0, bb1 = 0, bb2 = 0, depth = 0;
            if (depth_on || !(psfast && ortho)) {
                bb0 = e0 * inv_area; bb1 = e1 * inv_area; bb2 = e2 * inv_area;
                depth = bb0 * z0 + bb1 * z1 + bb2 * z2;
            }
            if (depth_on) {
                BYTE *dp = st->dbase + (SIZE_T)py * st->dpitch + (SIZE_T)px * st->dbpp;
                float old = format_read_depth(st->dfmt, dp);
                if (!depth_pass(depth, old, depth_func)) goto advance;
                if (depth_write) format_write_depth(st->dfmt, dp, depth);
            }
            if (psfast) {
                float col[4];
                if (!ortho) {
                    float k0, k1, k2;
                    float invw = bb0 * w0i + bb1 * w1i + bb2 * w2i;
                    float invw_safe = (invw != 0.0f) ? invw : 1.0f;
                    float inv = 1.0f / invw_safe;
                    k0 = bb0 * w0i * inv; k1 = bb1 * w1i * inv; k2 = bb2 * w2i * inv;
                    for (int k = 0; k < 4; k++) {
                        v1f[k] = k0 * a->o[1].c[k].f + k1 * b->o[1].c[k].f + k2 * c->o[1].c[k].f;
                        v2f[k] = k0 * a->o[2].c[k].f + k1 * b->o[2].c[k].f + k2 * c->o[2].c[k].f;
                    }
                }
                if (psfast == 1) {
                    float tex[4];
                    ftex_sample(&ft, v2f[0], v2f[1], tex);
                    float r2x = tex[0] * v1f[0], r2y = tex[1] * v1f[1], r2z = tex[2] * v1f[2], r2w = tex[3] * v1f[3];
                    if (f_at_en && f_at_ref >= r2w) goto advance;
                    if (f_fog_en) {
                        float t = v2f[2]; if (t < 0.0f) t = 0.0f; if (t > 1.0f) t = 1.0f;
                        col[0] = t * (f_fog_col[0] - v1f[0] * tex[0]) + r2x;
                        col[1] = t * (f_fog_col[1] - v1f[1] * tex[1]) + r2y;
                        col[2] = t * (f_fog_col[2] - v1f[2] * tex[2]) + r2z;
                    } else { col[0] = r2x; col[1] = r2y; col[2] = r2z; }
                    col[3] = r2w;
                } else {
                    if (f_at_en && f_at_ref >= v1f[3]) goto advance;
                    if (f_fog_en) {
                        float t = v2f[0]; if (t < 0.0f) t = 0.0f; if (t > 1.0f) t = 1.0f;
                        col[0] = t * (f_fog_col[0] - v1f[0]) + v1f[0];
                        col[1] = t * (f_fog_col[1] - v1f[1]) + v1f[1];
                        col[2] = t * (f_fog_col[2] - v1f[2]) + v1f[2];
                    } else { col[0] = v1f[0]; col[1] = v1f[1]; col[2] = v1f[2]; }
                    col[3] = v1f[3];
                }
                write_pixel(st, (UINT)px, (UINT)py, col);
                goto advance;
            }
            float invw = bb0 * w0i + bb1 * w1i + bb2 * w2i;
            float invw_safe = (invw != 0.0f) ? invw : 1.0f;
            float inv = 1.0f / invw_safe;
            float k0 = bb0 * w0i * inv;
            float k1 = bb1 * w1i * inv;
            float k2 = bb2 * w2i * inv;
            for (UINT r = 0; r <= interp_max && r < 16; r++) {
                if ((int)r == vs_pos) continue;
                for (int k = 0; k < 4; k++) {
                    float val = k0 * a->o[r].c[k].f + k1 * b->o[r].c[k].f + k2 * c->o[r].c[k].f;
                    pe->v[r].c[k].f = val;
                }
            }
            if (ps_pos >= 0 && ps_pos < 32) {
                pe->v[ps_pos].c[0].f = (float)px + 0.5f;
                pe->v[ps_pos].c[1].f = fy;
                pe->v[ps_pos].c[2].f = depth;
                pe->v[ps_pos].c[3].f = invw_safe;
            }
            shader_exec(ps, pe, st->c, 1);
            if (pe->discard) goto advance;
            {
                float col[4];
                for (int k = 0; k < 4; k++) col[k] = pe->o[tgt].c[k].f;
                write_pixel(st, (UINT)px, (UINT)py, col);
            }
        advance:
            e0 += de0dx; e1 += de1dx; e2 += de2dx;
            if (psfast && ortho) {
                for (int k = 0; k < 4; k++) v1f[k] += dv1[k];
                for (UINT k = 0; k < nv2; k++) v2f[k] += dv2[k];
            }
        }
    }
}

// ---- draw entry ---------------------------------------------------------------------------------------------------------

static UINT read_index(struct d3d_context *c, UINT pos, int *ok) {
    *ok = 0;
    if (!c->ib || !c->ib->data) return 0;
    UINT bytes = c->ib_format ? 4 : 2;
    SIZE_T off = (SIZE_T)c->ib_off + (SIZE_T)pos * bytes;
    if (off + bytes > c->ib->desc.ByteWidth) return 0;
    *ok = 1;
    if (bytes == 4) return ld32_(c->ib->data + off);
    unsigned short v; __builtin_memcpy(&v, c->ib->data + off, 2);
    return v;
}

static void init_state(struct draw_state *st, struct d3d_context *c) {
    d3d_zero(st, sizeof *st);
    st->c = c;
    st->vs = c->vs ? c->vs->parsed : 0;
    st->ps = c->ps ? c->ps->parsed : 0;
    if (!st->vs || !st->ps) return;
    // render target
    if (!c->rtv[0] || !c->rtv[0]->tex || !c->rtv[0]->tex->pixels) { st->vs = 0; return; }
    struct d3d_view *rv = c->rtv[0];
    struct d3d_texture *rt = rv->tex;
    UINT texbpp = format_bpp(rt->desc.Format);
    if (!texbpp) { st->vs = 0; return; }
    UINT mips = rt->desc.MipLevels ? rt->desc.MipLevels : 1;
    UINT mip = rv->mip; if (mip >= mips) mip = mips - 1;
    UINT w = rt->desc.Width, h = rt->desc.Height;
    SIZE_T moff = 0;
    for (UINT m = 0; m < mip; m++) { moff += (SIZE_T)w * h * texbpp; if (w > 1) w >>= 1; if (h > 1) h >>= 1; }
    st->rbase = rt->pixels + moff;
    st->rw = w; st->rh = h;
    st->rpitch = w * texbpp;
    st->rfmt = rv->desc.rtv.Format ? rv->desc.rtv.Format : rt->desc.Format;
    st->rbpp = format_bpp(st->rfmt);
    if (!st->rbpp) st->rbpp = texbpp;
    // depth
    if (c->dsv && c->dsv->tex && c->dsv->tex->pixels) {
        struct d3d_view *dv = c->dsv;
        struct d3d_texture *dt = dv->tex;
        UINT dtexbpp = format_bpp(dt->desc.Format);
        UINT dmips = dt->desc.MipLevels ? dt->desc.MipLevels : 1;
        UINT dmip = dv->mip; if (dmip >= dmips) dmip = dmips - 1;
        UINT dw = dt->desc.Width, dh = dt->desc.Height;
        SIZE_T doff = 0;
        for (UINT m = 0; m < dmip; m++) { doff += (SIZE_T)dw * dh * dtexbpp; if (dw > 1) dw >>= 1; if (dh > 1) dh >>= 1; }
        st->dbase = dt->pixels + doff;
        st->dw = dw; st->dh = dh; st->dbpp = dtexbpp; st->dpitch = dw * dtexbpp;
        st->dfmt = dv->desc.dsv.Format ? dv->desc.dsv.Format : dt->desc.Format;
        struct d3d_dss *ds = c->dss;
        if (ds) {
            st->depth_on = ds->desc.DepthEnable;
            st->depth_func = ds->desc.DepthFunc ? ds->desc.DepthFunc : D3D11_COMPARISON_LESS;
            st->depth_write = ds->desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL;
        } else {
            st->depth_on = 1;
            st->depth_func = D3D11_COMPARISON_LESS;
            st->depth_write = 1;
        }
    } else {
        st->depth_on = 0;
    }
    // rasterizer state
    if (c->rast) {
        st->cull = c->rast->desc.CullMode;
        st->front_ccw = c->rast->desc.FrontCounterClockwise;
    } else {
        st->cull = D3D11_CULL_NONE;
        st->front_ccw = 0;
    }
    // viewport
    if (c->nvp > 0) st->vp = c->vp[0];
    else { st->vp.TopLeftX = 0; st->vp.TopLeftY = 0; st->vp.Width = (float)st->rw; st->vp.Height = (float)st->rh; st->vp.MinDepth = 0; st->vp.MaxDepth = 1; }
    // scissor / target bounds
    st->clip_l = 0; st->clip_t = 0; st->clip_r = (INT)st->rw - 1; st->clip_b = (INT)st->rh - 1;
    if (c->rast && c->rast->desc.ScissorEnable && c->nsc > 0) {
        st->clip_l = c->sc[0].left; st->clip_t = c->sc[0].top;
        st->clip_r = c->sc[0].right - 1; st->clip_b = c->sc[0].bottom - 1;
        if (st->clip_l < 0) st->clip_l = 0;
        if (st->clip_t < 0) st->clip_t = 0;
        if (st->clip_r >= (INT)st->rw) st->clip_r = (INT)st->rw - 1;
        if (st->clip_b >= (INT)st->rh) st->clip_b = (INT)st->rh - 1;
    }
    // blend state
    if (c->blend) {
        const D3D11_RENDER_TARGET_BLEND_DESC *rtb = &c->blend->desc.RenderTarget[0];
        st->blend_en = rtb->BlendEnable;
        st->blend_src = rtb->SrcBlend; st->blend_dst = rtb->DestBlend; st->blend_op = rtb->BlendOp;
        st->blend_src_a = rtb->SrcBlendAlpha; st->blend_dst_a = rtb->DestBlendAlpha; st->blend_op_a = rtb->BlendOpAlpha;
        st->write_mask = rtb->RenderTargetWriteMask;
        for (int i = 0; i < 4; i++) st->blend_factor[i] = c->blend_factor[i];
    } else {
        st->blend_en = 0; st->write_mask = 0xf;
    }
    // input layout mapping
    struct d3d_input_layout *il = c->il;
    st->il = il;
    if (il && il->elems) {
        st->elems = il->elems;
        st->nelems = il->count > 64 ? 64 : il->count;
        UINT auto_off[32];
        for (int i = 0; i < 32; i++) auto_off[i] = 0;
        for (UINT i = 0; i < st->nelems; i++) {
            const D3D11_INPUT_ELEMENT_DESC *le = &il->elems[i];
            UINT slot = le->InputSlot < 32 ? le->InputSlot : 31;
            UINT off = le->AlignedByteOffset;
            if (off == 0xFFFFFFFFu) off = auto_off[slot];
            st->elem_off[i] = off;
            auto_off[slot] = off + format_bpp(le->Format);
            INT found = -1;
            for (UINT k = 0; k < st->vs->nisgn; k++) {
                if (name_eq_ci(le->SemanticName, st->vs->isgn[k].name) && le->SemanticIndex == st->vs->isgn[k].sem_idx) { found = (INT)k; break; }
            }
            st->elem_map[i] = found;
        }
        for (int s = 0; s < 32; s++) {
            UINT stride = c->vb_stride[s];
            if (!stride) stride = auto_off[s];
            st->elem_stride[s] = stride;
        }
    }
    UINT im = st->vs->max_out_reg;
    if (im > 15) im = 15;
    if (st->ps->nisgn) {
        for (UINT k = 0; k < st->ps->nisgn; k++) if (st->ps->isgn[k].reg > im && st->ps->isgn[k].reg < 16) im = st->ps->isgn[k].reg;
    }
    st->interp_max = im;
    for (int r = 0; r < 32; r++) zero_v(&st->pse.v[r]);
}

void d3d_draw(struct d3d_context *c, UINT vcount, UINT icount, UINT start_v, INT base_v, UINT start_i, int indexed, UINT instance_count, UINT start_instance) {
    if (!c || !c->vs || !c->vs->parsed || !c->ps || !c->ps->parsed) return;
    if (instance_count == 0) return;
    struct draw_state st;
    init_state(&st, c);
    if (!st.vs || !st.ps) return;
    UINT count = indexed ? icount : vcount;
    if (!count) return;
    UINT topo = c->topology;
    UINT ntri = 0;
    if (topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) ntri = count / 3;
    else if (topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) ntri = count >= 3 ? count - 2 : 0;
    else if (topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ) ntri = count / 6;
    else if (topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ) ntri = count >= 4 ? count - 3 : 0;
    if (!ntri) return;

    for (UINT inst = 0; inst < instance_count; inst++) {
        UINT ii = start_instance + inst;
        for (UINT t = 0; t < ntri; t++) {
            UINT pos[3];
            if (topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
                UINT base = indexed ? start_i + t * 3 : start_v + t * 3;
                pos[0] = base; pos[1] = base + 1; pos[2] = base + 2;
            } else if (topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) {
                UINT base = indexed ? start_i + t : start_v + t;
                if ((t & 1) == 0) { pos[0] = base; pos[1] = base + 1; pos[2] = base + 2; }
                else { pos[0] = base + 1; pos[1] = base; pos[2] = base + 2; }
            } else if (topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ) {
                UINT base = indexed ? start_i + t * 6 : start_v + t * 6;
                pos[0] = base + 0; pos[1] = base + 2; pos[2] = base + 4;
            } else { // TRIANGLESTRIP_ADJ: vertices 0,1,2,3,4,5...
                UINT base = indexed ? start_i + t : start_v + t;
                pos[0] = base + 0; pos[1] = base + 2; pos[2] = base + 4;
            }
            struct vs_vertex vv[3];
            int bad = 0;
            for (int j = 0; j < 3; j++) {
                INT vi;
                if (indexed) {
                    int ok = 0;
                    UINT idx = read_index(c, pos[j], &ok);
                    if (!ok) { bad = 1; break; }
                    vi = (INT)idx + base_v;
                } else {
                    vi = (INT)pos[j];
                }
                run_vs(&st, vi, ii, &vv[j]);
            }
            if (bad) continue;
            raster_tri(&st, &vv[0], &vv[1], &vv[2]);
        }
    }
}
