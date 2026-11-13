// wgl_ir.c — GLSL AST -> IR lowering, built-in expansion, storage layout and linking.
// Both stages of a program are lowered by ONE lowering context so default-block uniforms share
// offsets across stages (no later patching); varyings are matched by name into slot indices that
// both stages address directly in VARY space.
//
// Storage conventions (see wgl.h operand docs): TEMP = vec4 registers (scalar: all 4 lanes hold
// the value; a matrix is `cols` consecutive registers, column-major); UNI = float index into the
// program uniform storage (UBO std140 bytes are memcpy'd in by the draw path); VARY = varying
// slot (0..31), attributes live at WGL_VAR_BASE + location; CONST = float index into the const
// pool; SPEC = exec-provided values. Booleans are floats 0/1 in the float file (and 0/1 ints
// where int ops need them); control-flow conditions convert with F2B into the int file.
#include "wgl_parse.h"

#define SWXYZ 0xE4                      // identity swizzle (x y z w)
#define OP_B2I_F2I 255                  // internal: bool->int goes through B2F then F2I
#define VAR_BASE 64                     // VARY space: attributes at 64+loc
#define SWIZ(c0,c1,c2,c3) ((c0) | ((c1)<<2) | ((c2)<<4) | ((c3)<<6))

// GL enum values we hand back through introspection
#define GLE_FLOAT 0x1406
#define GLE_VEC2 0x8B50
#define GLE_VEC3 0x8B51
#define GLE_VEC4 0x8B52
#define GLE_INT 0x1404
#define GLE_IVEC2 0x8B53
#define GLE_IVEC3 0x8B54
#define GLE_IVEC4 0x8B55
#define GLE_UINT 0x1405
#define GLE_UVEC2 0x8DC6
#define GLE_UVEC3 0x8DC7
#define GLE_UVEC4 0x8DC8
#define GLE_BOOL 0x8B56
#define GLE_BVEC2 0x8B57
#define GLE_BVEC3 0x8B58
#define GLE_BVEC4 0x8B59
#define GLE_MAT2 0x8B5A
#define GLE_MAT3 0x8B5B
#define GLE_MAT4 0x8B5C
#define GLE_MAT2X3 0x8B65
#define GLE_MAT2X4 0x8B66
#define GLE_MAT3X2 0x8B67
#define GLE_MAT3X4 0x8B68
#define GLE_MAT4X2 0x8B69
#define GLE_MAT4X3 0x8B6A
#define GLE_SAMP2D 0x8B5E
#define GLE_SAMP3D 0x8B5F
#define GLE_SAMPCUBE 0x8B60
#define GLE_SAMP2DARR 0x8DC1
#define GLE_SAMP2DSH 0x8B62
#define GLE_SAMPCUBESH 0x8DC5
#define GLE_SAMP2DARRSH 0x8DC4
#define GLE_INT_SAMPLER2D 0x8DCA
#define GLE_UINT_SAMPLER2D 0x8DD2

static int ir_streq(const char* a, const char* b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }

static void snprintf_k(char* dst, int n, const char* s) {
    int i = 0;
    while (s[i] && i < n - 1) { dst[i] = s[i]; i++; }
    dst[i] = 0;
}

static int gl_enum_of(struct gtype* t) {
    if (t->base == TB_STRUCT) return 0;   // not a GL uniform type (flattened before this)
    if (t->cols) {
        if (t->dim == 2 && t->cols == 2) return GLE_MAT2;
        if (t->dim == 3 && t->cols == 3) return GLE_MAT3;
        if (t->dim == 4 && t->cols == 4) return GLE_MAT4;
        if (t->dim == 3 && t->cols == 2) return GLE_MAT2X3;
        if (t->dim == 4 && t->cols == 2) return GLE_MAT2X4;
        if (t->dim == 2 && t->cols == 3) return GLE_MAT3X2;
        if (t->dim == 4 && t->cols == 3) return GLE_MAT3X4;
        if (t->dim == 2 && t->cols == 4) return GLE_MAT4X2;
        if (t->dim == 3 && t->cols == 4) return GLE_MAT4X3;
        return GLE_MAT4;
    }
    switch (t->base) {
    case TB_FLOAT: return t->dim == 1 ? GLE_FLOAT : GLE_VEC2 + (t->dim - 2);
    case TB_INT: return t->dim == 1 ? GLE_INT : GLE_IVEC2 + (t->dim - 2);
    case TB_UINT: return t->dim == 1 ? GLE_UINT : GLE_UVEC2 + (t->dim - 2);
    case TB_BOOL: return t->dim == 1 ? GLE_BOOL : GLE_BVEC2 + (t->dim - 2);
    case TB_SAMP2D: return GLE_SAMP2D;
    case TB_SAMP3D: return GLE_SAMP3D;
    case TB_SAMPCUBE: return GLE_SAMPCUBE;
    case TB_SAMP2DARR: return GLE_SAMP2DARR;
    case TB_SAMP2DSH: return GLE_SAMP2DSH;
    case TB_SAMPCUBESH: return GLE_SAMPCUBESH;
    case TB_SAMP2DARRSH: return GLE_SAMP2DARRSH;
    }
    return GLE_FLOAT;
}

// ---------------------------------------------------------------- lowering context
struct gstor {
    struct gtype t;
    int space;           // WGS_*
    int reg;             // base (TEMP reg / UNI float idx / VARY slot)
    int idxreg;          // -1 or int temp holding the dynamic index
    int iscale;          // TEMP: registers per element; UNI/CONST: floats per element
    int swiz;            // FIELDSEL swizzle stash (full 8 bits, parse_swz low byte); 0 identity
};
struct lframe { char name[64]; struct gstor st; };
#define LMAXFR 512

struct lctx {
    struct gl_ast* a;
    int stage;                       // 0 = vertex, 1 = fragment
    struct gl_ir* ir;
    int nf, ni;
    // scopes
    struct lframe fr[LMAXFR];
    int nfr, frmark[32], frn;
    // shared (program-wide) uniform allocation
    struct gl_prog* prog;
    int* puf;                        // next free float uniform slot (program-wide)
    int* pui;                        // next free int uniform slot
    // varyings (shared): name -> slot
    struct vmap { char name[64]; int slot; int nslots; int flat; } vm[128];
    int nvm, vslots;
    int n_at;                        // attributes assigned so far (auto locations)
    // inlined-call / control-flow bookkeeping
    int retlab[24], retn;
    struct gstor retdst[24];
    int retjmps[24][64], nretjmps[24];   // return-jumps of the inlined fn at this level, patched at inline end
    int brk[24], cont[24], brkn;
    int ninline;
    // fs outputs
    int color_out[WGL_MAX_ATTS];
    int ncolor;
    int pos_reg, psize_reg, fdepth_reg;
};

static int em(struct lctx* c, int op, int wm, gl_opnd d, gl_opnd a, gl_opnd b, gl_opnd cc, int imm) {
    struct gl_ir* ir = c->ir;
    if (ir->nops >= WGL_MAX_OPS) { c->a->nerrs++; return -1; }
    if (ir->nops >= ir->cap) {
        int nc = ir->cap * 2 + 256;
        gl_irop* no = (gl_irop*)w_malloc((size_t)nc * sizeof(gl_irop));
        if (!no) { c->a->nerrs++; return -1; }
        if (ir->ops) { memcpy(no, ir->ops, (size_t)ir->nops * sizeof(gl_irop)); w_free(ir->ops); }
        ir->ops = no;
        ir->cap = nc;
    }
    gl_irop* o = &ir->ops[ir->nops];
    memset(o, 0, sizeof *o);
    o->op = (uint8_t)op;
    o->wm = (uint8_t)(wm ? wm : 0xF);
    o->d = d;
    o->a = a;
    o->b = b;
    o->c = cc;
    o->imm = imm;
    return ir->nops++;
}

static gl_opnd O(int space, int reg, int swiz) {
    gl_opnd o;
    memset(&o, 0, sizeof o);
    o.space = (uint8_t)space;
    o.reg = (uint16_t)reg;
    o.swiz = (uint8_t)swiz;
    o.idxreg = 255;
    o.iscale = 1;
    return o;
}
static gl_opnd OT(int r) { return O(WGS_TEMP, r, SWXYZ); }
static gl_opnd OU(int f) { return O(WGS_UNI, f, SWXYZ); }
static gl_opnd OVI(int i) { return O(WGS_UNI, i, SWXYZ); }        // int file (int opcodes)
static gl_opnd OV(int slot) { return O(WGS_VARY, slot, SWXYZ); }
static gl_opnd OC(int f) { return O(WGS_CONST, f, 0); }           // broadcast lane 0
static gl_opnd OS(int which) { return O(WGS_SPEC, which, SWXYZ); }
static gl_opnd oidx(gl_opnd o, int idxreg, int iscale) {
    o.idxreg = (uint8_t)idxreg;
    o.iscale = (uint8_t)iscale;
    return o;
}
static gl_opnd osel(gl_opnd o, int comps) {
    // first `comps` lanes swizzle
    static const int seltab[5] = { 0, 0x00, 0x40 | 0x00 | (0 << 4) | (1 << 6), 0, SWXYZ };
    (void)seltab;
    if (comps >= 4) { o.swiz = SWXYZ; return o; }
    int s = 0;
    for (int i = 0; i < comps; i++) s |= i << (2 * i);
    for (int i = comps; i < 4; i++) s |= (comps - 1) << (2 * i);   // clamp repeats (ignored by wm)
    o.swiz = (uint8_t)s;
    return o;
}

static int tnew(struct lctx* c) { return c->nf < WGL_MAX_REGS ? c->nf++ : 0; }
static int tinew(struct lctx* c) { return c->ni < WGL_MAX_REGS ? c->ni++ : 0; }

static int cnew(struct lctx* c, float v) {
    struct gl_ir* ir = c->ir;
    if (ir->nconsts >= ir->ccap) {
        int nc = ir->ccap * 2 + 64;
        float* np = (float*)w_malloc((size_t)nc * sizeof(float));
        if (!np) { c->a->nerrs++; return -1; }
        if (ir->consts) { memcpy(np, ir->consts, (size_t)ir->nconsts * sizeof(float)); w_free(ir->consts); }
        ir->consts = np;
        ir->ccap = nc;
    }
    ir->consts[ir->nconsts] = v;
    return ir->nconsts++;
}

// ---------------------------------------------------------------- scopes
static void scope_push(struct lctx* c) { c->frmark[c->frn++] = c->nfr; }
static void scope_pop(struct lctx* c) { c->nfr = c->frmark[--c->frn]; }
static void bind(struct lctx* c, const char* name, struct gstor st) {
    if (c->nfr >= LMAXFR) return;
    struct lframe* f = &c->fr[c->nfr++];
    memset(f, 0, sizeof *f);
    int l = 0;
    while (name[l] && l < 63) { f->name[l] = name[l]; l++; }
    f->st = st;
}
static struct gstor* lookup(struct lctx* c, const char* name) {
    for (int i = c->nfr - 1; i >= 0; i--)
        if (ir_streq(c->fr[i].name, name)) return &c->fr[i].st;
    return 0;
}

// ---------------------------------------------------------------- value refs
struct vref {
    gl_opnd o;
    struct gtype t;
    int lval;
    struct gstor st;     // when lval
};

static struct gtype tfloat() { struct gtype t; memset(&t, 0, sizeof t); t.base = TB_FLOAT; t.dim = 1; return t; }
static struct gtype tint() { struct gtype t; memset(&t, 0, sizeof t); t.base = TB_INT; t.dim = 1; return t; }
static struct gtype tuint() { struct gtype t; memset(&t, 0, sizeof t); t.base = TB_UINT; t.dim = 1; return t; }
static struct gtype tbool() { struct gtype t; memset(&t, 0, sizeof t); t.base = TB_BOOL; t.dim = 1; return t; }
static struct gtype tvoid() { struct gtype t; memset(&t, 0, sizeof t); t.base = TB_VOID; t.dim = 1; return t; }
static struct gtype tvec(int base, int n) { struct gtype t; memset(&t, 0, sizeof t); t.base = (uint8_t)base; t.dim = (uint8_t)n; return t; }
static struct gtype tmat(int cols, int rows) { struct gtype t; memset(&t, 0, sizeof t); t.base = TB_FLOAT; t.dim = (uint8_t)rows; t.cols = (uint8_t)cols; return t; }
static int t_isamp(struct gtype* t) { return t->base >= TB_SAMP2D && t->base <= TB_SAMP2DARRSH; }

// slots a value of type t occupies (TEMP registers == uniform float slots arithmetic)
static int t_slots(struct lctx* c, struct gtype* t) {
    (void)c;
    if (t->is_array) return t->arrn * 1;   // every element (even scalars) takes one unit
    if (t->cols) return t->cols;
    return 1;
}

// implicit scalar conversion; returns 0 on failure
static int conv(struct lctx* c, struct vref* v, struct gtype* to) {
    if (gt_same(&v->t, to)) return 1;
    if (v->t.dim != 1 || to->dim != 1 || v->t.cols || to->cols) return 0;
    int op = 0;
    if (v->t.base == TB_INT && to->base == TB_FLOAT) op = OP_I2F;
    else if (v->t.base == TB_UINT && to->base == TB_FLOAT) op = OP_U2F;
    else if (v->t.base == TB_INT && to->base == TB_UINT) op = OP_MOV;   // (allowed in GLSL ES 3.00? no; accept for leniency on literals)
    else if (v->t.base == TB_UINT && to->base == TB_INT) op = OP_MOV;
    else if (v->t.base == TB_BOOL && to->base == TB_FLOAT) op = OP_B2F;
    else if (v->t.base == TB_BOOL && to->base == TB_INT) op = OP_B2F;
    else if (v->t.base == TB_FLOAT && to->base == TB_INT) return 0;
    else return 0;
    int r = tnew(c);
    em(c, op, 0xF, OT(r), v->o, O(0, 0, 0), O(0, 0, 0), 0);
    if (v->t.base == TB_BOOL && to->base == TB_INT) {
        int r2 = tnew(c);
        em(c, OP_F2I, 0xF, OT(r2), OT(r), O(0, 0, 0), O(0, 0, 0), 0);
        r = r2;
    }
    v->o = OT(r);
    v->t = *to;
    v->lval = 0;
    return 1;
}

// arithmetic base unify: float wins over int over uint; bool never
static int arith_base(struct lctx* c, struct vref* a, struct vref* b, struct gtype* out) {
    int ba = a->t.base, bb = b->t.base;
    if (ba == TB_BOOL || bb == TB_BOOL) return 0;
    int res = ba == TB_FLOAT || bb == TB_FLOAT ? TB_FLOAT : ba == TB_INT && bb == TB_INT ? TB_INT : TB_UINT;
    struct gtype want = *out;   // shape (vec size)
    if (res != ba) { struct gtype to = want; to.base = (uint8_t)res; if (!conv(c, a, &to)) return 0; }
    if (res != bb) { struct gtype to = want; to.base = (uint8_t)res; if (!conv(c, b, &to)) return 0; }
    out->base = (uint8_t)res;
    return 1;
}

// ---------------------------------------------------------------- storage allocation
static int uni_record(struct lctx* c, const char* name, struct gtype* t, int foff, int ioff, int size, int stride) {
    struct gl_prog* p = c->prog;
    if (p->nun >= 128) return -1;
    struct gl_uni* u = &p->uni[p->nun];
    memset(u, 0, sizeof *u);
    int l = 0;
    while (name[l] && l < 63) { u->name[l] = name[l]; l++; }
    u->type = gl_enum_of(t);
    u->loc = p->nun;
    u->size = size;
    u->foff = foff;
    u->ioff = ioff;
    u->comps = t->cols ? 4 : (t->dim ? t->dim : 1);
    u->cols = t->cols;
    u->rows = t->dim;
    u->stride = stride;
    u->sampler = t_isamp(t);
    return p->nun++;
}

// declare a default-block uniform; returns the storage (space UNI/UNII) for the whole variable.
// Float storage is laid out in 4-float groups (scalar/vec = 4 floats, mat = cols*4, array
// elements at stride), int storage in 4-int groups the same way.
static int uni_declare(struct lctx* c, const char* name, struct gtype* t, struct gstor* out) {
    struct gl_prog* p = c->prog;
    if (t_isamp(t)) {
        int off = (*c->pui)++;
        out->t = *t; out->space = WGS_UNII; out->reg = off; out->idxreg = -1; out->iscale = 1;
        if (t->is_array) {
            char nm[64]; int l = 0;
            const char* q = name;
            while (*q && l < 60) nm[l++] = *q++;
            while (l < 63) nm[l++] = 0;
            { const char* q2 = name; int l2 = 0; while (*q2 && l2 < 60) nm[l2++] = *q2++; nm[l2++] = '['; nm[l2++] = '0'; nm[l2++] = ']'; nm[l2] = 0; }
            uni_record(c, nm, t, -1, off, 1, 1);
        } else uni_record(c, name, t, -1, off, 1, 1);
        return 1;
    }
    if (t->base == TB_INT || t->base == TB_UINT || t->base == TB_BOOL) {
        int base = *c->pui;
        int n = t->is_array ? t->arrn : 1;
        *c->pui += n * 4;
        out->t = *t; out->space = WGS_UNII; out->reg = base; out->idxreg = -1; out->iscale = 4;
        if (t->is_array) {
            char nm[64];
            { const char* q2 = name; int l2 = 0; while (*q2 && l2 < 60) nm[l2++] = *q2++; nm[l2++] = '['; nm[l2++] = '0'; nm[l2++] = ']'; nm[l2] = 0; }
            uni_record(c, nm, t, -1, base, n, 4);
        } else uni_record(c, name, t, -1, base, n, 4);
        return 1;
    }
    if (t->base == TB_STRUCT) {
        // flatten members: dotted names, each leaf its own groups; arrays record the
        // canonical GLES name "name[0].member" with the element stride so per-element
        // uniform uploads (StructuredUniform) land on the right slot
        struct gl_struct* s = glsl_struct(c->a, t->struct_id);
        int base = *c->puf;
        int cur = base;
        int mark = p->nun;
        int fl0 = 0;
        while (name[fl0] && fl0 < 60) fl0++;
        for (int m = 0; m < s->n; m++) {
            char full[64];
            int fl = 0;
            const char* q = name;
            while (*q && fl < 60) full[fl++] = *q++;
            full[fl++] = '.';
            const char* mn = s->f[m].name;
            while (*mn && fl < 63) full[fl++] = *mn++;
            full[fl] = 0;
            struct gstor ms;
            int save = *c->puf;
            *c->puf = cur;
            if (!uni_declare(c, full, &s->f[m].t, &ms)) return 0;
            cur = *c->puf;
            *c->puf = save;
        }
        out->t = *t; out->space = WGS_UNI; out->reg = base; out->idxreg = -1;
        out->iscale = (uint8_t)(t->is_array ? (cur - base + t->arrn - 1) / t->arrn : 0);
        if (t->is_array) {
            *c->puf = base + t->arrn * out->iscale;
            // rewrite the just-recorded leaves into canonical "name[0].member" form
            int estride = (int)out->iscale * 4;
            for (int u = mark; u < p->nun; u++) {
                char nm[64];
                const char* src = p->uni[u].name;
                int dl = 0;
                for (int k = 0; k < fl0 && src[k]; k++) nm[dl++] = src[k];
                { const char* q2 = src + fl0; nm[dl++] = '['; nm[dl++] = '0'; nm[dl++] = ']'; while (*q2 && dl < 63) nm[dl++] = *q2++; }
                nm[dl] = 0;
                int l2 = 0;
                while (nm[l2] && l2 < 63) { p->uni[u].name[l2] = nm[l2]; l2++; }
                p->uni[u].name[l2] = 0;
                p->uni[u].size = t->arrn;
                p->uni[u].stride = estride;
            }
        }
        return 1;
    }
    // float scalar/vec/mat (+ arrays): 4-float groups
    int base = *c->puf;
    int stride = t->cols ? t->cols * 4 : 4;
    int n = t->is_array ? t->arrn : 1;
    *c->puf += n * stride;
    out->t = *t; out->space = WGS_UNI; out->reg = base; out->idxreg = -1;
    out->iscale = (uint8_t)(stride > 255 ? 255 : stride);
    if (t->is_array) {
        char nm[64];
        const char* q2 = name;
        int l2 = 0;
        while (*q2 && l2 < 60) nm[l2++] = *q2++;
        nm[l2++] = '['; nm[l2++] = '0'; nm[l2++] = ']'; nm[l2] = 0;
        uni_record(c, nm, t, base, -1, n, stride);
    } else uni_record(c, name, t, base, -1, n, stride);
    return 1;
}

// std140 size/align of a type in BYTES
static void std140(struct lctx* c, struct gtype* t, int* size, int* align) {
    (void)c;
    if (t->is_array) {
        int es, ea;
        struct gtype e = *t;
        e.is_array = 0;
        std140(c, &e, &es, &ea);
        if (ea < 16) ea = 16;
        *size = (es + 15) / 16 * 16 + (t->arrn - 1) * ((es + 15) / 16 * 16);
        *align = ea < 16 ? 16 : ea;
        return;
    }
    if (t->base == TB_STRUCT) {
        struct gl_struct* s = glsl_struct(c->a, t->struct_id);
        int off = 0, maxa = 16;
        for (int m = 0; m < s->n; m++) {
            int ms, ma;
            std140(c, &s->f[m].t, &ms, &ma);
            if (ma > maxa) maxa = ma;
            off = (off + ma - 1) / ma * ma + ms;
        }
        *size = (off + 15) / 16 * 16;
        *align = maxa;
        return;
    }
    if (t->cols) {   // matCxR = array of C columns of vecR
        int cs = t->dim * 4;
        int ca = t->dim == 2 ? 8 : 16;
        if (ca < 16) ca = 16;
        *size = (cs + 15) / 16 * 16 + (t->cols - 1) * ((cs + 15) / 16 * 16);
        *align = ca;
        return;
    }
    switch (t->dim) {
    case 1: *size = 4; *align = 4; return;
    case 2: *size = 8; *align = 8; return;
    default: *size = 16; *align = 16; return;
    }
}

// declare a UBO block: lay out members at std140 byte offsets; members map into the per-context
// UBO staging area (float view WGS_UBOF / int view WGS_UBOI, filled from the bound buffers at
// draw time). p->ubo_base[bi] is the staging float/int index of block bi's start.
static int ubo_declare(struct lctx* c, struct gl_ast* a, struct gl_ubodecl* ub, const char* iname) {
    struct gl_prog* p = c->prog;
    struct gl_struct* s = glsl_struct(a, ub->sid);
    int bi = -1;
    for (int i = 0; i < p->nubo; i++)
        if (ir_streq(p->ubo[i].name, ub->name)) { bi = i; break; }
    if (bi < 0) {
        if (p->nubo >= WGL_MAX_UBO) return 0;
        bi = p->nubo++;
        memset(&p->ubo[bi], 0, sizeof p->ubo[bi]);
        int l = 0;
        while (ub->name[l] && l < 63) { p->ubo[bi].name[l] = ub->name[l]; l++; }
        p->ubo[bi].binding = ub->binding;
        p->ubo[bi].used = 1;
    }
    if (!p->ubo_sized[bi]) {
        int total = 0;
        for (int m = 0; m < s->n; m++) {
            int ms, ma;
            std140(c, &s->f[m].t, &ms, &ma);
            total = (total + ma - 1) / ma * ma + ms;
        }
        p->ubo[bi].size = (total + 15) / 16 * 16;
        p->ubo_base[bi] = *c->puf;
        *c->puf += (p->ubo[bi].size + 3) / 4;
        p->ubo_sized[bi] = 1;
    }
    // member storage: staging space, reg = block base + byteoff/4
    int off = 0;
    for (int m = 0; m < s->n; m++) {
        int ms, ma;
        std140(c, &s->f[m].t, &ms, &ma);
        off = (off + ma - 1) / ma * ma;
        struct gstor st;
        memset(&st, 0, sizeof st);
        st.t = s->f[m].t;
        int isint = s->f[m].t.base == TB_INT || s->f[m].t.base == TB_UINT || s->f[m].t.base == TB_BOOL;
        st.space = isint ? WGS_UBOI : WGS_UBOF;
        st.reg = p->ubo_base[bi] + off / 4;
        st.idxreg = -1;
        st.iscale = 1;
        if (s->f[m].t.is_array) {
            int es, ea;
            struct gtype e = s->f[m].t;
            e.is_array = 0;
            std140(c, &e, &es, &ea);
            if (ea < 16) ea = 16;
            st.iscale = ea / 4;
        }
        if (s->f[m].t.cols) st.iscale = (s->f[m].t.dim * 4 + 15) / 16 * 16 / 4;
        char full[64];
        int fl = 0;
        if (iname) { const char* q = iname; while (*q && fl < 60) full[fl++] = *q++; full[fl++] = '.'; }
        const char* mn = s->f[m].name;
        while (*mn && fl < 63) full[fl++] = *mn++;
        full[fl] = 0;
        bind(c, full, st);
        off += ms;
    }
    return 1;
}

// ---------------------------------------------------------------- interface storage
// attribute (VS input): VARY space at VAR_BASE + location
static int attrib_declare(struct lctx* c, const char* name, struct gtype* t, int loc) {
    struct gl_prog* p = c->prog;
    if (loc < 0) loc = c->n_at++;
    if (loc >= WGL_MAX_ATTRIBS) return 0;
    for (int i = 0; i < p->nat; i++)
        if (p->at[i].loc == loc && !ir_streq(p->at[i].name, name)) return 0;   // conflict: caller errors
    if (p->nat >= WGL_MAX_ATTRIBS) return 0;
    struct gl_ainfo* ai = &p->at[p->nat++];
    memset(ai, 0, sizeof *ai);
    int l = 0;
    while (name[l] && l < 63) { ai->name[l] = name[l]; l++; }
    ai->type = gl_enum_of(t);
    ai->loc = loc;
    ai->size = 1;
    struct gstor st;
    memset(&st, 0, sizeof st);
    st.t = *t;
    st.space = WGS_VARY;
    st.reg = VAR_BASE + loc;
    st.idxreg = -1;
    st.iscale = 1;
    bind(c, name, st);
    return loc;
}

// varying slot allocation shared across stages
static int vary_slot(struct lctx* c, const char* name, struct gtype* t, int* nslots, int* flat) {
    for (int i = 0; i < c->nvm; i++)
        if (ir_streq(c->vm[i].name, name)) {
            *nslots = c->vm[i].nslots;
            *flat = c->vm[i].flat;
            return c->vm[i].slot;
        }
    if (c->nvm >= 128) return -1;
    int ns = 1;
    if (t->is_array) ns = t->arrn;
    else if (t->base == TB_STRUCT) {
        // flatten struct members (each leaf 1 slot); total = scalar component count rounded up
        struct gl_struct* s = glsl_struct(c->a, t->struct_id);
        int comp = 0;
        for (int m = 0; m < s->n; m++) comp += gt_ncomp(&s->f[m].t) * (s->f[m].t.is_array ? s->f[m].t.arrn : 1);
        ns = comp;
    }
    int slot = c->vslots;
    if (slot + ns > WGL_MAX_VARY) return -1;
    c->vslots += ns;
    c->vm[c->nvm].slot = slot;
    c->vm[c->nvm].nslots = ns;
    c->vm[c->nvm].flat = *flat = t->flat;
    int l = 0;
    while (name[l] && l < 63) { c->vm[c->nvm].name[l] = name[l]; l++; }
    c->nvm++;
    *nslots = ns;
    return slot;
}

// ---------------------------------------------------------------- swizzle parsing
// returns lane select nibbles or -1
static int parse_swz(const char* f, int dim) {
    int s = 0, n = 0;
    for (; f[n] && n < 4; n++) {
        char ch = f[n];
        int idx = (ch == 'x' || ch == 'r' || ch == 's') ? 0 : (ch == 'y' || ch == 'g' || ch == 't') ? 1 : (ch == 'z' || ch == 'b' || ch == 'p') ? 2 : 3;
        if (idx >= dim) return -1;
        s |= idx << (2 * n);
    }
    if (!n || n > 4) return -1;
    if (n < 4) for (int i = n; i < 4; i++) s |= (n - 1) << (2 * i);
    return s | (n << 8);   // count in high bits
}

// ==== [PART2: expressions, builtins, statements, link] ====

// operand for reading a storage slot; elem = element offset (array index / matrix column).
// TEMP space counts in registers; uniform/staging spaces count in 4-float groups.
static gl_opnd gopnd(struct gstor* st, int elem, int idxreg) {
    int sw = SWXYZ;
    if ((st->space == WGS_UNI || st->space == WGS_UNII || st->space == WGS_UBOF || st->space == WGS_UBOI) &&
        !st->t.cols && st->t.dim == 1 && !st->t.is_array) sw = 0;   // scalar uniform: broadcast
    int grp = st->space == WGS_TEMP ? 1 : 4;
    gl_opnd o = O(st->space, st->reg + elem * grp, sw);
    if (idxreg >= 0) o = oidx(o, idxreg, st->iscale);
    return o;
}
static gl_opnd vop(struct vref* v) { return v->o; }

static void emit_store(struct lctx* c, struct gstor* st, int elem, int idxreg, gl_opnd src, int comps) {
    gl_opnd d = gopnd(st, elem, idxreg);
    if (comps < 4) {
        // write only the first comps lanes
        int wm = 0;
        for (int i = 0; i < comps; i++) wm |= 1 << i;
        em(c, OP_MOV, wm, d, src, O(0, 0, 0), O(0, 0, 0), 0);
    } else {
        em(c, OP_MOV, 0xF, d, src, O(0, 0, 0), O(0, 0, 0), 0);
    }
}

// convert a value to a destination base for constructors
static int conv_base(struct lctx* c, struct vref* v, int base) {
    if (v->t.base == base) return 1;
    if (v->t.dim != 1 || v->t.cols) return 0;
    int op = 0;
    if (v->t.base == TB_FLOAT && base == TB_INT) op = OP_F2I;
    else if (v->t.base == TB_FLOAT && base == TB_UINT) op = OP_F2U;
    else if (v->t.base == TB_INT && base == TB_FLOAT) op = OP_I2F;
    else if (v->t.base == TB_UINT && base == TB_FLOAT) op = OP_U2F;
    else if (v->t.base == TB_INT && base == TB_UINT) op = OP_MOV;
    else if (v->t.base == TB_UINT && base == TB_INT) op = OP_MOV;
    else if (v->t.base == TB_BOOL && base == TB_FLOAT) op = OP_B2F;
    else if (v->t.base == TB_BOOL && base == TB_INT) op = OP_F2I, op = OP_B2I_F2I;
    else if (v->t.base == TB_FLOAT && base == TB_BOOL) op = OP_F2B;
    else if (v->t.base == TB_INT && base == TB_BOOL) op = OP_F2B;
    else return 0;
    int r = tnew(c);
    em(c, op == OP_B2I_F2I ? OP_B2F : op, 0xF, OT(r), v->o, O(0, 0, 0), O(0, 0, 0), 0);
    if (op == OP_B2I_F2I) { int r2 = tnew(c); em(c, OP_F2I, 0xF, OT(r2), OT(r), O(0, 0, 0), O(0, 0, 0), 0); r = r2; }
    v->o = OT(r);
    v->t.base = (uint8_t)base;
    v->lval = 0;
    return 1;
}

// ---------------------------------------------------------------- builtins
enum {
    B_SIN, B_COS, B_TAN, B_ASIN, B_ACOS, B_ATAN, B_POW, B_EXP, B_LOG, B_EXP2, B_LOG2, B_SQRT,
    B_INVSQRT, B_ABS, B_SIGN, B_FLOOR, B_CEIL, B_FRACT, B_MOD, B_MIN, B_MAX, B_CLAMP, B_MIX,
    B_STEP, B_SMOOTH, B_LENGTH, B_DISTANCE, B_DOT, B_CROSS, B_NORMALIZE, B_FACE, B_REFLECT,
    B_REFRACT, B_MCOMP, B_OP, B_TRANSPOSE, B_DET, B_INV, B_LESS, B_LESSEQ, B_GREAT, B_GREATEQ,
    B_EQV, B_NEQV, B_ANY, B_ALL, B_NOTV, B_TEX, B_TEXLOD, B_TEXGRAD, B_TEXOFF, B_FETCH,
    B_FETCHLOD, B_TEXSIZE, B_DFDX, B_DFDY, B_FWID, B_RAD, B_DEG, B_ROUND, B_TRUNC, B_ISNAN,
    B_ISINF, B_PROJ, B_QUERYLOD, B_NID
};
struct bdef { const char* name; int id; };
static const struct bdef bdefs[] = {
    { "radians", B_RAD }, { "degrees", B_DEG }, { "sin", B_SIN }, { "cos", B_COS }, { "tan", B_TAN },
    { "asin", B_ASIN }, { "acos", B_ACOS }, { "atan", B_ATAN }, { "pow", B_POW }, { "exp", B_EXP },
    { "log", B_LOG }, { "exp2", B_EXP2 }, { "log2", B_LOG2 }, { "sqrt", B_SQRT },
    { "inversesqrt", B_INVSQRT }, { "abs", B_ABS }, { "sign", B_SIGN }, { "floor", B_FLOOR },
    { "ceil", B_CEIL }, { "fract", B_FRACT }, { "mod", B_MOD }, { "min", B_MIN }, { "max", B_MAX },
    { "clamp", B_CLAMP }, { "mix", B_MIX }, { "step", B_STEP }, { "smoothstep", B_SMOOTH },
    { "length", B_LENGTH }, { "distance", B_DISTANCE }, { "dot", B_DOT }, { "cross", B_CROSS },
    { "normalize", B_NORMALIZE }, { "faceforward", B_FACE }, { "reflect", B_REFLECT },
    { "refract", B_REFRACT }, { "matrixCompMult", B_MCOMP }, { "outerProduct", B_OP },
    { "transpose", B_TRANSPOSE }, { "determinant", B_DET }, { "inverse", B_INV },
    { "lessThan", B_LESS }, { "lessThanEqual", B_LESSEQ }, { "greaterThan", B_GREAT },
    { "greaterThanEqual", B_GREATEQ }, { "equal", B_EQV }, { "notEqual", B_NEQV },
    { "any", B_ANY }, { "all", B_ALL }, { "not", B_NOTV },
    { "texture2D", B_TEX }, { "texture2DProj", B_PROJ }, { "textureCube", B_TEX },
    { "texture", B_TEX }, { "textureProj", B_PROJ }, { "textureLod", B_TEXLOD },
    { "texture2DLod", B_TEXLOD }, { "texture2DProjLod", B_PROJ }, { "textureCubeLod", B_TEXLOD },
    { "textureGrad", B_TEXGRAD }, { "textureOffset", B_TEXOFF }, { "texelFetch", B_FETCH },
    { "texelFetchOffset", B_FETCH }, { "textureSize", B_TEXSIZE }, { "dFdx", B_DFDX },
    { "dFdy", B_DFDY }, { "fwidth", B_FWID }, { "round", B_ROUND }, { "roundEven", B_ROUND },
    { "trunc", B_TRUNC }, { "isnan", B_ISNAN }, { "isinf", B_ISINF }, { "queryLod", B_QUERYLOD },
    { 0, 0 }
};
static int builtin_find(const char* name) {
    for (int i = 0; bdefs[i].name; i++) if (ir_streq(bdefs[i].name, name)) return bdefs[i].id;
    return -1;
}

// forward
static struct vref lower_expr(struct lctx* c, struct gnode* n);
static int lower_stmt(struct lctx* c, struct gnode* n);
static struct gtype t_scalar_of(int base);
static int i_want_diag(int j, int dim);

// deref an lvalue vref into a readable vref (they are the same for us)
static struct vref as_rval(struct vref v) { v.lval = 0; return v; }

// broadcast a scalar to all lanes (identity works because scalars live all-lane-equal)
static gl_opnd scalar_op(struct vref* v) { return v->o; }

// emit a component-wise binop; result shape = max dim; returns dst reg
static struct vref emit_bin(struct lctx* c, int fop, int iop, struct vref* a, struct vref* b, int cmp) {
    // shape
    int dim = a->t.dim > b->t.dim ? a->t.dim : b->t.dim;
    struct gtype rt = tvec(cmp ? TB_BOOL : a->t.base, dim ? dim : 1);
    int r = tnew(c);
    gl_opnd d = OT(r);
    gl_opnd ba = a->o, bb = b->o;
    if (a->t.base == TB_FLOAT || a->t.base == TB_UINT || b->t.base == TB_FLOAT || b->t.base == TB_UINT) {
        if (a->t.base == TB_INT || a->t.base == TB_UINT) { struct gtype f = tfloat(); conv(c, a, &f); }
        if (b->t.base == TB_INT || b->t.base == TB_UINT) { struct gtype f = tfloat(); conv(c, b, &f); }
    }
    int op = a->t.base == TB_FLOAT ? fop : iop;
    em(c, op, 0xF, d, ba, bb, O(0, 0, 0), 0);
    struct vref out;
    memset(&out, 0, sizeof out);
    out.o = d;
    out.t = rt;
    return out;
}

// unary component-wise
static struct vref emit_un(struct lctx* c, int fop, int iop, struct vref* a) {
    int r = tnew(c);
    int op = a->t.base == TB_FLOAT ? fop : iop;
    em(c, op, 0xF, OT(r), a->o, O(0, 0, 0), O(0, 0, 0), 0);
    struct vref out;
    memset(&out, 0, sizeof out);
    out.o = OT(r);
    out.t = a->t;
    return out;
}

// matrix (col-major) column read: operand with base+col
static gl_opnd mat_col(struct vref* m, int col) {
    int grp = m->o.space == WGS_TEMP ? 1 : 4;   // TEMP mats: consecutive regs; UNI mats: 4-float groups
    return O(m->o.space, m->o.reg + col * grp, SWXYZ);
}

// matmul: A (ma x na) * B (nb x pb), na == nb
static struct vref emit_matmul(struct lctx* c, struct vref* A, struct vref* B) {
    int m = A->t.dim, n = A->t.cols, p = B->t.cols;
    int base = tnew(c);
    for (int j = 0; j < p; j++) {
        int acc = tnew(c);
        // acc = A.col0 * B[j][0]
        em(c, OP_FMUL, 0xF, OT(acc), mat_col(A, 0), osel(mat_col(B, j), n) /* scalar via lane k below */, O(0, 0, 0), 0);
        // fix: need broadcast of lane k — do explicit swiz per k
        for (int k = 1; k < n; k++) {
            int t = tnew(c);
            gl_opnd bk = mat_col(B, j);
            bk.swiz = (uint8_t)SWIZ(k, k, k, k);
            em(c, OP_FMUL, 0xF, OT(t), mat_col(A, k), bk, O(0, 0, 0), 0);
            em(c, OP_FADD, 0xF, OT(acc), OT(acc), OT(t), O(0, 0, 0), 0);
        }
        if (j == 0) em(c, OP_MOV, 0xF, OT(base), OT(acc), O(0, 0, 0), O(0, 0, 0), 0);
        else em(c, OP_MOV, 0xF, OT(base + j), OT(acc), O(0, 0, 0), O(0, 0, 0), 0);
    }
    struct vref out;
    memset(&out, 0, sizeof out);
    out.o = OT(base);
    out.t = tmat(p, m);
    return out;
}

// mat * vec (MxN * N) -> vecM ; vec * mat -> vecP
static struct vref emit_matvec(struct lctx* c, struct vref* M, struct vref* v, int vmul) {
    int rows = M->t.dim, cols = M->t.cols;
    int base = tnew(c);
    if (!vmul) {
        // result[r] = sum_k M.col_k[r] * v[k]
        for (int k = 0; k < cols; k++) {
            gl_opnd vk = v->o;
            vk.swiz = (uint8_t)SWIZ(k % 4, k % 4, k % 4, k % 4);
            if (k == 0) em(c, OP_FMUL, 0xF, OT(base), mat_col(M, 0), vk, O(0, 0, 0), 0);
            else {
                int t = tnew(c);
                em(c, OP_FMUL, 0xF, OT(t), mat_col(M, k), vk, O(0, 0, 0), 0);
                em(c, OP_FADD, 0xF, OT(base), OT(base), OT(t), O(0, 0, 0), 0);
            }
        }
    } else {
        // result[p] = dot(v, M.col_p)
        for (int p2 = 0; p2 < cols; p2++) {
            em(c, OP_FDP, 0xF, OT(base + p2), v->o, mat_col(M, p2), O(0, 0, 0), rows);
        }
    }
    struct vref out;
    memset(&out, 0, sizeof out);
    out.o = OT(base);
    out.t = tvec(TB_FLOAT, vmul ? cols : rows);
    return out;
}

// texture op from sampler type: returns op or 0; coord dim via out param
static int tex_op_for(struct gtype* samp, int variant, int* cdim) {
    int target = gt_sampler_target(samp);
    int sh = samp->base == TB_SAMP2DSH || samp->base == TB_SAMPCUBESH || samp->base == TB_SAMP2DARRSH;
    *cdim = target == 0 ? 2 : target == 1 ? 3 : target == 2 ? 3 : 3;   // cube: 3 used
    if (target == 0) {
        if (sh) return variant == 0 ? OP_TEX2DSH : variant == 1 ? OP_TEX2DLOD : variant == 2 ? OP_TEX2DGRAD : OP_TEX2D;
        return variant == 0 ? OP_TEX2D : variant == 1 ? OP_TEX2DLOD : variant == 2 ? OP_TEX2DGRAD : variant == 3 ? OP_TEX2DBIAS : OP_TEX2D;
    }
    if (target == 1) {
        return variant == 0 ? OP_TEX3D : variant == 1 ? OP_TEX3DLOD : variant == 2 ? OP_TEX3DGRAD : variant == 3 ? OP_TEX3DBIAS : OP_TEX3D;
    }
    if (target == 2) {
        if (sh) return variant == 0 ? OP_TEXARRSH : OP_TEXARR;
        return variant == 0 ? OP_TEXARR : variant == 1 ? OP_TEXARRLOD : variant == 2 ? OP_TEXARRGRAD : variant == 3 ? OP_TEXARRBIAS : OP_TEXARR;
    }
    if (sh) return variant == 0 ? OP_TEXCUBESH : variant == 1 ? OP_TEXCUBELOD : OP_TEXCUBE;
    return variant == 0 ? OP_TEXCUBE : variant == 1 ? OP_TEXCUBELOD : variant == 2 ? OP_TEXCUBEGRAD : variant == 3 ? OP_TEXCUBEBIAS : OP_TEXCUBE;
}

// texture op emission: a = coord, b = lod/bias/ddx/fetch-index, c = ddy (grad), imm carries the
// sampler int-uniform offset in the low 16 bits and the packed texel offset in bits 16..27
static struct vref emit_tex(struct lctx* c, int op, struct vref* coord, struct vref* extra, struct vref* grad2, int imm) {
    int r = tnew(c);
    em(c, op, 0xF, OT(r), coord->o, extra ? extra->o : O(0, 0, 0), grad2 ? grad2->o : O(0, 0, 0), imm);
    struct vref out;
    memset(&out, 0, sizeof out);
    out.o = OT(r);
    out.t = tvec(TB_FLOAT, 4);
    return out;
}

// built-in call lowering; args already evaluated. Returns 0 if not a builtin match.
static int lower_builtin(struct lctx* c, int id, struct gnode* call, struct vref* args, int nargs, struct vref* out) {
    memset(out, 0, sizeof *out);
    switch (id) {
    case B_RAD: case B_DEG: {
        if (nargs != 1) return 0;
        float k = id == B_RAD ? 0.017453292519943295f : 57.29577951308232f;
        int r = tnew(c);
        em(c, OP_FMUL, 0xF, OT(r), args[0].o, OC(cnew(c, k)), O(0, 0, 0), 0);
        out->o = OT(r); out->t = args[0].t;
        return 1;
    }
    case B_SIN: case B_COS: case B_TAN: case B_ASIN: case B_ACOS: case B_EXP: case B_LOG:
    case B_EXP2: case B_LOG2: case B_SQRT: case B_INVSQRT: case B_FLOOR: case B_CEIL:
    case B_FRACT: case B_ROUND: case B_TRUNC: case B_NORMALIZE: case B_DFDX: case B_DFDY: case B_FWID: {
        if (nargs != 1) return 0;
        static const int tab[] = { [B_SIN] = OP_FSIN, [B_COS] = OP_FCOS, [B_TAN] = OP_FTAN,
            [B_ASIN] = OP_FASIN, [B_ACOS] = OP_FACOS, [B_EXP] = OP_FEXP, [B_LOG] = OP_FLOG,
            [B_EXP2] = OP_FEXP2, [B_LOG2] = OP_FLOG2, [B_SQRT] = OP_FSQRT, [B_INVSQRT] = OP_FRSQ,
            [B_FLOOR] = OP_FFLOOR, [B_CEIL] = OP_FCEIL, [B_FRACT] = OP_FFRACT, [B_ROUND] = OP_FRND,
            [B_TRUNC] = OP_FTRUNC, [B_NORMALIZE] = OP_FNORMI, [B_DFDX] = OP_DDX, [B_DFDY] = OP_DDY,
            [B_FWID] = OP_FWID };
        int op = tab[id];
        if (!op) return 0;
        if ((id == B_DFDX || id == B_DFDY || id == B_FWID) && c->stage != 1) return 0;
        int r = tnew(c);
        em(c, op, 0xF, OT(r), args[0].o, O(0, 0, 0), O(0, 0, 0), id == B_NORMALIZE ? args[0].t.dim : 0);
        out->o = OT(r); out->t = args[0].t;
        return 1;
    }
    case B_ATAN: {
        if (nargs == 1) {
            int r = tnew(c);
            em(c, OP_FATAN, 0xF, OT(r), args[0].o, O(0, 0, 0), O(0, 0, 0), 0);
            out->o = OT(r); out->t = args[0].t;
            return 1;
        }
        if (nargs == 2) {
            int r = tnew(c);
            em(c, OP_FATAN2, 0xF, OT(r), args[0].o, args[1].o, O(0, 0, 0), 0);
            out->o = OT(r); out->t = args[0].t;
            return 1;
        }
        return 0;
    }
    case B_POW: case B_MOD: case B_STEP: {
        if (nargs != 2) return 0;
        static const int tab[] = { [B_POW] = OP_FPOW, [B_MOD] = OP_FMOD, [B_STEP] = OP_FSTEP };
        int r = tnew(c);
        em(c, tab[id], 0xF, OT(r), args[0].o, args[1].o, O(0, 0, 0), 0);
        out->o = OT(r); out->t = args[0].t;
        return 1;
    }
    case B_ABS: case B_SIGN: {
        if (nargs != 1) return 0;
        int isf = args[0].t.base == TB_FLOAT;
        int r = tnew(c);
        em(c, isf ? OP_FABS : OP_IABS, 0xF, OT(r), args[0].o, O(0, 0, 0), O(0, 0, 0), 0);
        out->o = OT(r); out->t = args[0].t;
        return 1;
    }
    case B_MIN: case B_MAX: {
        if (nargs != 2) return 0;
        struct vref a = args[0], b = args[1];
        if (a.t.dim > 1 && b.t.dim == 1) { /* scalar broadcast: identity works */ }
        if (a.t.dim == 1 && b.t.dim > 1) { struct vref t = a; a = b; b = t; }
        int isf = a.t.base == TB_FLOAT;
        int r = tnew(c);
        em(c, isf ? (id == B_MIN ? OP_FMIN : OP_FMAX) : (id == B_MIN ? OP_IMIN : OP_IMAX), 0xF, OT(r), a.o, b.o, O(0, 0, 0), 0);
        out->o = OT(r); out->t = a.t;
        return 1;
    }
    case B_CLAMP: {
        if (nargs != 3) return 0;
        int isf = args[0].t.base == TB_FLOAT;
        int r = tnew(c);
        em(c, isf ? OP_FCLAMP : OP_ICLAMP, 0xF, OT(r), args[0].o, args[1].o, args[2].o, 0);
        out->o = OT(r); out->t = args[0].t;
        return 1;
    }
    case B_MIX: {
        if (nargs < 2 || nargs > 3) return 0;
        int r = tnew(c);
        if (nargs == 2) { em(c, OP_FMIX, 0xF, OT(r), args[0].o, args[1].o, O(0, 0, 0), 0); out->t = args[0].t; }
        else {
            if (args[2].t.base == TB_BOOL) em(c, OP_FMIXI, 0xF, OT(r), args[0].o, args[1].o, args[2].o, 0);
            else em(c, OP_FMIX, 0xF, OT(r), args[0].o, args[1].o, args[2].o, 0);
            out->t = args[0].t;
        }
        out->o = OT(r);
        return 1;
    }
    case B_SMOOTH: {
        if (nargs != 3) return 0;
        int r = tnew(c);
        em(c, OP_FSMOOTH, 0xF, OT(r), args[0].o, args[1].o, args[2].o, 0);
        out->o = OT(r); out->t = args[0].t;
        return 1;
    }
    case B_LENGTH: {
        if (nargs != 1) return 0;
        int r = tnew(c);
        em(c, OP_FDP, 0xF, OT(r), args[0].o, args[0].o, O(0, 0, 0), args[0].t.dim);
        int r2 = tnew(c);
        em(c, OP_FSQRT, 0xF, OT(r2), OT(r), O(0, 0, 0), O(0, 0, 0), 0);
        out->o = OT(r2); out->t = tfloat();
        return 1;
    }
    case B_DISTANCE: {
        if (nargs != 2) return 0;
        int t = tnew(c);
        em(c, OP_FSUB, 0xF, OT(t), args[0].o, args[1].o, O(0, 0, 0), 0);
        int r = tnew(c);
        em(c, OP_FDP, 0xF, OT(r), OT(t), OT(t), O(0, 0, 0), args[0].t.dim);
        int r2 = tnew(c);
        em(c, OP_FSQRT, 0xF, OT(r2), OT(r), O(0, 0, 0), O(0, 0, 0), 0);
        out->o = OT(r2); out->t = tfloat();
        return 1;
    }
    case B_DOT: {
        if (nargs != 2 || args[0].t.dim != args[1].t.dim) return 0;
        if (args[0].t.dim == 1) { *out = emit_bin(c, OP_FMUL, OP_IMUL, &args[0], &args[1], 0); return 1; }
        int r = tnew(c);
        em(c, OP_FDP, 0xF, OT(r), args[0].o, args[1].o, O(0, 0, 0), args[0].t.dim);
        out->o = OT(r); out->t = tfloat();
        return 1;
    }
    case B_CROSS: {
        if (nargs != 2 || args[0].t.dim != 3) return 0;
        int r = tnew(c);
        em(c, OP_FCROSS, 0xF, OT(r), args[0].o, args[1].o, O(0, 0, 0), 0);
        out->o = OT(r); out->t = tvec(TB_FLOAT, 3);
        return 1;
    }
    case B_FACE: {
        if (nargs != 3) return 0;
        int r = tnew(c);
        em(c, OP_FFACE, 0xF, OT(r), args[0].o, args[1].o, args[2].o, args[0].t.dim);
        out->o = OT(r); out->t = args[0].t;
        return 1;
    }
    case B_REFLECT: {
        if (nargs != 2) return 0;
        int r = tnew(c);
        em(c, OP_FREFLECT, 0xF, OT(r), args[0].o, args[1].o, O(0, 0, 0), args[0].t.dim);
        out->o = OT(r); out->t = args[0].t;
        return 1;
    }
    case B_REFRACT: {
        if (nargs != 3) return 0;
        int r = tnew(c);
        em(c, OP_FREFRACT, 0xF, OT(r), args[0].o, args[1].o, args[2].o, args[0].t.dim);
        out->o = OT(r); out->t = args[0].t;
        return 1;
    }
    case B_MCOMP: {
        if (nargs != 2 || !args[0].t.cols || args[0].t.cols != args[1].t.cols || args[0].t.dim != args[1].t.dim) return 0;
        int base = tnew(c);
        for (int j = 0; j < args[0].t.cols; j++)
            em(c, OP_FMUL, 0xF, OT(base + j), mat_col(&args[0], j), mat_col(&args[1], j), O(0, 0, 0), 0);
        out->o = OT(base); out->t = args[0].t;
        return 1;
    }
    case B_OP: {
        // outerProduct(column c (n), row r (m)) -> mat with m cols, n rows
        if (nargs != 2 || args[0].t.cols || args[1].t.cols) return 0;
        int n = args[0].t.dim, m = args[1].t.dim;
        int base = tnew(c);
        for (int j = 0; j < m; j++) {
            gl_opnd rj = args[1].o;
            rj.swiz = (uint8_t)SWIZ(j % 4, j % 4, j % 4, j % 4);
            em(c, OP_FMUL, 0xF, OT(base + j), args[0].o, rj, O(0, 0, 0), 0);
        }
        out->o = OT(base); out->t = tmat(m, n);
        return 1;
    }
    case B_TRANSPOSE: {
        if (nargs != 1 || !args[0].t.cols) return 0;
        int R = args[0].t.dim, C2 = args[0].t.cols;
        int base = tnew(c);
        for (int j = 0; j < C2; j++)
            for (int i = 0; i < R; i++) {
                gl_opnd s = mat_col(&args[0], i);
                s.swiz = (uint8_t)SWIZ(j % 4, j % 4, j % 4, j % 4);
                int wm = 1 << i;
                em(c, OP_MOV, wm, OT(base + j), s, O(0, 0, 0), O(0, 0, 0), 0);
            }
        out->o = OT(base); out->t = tmat(R, C2);
        return 1;
    }
    case B_DET: {
        if (nargs != 1 || !args[0].t.cols) return 0;
        int r = tnew(c);
        em(c, OP_DETM, 0xF, OT(r), args[0].o, O(0, 0, 0), O(0, 0, 0), args[0].t.cols);
        out->o = OT(r); out->t = tfloat();
        return 1;
    }
    case B_INV: {
        if (nargs != 1 || !args[0].t.cols) return 0;
        int base = tnew(c);
        em(c, OP_INVM, 0xF, OT(base), args[0].o, O(0, 0, 0), O(0, 0, 0), args[0].t.cols);
        out->o = OT(base); out->t = args[0].t;
        return 1;
    }
    case B_LESS: case B_LESSEQ: case B_GREAT: case B_GREATEQ: case B_EQV: case B_NEQV: {
        if (nargs != 2 || args[0].t.dim != args[1].t.dim || args[0].t.dim == 1) return 0;
        int isf = args[0].t.base == TB_FLOAT || args[0].t.base == TB_INT || args[0].t.base == TB_UINT;
        int op;
        if (isf) {
            switch (id) {
            case B_LESS: op = OP_FLT; break;
            case B_LESSEQ: op = OP_FLE; break;
            case B_GREAT: op = OP_FGT; break;
            case B_GREATEQ: op = OP_FGE; break;
            case B_EQV: op = OP_FEQ; break;
            default: op = OP_FNE; break;
            }
        } else {
            switch (id) {
            case B_LESS: op = OP_ILT; break;
            case B_LESSEQ: op = OP_ILE; break;
            case B_GREAT: op = OP_IGT; break;
            case B_GREATEQ: op = OP_IGE; break;
            case B_EQV: op = OP_IEQ; break;
            default: op = OP_INE; break;
            }
        }
        if (!isf && (args[0].t.base == TB_UINT)) {
            op = id == B_LESS ? OP_ULT : id == B_LESSEQ ? OP_ULE : id == B_GREAT ? OP_UGT : id == B_GREATEQ ? OP_UGE : id == B_EQV ? OP_UEQ : OP_UNE;
        }
        int r = tnew(c);
        em(c, op, 0xF, OT(r), args[0].o, args[1].o, O(0, 0, 0), 0);
        out->o = OT(r); out->t = tvec(TB_BOOL, args[0].t.dim);
        return 1;
    }
    case B_ANY: case B_ALL: case B_NOTV: {
        if (nargs != 1 || args[0].t.dim < 2) return 0;
        int r = tnew(c);
        em(c, id == B_ANY ? OP_FANY : id == B_ALL ? OP_FALL : OP_FNOTV, 0xF, OT(r), args[0].o, O(0, 0, 0), O(0, 0, 0), 0);
        out->o = OT(r);
        out->t = id == B_NOTV ? args[0].t : tbool();
        return 1;
    }
    case B_ISNAN: case B_ISINF: {
        if (nargs != 1) return 0;
        int r = tnew(c);
        em(c, id == B_ISNAN ? OP_FISNAN : OP_FISINF, 0xF, OT(r), args[0].o, O(0, 0, 0), O(0, 0, 0), 0);
        out->o = OT(r); out->t = tvec(TB_BOOL, args[0].t.dim);
        return 1;
    }
    case B_TEX: case B_TEXLOD: case B_TEXGRAD: case B_TEXOFF: case B_PROJ:
    case B_FETCH: case B_FETCHLOD: case B_TEXSIZE: case B_QUERYLOD: {
        if (nargs < 1) return 0;
        if (!t_isamp(&args[0].t)) return 0;
        int variant = 0;   // 0 implicit, 1 lod, 2 grad, 3 bias
        if (id == B_TEXLOD) variant = 1;
        if (id == B_TEXGRAD) variant = 2;
        if (id == B_TEX && nargs == 3) variant = 3;
        if (id == B_FETCH) variant = 10;
        if (id == B_FETCHLOD) variant = 11;
        if (id == B_TEXSIZE) variant = 12;
        if (id == B_QUERYLOD) variant = 13;
        int cdim = 2;
        int op = tex_op_for(&args[0].t, variant == 10 || variant == 11 ? 0 : variant, &cdim);
        if (variant == 10) {
            static const int fops[] = { OP_FETCH2D, OP_FETCH3D, OP_FETCHARR, OP_FETCHCUBE };
            op = fops[gt_sampler_target(&args[0].t)];
        } else if (variant == 11) {
            op = gt_sampler_target(&args[0].t) == 2 ? OP_FETCHARRLOD : OP_FETCH2DLOD;
        } else if (variant == 12) {
            int r = tnew(c);
            int ri = tinew(c);
            (void)ri;
            em(c, OP_TEXSIZE, 0xF, OT(r), args[0].o, nargs > 1 ? args[1].o : O(0, 0, 0), O(0, 0, 0), 0);
            // textureSize returns ivec — our int temps share the index space; mark result as int
            out->o = OT(r);
            out->t = tvec(TB_INT, gt_sampler_target(&args[0].t) >= 1 ? 3 : 2);
            return 1;
        } else if (variant == 13) {
            int r = tnew(c);
            em(c, OP_QUERYLOD, 0xF, OT(r), args[0].o, args[1].o, O(0, 0, 0), 0);
            out->o = OT(r); out->t = tvec(TB_FLOAT, 2);
            return 1;
        }
        // coord
        struct vref coord = args[1];
        struct vref extra, grad2;
        memset(&extra, 0, sizeof extra);
        memset(&grad2, 0, sizeof grad2);
        int ox = 0, oy = 0, oz = 0;
        if (variant == 1) extra = args[2];                       // lod
        else if (variant == 2) { extra = args[2]; grad2 = args[3]; }
        else if (variant == 3) extra = args[2];                  // bias
        else if (variant == 10 || variant == 11) extra = args[2];  // lod / element index
        if (id == B_TEXOFF || (id == B_FETCH && nargs == 4)) {
            // offset argument: constant ivec — the 4th (texoff) or 4th (fetch+off) argument
            float fv[4]; int iv[4]; struct gtype t2;
            struct gnode* offn = 0;
            int argi = 0;
            for (struct gnode* q = call->c1; q; q = q->next, argi++)
                if (argi == 3) { offn = q; break; }
            if (offn && glsl_const_eval(c->a, offn, fv, iv, &t2)) { ox = iv[0]; oy = iv[1]; oz = iv[2]; }
        }
        // proj: pre-divide
        if (id == B_PROJ) {
            int t = tnew(c);
            gl_opnd w = coord.o;
            w.swiz = (uint8_t)SWIZ(3, 3, 3, 3);
            em(c, OP_FRCP, 0xF, OT(t), w, O(0, 0, 0), O(0, 0, 0), 0);
            int t2 = tnew(c);
            em(c, OP_FMUL, 0xF, OT(t2), coord.o, OT(t), O(0, 0, 0), 0);
            coord.o = OT(t2);
        }
        // sampler int-uniform offset goes in imm low bits; texel offset in bits 16..27
        int simp = args[0].o.reg & 0xFFFF;
        int opp = ((ox & 15)) | ((oy & 15) << 4) | ((oz & 15) << 8);
        if (variant == 12) {
            // textureSize: a = lod operand, sampler in imm
            int r = tnew(c);
            em(c, OP_TEXSIZE, 0xF, OT(r), nargs > 1 ? args[1].o : O(0, 0, 0), O(0, 0, 0), O(0, 0, 0),
               simp | (opp << 16));
            out->o = OT(r);
            out->t = tvec(TB_INT, gt_sampler_target(&args[0].t) >= 1 ? 3 : 2);
            return 1;
        }
        if (variant == 13) {
            int r = tnew(c);
            em(c, OP_QUERYLOD, 0xF, OT(r), args[1].o, O(0, 0, 0), O(0, 0, 0), simp);
            out->o = OT(r);
            out->t = tvec(TB_FLOAT, 2);
            return 1;
        }
        (void)cdim;
        return *out = emit_tex(c, op, &coord, extra.t.base ? &extra : 0,
                               grad2.t.base ? &grad2 : 0, simp | (opp << 16)), 1;
    }
    }
    return 0;
}

// constructor lowering (GN_CALL op 1/2)
static struct vref lower_ctor(struct lctx* c, struct gnode* n) {
    struct vref out;
    memset(&out, 0, sizeof out);
    if (n->op == 2) {
        // struct ctor
        struct gl_struct* s = glsl_struct(c->a, n->sid);
        int base = tnew(c);
        // flatten: members in order; each member's comps
        int reg = base;
        struct gnode* arg = n->c1;
        for (int m = 0; m < s->n && arg; m++, arg = arg->next) {
            struct vref v = lower_expr(c, arg);
            int comps = gt_ncomp(&s->f[m].t);
            if (s->f[m].t.cols || s->f[m].t.base == TB_STRUCT || s->f[m].t.is_array) {
                // simple member copy (single reg granularity not exact for mats) — flatten fully
                int ms = s->f[m].t.cols ? s->f[m].t.cols : 1;
                for (int q = 0; q < ms; q++) {
                    gl_opnd src = s->f[m].t.cols ? O(v.o.space, v.o.reg + q, SWXYZ) : v.o;
                    em(c, OP_MOV, 0xF, OT(reg++), src, O(0, 0, 0), O(0, 0, 0), 0);
                }
            } else {
                // convert base
                if (v.t.base != s->f[m].t.base) conv_base(c, &v, s->f[m].t.base);
                int wm = 0;
                for (int q = 0; q < comps; q++) wm |= 1 << q;
                em(c, OP_MOV, wm, OT(reg), v.o, O(0, 0, 0), O(0, 0, 0), 0);
                reg++;
            }
        }
        out.o = OT(base);
        out.t = n->t;
        return out;
    }
    struct gtype t = n->t;
    if (t.base == TB_VOID) return out;
    if (t.cols) {
        // matrix constructor
        int base = tnew(c);
        // scalar diag?
        if (n->c1 && !n->c1->next) {
            struct vref v = lower_expr(c, n->c1);
            if (!v.t.cols && v.t.dim == 1) {
                for (int j = 0; j < t.cols; j++) {
                    int wm = 0;
                    for (int i = 0; i < t.dim; i++) wm |= (i == j ? 1 : 0) << i;
                    if (!wm) wm = 0;
                    // diag = k; off-diag = 0: build via two movs (zero then set diag)
                    int zero = cnew(c, 0.0f);
                    em(c, OP_MOV, 0xF, OT(base + j), OC(zero), O(0, 0, 0), O(0, 0, 0), 0);
                    if (i_want_diag(j, t.dim)) {
                        gl_opnd sv = v.o;
                        em(c, OP_MOV, 1 << j, OT(base + j), sv, O(0, 0, 0), O(0, 0, 0), 0);
                    }
                }
                out.o = OT(base); out.t = t;
                return out;
            }
            if (v.t.cols) {
                // matrix copy: min(cols, rows) block
                for (int j = 0; j < t.cols; j++) {
                    int zero = cnew(c, 0.0f);
                    em(c, OP_MOV, 0xF, OT(base + j), OC(zero), O(0, 0, 0), O(0, 0, 0), 0);
                }
                int cj = v.t.cols < t.cols ? v.t.cols : t.cols;
                int ri = v.t.dim < t.dim ? v.t.dim : t.dim;
                for (int j = 0; j < cj; j++) {
                    int wm = 0;
                    for (int i = 0; i < ri; i++) wm |= 1 << i;
                    em(c, OP_MOV, wm, OT(base + j), O(v.o.space, v.o.reg + j, SWXYZ), O(0, 0, 0), O(0, 0, 0), 0);
                }
                out.o = OT(base); out.t = t;
                return out;
            }
        }
        // column vectors or scalar list (column-major fill)
        int filled = 0;   // scalar components filled in column-major order
        int total = t.dim * t.cols;
        // zero all first (for partial fills)
        int zero = cnew(c, 0.0f);
        for (int j = 0; j < t.cols; j++) em(c, OP_MOV, 0xF, OT(base + j), OC(zero), O(0, 0, 0), O(0, 0, 0), 0);
        struct gnode* arg = n->c1;
        int argi = 0;
        int ncols_args = 0;
        for (struct gnode* q = n->c1; q; q = q->next) ncols_args++;
        // count: if every arg is a vec of dim == t.dim and count == t.cols → column args
        int allcols = ncols_args == t.cols;
        if (allcols) {
            for (arg = n->c1; arg && allcols; arg = arg->next, argi++) {
                struct vref v = lower_expr(c, arg);
                if (v.t.cols || v.t.dim != t.dim) allcols = 0;
            }
        }
        if (allcols) {
            argi = 0;
            for (arg = n->c1; arg; arg = arg->next, argi++) {
                struct vref v = lower_expr(c, arg);
                int wm = 0;
                for (int i = 0; i < t.dim; i++) wm |= 1 << i;
                em(c, OP_MOV, wm, OT(base + argi), v.o, O(0, 0, 0), O(0, 0, 0), 0);
            }
        } else {
            for (arg = n->c1; arg && filled < total; arg = arg->next) {
                struct vref v = lower_expr(c, arg);
                int comps = gt_ncomp(&v.t);
                for (int q = 0; q < comps && filled < total; q++, filled++) {
                    int col = filled / t.dim, row = filled % t.dim;
                    gl_opnd sv = v.o;
                    if (v.t.dim > 1 || v.t.cols) sv.swiz = (uint8_t)SWIZ(q % 4, q % 4, q % 4, q % 4);
                    if (v.t.base != TB_FLOAT) conv_base(c, &v, TB_FLOAT);
                    em(c, OP_MOV, 1 << row, OT(base + col), sv, O(0, 0, 0), O(0, 0, 0), 0);
                }
            }
        }
        out.o = OT(base);
        out.t = t;
        return out;
    }
    // vector / scalar constructor
    int dim = t.dim ? t.dim : 1;
    int base = tnew(c);
    if (!n->c1) { out.o = OT(base); out.t = t; return out; }
    // single scalar arg splats (args are lowered exactly once, in the gather below)
    if (!n->c1->next && n->c1->k != GN_INITLIST) {
        // peek cheaply: a scalar arg is an iconst/fconst/bconst/ucnst or an ident/expr of dim 1;
        // we must know before committing to the gather, so lower once and reuse
        struct vref first = lower_expr(c, n->c1);
        if (first.t.dim == 1 && !first.t.cols && !first.t.is_array) {
            conv_base(c, &first, t.base);
            em(c, OP_MOV, 0xF, OT(base), first.o, O(0, 0, 0), O(0, 0, 0), 0);
            out.o = OT(base);
            out.t = t;
            return out;
        }
        // vector arg: truncate/broadcast into the target
        if (!first.t.cols && first.t.dim >= 2) {
            int comps = first.t.dim < dim ? first.t.dim : dim;
            for (int q = 0; q < dim; q++) {
                gl_opnd sv = first.o;
                int lane = q < comps ? q : comps - 1;
                if (first.t.dim > 1) sv.swiz = (uint8_t)SWIZ(lane % 4, lane % 4, lane % 4, lane % 4);
                em(c, OP_MOV, 1 << q, OT(base), sv, O(0, 0, 0), O(0, 0, 0), 0);
            }
            out.o = OT(base);
            out.t = t;
            return out;
        }
        // struct/array arg to vector: unsupported, fall through to error
        c->a->nerrs++;
        out.o = OT(base);
        out.t = t;
        return out;
    }
    // gather components (each argument lowered exactly once)
    int filled = 0;
    struct gnode* arg = n->c1;
    while (arg && filled < dim) {
        struct vref v = lower_expr(c, arg);
        if (v.t.base != t.base) conv_base(c, &v, t.base);   // convert once, before the operand copy below
        int comps = gt_ncomp(&v.t);
        // a scalar argument occupies ONE lane of its register: broadcast lane 0 into
        // every destination component it fills (reading comp 1..3 of a scalar temp
        // reads whatever else that register holds)
        int scalar = v.t.dim <= 1 && !v.t.cols && !v.t.is_array;
        for (int q = 0; q < comps && filled < dim; q++, filled++) {
            gl_opnd sv = v.o;
            int lane = scalar ? 0 : q % 4;
            sv.swiz = (uint8_t)SWIZ(lane, lane, lane, lane);
            em(c, OP_MOV, 1 << filled, OT(base), sv, O(0, 0, 0), O(0, 0, 0), 0);
        }
        arg = arg->next;
    }
    out.o = OT(base);
    out.t = t;
    return out;
}

static int i_want_diag(int j, int dim) { return j < dim; }

// user function call (inlined)
static int lower_call_user(struct lctx* c, struct gl_fndecl* fd, struct gnode* call, struct vref* out) {
    if (c->ninline >= 20) return 0;
    // evaluate args
    struct vref argv[16];
    int na = 0;
    for (struct gnode* q = call->c1; q && na < 16; q = q->next, na++) argv[na] = lower_expr(c, q);
    if (na != fd->np) return 0;
    int fr = c->nfr;
    int save_retn = c->retn;
    // result storage
    struct gstor rdst;
    memset(&rdst, 0, sizeof rdst);
    if (fd->ret.base != TB_VOID) {
        rdst.t = fd->ret;
        rdst.space = WGS_TEMP;
        rdst.reg = tnew(c);
        rdst.idxreg = -1;
        rdst.iscale = 1;
    }
    // the body is inlined on fall-through; each return stores and jumps to the continuation
    // (return-jumps are recorded and patched below). retlab only marks "a return context is
    // active" for GN_RET — no op is emitted here.
    int retlab = c->ir->nops;
    c->retlab[c->retn] = retlab;
    c->retdst[c->retn] = rdst;
    c->retn++;
    c->ninline++;
    // bind params
    int i = 0;
    for (struct gnode* q = call->c1; q; q = q->next, i++) {
        struct gl_fnparam* pm = &fd->ps[i];
        struct gstor st;
        memset(&st, 0, sizeof st);
        st.t = pm->t;
        st.space = WGS_TEMP;
        st.idxreg = -1;
        st.iscale = 1;
        if (pm->qual == 0) {
            // in: copy value
            st.reg = tnew(c);
            struct vref v = argv[i];
            struct gtype want = pm->t;
            if (!gt_same(&v.t, &want)) {
                if (v.t.base != want.base && v.t.dim == 1 && want.dim == 1 && !v.t.cols && !want.cols) conv_base(c, &v, want.base);
                else { c->a->nerrs++; return 0; }
            }
            emit_store(c, &st, 0, -1, v.o, gt_ncomp(&want) > 4 ? 4 : gt_ncomp(&want));
        } else {
            // out/inout: alias the arg lvalue if possible
            struct vref lv;
            memset(&lv, 0, sizeof lv);
            struct gnode* argn = q;
            // lvalue check: ident/field/index chains
            int islval = argn->k == GN_IDENT || argn->k == GN_FIELDSEL || argn->k == GN_INDEX;
            if (islval) {
                struct vref tmp = lower_expr(c, argn);
                if (tmp.lval) st = tmp.st;
                else st.reg = tnew(c), st.t = tmp.t, emit_store(c, &st, 0, -1, tmp.o, 4);
            } else {
                struct vref v = lower_expr(c, argn);
                st.reg = tnew(c);
                st.t = pm->t;
                emit_store(c, &st, 0, -1, v.o, 4);
            }
            st.iscale = 1;
        }
        bind(c, pm->name ? pm->name : "", st);
    }
    // lower body
    lower_stmt(c, fd->body);
    // patch every return-jump of this inline level to the continuation (the op AFTER the body)
    for (int k = 0; k < c->nretjmps[save_retn] && k < 64; k++)
        c->ir->ops[c->retjmps[save_retn][k]].imm = c->ir->nops;
    c->nretjmps[save_retn] = 0;
    c->retn = save_retn;
    c->nfr = fr;
    c->ninline--;
    // copy back out params: we aliased lvalues directly, temps discarded (GL allows unspecified)
    if (fd->ret.base != TB_VOID) {
        memset(out, 0, sizeof *out);
        out->o = OT(rdst.reg);
        out->t = fd->ret;
    }
    return 1;
}


// ---------------------------------------------------------------- lvalues
// lower an lvalue into a gstor (storage description); 0 on failure
static int lower_lval(struct lctx* c, struct gnode* n, struct gstor* out) {
    memset(out, 0, sizeof *out);
    out->idxreg = -1;
    out->iscale = 1;
    switch (n->k) {
    case GN_IDENT: {
        struct gstor* st = lookup(c, n->name);
        if (!st) return 0;
        *out = *st;
        return 1;
    }
    case GN_FIELDSEL: {
        struct gstor base;
        if (!lower_lval(c, n->c1, &base)) return 0;
        if (base.t.cols) return 0;                       // matrix component write unsupported as lvalue
        if (base.t.base == TB_STRUCT) {
            struct gl_struct* s = glsl_struct(c->a, base.t.struct_id);
            int grp = base.space == WGS_TEMP ? 1 : 4;
            int off = 0;
            for (int m = 0; m < s->n; m++) {
                if (ir_streq(s->f[m].name, n->name)) {
                    *out = base;
                    out->t = s->f[m].t;
                    out->reg = base.reg + off;
                    return 1;
                }
                off += (s->f[m].t.cols ? s->f[m].t.cols : 1) * grp;
            }
            return 0;
        }
        // vector swizzle write
        int sw = parse_swz(n->name, base.t.dim);
        if (sw < 0) return 0;
        int cnt = sw >> 8;
        int dup = 0;
        int lanes[4];
        for (int i = 0; i < cnt; i++) {
            lanes[i] = (sw >> (2 * i)) & 3;
            for (int j = 0; j < i; j++) if (lanes[j] == lanes[i]) dup = 1;
        }
        if (dup) return 0;
        *out = base;
        out->t = base.t;
        out->t.dim = (uint8_t)cnt;
        // stash the destination swizzle (full 8 bits) + named-lane count beside the storage;
        // applied at write time
        out->t.prec = (uint8_t)(0x80 | cnt);
        out->swiz = sw & 0xFF;
        return 1;
    }
    case GN_INDEX: {
        struct gstor base;
        if (!lower_lval(c, n->c1, &base)) return 0;
        struct vref ix = lower_expr(c, n->c2);
        int dyn = -1;
        int cidx = 0;
        if (ix.t.base == TB_INT || ix.t.base == TB_UINT) {
            float fv[4]; int iv[4]; struct gtype t2;
            if (glsl_const_eval(c->a, n->c2, fv, iv, &t2)) cidx = iv[0];
            else {
                // dynamic index: int temp
                struct vref ivx = ix;
                if (ivx.t.base == TB_UINT) { struct gtype to = tint(); conv(c, &ivx, &to); }
                int ti = tinew(c);
                em(c, OP_MOV, 0xF, O(WGS_TEMP, ti, SWXYZ), ivx.o, O(0, 0, 0), O(0, 0, 0), 0);
                dyn = ti;
            }
        } else return 0;
        if (base.t.is_array) {
            int grp = base.space == WGS_TEMP ? 1 : 4;
            int stride = base.t.cols ? base.t.cols * grp : grp;
            if (base.t.base == TB_STRUCT) {
                // struct element size in regs
                struct gl_struct* s = glsl_struct(c->a, base.t.struct_id);
                stride = 0;
                for (int m = 0; m < s->n; m++) stride += (s->f[m].t.cols ? s->f[m].t.cols : 1) * grp;
            }
            *out = base;
            out->t.is_array = 0;
            if (dyn >= 0) { out->idxreg = dyn; out->iscale = stride > 255 ? 255 : stride; out->reg = base.reg; }
            else out->reg = base.reg + cidx * stride;
            return 1;
        }
        if (base.t.cols) {
            // matrix column
            *out = base;
            out->t = tvec(TB_FLOAT, base.t.dim);
            if (dyn >= 0) { out->idxreg = dyn; out->iscale = 1; out->reg = base.reg; }
            else out->reg = base.reg + cidx;
            return 1;
        }
        // vector lane
        if (dyn >= 0) {
            *out = base;
            out->t = t_scalar_of(base.t.base);
            out->t.prec = 0xC0;   // mark "dynamic lane write" (SETLANE at store, reg keeps base)
            return 1;
        }
        if (cidx < 0 || cidx > 3) return 0;
        *out = base;
        out->t = t_scalar_of(base.t.base);
        out->t.prec = (uint8_t)(0x40 | cidx);   // mark "lane write" with lane index
        return 1;
    }
    }
    return 0;
}

static struct gtype t_scalar_of(int base) {
    struct gtype t;
    memset(&t, 0, sizeof t);
    t.base = (uint8_t)base;
    t.dim = 1;
    return t;
}

// store a value into an lvalue gstor
static void store_to(struct lctx* c, struct gstor* st, gl_opnd src, struct gtype* vt) {
    int comps = st->t.cols ? 4 : (st->t.dim ? st->t.dim : 1);
    if (st->t.prec & 0x80) {
        // swizzled vector write (from FIELDSEL): full 8-bit swiz stashed in st->swiz,
        // the named-lane count in the high bits of the stashed parse_swz value
        int sw = st->swiz;
        int cnt = st->t.prec & 7;
        gl_opnd d = gopnd(st, 0, st->idxreg);
        d.swiz = (uint8_t)sw;
        // write: component i of src goes to lane sel_i of dst
        for (int i = 0; i < cnt && i < comps; i++) {
            gl_opnd sc = src;
            sc.swiz = (uint8_t)SWIZ(i % 4, i % 4, i % 4, i % 4);
            em(c, OP_MOV, 1 << ((sw >> (2 * i)) & 3), d, sc, O(0, 0, 0), O(0, 0, 0), 0);
        }
        return;
    }
    if (st->t.prec & 0x40) {
        int lane = st->t.prec & 0x3F;
        if (lane >= 4) {
            // dynamic lane write: lane in int temp (reg is the temp we stashed? we did not —
            // recompute: dynamic lane writes were marked 0xC0 with the base reg; do SETLANE with
            // the index temp stored alongside: we kept idxreg for arrays; for lanes we need the
            // int temp — stash it in iscale is impossible; instead the INDEX lowering for vector
            // dyn lane wrote the index temp into st->idxreg
            gl_opnd d = gopnd(st, 0, -1);
            em(c, OP_SETLANE, 0xF, d, src, O(WGS_TEMP, st->idxreg >= 0 ? st->idxreg : 0, SWXYZ), O(0, 0, 0), 0);
            return;
        }
        gl_opnd d = gopnd(st, 0, -1);
        d.swiz = (uint8_t)SWIZ(lane, lane, lane, lane);
        em(c, OP_MOV, 1 << lane, d, src, O(0, 0, 0), O(0, 0, 0), 0);
        return;
    }
    emit_store(c, st, 0, st->idxreg, src, comps);
    (void)vt;
}

// ---------------------------------------------------------------- expressions
static struct vref lower_expr(struct lctx* c, struct gnode* n) {
    struct vref out;
    memset(&out, 0, sizeof out);
    out.t = tvoid();
    switch (n->k) {
    case GN_ICONST: case GN_FCONST: case GN_UCONST: case GN_BCONST: {
        float v = n->k == GN_FCONST ? (float)n->fval : (float)n->ival;
        int f = cnew(c, v);
        out.o = OC(f);
        out.t = n->t;
        return out;
    }
    case GN_IDENT: {
        struct gstor* st = lookup(c, n->name);
        if (st) {
            out.o = gopnd(st, 0, -1);
            out.t = st->t;
            out.lval = 1;
            out.st = *st;
            return out;
        }
        // built-in read-only values
        if (ir_streq(n->name, "gl_FragCoord") && c->stage == 1) { out.o = OS(0); out.t = tvec(TB_FLOAT, 4); return out; }
        if (ir_streq(n->name, "gl_PointCoord") && c->stage == 1) { out.o = OS(1); out.t = tvec(TB_FLOAT, 2); return out; }
        if (ir_streq(n->name, "gl_FrontFacing") && c->stage == 1) { out.o = OS(2); out.t = tbool(); return out; }
        if (ir_streq(n->name, "gl_VertexID") && c->stage == 0) { out.o = O(WGS_SPEC, 3, SWXYZ); out.t = tint(); return out; }
        if (ir_streq(n->name, "gl_InstanceID") && c->stage == 0) { out.o = O(WGS_SPEC, 4, SWXYZ); out.t = tint(); return out; }
        if (ir_streq(n->name, "gl_FragColor") && c->stage == 1 && c->a->version == 100) {
            struct gstor* fc = lookup(c, "gl_FragColor");
            if (fc) { out.o = gopnd(fc, 0, -1); out.t = fc->t; out.lval = 1; out.st = *fc; return out; }
        }
        if (ir_streq(n->name, "gl_FragData") && c->stage == 1 && c->a->version == 100) {
            out.t = tvoid();
            out.lval = 2;   // special: FragData root (INDEX resolves the attachment)
            return out;
        }
        if (ir_streq(n->name, "gl_FragDepth") && c->stage == 1) {
            struct gstor* fd2 = lookup(c, "gl_FragDepth");
            if (fd2) { out.o = gopnd(fd2, 0, -1); out.t = fd2->t; out.lval = 1; out.st = *fd2; return out; }
        }
        c->a->nerrs++;
        return out;
    }
    case GN_BIN: {
        struct vref a = lower_expr(c, n->c1);
        struct vref b = lower_expr(c, n->c2);
        int op = n->op;
        if (op == OPX_LAND || op == OPX_LOR) {
            int ai = tinew(c);
            em(c, OP_F2B, 0xF, OT(ai), a.o, O(0, 0, 0), O(0, 0, 0), 0);
            int r = tnew(c);
            em(c, OP_MOV, 0xF, OT(r), a.o, O(0, 0, 0), O(0, 0, 0), 0);
            int j = em(c, op == OPX_LAND ? OP_JZ : OP_JNZ, 0, O(0, 0, 0), OT(ai), O(0, 0, 0), O(0, 0, 0), 0);
            struct vref b2 = lower_expr(c, n->c2);
            int bi = tinew(c);
            em(c, OP_F2B, 0xF, OT(bi), b2.o, O(0, 0, 0), O(0, 0, 0), 0);
            em(c, op == OPX_LAND ? OP_FMUL : OP_FMAX, 0xF, OT(r), OT(r), b2.o, O(0, 0, 0), 0);
            c->ir->ops[j].imm = c->ir->nops;
            out.o = OT(r);
            out.t = a.t.dim > 1 ? tvec(TB_BOOL, a.t.dim) : tbool();
            return out;
        }
        if (op == '<' || op == '>' || op == OPX_LE || op == OPX_GE || op == OPX_EQ || op == OPX_NE) {
            struct vref r2 = emit_bin(c,
                op == '<' ? OP_FLT : op == '>' ? OP_FGT : op == OPX_LE ? OP_FLE : op == OPX_GE ? OP_FGE : op == OPX_EQ ? OP_FEQ : OP_FNE,
                op == '<' ? OP_ILT : op == '>' ? OP_IGT : op == OPX_LE ? OP_ILE : op == OPX_GE ? OP_IGE : op == OPX_EQ ? OP_IEQ : OP_INE,
                &a, &b, 1);
            if (a.t.base == TB_UINT && b.t.base == TB_UINT) {
                int rr = tnew(c);
                int uop = op == '<' ? OP_ULT : op == '>' ? OP_UGT : op == OPX_LE ? OP_ULE : op == OPX_GE ? OP_UGE : op == OPX_EQ ? OP_UEQ : OP_UNE;
                em(c, uop, 0xF, OT(rr), a.o, b.o, O(0, 0, 0), 0);
                r2.o = OT(rr);
            }
            return r2;
        }
        if (op == '&' || op == '|' || op == '^' || op == OPX_SHL || op == OPX_SHR) {
            int iop = op == '&' ? OP_IAND : op == '|' ? OP_IOR : op == '^' ? OP_IXOR : op == OPX_SHL ? OP_ISHL : OP_ISHR;
            return emit_bin(c, iop, iop, &a, &b, 0);
        }
        if (op == '+' || op == '-' || op == '*' || op == '/' || op == '%') {
            if (a.t.cols && b.t.cols) {
                if (a.t.cols != b.t.dim) { c->a->nerrs++; return out; }
                return emit_matmul(c, &a, &b);
            }
            if (a.t.cols && !b.t.cols) {
                if (a.t.cols != b.t.dim) { c->a->nerrs++; return out; }
                return emit_matvec(c, &a, &b, 0);
            }
            if (!a.t.cols && b.t.cols) {
                if (b.t.dim != a.t.dim) { c->a->nerrs++; return out; }
                return emit_matvec(c, &b, &a, 1);
            }
            struct gtype shape = a.t.dim >= b.t.dim ? a.t : b.t;
            shape.dim = (uint8_t)(a.t.dim > b.t.dim ? a.t.dim : b.t.dim);
            if (!arith_base(c, &a, &b, &shape)) { c->a->nerrs++; return out; }
            int fop = op == '+' ? OP_FADD : op == '-' ? OP_FSUB : op == '*' ? OP_FMUL : op == '/' ? OP_FDIV : OP_FMOD;
            int iop = op == '+' ? OP_IADD : op == '-' ? OP_ISUB : op == '*' ? OP_IMUL : op == '/' ? (a.t.base == TB_UINT ? OP_UDIV : OP_IDIV) : (a.t.base == TB_UINT ? OP_IMOD : OP_IMOD);
            struct vref r2 = emit_bin(c, fop, iop, &a, &b, 0);
            r2.t = shape;
            return r2;
        }
        c->a->nerrs++;
        return out;
    }
    case GN_UN: {
        struct vref a = lower_expr(c, n->c1);
        if (n->op == '-') return emit_un(c, OP_FNEG, OP_INEG, &a);
        if (n->op == '!') {
            int r = tnew(c);
            em(c, OP_FNOT, 0xF, OT(r), a.o, O(0, 0, 0), O(0, 0, 0), 0);
            out.o = OT(r);
            out.t = a.t;
            return out;
        }
        if (n->op == '~') return emit_un(c, OP_INOT, OP_INOT, &a);
        c->a->nerrs++;
        return out;
    }
    case GN_INCDEC: {
        struct gstor st;
        if (!lower_lval(c, n->c1, &st)) { c->a->nerrs++; return out; }
        struct vref cur;
        memset(&cur, 0, sizeof cur);
        cur.o = gopnd(&st, 0, st.idxreg);
        cur.t = st.t;
        int r = tnew(c);
        if (st.t.base == TB_FLOAT) {
            int one = cnew(c, 1.0f);
            em(c, n->op == OPX_INC ? OP_FADD : OP_FSUB, 0xF, OT(r), cur.o, OC(one), O(0, 0, 0), 0);
        } else {
            int onei = tinew(c);
            em(c, OP_MOV, 0xF, OT(onei), OC(cnew(c, 1.0f)), O(0, 0, 0), O(0, 0, 0), 0);
            em(c, OP_F2I, 0xF, OT(onei), OT(onei), O(0, 0, 0), O(0, 0, 0), 0);
            em(c, n->op == OPX_INC ? OP_IADD : OP_ISUB, 0xF, OT(r), cur.o, OT(onei), O(0, 0, 0), 0);
        }
        store_to(c, &st, OT(r), &st.t);
        out.o = OT(r);
        out.t = st.t;
        return out;
    }
    case GN_ASGN: {
        struct gstor st;
        if (!lower_lval(c, n->c1, &st)) { c->a->nerrs++; return out; }
        struct vref rhs = lower_expr(c, n->c2);
        int op = n->op;
        if (op != '=') {
            struct vref cur;
            memset(&cur, 0, sizeof cur);
            cur.o = gopnd(&st, 0, st.idxreg);
            cur.t = st.t;
            int fop = 0, iop = 0;
            switch (op) {
            case OPX_ADDA: fop = OP_FADD; iop = OP_IADD; break;
            case OPX_SUBA: fop = OP_FSUB; iop = OP_ISUB; break;
            case OPX_MULA: fop = OP_FMUL; iop = OP_IMUL; break;
            case OPX_DIVA: fop = OP_FDIV; iop = OP_IDIV; break;
            case OPX_MODA: fop = OP_FMOD; iop = OP_IMOD; break;
            case OPX_ANDA: iop = OP_IAND; break;
            case OPX_ORA: iop = OP_IOR; break;
            case OPX_XORA: iop = OP_IXOR; break;
            case OPX_SHLA: iop = OP_ISHL; break;
            case OPX_SHRA: iop = OP_ISHR; break;
            }
            rhs = emit_bin(c, fop, iop, &cur, &rhs, 0);
        }
        if (rhs.t.dim != st.t.dim || rhs.t.cols != st.t.cols || rhs.t.base != st.t.base) {
            c->a->nerrs++;
            return out;
        }
        store_to(c, &st, rhs.o, &rhs.t);
        out.o = gopnd(&st, 0, st.idxreg);
        out.t = st.t;
        out.lval = 1;
        out.st = st;
        return out;
    }
    case GN_TERN: {
        struct vref cd = lower_expr(c, n->c1);
        int ci = tinew(c);
        em(c, OP_F2B, 0xF, OT(ci), cd.o, O(0, 0, 0), O(0, 0, 0), 0);
        struct vref a = lower_expr(c, n->c2);
        struct vref b = lower_expr(c, n->c3);
        int r = tnew(c);
        int selop = (a.t.base == TB_INT || a.t.base == TB_UINT) ? OP_SELI : OP_SEL;
        em(c, selop, 0xF, OT(r), a.o, b.o, O(WGS_TEMP, ci, SWXYZ), 0);
        out.o = OT(r);
        out.t = a.t;
        return out;
    }
    case GN_CALL: {
        if (n->op == 1 || n->op == 2) return lower_ctor(c, n);
        int bid = builtin_find(n->name);
        if (bid >= 0) {
            struct vref args[8];
            int na = 0;
            for (struct gnode* q = n->c1; q && na < 8; q = q->next, na++) args[na] = lower_expr(c, q);
            struct vref r2;
            if (lower_builtin(c, bid, n, args, na, &r2)) return r2;
        }
        int ncand = 0;
        for (int i = 0; i < c->a->nfns; i++) {
            struct gl_fndecl* fd = glsl_fn(c->a, i);
            if (!ir_streq(fd->name, n->name)) continue;
            int na2 = 0;
            for (struct gnode* q = n->c1; q; q = q->next) na2++;
            if (na2 == fd->np) ncand++;
        }
        for (int i = 0; i < c->a->nfns; i++) {
            struct gl_fndecl* fd = glsl_fn(c->a, i);
            if (!ir_streq(fd->name, n->name)) continue;
            int na = 0;
            for (struct gnode* q = n->c1; q; q = q->next) na++;
            if (na != fd->np) continue;
            // one candidate: no overload filter (the filter lowers the arguments to IR just
            // to compare types, and the inliner lowers them again — a double evaluation that
            // breaks reads of the fragment out-variable)
            if (ncand == 1) {
                struct vref r3;
                if (lower_call_user(c, fd, n, &r3)) return r3;
                continue;
            }
            int ok = 1, ai = 0;
            for (struct gnode* q = n->c1; q && ok; q = q->next, ai++) {
                struct gtype at = lower_expr(c, q).t;
                struct gtype* pt = &fd->ps[ai].t;
                if (!gt_same(&at, pt)) {
                    int sc = at.dim == 1 && pt->dim == 1 && !at.cols && !pt->cols &&
                             ((at.base == TB_INT && pt->base == TB_FLOAT) || (at.base == TB_UINT && pt->base == TB_FLOAT));
                    if (!sc) ok = 0;
                }
            }
            if (!ok) continue;
            struct vref r3;
            if (lower_call_user(c, fd, n, &r3)) return r3;
        }
        c->a->nerrs++;
        return out;
    }
    case GN_INDEX: {
        if (n->c1->k == GN_IDENT && ir_streq(n->c1->name, "gl_FragData") && c->stage == 1 && c->a->version == 100) {
            float fv[4]; int iv[4]; struct gtype t2;
            int att = 0;
            if (glsl_const_eval(c->a, n->c2, fv, iv, &t2)) att = iv[0];
            struct gstor* fd3 = lookup(c, "gl_FragData");
            if (!fd3) {
                struct gstor st;
                memset(&st, 0, sizeof st);
                st.t = tvec(TB_FLOAT, 4);
                st.space = WGS_TEMP;
                st.reg = tnew(c);
                st.idxreg = -1;
                st.iscale = 1;
                bind(c, "gl_FragData", st);
                if (att >= 0 && att < WGL_MAX_ATTS) c->color_out[att] = st.reg;
                fd3 = lookup(c, "gl_FragData");
            }
            out.o = gopnd(fd3, 0, -1);
            out.t = fd3->t;
            out.lval = 1;
            out.st = *fd3;
            return out;
        }
        struct gstor base;
        if (!lower_lval(c, n, &base)) { c->a->nerrs++; return out; }
        out.o = gopnd(&base, 0, base.idxreg);
        out.t = base.t;
        out.lval = 1;
        out.st = base;
        return out;
    }
    case GN_FIELDSEL: {
        if (n->op == 'L') {
            struct vref b = lower_expr(c, n->c1);
            int len = b.t.cols ? b.t.cols : b.t.dim;
            if (b.t.is_array) len = b.t.arrn;
            int f = cnew(c, (float)len);
            out.o = OC(f);
            out.t = tint();
            return out;
        }
        struct gstor base;
        if (lower_lval(c, n, &base)) {
            out.o = gopnd(&base, 0, base.idxreg);
            out.t = base.t;
            out.lval = 1;
            out.st = base;
            if ((base.t.prec & 0x80) && !base.t.cols) {
                gl_opnd o = out.o;
                o.swiz = (uint8_t)(base.swiz & 0xFF);
                out.o = o;
                int ps = parse_swz(n->name, 4);
                out.t.dim = (uint8_t)(ps >> 8);
                out.t.base = base.t.base;
                out.lval = 1;
            }
            return out;
        }
        // field/swizzle read on an rvalue base: "( m * v ).xyz" — lower the base as an
        // expression and swizzle the value through a temp
        {
            struct vref b = lower_expr(c, n->c1);
            if (b.t.cols || b.t.is_array) { c->a->nerrs++; return out; }
            int sw = parse_swz(n->name, b.t.dim);
            if (sw < 0) { c->a->nerrs++; return out; }
            int cnt = sw >> 8;
            int r = tnew(c);
            unsigned wm = (unsigned)((1u << cnt) - 1);
            gl_opnd so = b.o;
            so.swiz = (uint8_t)sw;
            em(c, OP_MOV, wm, OT(r), so, O(0, 0, 0), O(0, 0, 0), 0);
            out.o = OT(r);
            out.t = b.t;
            out.t.dim = (uint8_t)cnt;
            return out;
        }
    }
    case GN_SEQ: {
        lower_expr(c, n->c1);
        return lower_expr(c, n->c2);
    }
    }
    c->a->nerrs++;
    return out;
}

// ---------------------------------------------------------------- statements
static void lower_decl(struct lctx* c, struct gnode* n) {
    int stor = n->sid;   // -1 plain, 0 const, 1 uniform, 2 attr/varying
    for (struct gnode* d = n->c1; d; d = d->next) {
        struct gtype t = d->t;
        // resolve array size
        if (t.is_array && !t.arrn && d->c1) {
            float fv[4]; int iv[4]; struct gtype t2;
            if (glsl_const_eval(c->a, d->c1, fv, iv, &t2)) t.arrn = (uint16_t)(iv[0] > 0 ? iv[0] : 0);
            else { c->a->nerrs++; return; }
        }
        if (stor == 1) {
            struct gstor st;
            if (!uni_declare(c, d->name, &t, &st)) { c->a->nerrs++; return; }
            if (d->c2) { /* uniform initializers are invalid in ES */ }
            bind(c, d->name, st);
            continue;
        }
        if (stor == 2) {
            int kind = -1;
            // recover the io kind recorded by the parser: match by name
            for (int i = 0; i < c->a->n_io; i++)
                if (ir_streq(c->a->io[i].name, d->name)) { kind = c->a->io[i].kind; break; }
            if (c->stage == 0 && (kind == IO_ATTR || kind == IO_IN300)) {
                int loc = d->loc;
                if (attrib_declare(c, d->name, &t, loc) < 0) c->a->nerrs++;
                continue;
            }
            if (c->stage == 1 && kind == IO_ATTR) {
                c->a->nerrs++;   // attributes not allowed in fragment shaders
                continue;
            }
            if (c->stage == 0 && (kind == IO_VARY100 || kind == IO_OUT300)) {
                int nslots = 0, flat = t.flat;
                int slot = vary_slot(c, d->name, &t, &nslots, &flat);
                if (slot < 0) { c->a->nerrs++; return; }
                struct gstor st;
                memset(&st, 0, sizeof st);
                st.t = t;
                st.space = WGS_VARY;
                st.reg = slot;
                st.idxreg = -1;
                st.iscale = 1;
                if (flat) c->prog->vflat[slot] = 1;
                bind(c, d->name, st);
                continue;
            }
            if (c->stage == 1 && (kind == IO_VARY100 || kind == IO_IN300)) {
                int nslots = 0, flat = t.flat;
                int slot = vary_slot(c, d->name, &t, &nslots, &flat);
                if (slot < 0) { c->a->nerrs++; return; }
                struct gstor st;
                memset(&st, 0, sizeof st);
                st.t = t;
                st.space = WGS_VARY;
                st.reg = slot;
                st.idxreg = -1;
                st.iscale = 1;
                if (flat) c->prog->vflat[slot] = 1;
                bind(c, d->name, st);
                continue;
            }
            if (c->stage == 1 && kind == IO_OUT300) {
                // fragment output
                struct gstor st;
                memset(&st, 0, sizeof st);
                st.t = t;
                st.space = WGS_TEMP;
                st.reg = tnew(c);
                st.idxreg = -1;
                st.iscale = 1;
                int att = d->loc >= 0 ? d->loc : c->ncolor;
                if (att < WGL_MAX_ATTS) {
                    c->color_out[att] = st.reg;
                    if (att >= c->ncolor) c->ncolor = att + 1;
                }
                bind(c, d->name, st);
                continue;
            }
            c->a->nerrs++;
            continue;
        }
        // plain / const local or global
        struct gstor st;
        memset(&st, 0, sizeof st);
        st.t = t;
        st.space = WGS_TEMP;
        st.idxreg = -1;
        if (t.is_array) {
            int stride = t.cols ? t.cols : 1;
            if (t.base == TB_STRUCT) {
                struct gl_struct* s = glsl_struct(c->a, t.struct_id);
                stride = 0;
                for (int m = 0; m < s->n; m++) stride += s->f[m].t.cols ? s->f[m].t.cols : 1;
            }
            st.iscale = stride;
            st.reg = tnew(c);
            for (int q = 1; q < t.arrn * stride; q++) tnew(c);
        } else if (t.cols) {
            st.iscale = t.cols;
            st.reg = tnew(c);
            for (int q = 1; q < t.cols; q++) tnew(c);
        } else if (t.base == TB_STRUCT) {
            struct gl_struct* s = glsl_struct(c->a, t.struct_id);
            st.reg = tnew(c);
            int tot = 0;
            for (int m = 0; m < s->n; m++) tot += s->f[m].t.cols ? s->f[m].t.cols : 1;
            for (int q = 1; q < tot; q++) tnew(c);
        } else {
            st.reg = tnew(c);
        }
        bind(c, d->name, st);
        if (d->c2) {
            // initializer
            if (d->c2->k == GN_INITLIST) {
                int idx = 0;
                for (struct gnode* q = d->c2->c1; q; q = q->next, idx++) {
                    struct vref v = lower_expr(c, q);
                    if (v.t.base != t.base) conv_base(c, &v, t.base);
                    int stride = st.iscale;
                    emit_store(c, &st, idx * stride, -1, v.o, t.cols ? t.dim : (t.dim ? t.dim : 1));
                }
            } else {
                struct vref v = lower_expr(c, d->c2);
                if (t.base == TB_STRUCT || t.is_array) {
                    // struct/array copy: element-wise MOVs (flat registers)
                    int tot = t.is_array ? t.arrn * (t.cols ? t.cols : 1) : (t.cols ? t.cols : 1);
                    if (t.base == TB_STRUCT && !t.is_array) {
                        struct gl_struct* s = glsl_struct(c->a, t.struct_id);
                        tot = 0;
                        for (int m = 0; m < s->n; m++) tot += s->f[m].t.cols ? s->f[m].t.cols : 1;
                    }
                    for (int q = 0; q < tot; q++)
                        em(c, OP_MOV, 0xF, OT(st.reg + q), O(v.o.space, v.o.reg + q, SWXYZ), O(0, 0, 0), O(0, 0, 0), 0);
                } else {
                    if (v.t.base != t.base) conv_base(c, &v, t.base);
                    emit_store(c, &st, 0, -1, v.o, t.dim ? t.dim : 1);
                }
            }
        }
    }
}

static int lower_stmt(struct lctx* c, struct gnode* n) {
    switch (n->k) {
    case GN_BLOCK: {
        scope_push(c);
        for (struct gnode* q = n->c1; q; q = q->next)
            if (!lower_stmt(c, q)) { scope_pop(c); return 0; }
        scope_pop(c);
        return 1;
    }
    case GN_DECL: lower_decl(c, n); return 1;
    case GN_EXPRSTMT: if (n->c1) lower_expr(c, n->c1); return 1;
    case GN_IF: {
        struct vref cd = lower_expr(c, n->c1);
        int ci = tinew(c);
        em(c, OP_F2B, 0xF, OT(ci), cd.o, O(0, 0, 0), O(0, 0, 0), 0);
        int j = em(c, OP_JZ, 0, O(0, 0, 0), OT(ci), O(0, 0, 0), O(0, 0, 0), 0);
        lower_stmt(c, n->c2);
        if (n->c3) {
            int j2 = em(c, OP_JMP, 0, O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), 0);
            c->ir->ops[j].imm = c->ir->nops;
            lower_stmt(c, n->c3);
            c->ir->ops[j2].imm = c->ir->nops;
        } else {
            c->ir->ops[j].imm = c->ir->nops;
        }
        return 1;
    }
    case GN_FOR: {
        scope_push(c);
        if (n->c1) {
            if (n->c1->k == GN_DECL) lower_decl(c, n->c1);
            else lower_expr(c, n->c1);
        }
        int top = c->ir->nops;
        int jexit = -1;
        if (n->c2) {
            struct vref cd = lower_expr(c, n->c2);
            int ci = tinew(c);
            em(c, OP_F2B, 0xF, OT(ci), cd.o, O(0, 0, 0), O(0, 0, 0), 0);
            jexit = em(c, OP_JZ, 0, O(0, 0, 0), OT(ci), O(0, 0, 0), O(0, 0, 0), 0);
        }
        if (c->brkn < 24) { c->brk[c->brkn] = jexit >= 0 ? jexit : em(c, OP_JMP, 0, O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), 0); c->cont[c->brkn] = -1; c->brkn++; }
        int contslot = c->brkn - 1;
        lower_stmt(c, n->c4);
        int cjump = c->ir->nops;
        if (n->c3) lower_expr(c, n->c3);
        em(c, OP_JMP, 0, O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), top);
        if (jexit >= 0) c->ir->ops[jexit].imm = c->ir->nops;
        else c->ir->ops[c->brk[contslot]].imm = c->ir->nops;
        if (c->brk[contslot] >= 0 && c->ir->ops[c->brk[contslot]].op == OP_JMP && c->brk[contslot] != jexit)
            c->ir->ops[c->brk[contslot]].imm = c->ir->nops;
        c->brkn--;
        (void)cjump;
        scope_pop(c);
        return 1;
    }
    case GN_WHILE: {
        int top = c->ir->nops;
        struct vref cd = lower_expr(c, n->c1);
        int ci = tinew(c);
        em(c, OP_F2B, 0xF, OT(ci), cd.o, O(0, 0, 0), O(0, 0, 0), 0);
        int jexit = em(c, OP_JZ, 0, O(0, 0, 0), OT(ci), O(0, 0, 0), O(0, 0, 0), 0);
        if (c->brkn < 24) { c->brk[c->brkn] = jexit; c->cont[c->brkn] = top; c->brkn++; }
        lower_stmt(c, n->c2);
        em(c, OP_JMP, 0, O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), top);
        c->ir->ops[jexit].imm = c->ir->nops;
        c->brkn--;
        return 1;
    }
    case GN_DO: {
        int top = c->ir->nops;
        if (c->brkn < 24) { c->brk[c->brkn] = -1; c->cont[c->brkn] = top; c->brkn++; }
        lower_stmt(c, n->c1);
        struct vref cd = lower_expr(c, n->c2);
        int ci = tinew(c);
        em(c, OP_F2B, 0xF, OT(ci), cd.o, O(0, 0, 0), O(0, 0, 0), 0);
        int jback = em(c, OP_JNZ, 0, O(0, 0, 0), OT(ci), O(0, 0, 0), O(0, 0, 0), top);
        int end = c->ir->nops;
        if (c->brk[c->brkn - 1] < 0) c->brk[c->brkn - 1] = jback;   // (patched below)
        c->brk[c->brkn - 1] = em(c, OP_JMP, 0, O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), 0);
        c->ir->ops[c->brk[c->brkn - 1]].imm = end;
        (void)jback;
        c->brkn--;
        return 1;
    }
    case GN_RET: {
        int lab = c->retn > 0 ? c->retlab[c->retn - 1] : -1;
        if (n->c1) {
            struct vref v = lower_expr(c, n->c1);
            struct gstor* dst = &c->retdst[c->retn - 1];
            if (c->retn > 0 && dst->t.base != TB_VOID) {
                struct gtype want = dst->t;
                if (!gt_same(&v.t, &want)) {
                    if (v.t.dim == 1 && want.dim == 1 && !v.t.cols && !want.cols) conv_base(c, &v, want.base);
                }
                emit_store(c, dst, 0, -1, v.o, want.cols ? 4 : (want.dim ? want.dim : 1));
            }
        }
        if (lab >= 0) {
            int j = em(c, OP_JMP, 0, O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), -1);
            // recorded per inline level; lower_call_user patches these to the continuation
            if (c->retn > 0 && c->retn <= 24 && c->nretjmps[c->retn - 1] < 64)
                c->retjmps[c->retn - 1][c->nretjmps[c->retn - 1]++] = j;
        }
        else em(c, OP_RET, 0, O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), 0);
        return 1;
    }
    case GN_BREAK: {
        if (c->brkn > 0) {
            int j = em(c, OP_JMP, 0, O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), 0);
            c->brk[c->brkn - 1] = j;   // patched to loop end (for/while already resolved jexit form)
        }
        return 1;
    }
    case GN_CONT: {
        if (c->brkn > 0) em(c, OP_JMP, 0, O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), c->cont[c->brkn - 1]);
        return 1;
    }
    case GN_DISCARD: em(c, OP_DISCARD, 0, O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), 0); return 1;
    case GN_SWITCH: {
        struct vref s = lower_expr(c, n->c1);
        int matched = tnew(c);
        int zero = cnew(c, 0.0f);
        int one = cnew(c, 1.0f);
        em(c, OP_MOV, 0xF, OT(matched), OC(zero), O(0, 0, 0), O(0, 0, 0), 0);
        // case label comparisons
        int jumps[64], nj = 0;
        struct gnode* cases[64];
        int nc = 0;
        for (struct gnode* q = n->c2; q && nc < 64; q = q->next)
            if (q->k == GN_CASE) cases[nc++] = q;
        for (int i = 0; i < nc && nj < 64; i++) {
            if (!cases[i]->op) {
                struct vref cv = lower_expr(c, cases[i]->c1);
                struct vref eq = emit_bin(c, OP_FEQ, OP_IEQ, &s, &cv, 1);
                struct vref any = eq;
                if (eq.t.dim > 1) {
                    int r = tnew(c);
                    em(c, OP_FANY, 0xF, OT(r), eq.o, O(0, 0, 0), O(0, 0, 0), 0);
                    any.o = OT(r);
                    any.t = tbool();
                }
                // matched = matched || any
                em(c, OP_FMAX, 0xF, OT(matched), OT(matched), any.o, O(0, 0, 0), 0);
            } else {
                // default always matches when nothing else did
            }
        }
        // default: matched = matched || !anymatch  — track via a "hit" flag
        int hasdef = 0;
        for (int i = 0; i < nc; i++) if (cases[i]->op) hasdef = 1;
        if (hasdef) {
            int anyhit = tinew(c);
            em(c, OP_F2B, 0xF, OT(anyhit), OT(matched), O(0, 0, 0), O(0, 0, 0), 0);
            int jdef = em(c, OP_JNZ, 0, O(0, 0, 0), OT(anyhit), O(0, 0, 0), O(0, 0, 0), 0);
            em(c, OP_MOV, 0xF, OT(matched), OC(one), O(0, 0, 0), O(0, 0, 0), 0);
            jumps[nj++] = jdef;   // skip the "set matched" when already matched
            // note: the JNZ target is patched to AFTER the mov below
            c->ir->ops[jdef].imm = c->ir->nops;
        }
        // body: run once, gated by matched (break jumps to the end)
        int jend = em(c, OP_JMP, 0, O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), O(0, 0, 0), 0);   // patched to end (unconditional? no)
        // we need conditional entry: if !matched skip body
        int bodytest = tinew(c);
        em(c, OP_F2B, 0xF, OT(bodytest), OT(matched), O(0, 0, 0), O(0, 0, 0), 0);
        int jskip = em(c, OP_JZ, 0, O(0, 0, 0), OT(bodytest), O(0, 0, 0), O(0, 0, 0), 0);
        c->ir->ops[jend].op = OP_MOV;   // reuse slot as nop (wm 0 dst 0 harmless? make it a real nop)
        c->ir->ops[jend].op = OP_JMP;
        c->ir->ops[jend].imm = c->ir->nops;   // jump to next op = nop
        c->brk[c->brkn < 24 ? c->brkn : 23] = jskip;
        int sv = c->brkn;
        if (c->brkn < 24) { c->brk[c->brkn] = jskip; c->cont[c->brkn] = -1; c->brkn++; }
        for (struct gnode* q = n->c2; q; q = q->next)
            if (q->k != GN_CASE) lower_stmt(c, q);
        c->brkn = sv;
        c->ir->ops[jskip].imm = c->ir->nops;
        return 1;
    }
    case GN_INVOKE: case GN_PREC: case GN_STRUCTDEF: case GN_UNIT: return 1;
    }
    return 1;
}

// ---------------------------------------------------------------- link
static void ir_free(struct gl_ir* ir) {
    if (!ir) return;
    if (ir->ops) w_free(ir->ops);
    if (ir->consts) w_free(ir->consts);
    w_free(ir);
}

static void lctx_end_stage(struct lctx* c) {
    c->ir->nf = c->nf;
    c->ir->ni = c->ni;
}

int wgl_lower(struct gl_ast* va, struct gl_ast* fa, struct gl_prog* p, char* log, int logn) {
    memset(p, 0, offsetof(struct gl_prog, udata));
    // udata/idata zeroed below
    memset(p->udata, 0, sizeof p->udata);
    memset(p->idata, 0, sizeof p->idata);
    int uf = 0, ui = 0;
    struct gl_ir* vir = (struct gl_ir*)w_malloc(sizeof(struct gl_ir));
    struct gl_ir* fir = (struct gl_ir*)w_malloc(sizeof(struct gl_ir));
    if (!vir || !fir) { if (vir) w_free(vir); if (fir) w_free(fir); return 0; }
    memset(vir, 0, sizeof *vir);
    memset(fir, 0, sizeof *fir);
    p->vir = vir;
    p->fir = fir;

    struct lctx c;
    memset(&c, 0, sizeof c);
    c.puf = &uf;
    c.pui = &ui;
    c.prog = p;
    c.pos_reg = c.psize_reg = c.fdepth_reg = -1;

    // ---- vertex stage
    c.a = va;
    c.stage = 0;
    c.ir = vir;
    scope_push(&c);
    c.pos_reg = tnew(&c);
    c.psize_reg = tnew(&c);
    {
        struct gstor st;
        memset(&st, 0, sizeof st);
        st.t = tvec(TB_FLOAT, 4);
        st.space = WGS_TEMP;
        st.reg = c.pos_reg;
        st.idxreg = -1;
        st.iscale = 1;
        bind(&c, "gl_Position", st);
        memset(&st, 0, sizeof st);
        st.t = tfloat();
        st.space = WGS_TEMP;
        st.reg = c.psize_reg;
        st.idxreg = -1;          // no dynamic index (0 would index int register 0)
        st.iscale = 1;
        bind(&c, "gl_PointSize", st);
    }
    for (struct gnode* d = va->unit->c1; d; d = d->next) {
        if (d->k == GN_DECL) lower_decl(&c, d);
        else if (d->k == GN_INVOKE || d->k == GN_PREC) continue;
        // functions handled via ast->fns on call
    }
    // main()
    struct gl_fndecl* vmain = 0;
    for (int i = 0; i < va->nfns; i++)
        if (ir_streq(glsl_fn(va, i)->name, "main") && glsl_fn(va, i)->np == 0) vmain = glsl_fn(va, i);
    if (!vmain || !vmain->body) {
        if (log && logn) snprintf_k(log, logn, "vertex shader has no main()");
        ir_free(vir);
        ir_free(fir);
        return 0;
    }
    lower_stmt(&c, vmain->body);
    scope_pop(&c);
    lctx_end_stage(&c);
    if (va->nerrs) {
        if (log && logn) snprintf_k(log, logn, "vertex shader compile errors");
        ir_free(vir);
        ir_free(fir);
        return 0;
    }
    p->pos_reg = c.pos_reg;
    p->psize_reg = c.psize_reg;

    // ---- fragment stage
    c.a = fa;
    c.stage = 1;
    c.ir = fir;
    c.nf = 0;
    c.ni = 0;
    c.nfr = 0;
    c.frn = 0;
    scope_push(&c);
    // implicit gl_FragColor for 100
    if (fa->version == 100) {
        struct gstor st;
        memset(&st, 0, sizeof st);
        st.t = tvec(TB_FLOAT, 4);
        st.space = WGS_TEMP;
        st.reg = tnew(&c);
        st.idxreg = -1;
        st.iscale = 1;
        bind(&c, "gl_FragColor", st);
        c.color_out[0] = st.reg;
        c.ncolor = 1;
        memset(&st, 0, sizeof st);
        st.t = tfloat();
        st.space = WGS_TEMP;
        st.reg = tnew(&c);
        st.idxreg = -1;
        st.iscale = 1;
        bind(&c, "gl_FragDepth", st);
        c.fdepth_reg = st.reg;
    } else {
        struct gstor st;
        memset(&st, 0, sizeof st);
        st.t = tfloat();
        st.space = WGS_TEMP;
        st.reg = tnew(&c);
        st.idxreg = -1;
        st.iscale = 1;
        bind(&c, "gl_FragDepth", st);
        c.fdepth_reg = st.reg;
    }
    for (struct gnode* d = fa->unit->c1; d; d = d->next) {
        if (d->k == GN_DECL) lower_decl(&c, d);
        else if (d->k == GN_INVOKE || d->k == GN_PREC) continue;
    }
    struct gl_fndecl* fmain = 0;
    for (int i = 0; i < fa->nfns; i++)
        if (ir_streq(glsl_fn(fa, i)->name, "main") && glsl_fn(fa, i)->np == 0) fmain = glsl_fn(fa, i);
    if (!fmain || !fmain->body) {
        if (log && logn) snprintf_k(log, logn, "fragment shader has no main()");
        ir_free(vir);
        ir_free(fir);
        return 0;
    }
    lower_stmt(&c, fmain->body);
    scope_pop(&c);
    lctx_end_stage(&c);
    if (fa->nerrs) {
        if (log && logn) snprintf_k(log, logn, "fragment shader compile errors");
        ir_free(vir);
        ir_free(fir);
        return 0;
    }
    for (int i = 0; i < WGL_MAX_ATTS; i++) p->color_out[i] = c.color_out[i];
    p->ncolor = c.ncolor;
    p->fdepth_reg = c.fdepth_reg;
    p->writes_fragdepth = 0;
    for (int i = 0; i < fir->nops; i++)
        if (fir->ops[i].d.space == WGS_TEMP && fir->ops[i].d.reg == c.fdepth_reg && fir->ops[i].op != OP_MOV) p->writes_fragdepth = 1;
        else if (fir->ops[i].d.space == WGS_TEMP && fir->ops[i].d.reg == c.fdepth_reg) p->writes_fragdepth = 1;
    p->vslots = c.vslots;
    p->uf_n = uf;
    p->ui_n = ui;
    p->linked = 1;
    (void)log; (void)logn;
    return 1;
}

void wgl_prog_free(struct gl_prog* p) {
    if (p->vir) { ir_free(p->vir); p->vir = 0; }
    if (p->fir) { ir_free(p->fir); p->fir = 0; }
}
