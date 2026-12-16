// d3d11.dll: DXBC container parsing and a tokenized shader interpreter (SM4/SM5 subset used by our shaders).
#include "d3d.h"

static UINT rd32(const BYTE *p) { return (UINT)p[0] | ((UINT)p[1] << 8) | ((UINT)p[2] << 16) | ((UINT)p[3] << 24); }
static float u2f(UINT u) { float f; __builtin_memcpy(&f, &u, 4); return f; }
static UINT f2u(float f) { UINT u; __builtin_memcpy(&u, &f, 4); return u; }
static float fsqrt_(float x) { float r; __asm__("sqrtss %1, %0" : "=x"(r) : "x"(x)); return r; }
static float ffloor_(float x) { int i = (int)x; if ((float)i > x) i--; return (float)i; }

static void zero_vec(struct sh_vec *v) { for (int i = 0; i < 4; i++) v->c[i].u = 0; }

static int name_eq(const char *a, const char *b) {
    for (;;) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return 0;
        if (!ca) return 1;
    }
}
static int str_eq(const char *a, const char *b) {
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}
static void shader_compile(struct shader *s);
static void shader_free_prog(struct shader *s);

// ---- parsing ------------------------------------------------------------------------------------------------------------

static void parse_sig(const BYTE *b, UINT sz, struct sh_sig_elem **out, UINT *count) {
    *out = 0; *count = 0;
    if (!b || sz < 8) return;
    UINT n = rd32(b), off = rd32(b + 4);
    if (n > 32) n = 32;
    if (off > sz) return;
    if (n * 24 > sz - off) n = (sz - off) / 24;
    if (!n) return;
    struct sh_sig_elem *els = (struct sh_sig_elem *)d3d_alloc(sizeof(struct sh_sig_elem) * n);
    if (!els) return;
    d3d_zero(els, sizeof(struct sh_sig_elem) * n);
    for (UINT i = 0; i < n; i++) {
        const BYTE *e = b + off + i * 24;
        UINT no = rd32(e), si = rd32(e + 4), sv = rd32(e + 8), ct = rd32(e + 12), reg = rd32(e + 16), mask = rd32(e + 20) & 0xff;
        els[i].sem_idx = si; els[i].sysval = sv; els[i].comp_type = ct; els[i].reg = reg; els[i].mask = mask;
        if (no < sz) {
            const char *nm = (const char *)(b + no);
            UINT k = 0;
            while (k < 31 && no + k < sz && nm[k]) { els[i].name[k] = nm[k]; k++; }
            els[i].name[k] = 0;
        }
    }
    *out = els; *count = n;
}

static const char *rdef_cstr(const BYTE *rdef, UINT sz, UINT off) {
    if (off >= sz) return "";
    return (const char *)(rdef + off);
}

static void parse_rdef(struct shader *s, const BYTE *rdef, UINT sz) {
    if (sz < 28) return;
    UINT cb_count = rd32(rdef), cb_off = rd32(rdef + 4);
    UINT res_count = rd32(rdef + 8), res_off = rd32(rdef + 12);
    for (UINT i = 0; i < res_count; i++) {
        if (res_off + i * 32 + 32 > sz) break;
        const BYTE *e = rdef + res_off + i * 32;
        UINT no = rd32(e), itype = rd32(e + 4), bind = rd32(e + 20), bcount = rd32(e + 24);
        const char *nm = rdef_cstr(rdef, sz, no);
        if (itype == 0) {
            // constant buffer: find its size in the cb table by name
            for (UINT j = 0; j < cb_count; j++) {
                if (cb_off + j * 24 + 24 > sz) break;
                const BYTE *ce = rdef + cb_off + j * 24;
                const char *cn = rdef_cstr(rdef, sz, rd32(ce));
                if (str_eq(cn, nm)) {
                    UINT cbsz = rd32(ce + 12);
                    if (bind < 16) s->cb_size[bind] = cbsz;
                    break;
                }
            }
        } else if (itype == 2) {
            if (bind + (bcount ? bcount : 1) > s->max_tex) s->max_tex = bind + (bcount ? bcount : 1);
        } else if (itype == 3) {
            if (bind + (bcount ? bcount : 1) > s->max_samp) s->max_samp = bind + (bcount ? bcount : 1);
        }
    }
}

static void parse_jumps(struct shader *s) {
    UINT nt = s->ntokens;
    s->jump = (UINT *)d3d_alloc(sizeof(UINT) * nt);
    if (!s->jump) return;
    d3d_zero(s->jump, sizeof(UINT) * nt);
    struct { UINT if_pc, else_pc; } ifs[16]; int nif = 0;
    struct { UINT loop_pc; UINT breaks[32]; int nb; } loops[16]; int nlp = 0;
    UINT pc = 2;
    while (pc < nt) {
        UINT tok = s->tokens[pc];
        UINT opc = tok & 0x7ff;
        UINT len = (tok >> 24) & 0x7f;
        if (len == 0 || pc + len > nt) break;
        if (opc == 0x68 && len >= 2) s->temp_count = s->tokens[pc + 1] & 0xffff;
        if (opc == 0x1f) {                         // if
            if (nif < 16) { ifs[nif].if_pc = pc; ifs[nif].else_pc = 0; nif++; }
        } else if (opc == 0x12) {                  // else
            if (nif > 0) {
                ifs[nif - 1].else_pc = pc;
                s->jump[ifs[nif - 1].if_pc] = pc + len;
            }
        } else if (opc == 0x15) {                  // endif
            if (nif > 0) {
                nif--;
                UINT epc = ifs[nif].else_pc;
                if (epc) s->jump[epc] = pc + len;
                else s->jump[ifs[nif].if_pc] = pc + len;
            }
        } else if (opc == 0x30) {                  // loop
            if (nlp < 16) { loops[nlp].loop_pc = pc; loops[nlp].nb = 0; nlp++; }
        } else if (opc == 0x03) {                  // breakc
            if (nlp > 0 && loops[nlp - 1].nb < 32) loops[nlp - 1].breaks[loops[nlp - 1].nb++] = pc;
        } else if (opc == 0x16) {                  // endloop
            if (nlp > 0) {
                nlp--;
                UINT lpc = loops[nlp].loop_pc;
                UINT llen = (s->tokens[lpc] >> 24) & 0x7f;
                s->jump[pc] = lpc + llen;
                for (int k = 0; k < loops[nlp].nb; k++) s->jump[loops[nlp].breaks[k]] = pc + len;
            }
        }
        pc += len;
    }
}

struct shader *shader_parse(const BYTE *code, UINT size, int *err) {
    if (err) *err = 1;
    if (!code || size < 32) return 0;
    if (code[0] != 'D' || code[1] != 'X' || code[2] != 'B' || code[3] != 'C') return 0;
    UINT total = rd32(code + 24);
    UINT nch = rd32(code + 28);
    if (total > size) total = size;
    if (nch > 32) return 0;
    const BYTE *rdef = 0, *isgn = 0, *osgn = 0, *shdr = 0;
    UINT rdef_sz = 0, isgn_sz = 0, osgn_sz = 0, shdr_sz = 0;
    for (UINT i = 0; i < nch; i++) {
        if (32 + 4 * i + 4 > total) break;
        UINT off = rd32(code + 32 + 4 * i);
        if (off + 8 > total) continue;
        const BYTE *fh = code + off;
        UINT csz = rd32(fh + 4);
        if (off + 8 + csz > total) continue;
        const BYTE *d = fh + 8;
        if (fh[0] == 'R' && fh[1] == 'D' && fh[2] == 'E' && fh[3] == 'F') { rdef = d; rdef_sz = csz; }
        else if (fh[0] == 'I' && fh[1] == 'S' && fh[2] == 'G' && fh[3] == 'N') { isgn = d; isgn_sz = csz; }
        else if (fh[0] == 'O' && fh[1] == 'S' && fh[2] == 'G' && fh[3] == 'N') { osgn = d; osgn_sz = csz; }
        else if ((fh[0] == 'S' && fh[1] == 'H' && fh[2] == 'D' && fh[3] == 'R') || (fh[0] == 'S' && fh[1] == 'H' && fh[2] == 'E' && fh[3] == 'X')) { shdr = d; shdr_sz = csz; }
    }
    if (!shdr || shdr_sz < 8) return 0;
    UINT nt = rd32(shdr + 4);
    if (nt < 2 || nt > shdr_sz / 4) nt = shdr_sz / 4;
    struct shader *s = (struct shader *)d3d_alloc(sizeof *s);
    if (!s) return 0;
    d3d_zero(s, sizeof *s);
    UINT ver = rd32(shdr);
    s->type = (int)((ver >> 16) & 0xffff);
    s->major = (ver >> 4) & 0xf;
    s->minor = ver & 0xf;
    s->pos_reg = -1;
    s->pos_in_reg = -1;
    s->ntokens = nt;
    s->tokens = (UINT *)d3d_alloc(sizeof(UINT) * nt);
    if (!s->tokens) { shader_free(s); return 0; }
    d3d_copy(s->tokens, shdr, sizeof(UINT) * nt);
    {
        unsigned long long h = 14695981039346656037ull;
        for (UINT i = 0; i < nt; i++) {
            UINT t = s->tokens[i];
            for (int k = 0; k < 4; k++) { h ^= (t >> (8 * k)) & 0xff; h *= 1099511628211ull; }
        }
        if (s->type == 0 && h == 0xfc7e2ad6eda12c2full) s->fast = 1;
        else if (s->type == 0 && h == 0x8b8f2ac433cab263ull) s->fast = 2;
    }
    parse_rdef(s, rdef, rdef_sz);
    parse_sig(isgn, isgn_sz, &s->isgn, &s->nisgn);
    parse_sig(osgn, osgn_sz, &s->osgn, &s->nosgn);
    for (UINT i = 0; i < s->nisgn; i++) {
        if (name_eq(s->isgn[i].name, "SV_Position") || s->isgn[i].sysval == 1) s->pos_in_reg = (int)s->isgn[i].reg;
    }
    for (UINT i = 0; i < s->nosgn; i++) {
        if (s->osgn[i].reg > s->max_out_reg) s->max_out_reg = s->osgn[i].reg;
        if (name_eq(s->osgn[i].name, "SV_Position") || s->osgn[i].sysval == 1) s->pos_reg = (int)s->osgn[i].reg;
        if (name_eq(s->osgn[i].name, "SV_Target") && s->osgn[i].sem_idx == 0) s->target_reg = s->osgn[i].reg;
    }
    parse_jumps(s);
    if (s->temp_count > 64) s->temp_count = 64;
    shader_compile(s);
    if (err) *err = 0;
    return s;
}

void shader_free(struct shader *s) {
    if (!s) return;
    shader_free_prog(s);
    if (s->tokens) d3d_free(s->tokens);
    if (s->jump) d3d_free(s->jump);
    if (s->isgn) d3d_free(s->isgn);
    if (s->osgn) d3d_free(s->osgn);
    d3d_free(s);
}

// compatibility helpers (not used by the renderer)
UINT shader_input_sig_size(struct shader *s) { (void)s; return 0; }
const BYTE *shader_input_sig(struct shader *s) { (void)s; return 0; }
UINT shader_constant_count(struct shader *s, int stage) { (void)stage; UINT n = 0; if (s) for (UINT i = 0; i < 16; i++) if (s->cb_size[i]) n++; return n; }
UINT shader_texture_count(struct shader *s, int stage) { (void)stage; return s ? s->max_tex : 0; }
UINT shader_sampler_count(struct shader *s, int stage) { (void)stage; return s ? s->max_samp : 0; }
const char *shader_semantic_name(struct shader *s, int stage, UINT index) {
    if (!s) return 0;
    if (stage == 0) return index < s->nisgn ? s->isgn[index].name : 0;
    return index < s->nosgn ? s->osgn[index].name : 0;
}

// ---- operand parsing ----------------------------------------------------------------------------------------------------

struct sh_op {
    UINT type, ncomp, selmode, mask, reg;
    struct sh_vec val;
};

static const UINT *sh_parse_op(struct shader *s, struct sh_exec *e, struct d3d_context *ctx, int stage,
                               const UINT *p, const UINT *end, int is_dest, struct sh_op *op) {
    (void)s;
    d3d_zero(op, sizeof *op);
    if (p >= end) return p;
    UINT t = *p++;
    UINT ext = 0;
    if (t & 0x80000000u) { if (p < end) ext = *p++; }
    op->type = (t >> 12) & 0xff;
    op->ncomp = t & 3;
    op->selmode = (t >> 2) & 3;
    op->mask = 0xf;
    UINT sel[4] = { 0, 1, 2, 3 };
    if (op->ncomp == 2) {
        if (op->selmode == 1) {
            UINT swz = (t >> 4) & 0xff;
            for (int i = 0; i < 4; i++) sel[i] = (swz >> (2 * i)) & 3;
        } else if (op->selmode == 2) {
            UINT c = (t >> 4) & 3;
            for (int i = 0; i < 4; i++) sel[i] = c;
        } else {
            op->mask = (t >> 4) & 0xf;
        }
    } else if (op->ncomp == 1) {
        for (int i = 0; i < 4; i++) sel[i] = 0;
    }

    struct sh_vec base;
    zero_vec(&base);

    if (op->type == 0) {                         // temp
        UINT r = (p < end) ? *p++ : 0;
        op->reg = r;
        if (!is_dest && r < 64) base = e->r[r];
    } else if (op->type == 1) {                  // input
        UINT r = (p < end) ? *p++ : 0;
        op->reg = r;
        if (!is_dest && r < 32) base = e->v[r];
    } else if (op->type == 2) {                  // output
        UINT r = (p < end) ? *p++ : 0;
        op->reg = r;
        if (!is_dest && r < 16) base = e->o[r];
    } else if (op->type == 4) {                  // immediate32
        if (op->ncomp == 1) {
            UINT x = (p < end) ? *p++ : 0;
            for (int i = 0; i < 4; i++) base.c[i].u = x;
        } else {
            for (int i = 0; i < 4; i++) base.c[i].u = (p < end) ? *p++ : 0;
        }
    } else if (op->type == 6 || op->type == 7) { // sampler / resource
        op->reg = (p < end) ? *p++ : 0;
    } else if (op->type == 8) {                  // constant buffer
        UINT slot = (p < end) ? *p++ : 0;
        UINT index = (p < end) ? *p++ : 0;
        if (((t >> 24) & 0x7f) != 0) {           // relative index follows
            struct sh_op idx;
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &idx);
            index += (UINT)idx.val.c[0].i;
        }
        if (!is_dest && ctx) {
            struct d3d_buffer *cb = stage ? ctx->ps_cb[slot < 14 ? slot : 0] : ctx->vs_cb[slot < 14 ? slot : 0];
            if (cb && cb->data) {
                SIZE_T off = (SIZE_T)index * 16;
                if (off + 16 <= cb->desc.ByteWidth) d3d_copy(&base, cb->data + off, 16);
                else if (off < cb->desc.ByteWidth) {
                    UINT n = (UINT)(cb->desc.ByteWidth - off);
                    d3d_copy(&base, cb->data + off, n);
                }
            }
        }
    } else if (op->type == 12) {                 // null
        zero_vec(&base);
    }

    if (ext) {
        UINT mod = (ext >> 6) & 3;
        if (mod & 1) for (int i = 0; i < 4; i++) base.c[i].u ^= 0x80000000u;
        if (mod & 2) for (int i = 0; i < 4; i++) base.c[i].u &= 0x7fffffffu;
    }
    for (int i = 0; i < 4; i++) op->val.c[i] = base.c[sel[i]];
    return p;
}

static void write_dest(struct sh_exec *e, struct sh_op *d, const struct sh_vec *val, int sat) {
    struct sh_vec *dst = 0;
    if (d->type == 0 && d->reg < 64) dst = &e->r[d->reg];
    else if (d->type == 2 && d->reg < 16) dst = &e->o[d->reg];
    else if (d->type == 1 && d->reg < 32) dst = &e->v[d->reg];
    if (!dst) return;
    for (int i = 0; i < 4; i++) {
        if (!(d->mask & (1u << i))) continue;
        UINT u = val->c[i].u;
        if (sat) {
            float f = u2f(u);
            if (f < 0.0f) f = 0.0f;
            if (f > 1.0f) f = 1.0f;
            u = f2u(f);
        }
        dst->c[i].u = u;
    }
}

// ---- texture sampling ---------------------------------------------------------------------------------------------------

static int sh_addr(INT *i, UINT size, UINT mode) {
    if (size == 0) return 0;
    switch (mode) {
    case 2: {
        INT period = (INT)size * 2;
        INT m = *i % period;
        if (m < 0) m += period;
        if (m >= (INT)size) m = period - 1 - m;
        *i = m;
        return 1;
    }
    case 3:
        if (*i < 0) *i = 0;
        if (*i >= (INT)size) *i = (INT)size - 1;
        return 1;
    case 4:
        return (*i >= 0 && *i < (INT)size);
    case 5:
        if (*i < 0) *i = -*i;
        if (*i >= (INT)size) *i = 2 * (INT)size - 1 - *i;
        if (*i < 0) *i = 0;
        if (*i >= (INT)size) *i = (INT)size - 1;
        return 1;
    default: {
        INT m = *i % (INT)size;
        if (m < 0) m += (INT)size;
        *i = m;
        return 1;
    }
    }
}

static void sh_fetch(UINT fmt, BYTE *base, UINT w, UINT h, UINT rowpitch, UINT bpp, INT x, INT y,
                     UINT au, UINT av, const float border[4], float out[4]) {
    INT xi = x, yi = y;
    int oku = sh_addr(&xi, w, au);
    int okv = sh_addr(&yi, h, av);
    if (!oku || !okv) { for (int i = 0; i < 4; i++) out[i] = border[i]; return; }
    format_to_rgba8(fmt, base + (SIZE_T)yi * rowpitch + (SIZE_T)xi * bpp, out);
}

static void sh_sample(struct d3d_context *ctx, int stage, UINT res_slot, UINT samp_slot, float u, float v, struct sh_vec *out) {
    zero_vec(out);
    out->c[3].f = 1.0f;
    if (!ctx) return;
    struct d3d_view *srv = stage ? ctx->ps_srv[res_slot & 127] : ctx->vs_srv[res_slot & 127];
    if (!srv || !srv->tex) return;
    struct d3d_texture *t = srv->tex;
    if (!t->pixels) return;
    UINT fmt = srv->desc.srv.Format ? srv->desc.srv.Format : t->desc.Format;
    if (fmt == 0) fmt = t->desc.Format;
    UINT bpp = format_bpp(t->desc.Format);
    if (!bpp) return;
    UINT mips = t->desc.MipLevels ? t->desc.MipLevels : 1;
    UINT mip = srv->mip;
    if (mip >= mips) mip = mips - 1;
    UINT w = t->desc.Width, h = t->desc.Height;
    SIZE_T off = 0;
    for (UINT m = 0; m < mip; m++) {
        off += (SIZE_T)w * h * bpp;
        if (w > 1) w >>= 1;
        if (h > 1) h >>= 1;
    }
    if (w == 0 || h == 0) return;
    BYTE *base = t->pixels + off;
    UINT rowpitch = w * bpp;

    struct d3d_sampler *smp = stage ? ctx->ps_samp[samp_slot & 15] : ctx->vs_samp[samp_slot & 15];
    UINT filter = smp ? smp->desc.Filter : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    UINT au = smp ? smp->desc.AddressU : D3D11_TEXTURE_ADDRESS_WRAP;
    UINT av = smp ? smp->desc.AddressV : D3D11_TEXTURE_ADDRESS_WRAP;
    float border[4] = { 0, 0, 0, 0 };
    if (smp) for (int i = 0; i < 4; i++) border[i] = smp->desc.BorderColor[i];
    int linear = (filter & 0x14) != 0;
    float c[4];
    if (!linear) {
        INT x = (INT)ffloor_(u * (float)w);
        INT y = (INT)ffloor_(v * (float)h);
        sh_fetch(fmt, base, w, h, rowpitch, bpp, x, y, au, av, border, c);
        for (int i = 0; i < 4; i++) out->c[i].f = c[i];
    } else {
        float fx = u * (float)w - 0.5f;
        float fy = v * (float)h - 0.5f;
        INT x0 = (INT)ffloor_(fx), y0 = (INT)ffloor_(fy);
        float tx = fx - (float)x0, ty = fy - (float)y0;
        float c00[4], c10[4], c01[4], c11[4];
        sh_fetch(fmt, base, w, h, rowpitch, bpp, x0, y0, au, av, border, c00);
        sh_fetch(fmt, base, w, h, rowpitch, bpp, x0 + 1, y0, au, av, border, c10);
        sh_fetch(fmt, base, w, h, rowpitch, bpp, x0, y0 + 1, au, av, border, c01);
        sh_fetch(fmt, base, w, h, rowpitch, bpp, x0 + 1, y0 + 1, au, av, border, c11);
        for (int i = 0; i < 4; i++) {
            float top = c00[i] * (1.0f - tx) + c10[i] * tx;
            float bot = c01[i] * (1.0f - tx) + c11[i] * tx;
            out->c[i].f = top * (1.0f - ty) + bot * ty;
        }
    }
}

// ---- execution ----------------------------------------------------------------------------------------------------------

static void __attribute__((unused)) shader_exec_legacy(struct shader *s, struct sh_exec *e, struct d3d_context *ctx, int stage) {
    if (!s || !e) return;
    e->discard = 0;
    UINT tc = s->temp_count;
    if (tc > 64) tc = 64;
    for (UINT i = 0; i < tc; i++) zero_vec(&e->r[i]);
    UINT orc = s->max_out_reg + 1;
    if (orc > 16) orc = 16;
    if (orc == 0) orc = 1;
    for (UINT i = 0; i < orc; i++) zero_vec(&e->o[i]);
    const UINT *tok = s->tokens;
    UINT nt = s->ntokens;
    UINT pc = 2;
    UINT steps = 0;
    while (pc < nt && steps++ < 200000) {
        UINT t = tok[pc];
        UINT opc = t & 0x7ff;
        UINT len = (t >> 24) & 0x7f;
        if (len == 0 || pc + len > nt) break;
        const UINT *p = tok + pc + 1;
        const UINT *end = tok + pc + len;
        int sat = (t & 0x2000) != 0;
        int nz = (t & 0x40000) != 0;
        struct sh_op d, a, b, c;
        struct sh_vec r;
        int adv = 1;
        switch (opc) {
        case 0x00: // add
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            for (int i = 0; i < 4; i++) r.c[i].f = a.val.c[i].f + b.val.c[i].f;
            write_dest(e, &d, &r, sat);
            break;
        case 0x38: // mul
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            for (int i = 0; i < 4; i++) r.c[i].f = a.val.c[i].f * b.val.c[i].f;
            write_dest(e, &d, &r, sat);
            break;
        case 0x32: // mad
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &c);
            for (int i = 0; i < 4; i++) r.c[i].f = a.val.c[i].f * b.val.c[i].f + c.val.c[i].f;
            write_dest(e, &d, &r, sat);
            break;
        case 0x0e: // div
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            for (int i = 0; i < 4; i++) r.c[i].f = a.val.c[i].f / b.val.c[i].f;
            write_dest(e, &d, &r, sat);
            break;
        case 0x36: // mov
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            write_dest(e, &d, &a.val, sat);
            break;
        case 0x37: // movc
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &c);
            for (int i = 0; i < 4; i++) r.c[i] = (a.val.c[i].u != 0) ? b.val.c[i] : c.val.c[i];
            write_dest(e, &d, &r, sat);
            break;
        case 0x10: { // dp3
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            float v = a.val.c[0].f * b.val.c[0].f + a.val.c[1].f * b.val.c[1].f + a.val.c[2].f * b.val.c[2].f;
            for (int i = 0; i < 4; i++) r.c[i].f = v;
            write_dest(e, &d, &r, sat);
            break;
        }
        case 0x33: // min
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            for (int i = 0; i < 4; i++) r.c[i].f = a.val.c[i].f < b.val.c[i].f ? a.val.c[i].f : b.val.c[i].f;
            write_dest(e, &d, &r, sat);
            break;
        case 0x34: // max
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            for (int i = 0; i < 4; i++) r.c[i].f = a.val.c[i].f > b.val.c[i].f ? a.val.c[i].f : b.val.c[i].f;
            write_dest(e, &d, &r, sat);
            break;
        case 0x4b: // sqrt
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            for (int i = 0; i < 4; i++) r.c[i].f = fsqrt_(a.val.c[i].f);
            write_dest(e, &d, &r, sat);
            break;
        case 0x44: // rsq
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            for (int i = 0; i < 4; i++) r.c[i].f = 1.0f / fsqrt_(a.val.c[i].f);
            write_dest(e, &d, &r, sat);
            break;
        case 0x1d: // ge
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            for (int i = 0; i < 4; i++) r.c[i].u = (a.val.c[i].f >= b.val.c[i].f) ? 0xffffffffu : 0;
            write_dest(e, &d, &r, 0);
            break;
        case 0x31: // lt
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            for (int i = 0; i < 4; i++) r.c[i].u = (a.val.c[i].f < b.val.c[i].f) ? 0xffffffffu : 0;
            write_dest(e, &d, &r, 0);
            break;
        case 0x27: // ine
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            for (int i = 0; i < 4; i++) r.c[i].u = (a.val.c[i].i != b.val.c[i].i) ? 0xffffffffu : 0;
            write_dest(e, &d, &r, 0);
            break;
        case 0x20: // ieq
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            for (int i = 0; i < 4; i++) r.c[i].u = (a.val.c[i].i == b.val.c[i].i) ? 0xffffffffu : 0;
            write_dest(e, &d, &r, 0);
            break;
        case 0x21: // ige
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            for (int i = 0; i < 4; i++) r.c[i].u = (a.val.c[i].i >= b.val.c[i].i) ? 0xffffffffu : 0;
            write_dest(e, &d, &r, 0);
            break;
        case 0x01: // and
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            for (int i = 0; i < 4; i++) r.c[i].u = a.val.c[i].u & b.val.c[i].u;
            write_dest(e, &d, &r, 0);
            break;
        case 0x1e: // iadd
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            for (int i = 0; i < 4; i++) r.c[i].i = a.val.c[i].i + b.val.c[i].i;
            write_dest(e, &d, &r, 0);
            break;
        case 0x29: // ishl
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);
            for (int i = 0; i < 4; i++) r.c[i].u = a.val.c[i].u << (b.val.c[i].u & 31);
            write_dest(e, &d, &r, 0);
            break;
        case 0x45: { // sample
            p = sh_parse_op(s, e, ctx, stage, p, end, 1, &d);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &b);   // resource
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &c);   // sampler
            sh_sample(ctx, stage, b.reg, c.reg, a.val.c[0].f, a.val.c[1].f, &r);
            write_dest(e, &d, &r, sat);
            break;
        }
        case 0x0d: { // discard
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            int cond = nz ? (a.val.c[0].u != 0) : (a.val.c[0].u == 0);
            if (cond) { e->discard = 1; return; }
            break;
        }
        case 0x1f: { // if
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            int cond = nz ? (a.val.c[0].u != 0) : (a.val.c[0].u == 0);
            if (!cond) {
                UINT j = s->jump[pc];
                pc = j ? j : pc + len;
                adv = 0;
            }
            break;
        }
        case 0x12: { // else
            UINT j = s->jump[pc];
            pc = j ? j : pc + len;
            adv = 0;
            break;
        }
        case 0x15: // endif
            break;
        case 0x30: // loop
            break;
        case 0x16: { // endloop
            UINT j = s->jump[pc];
            pc = j ? j : pc + len;
            adv = 0;
            break;
        }
        case 0x03: { // breakc
            p = sh_parse_op(s, e, ctx, stage, p, end, 0, &a);
            int cond = nz ? (a.val.c[0].u != 0) : (a.val.c[0].u == 0);
            if (cond) {
                UINT j = s->jump[pc];
                pc = j ? j : pc + len;
                adv = 0;
            }
            break;
        }
        case 0x3e: // ret
            return;
        default:
            // declarations and unused opcodes are no-ops at execution time
            break;
        }
        if (adv) pc += len;
    }
}

// ---- compiled instructions ----------------------------------------------------------------------------------------------

struct cop {
    UINT type, reg, mask, mod;
    UINT sel[4];
    UINT cb_slot, cb_index;
    struct cop *rel;
    struct sh_vec imm;
};
struct cinsn {
    UINT opc, sat, nz;
    UINT next, target;
    UINT nops;
    struct cop ops[4];
};

static const UINT *cop_parse(const UINT *p, const UINT *end, struct cop *op) {
    d3d_zero(op, sizeof *op);
    if (p >= end) return p;
    UINT t = *p++;
    UINT ext = 0;
    if (t & 0x80000000u) { if (p < end) ext = *p++; }
    op->type = (t >> 12) & 0xff;
    UINT ncomp = t & 3, selmode = (t >> 2) & 3;
    op->mask = 0xf;
    UINT sel[4] = { 0, 1, 2, 3 };
    if (ncomp == 2) {
        if (selmode == 1) {
            UINT swz = (t >> 4) & 0xff;
            for (int i = 0; i < 4; i++) sel[i] = (swz >> (2 * i)) & 3;
        } else if (selmode == 2) {
            UINT c = (t >> 4) & 3;
            for (int i = 0; i < 4; i++) sel[i] = c;
        } else op->mask = (t >> 4) & 0xf;
    } else if (ncomp == 1) {
        for (int i = 0; i < 4; i++) sel[i] = 0;
    }
    for (int i = 0; i < 4; i++) op->sel[i] = sel[i];
    UINT mod = (ext >> 6) & 3;
    if (op->type == 0 || op->type == 1 || op->type == 2 || op->type == 6 || op->type == 7) {
        op->reg = (p < end) ? *p++ : 0;
    } else if (op->type == 4) {
        struct sh_vec base;
        zero_vec(&base);
        if (ncomp == 1) {
            UINT x = (p < end) ? *p++ : 0;
            for (int i = 0; i < 4; i++) base.c[i].u = x;
        } else {
            for (int i = 0; i < 4; i++) base.c[i].u = (p < end) ? *p++ : 0;
        }
        for (int i = 0; i < 4; i++) op->imm.c[i] = base.c[sel[i]];
        if (mod & 1) for (int i = 0; i < 4; i++) op->imm.c[i].u ^= 0x80000000u;
        if (mod & 2) for (int i = 0; i < 4; i++) op->imm.c[i].u &= 0x7fffffffu;
        for (int i = 0; i < 4; i++) op->sel[i] = (UINT)i;
        mod = 0;
    } else if (op->type == 8) {
        op->cb_slot = (p < end) ? *p++ : 0;
        op->cb_index = (p < end) ? *p++ : 0;
        if (((t >> 24) & 0x7f) != 0 && p < end) {
            op->rel = (struct cop *)d3d_alloc(sizeof(struct cop));
            if (op->rel) p = cop_parse(p, end, op->rel);
        }
    }
    op->mod = mod;
    return p;
}

static void free_cop(struct cop *c) {
    if (c->rel) { free_cop(c->rel); d3d_free(c->rel); c->rel = 0; }
}

static void shader_free_prog(struct shader *s) {
    if (!s->prog) return;
    struct cinsn *prog = (struct cinsn *)s->prog;
    for (UINT i = 0; i < s->nprog; i++)
        for (UINT k = 0; k < prog[i].nops && k < 4; k++) free_cop(&prog[i].ops[k]);
    d3d_free(s->prog);
    s->prog = 0;
    s->nprog = 0;
}

static void shader_compile(struct shader *s) {
    UINT nt = s->ntokens;
    if (nt < 2) return;
    struct cinsn *ins = (struct cinsn *)d3d_alloc(sizeof(struct cinsn) * nt);
    UINT *pcidx = (UINT *)d3d_alloc(sizeof(UINT) * (nt + 1));
    UINT *ipc = (UINT *)d3d_alloc(sizeof(UINT) * nt);
    if (!ins || !pcidx || !ipc) { if (ins) d3d_free(ins); if (pcidx) d3d_free(pcidx); if (ipc) d3d_free(ipc); return; }
    d3d_zero(ins, sizeof(struct cinsn) * nt);
    for (UINT i = 0; i <= nt; i++) pcidx[i] = 0;
    UINT pc = 2, ni = 0;
    while (pc < nt && ni < nt) {
        UINT t = s->tokens[pc];
        UINT opc = t & 0x7ff;
        UINT len = (t >> 24) & 0x7f;
        if (len == 0 || pc + len > nt) break;
        pcidx[pc] = ni;
        struct cinsn *in = &ins[ni];
        in->opc = opc;
        in->sat = (t & 0x2000) != 0;
        in->nz = (t & 0x40000) != 0;
        const UINT *p = s->tokens + pc + 1, *end = s->tokens + pc + len;
        UINT nops = 0;
        switch (opc) {
        case 0x00: case 0x38: case 0x0e: case 0x10: case 0x33: case 0x34:
        case 0x1d: case 0x31: case 0x27: case 0x20: case 0x21: case 0x01: case 0x1e: case 0x29:
            nops = 3; break;
        case 0x32: case 0x37: case 0x45: nops = 4; break;
        case 0x4b: case 0x44: case 0x36: nops = 2; break;
        case 0x0d: case 0x1f: case 0x03: nops = 1; break;
        default: nops = 0; break;
        }
        in->nops = nops;
        for (UINT k = 0; k < nops; k++) p = cop_parse(p, end, &in->ops[k]);
        ipc[ni] = pc;
        ni++;
        pc += len;
    }
    pcidx[nt] = ni;
    for (UINT i = 0; i < ni; i++) {
        ins[i].next = i + 1;
        ins[i].target = i + 1;
        UINT opc = ins[i].opc;
        if (opc == 0x1f || opc == 0x12 || opc == 0x16 || opc == 0x03) {
            UINT j = s->jump ? s->jump[ipc[i]] : 0;
            if (j && j <= nt) ins[i].target = pcidx[j];
        }
    }
    s->prog = ins;
    s->nprog = ni;
    d3d_free(pcidx);
    d3d_free(ipc);
}

static inline void cop_eval(const struct cop *op, struct sh_exec *e, struct d3d_context *ctx, int stage, struct sh_vec *out) {
    if (op->type == 4) { *out = op->imm; return; }
    struct sh_vec base;
    switch (op->type) {
    case 0: if (op->reg < 64) base = e->r[op->reg]; else zero_vec(&base); break;
    case 1: if (op->reg < 32) base = e->v[op->reg]; else zero_vec(&base); break;
    case 2: if (op->reg < 16) base = e->o[op->reg]; else zero_vec(&base); break;
    case 8: {
        zero_vec(&base);
        if (ctx) {
            UINT slot = op->cb_slot < 14 ? op->cb_slot : 0;
            struct d3d_buffer *cb = stage ? ctx->ps_cb[slot] : ctx->vs_cb[slot];
            if (cb && cb->data) {
                UINT idx = op->cb_index;
                if (op->rel) { struct sh_vec rv; cop_eval(op->rel, e, ctx, stage, &rv); idx += (UINT)rv.c[0].i; }
                SIZE_T off = (SIZE_T)idx * 16;
                if (off + 16 <= cb->desc.ByteWidth) d3d_copy(&base, cb->data + off, 16);
                else if (off < cb->desc.ByteWidth) d3d_copy(&base, cb->data + off, (UINT)(cb->desc.ByteWidth - off));
            }
        }
        break;
    }
    default: zero_vec(&base); break;
    }
    if (op->sel[0] == 0 && op->sel[1] == 1 && op->sel[2] == 2 && op->sel[3] == 3) *out = base;
    else for (int i = 0; i < 4; i++) out->c[i] = base.c[op->sel[i]];
    if (op->mod) {
        if (op->mod & 1) for (int i = 0; i < 4; i++) out->c[i].u ^= 0x80000000u;
        if (op->mod & 2) for (int i = 0; i < 4; i++) out->c[i].u &= 0x7fffffffu;
    }
}

static inline void cop_write(struct sh_exec *e, const struct cop *d, const struct sh_vec *val, int sat) {
    struct sh_vec *dst = 0;
    if (d->type == 0 && d->reg < 64) dst = &e->r[d->reg];
    else if (d->type == 2 && d->reg < 16) dst = &e->o[d->reg];
    else if (d->type == 1 && d->reg < 32) dst = &e->v[d->reg];
    if (!dst) return;
    if (d->mask == 0xf && !sat) { *dst = *val; return; }
    for (int i = 0; i < 4; i++) {
        if (!(d->mask & (1u << i))) continue;
        UINT u = val->c[i].u;
        if (sat) {
            float f = u2f(u);
            if (f < 0.0f) f = 0.0f;
            if (f > 1.0f) f = 1.0f;
            u = f2u(f);
        }
        dst->c[i].u = u;
    }
}

// ---- cached texture sampling --------------------------------------------------------------------------------------------

struct smp_cache {
    struct d3d_view *srv;
    struct d3d_sampler *smp;
    struct d3d_texture *tex;
    BYTE *pixels;
    UINT mip, fmt, sw, sh, tfmt;
    BYTE *base;
    UINT w, h, rowpitch, bpp;
    UINT au, av;
    int linear;
    float border[4];
};
static struct smp_cache smpc[2];

static inline void smp_fetch(const struct smp_cache *sc, INT x, INT y, float out[4]) {
    if ((UINT)x < sc->w && (UINT)y < sc->h) {
        const BYTE *p = sc->base + (SIZE_T)y * sc->rowpitch + (SIZE_T)x * sc->bpp;
        if (sc->fmt == DXGI_FORMAT_B8G8R8A8_UNORM) {
            const float k = 1.0f / 255.0f;
            out[0] = p[2] * k; out[1] = p[1] * k; out[2] = p[0] * k; out[3] = p[3] * k;
            return;
        }
        if (sc->fmt == DXGI_FORMAT_R8G8B8A8_UNORM) {
            const float k = 1.0f / 255.0f;
            out[0] = p[0] * k; out[1] = p[1] * k; out[2] = p[2] * k; out[3] = p[3] * k;
            return;
        }
        format_to_rgba8(sc->fmt, p, out);
        return;
    }
    INT xi = x, yi = y;
    int oku = sh_addr(&xi, sc->w, sc->au);
    int okv = sh_addr(&yi, sc->h, sc->av);
    if (!oku || !okv) { for (int i = 0; i < 4; i++) out[i] = sc->border[i]; return; }
    const BYTE *p = sc->base + (SIZE_T)yi * sc->rowpitch + (SIZE_T)xi * sc->bpp;
    if (sc->fmt == DXGI_FORMAT_B8G8R8A8_UNORM) {
        const float k = 1.0f / 255.0f;
        out[0] = p[2] * k; out[1] = p[1] * k; out[2] = p[0] * k; out[3] = p[3] * k;
        return;
    }
    if (sc->fmt == DXGI_FORMAT_R8G8B8A8_UNORM) {
        const float k = 1.0f / 255.0f;
        out[0] = p[0] * k; out[1] = p[1] * k; out[2] = p[2] * k; out[3] = p[3] * k;
        return;
    }
    format_to_rgba8(sc->fmt, p, out);
}

static void sh_sample2(struct d3d_context *ctx, int stage, UINT res_slot, UINT samp_slot, float u, float v, struct sh_vec *out) {
    zero_vec(out);
    out->c[3].f = 1.0f;
    if (!ctx) return;
    struct d3d_view *srv = stage ? ctx->ps_srv[res_slot & 127] : ctx->vs_srv[res_slot & 127];
    if (!srv || !srv->tex) return;
    struct d3d_texture *t = srv->tex;
    if (!t->pixels) return;
    UINT fmt = srv->desc.srv.Format ? srv->desc.srv.Format : t->desc.Format;
    if (fmt == 0) fmt = t->desc.Format;
    struct d3d_sampler *smp = stage ? ctx->ps_samp[samp_slot & 15] : ctx->vs_samp[samp_slot & 15];
    struct smp_cache *sc = &smpc[stage & 1];
    if (sc->srv != srv || sc->smp != smp || sc->mip != srv->mip || sc->tex != t || sc->pixels != t->pixels ||
        sc->fmt != fmt || sc->sw != t->desc.Width || sc->sh != t->desc.Height || sc->tfmt != t->desc.Format) {
        sc->srv = srv; sc->smp = smp; sc->mip = srv->mip; sc->tex = t; sc->pixels = t->pixels;
        sc->fmt = fmt; sc->sw = t->desc.Width; sc->sh = t->desc.Height; sc->tfmt = t->desc.Format;
        UINT bpp = format_bpp(t->desc.Format);
        sc->base = 0; sc->w = 0; sc->h = 0; sc->rowpitch = 0; sc->bpp = bpp;
        if (bpp) {
            UINT mips = t->desc.MipLevels ? t->desc.MipLevels : 1;
            UINT mip = srv->mip;
            if (mip >= mips) mip = mips - 1;
            UINT w = t->desc.Width, h = t->desc.Height;
            SIZE_T off = 0;
            for (UINT m = 0; m < mip; m++) {
                off += (SIZE_T)w * h * bpp;
                if (w > 1) w >>= 1;
                if (h > 1) h >>= 1;
            }
            if (w && h) { sc->base = t->pixels + off; sc->w = w; sc->h = h; sc->rowpitch = w * bpp; }
        }
        UINT filter = smp ? smp->desc.Filter : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sc->au = smp ? smp->desc.AddressU : D3D11_TEXTURE_ADDRESS_WRAP;
        sc->av = smp ? smp->desc.AddressV : D3D11_TEXTURE_ADDRESS_WRAP;
        for (int i = 0; i < 4; i++) sc->border[i] = smp ? smp->desc.BorderColor[i] : 0.0f;
        sc->linear = (filter & 0x14) != 0;
    }
    if (!sc->base || !sc->w || !sc->h) return;
    if (!sc->linear) {
        INT x = (INT)ffloor_(u * (float)sc->w);
        INT y = (INT)ffloor_(v * (float)sc->h);
        float c[4];
        smp_fetch(sc, x, y, c);
        for (int i = 0; i < 4; i++) out->c[i].f = c[i];
    } else {
        float fx = u * (float)sc->w - 0.5f;
        float fy = v * (float)sc->h - 0.5f;
        INT x0 = (INT)ffloor_(fx), y0 = (INT)ffloor_(fy);
        float tx = fx - (float)x0, ty = fy - (float)y0;
        float c00[4], c10[4], c01[4], c11[4];
        smp_fetch(sc, x0, y0, c00);
        smp_fetch(sc, x0 + 1, y0, c10);
        smp_fetch(sc, x0, y0 + 1, c01);
        smp_fetch(sc, x0 + 1, y0 + 1, c11);
        float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty), w01 = (1.0f - tx) * ty, w11 = tx * ty;
        for (int i = 0; i < 4; i++) out->c[i].f = c00[i] * w00 + c10[i] * w10 + c01[i] * w01 + c11[i] * w11;
    }
}

void shader_exec(struct shader *s, struct sh_exec *e, struct d3d_context *ctx, int stage) {
    if (!s || !e) return;
    e->discard = 0;
    UINT tc = s->temp_count;
    if (tc > 64) tc = 64;
    for (UINT i = 0; i < tc; i++) zero_vec(&e->r[i]);
    UINT orc = s->max_out_reg + 1;
    if (orc > 16) orc = 16;
    if (orc == 0) orc = 1;
    for (UINT i = 0; i < orc; i++) zero_vec(&e->o[i]);
    struct cinsn *prog = (struct cinsn *)s->prog;
    if (!prog) return;
    UINT n = s->nprog, pc = 0, steps = 0;
    while (pc < n && steps++ < 200000) {
        struct cinsn *in = &prog[pc];
        struct sh_vec a, b, c, r;
        UINT nextpc = in->next;
        switch (in->opc) {
        case 0x00: // add
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            for (int i = 0; i < 4; i++) r.c[i].f = a.c[i].f + b.c[i].f;
            cop_write(e, &in->ops[0], &r, in->sat);
            break;
        case 0x38: // mul
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            for (int i = 0; i < 4; i++) r.c[i].f = a.c[i].f * b.c[i].f;
            cop_write(e, &in->ops[0], &r, in->sat);
            break;
        case 0x32: // mad
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            cop_eval(&in->ops[3], e, ctx, stage, &c);
            for (int i = 0; i < 4; i++) r.c[i].f = a.c[i].f * b.c[i].f + c.c[i].f;
            cop_write(e, &in->ops[0], &r, in->sat);
            break;
        case 0x0e: // div
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            for (int i = 0; i < 4; i++) r.c[i].f = a.c[i].f / b.c[i].f;
            cop_write(e, &in->ops[0], &r, in->sat);
            break;
        case 0x36: // mov
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_write(e, &in->ops[0], &a, in->sat);
            break;
        case 0x37: // movc
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            cop_eval(&in->ops[3], e, ctx, stage, &c);
            for (int i = 0; i < 4; i++) r.c[i] = a.c[i].u != 0 ? b.c[i] : c.c[i];
            cop_write(e, &in->ops[0], &r, in->sat);
            break;
        case 0x10: { // dp3
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            float v = a.c[0].f * b.c[0].f + a.c[1].f * b.c[1].f + a.c[2].f * b.c[2].f;
            for (int i = 0; i < 4; i++) r.c[i].f = v;
            cop_write(e, &in->ops[0], &r, in->sat);
            break;
        }
        case 0x33: // min
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            for (int i = 0; i < 4; i++) r.c[i].f = a.c[i].f < b.c[i].f ? a.c[i].f : b.c[i].f;
            cop_write(e, &in->ops[0], &r, in->sat);
            break;
        case 0x34: // max
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            for (int i = 0; i < 4; i++) r.c[i].f = a.c[i].f > b.c[i].f ? a.c[i].f : b.c[i].f;
            cop_write(e, &in->ops[0], &r, in->sat);
            break;
        case 0x4b: // sqrt
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            for (int i = 0; i < 4; i++) r.c[i].f = fsqrt_(a.c[i].f);
            cop_write(e, &in->ops[0], &r, in->sat);
            break;
        case 0x44: // rsq
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            for (int i = 0; i < 4; i++) r.c[i].f = 1.0f / fsqrt_(a.c[i].f);
            cop_write(e, &in->ops[0], &r, in->sat);
            break;
        case 0x1d: // ge
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            for (int i = 0; i < 4; i++) r.c[i].u = a.c[i].f >= b.c[i].f ? 0xffffffffu : 0;
            cop_write(e, &in->ops[0], &r, 0);
            break;
        case 0x31: // lt
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            for (int i = 0; i < 4; i++) r.c[i].u = a.c[i].f < b.c[i].f ? 0xffffffffu : 0;
            cop_write(e, &in->ops[0], &r, 0);
            break;
        case 0x27: // ine
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            for (int i = 0; i < 4; i++) r.c[i].u = a.c[i].i != b.c[i].i ? 0xffffffffu : 0;
            cop_write(e, &in->ops[0], &r, 0);
            break;
        case 0x20: // ieq
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            for (int i = 0; i < 4; i++) r.c[i].u = a.c[i].i == b.c[i].i ? 0xffffffffu : 0;
            cop_write(e, &in->ops[0], &r, 0);
            break;
        case 0x21: // ige
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            for (int i = 0; i < 4; i++) r.c[i].u = a.c[i].i >= b.c[i].i ? 0xffffffffu : 0;
            cop_write(e, &in->ops[0], &r, 0);
            break;
        case 0x01: // and
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            for (int i = 0; i < 4; i++) r.c[i].u = a.c[i].u & b.c[i].u;
            cop_write(e, &in->ops[0], &r, 0);
            break;
        case 0x1e: // iadd
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            for (int i = 0; i < 4; i++) r.c[i].i = a.c[i].i + b.c[i].i;
            cop_write(e, &in->ops[0], &r, 0);
            break;
        case 0x29: // ishl
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            cop_eval(&in->ops[2], e, ctx, stage, &b);
            for (int i = 0; i < 4; i++) r.c[i].u = a.c[i].u << (b.c[i].u & 31);
            cop_write(e, &in->ops[0], &r, 0);
            break;
        case 0x45: // sample
            cop_eval(&in->ops[1], e, ctx, stage, &a);
            sh_sample2(ctx, stage, in->ops[2].reg, in->ops[3].reg, a.c[0].f, a.c[1].f, &r);
            cop_write(e, &in->ops[0], &r, in->sat);
            break;
        case 0x0d: { // discard
            cop_eval(&in->ops[0], e, ctx, stage, &a);
            int cond = in->nz ? a.c[0].u != 0 : a.c[0].u == 0;
            if (cond) { e->discard = 1; return; }
            break;
        }
        case 0x1f: { // if
            cop_eval(&in->ops[0], e, ctx, stage, &a);
            int cond = in->nz ? a.c[0].u != 0 : a.c[0].u == 0;
            if (!cond) nextpc = in->target;
            break;
        }
        case 0x12: // else
            nextpc = in->target;
            break;
        case 0x15: // endif
            break;
        case 0x30: // loop
            break;
        case 0x16: // endloop
            nextpc = in->target;
            break;
        case 0x03: { // breakc
            cop_eval(&in->ops[0], e, ctx, stage, &a);
            int cond = in->nz ? a.c[0].u != 0 : a.c[0].u == 0;
            if (cond) nextpc = in->target;
            break;
        }
        case 0x3e: // ret
            return;
        default:
            break;
        }
        pc = nextpc;
    }
}
