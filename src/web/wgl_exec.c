// wgl_exec.c — the shader IR interpreter. Execution is per-lane with independent program
// counters (SPMD): quads of 4 fragments each run the same op stream with their own control
// flow, so divergent branches and discard behave correctly. Register files keep a lane
// dimension ([reg][comp][lane]) so a later 4-wide SSE2 JIT can reuse the layout; today the
// lanes execute one at a time (the uniform fast path and the JIT are the perf work).
//
// Fragment exec: the rasterizer preloads interpolated varyings (per lane), gl_FragCoord /
// gl_PointCoord / gl_FrontFacing, runs the program, and reads the color outputs, the written
// depth (if any) and the per-lane discard mask.
// Vertex exec: one invocation (nl = 1); the rasterizer preloads fetched attributes into the
// VARY space at WGL_VAR_BASE + location and reads gl_Position / gl_PointSize / varyings after.
#include "wgl.h"
#include "wgl_parse.h"

#define SWXYZ 0xE4
#define VAR_BASE 64

struct wgl_execs* wgl_exec_new(int nf, int ni, int nl) {
    struct wgl_execs* e = (struct wgl_execs*)w_malloc(sizeof(struct wgl_execs));
    if (!e) return 0;
    memset(e, 0, sizeof *e);
    e->nl = nl;
    e->nf = nf;
    e->ni = ni;
    if (nf > 0) {
        e->fr = (float*)w_malloc((size_t)nf * 4 * nl * sizeof(float));
        if (!e->fr) { w_free(e); return 0; }
    }
    if (ni > 0) {
        e->irr = (int*)w_malloc((size_t)ni * 4 * nl * sizeof(int));
        if (!e->irr) { w_free(e->fr); w_free(e); return 0; }
    }
    e->var = (float*)w_malloc((size_t)(VAR_BASE + WGL_MAX_ATTRIBS) * 4 * nl * sizeof(float));
    if (!e->var) { w_free(e->fr); w_free(e->irr); w_free(e); return 0; }
    return e;
}

void wgl_exec_free(struct wgl_execs* e) {
    if (!e) return;
    w_free(e->fr);
    w_free(e->irr);
    w_free(e->var);
    w_free(e);
}

// ---- operand access ------------------------------------------------------------------
static inline float rdf(struct wgl_execs* e, const gl_opnd* o, int comp, int lane) {
    int sw = (o->swiz >> (2 * comp)) & 3;
    int idx = o->reg;
    float v = 0;
    switch (o->space) {
    case WGS_TEMP: v = e->fr[((idx * 4) + sw) * e->nl + lane]; break;
    case WGS_UNI: v = e->udata[idx + sw]; break;
    case WGS_VARY: v = e->var[((idx * 4) + sw) * e->nl + lane]; break;
    case WGS_CONST: v = e->consts[idx + sw]; break;
    case WGS_UBOF: v = e->ubof[idx + sw]; break;
    case WGS_SPEC: v = e->sp[o->reg & 3][sw * e->nl + lane]; break;
    case WGS_UNII: v = (float)e->idata[idx + sw]; break;
    case WGS_UBOI: v = (float)e->uboi[idx + sw]; break;
    }
    if (o->idxreg != 255) {
        int ix = e->irr[(o->idxreg * 4) * e->nl + lane];
        switch (o->space) {
        case WGS_TEMP: v = e->fr[((idx + ix * o->iscale) * 4 + sw) * e->nl + lane]; break;
        case WGS_VARY: v = e->var[((idx + ix * o->iscale) * 4 + sw) * e->nl + lane]; break;
        case WGS_UNI: v = e->udata[idx + ix * o->iscale + sw]; break;
        case WGS_CONST: v = e->consts[idx + ix * o->iscale + sw]; break;
        case WGS_UBOF: v = e->ubof[idx + ix * o->iscale + sw]; break;
        case WGS_UNII: v = (float)e->idata[idx + ix * o->iscale + sw]; break;
        case WGS_UBOI: v = (float)e->uboi[idx + ix * o->iscale + sw]; break;
        }
    }
    if (o->flags & 1) v = fabsf(v);
    if (o->flags & 2) v = -v;
    return v;
}

static inline void wrf(struct wgl_execs* e, const gl_opnd* o, int comp, int lane, float v, int wm) {
    if (!(wm & (1 << comp))) return;
    int idx = o->reg;
    if (o->idxreg != 255) {
        int ix = e->irr[(o->idxreg * 4) * e->nl + lane];
        idx += ix * o->iscale;
    }
    switch (o->space) {
    case WGS_TEMP: e->fr[((idx * 4) + comp) * e->nl + lane] = v; break;
    case WGS_VARY: e->var[((idx * 4) + comp) * e->nl + lane] = v; break;
    case WGS_UBOF: ((float*)e->ubof)[idx + comp] = v; break;
    }
}

static inline int rdi(struct wgl_execs* e, const gl_opnd* o, int comp, int lane) {
    int sw = (o->swiz >> (2 * comp)) & 3;
    int idx = o->reg;
    int v = 0;
    switch (o->space) {
    case WGS_TEMP: v = e->irr[((idx * 4) + sw) * e->nl + lane]; break;
    case WGS_UNII: v = e->idata[idx + sw]; break;
    case WGS_UBOI: v = e->uboi[idx + sw]; break;
    case WGS_SPEC: if (o->reg == 3) v = e->spi[0]; else if (o->reg == 4) v = e->spi[1]; break;
    case WGS_UNI: v = (int)e->udata[idx + sw]; break;
    }
    if (o->idxreg != 255) {
        int ix = e->irr[(o->idxreg * 4) * e->nl + lane];
        switch (o->space) {
        case WGS_TEMP: v = e->irr[((idx + ix * o->iscale) * 4 + sw) * e->nl + lane]; break;
        case WGS_UNII: v = e->idata[idx + ix * o->iscale + sw]; break;
        case WGS_UBOI: v = e->uboi[idx + ix * o->iscale + sw]; break;
        }
    }
    if (o->flags & 1) v = v < 0 ? -v : v;
    if (o->flags & 2) v = -v;
    return v;
}

static inline void wri(struct wgl_execs* e, const gl_opnd* o, int comp, int lane, int v, int wm) {
    if (!(wm & (1 << comp))) return;
    int idx = o->reg;
    if (o->idxreg != 255) {
        int ix = e->irr[(o->idxreg * 4) * e->nl + lane];
        idx += ix * o->iscale;
    }
    switch (o->space) {
    case WGS_TEMP: e->irr[((idx * 4) + comp) * e->nl + lane] = v; break;
    case WGS_UBOI: ((int*)e->uboi)[idx + comp] = v; break;
    }
}

// gradient of a register across the quad (fragment only)
static inline float qddx(struct wgl_execs* e, const gl_opnd* o, int comp, int lane) {
    return rdf(e, o, comp, lane ^ 1) - rdf(e, o, comp, lane);
}
static inline float qddy(struct wgl_execs* e, const gl_opnd* o, int comp, int lane) {
    return rdf(e, o, comp, lane ^ 2) - rdf(e, o, comp, lane);
}

// execute one op for one lane. Returns the next pc, or -1 to use pc+1, or -2 for RET/halt.
static int exec_op(struct wgl_execs* e, const gl_irop* o, int lane) {
    int wm = o->wm;
    switch (o->op) {
    case OP_MOV: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, rdf(e, &o->a, c, lane), wm); break;
    case OP_FADD: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, rdf(e, &o->a, c, lane) + rdf(e, &o->b, c, lane), wm); break;
    case OP_FSUB: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, rdf(e, &o->a, c, lane) - rdf(e, &o->b, c, lane), wm); break;
    case OP_FMUL: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, rdf(e, &o->a, c, lane) * rdf(e, &o->b, c, lane), wm); break;
    case OP_FDIV: for (int c = 0; c < 4; c++) { float d2 = rdf(e, &o->b, c, lane); wrf(e, &o->d, c, lane, d2 ? rdf(e, &o->a, c, lane) / d2 : 0.0f, wm); } break;
    case OP_FRCP: for (int c = 0; c < 4; c++) { float d2 = rdf(e, &o->a, c, lane); wrf(e, &o->d, c, lane, d2 ? 1.0f / d2 : 0.0f, wm); } break;
    case OP_FRSQ: for (int c = 0; c < 4; c++) { float v = rdf(e, &o->a, c, lane); wrf(e, &o->d, c, lane, v > 0 ? 1.0f / sqrtf(v) : 0.0f, wm); } break;
    case OP_FSQRT: for (int c = 0; c < 4; c++) { float v = rdf(e, &o->a, c, lane); wrf(e, &o->d, c, lane, v > 0 ? sqrtf(v) : 0.0f, wm); } break;
    case OP_FMIN: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, fminf(rdf(e, &o->a, c, lane), rdf(e, &o->b, c, lane)), wm); break;
    case OP_FMAX: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, fmaxf(rdf(e, &o->a, c, lane), rdf(e, &o->b, c, lane)), wm); break;
    case OP_FSTEP: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, rdf(e, &o->a, c, lane) < rdf(e, &o->b, c, lane) ? 0.0f : 1.0f, wm); break;
    case OP_FSMOOTH: for (int c = 0; c < 4; c++) {
        float e0 = rdf(e, &o->a, c, lane), e1 = rdf(e, &o->b, c, lane), x = rdf(e, &o->c, c, lane);
        float t = e1 != e0 ? (x - e0) / (e1 - e0) : 0.0f;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        wrf(e, &o->d, c, lane, t * t * (3 - 2 * t), wm);
    } break;
    case OP_FMIX: for (int c = 0; c < 4; c++) {
        float a2 = rdf(e, &o->a, c, lane), b2 = rdf(e, &o->b, c, lane), t = rdf(e, &o->c, c, lane);
        wrf(e, &o->d, c, lane, a2 + (b2 - a2) * t, wm);
    } break;
    case OP_FMIXI: for (int c = 0; c < 4; c++) {
        float a2 = rdf(e, &o->a, c, lane), b2 = rdf(e, &o->b, c, lane);
        wrf(e, &o->d, c, lane, rdi(e, &o->c, c, lane) ? b2 : a2, wm);
    } break;
    case OP_FCLAMP: for (int c = 0; c < 4; c++) {
        float v = rdf(e, &o->a, c, lane), lo = rdf(e, &o->b, c, lane), hi = rdf(e, &o->c, c, lane);
        wrf(e, &o->d, c, lane, v < lo ? lo : v > hi ? hi : v, wm);
    } break;
    case OP_FSAT: for (int c = 0; c < 4; c++) { float v = rdf(e, &o->a, c, lane); wrf(e, &o->d, c, lane, v < 0 ? 0 : v > 1 ? 1 : v, wm); } break;
    case OP_FFLOOR: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, floorf(rdf(e, &o->a, c, lane)), wm); break;
    case OP_FCEIL: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, ceilf(rdf(e, &o->a, c, lane)), wm); break;
    case OP_FFRACT: for (int c = 0; c < 4; c++) { float v = rdf(e, &o->a, c, lane); wrf(e, &o->d, c, lane, v - floorf(v), wm); } break;
    case OP_FMOD: for (int c = 0; c < 4; c++) {
        float x = rdf(e, &o->a, c, lane), y = rdf(e, &o->b, c, lane);
        wrf(e, &o->d, c, lane, y ? x - y * floorf(x / y) : 0.0f, wm);
    } break;
    case OP_FABS: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, fabsf(rdf(e, &o->a, c, lane)), wm); break;
    case OP_FNEG: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, -rdf(e, &o->a, c, lane), wm); break;
    case OP_FPOW: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, powf(rdf(e, &o->a, c, lane), rdf(e, &o->b, c, lane)), wm); break;
    case OP_FEXP: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, expf(rdf(e, &o->a, c, lane)), wm); break;
    case OP_FLOG: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, logf(rdf(e, &o->a, c, lane)), wm); break;
    case OP_FEXP2: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, exp2f(rdf(e, &o->a, c, lane)), wm); break;
    case OP_FLOG2: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, log2f(rdf(e, &o->a, c, lane)), wm); break;
    case OP_FSIN: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, sinf(rdf(e, &o->a, c, lane)), wm); break;
    case OP_FCOS: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, cosf(rdf(e, &o->a, c, lane)), wm); break;
    case OP_FTAN: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, tanf(rdf(e, &o->a, c, lane)), wm); break;
    case OP_FASIN: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, asinf(rdf(e, &o->a, c, lane)), wm); break;
    case OP_FACOS: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, acosf(rdf(e, &o->a, c, lane)), wm); break;
    case OP_FATAN: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, atanf(rdf(e, &o->a, c, lane)), wm); break;
    case OP_FATAN2: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, atan2f(rdf(e, &o->a, c, lane), rdf(e, &o->b, c, lane)), wm); break;
    case OP_FLT: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, rdf(e, &o->a, c, lane) < rdf(e, &o->b, c, lane) ? 1.0f : 0.0f, wm); break;
    case OP_FGT: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, rdf(e, &o->a, c, lane) > rdf(e, &o->b, c, lane) ? 1.0f : 0.0f, wm); break;
    case OP_FLE: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, rdf(e, &o->a, c, lane) <= rdf(e, &o->b, c, lane) ? 1.0f : 0.0f, wm); break;
    case OP_FGE: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, rdf(e, &o->a, c, lane) >= rdf(e, &o->b, c, lane) ? 1.0f : 0.0f, wm); break;
    case OP_FEQ: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, rdf(e, &o->a, c, lane) == rdf(e, &o->b, c, lane) ? 1.0f : 0.0f, wm); break;
    case OP_FNE: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, rdf(e, &o->a, c, lane) != rdf(e, &o->b, c, lane) ? 1.0f : 0.0f, wm); break;
    case OP_FNOT: case OP_FNOTV: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, rdf(e, &o->a, c, lane) != 0 ? 0.0f : 1.0f, wm); break;
    case OP_FDP: {
        int n = o->imm ? o->imm : 4;
        if (n > 4) n = 4;
        for (int c = 0; c < 4; c++) {
            float acc = 0;
            for (int k = 0; k < n; k++) acc += rdf(e, &o->a, k, lane) * rdf(e, &o->b, k, lane);
            wrf(e, &o->d, c, lane, acc, wm);
        }
        break;
    }
    case OP_FANY: {
        float v = 0;
        for (int c = 0; c < 4; c++) if (rdf(e, &o->a, c, lane) != 0) { v = 1; break; }
        for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, v, wm);
        break;
    }
    case OP_FALL: {
        float v = 1;
        for (int c = 0; c < 4; c++) if (rdf(e, &o->a, c, lane) == 0) { v = 0; break; }
        for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, v, wm);
        break;
    }
    case OP_FCROSS: {
        float ax = rdf(e, &o->a, 0, lane), ay = rdf(e, &o->a, 1, lane), az = rdf(e, &o->a, 2, lane);
        float bx = rdf(e, &o->b, 0, lane), by = rdf(e, &o->b, 1, lane), bz = rdf(e, &o->b, 2, lane);
        wrf(e, &o->d, 0, lane, ay * bz - az * by, wm);
        wrf(e, &o->d, 1, lane, az * bx - ax * bz, wm);
        wrf(e, &o->d, 2, lane, ax * by - ay * bx, wm);
        break;
    }
    case OP_FNORMI: {
        int n = o->imm ? o->imm : 3;
        if (n > 4) n = 4;
        float acc = 0;
        for (int k = 0; k < n; k++) { float v = rdf(e, &o->a, k, lane); acc += v * v; }
        acc = acc > 0 ? 1.0f / sqrtf(acc) : 0.0f;
        for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, c < n ? rdf(e, &o->a, c, lane) * acc : 0.0f, wm);
        break;
    }
    case OP_FREFLECT: {
        int n = o->imm ? o->imm : 3;
        float d2 = 0;
        for (int k = 0; k < n; k++) d2 += rdf(e, &o->a, k, lane) * rdf(e, &o->b, k, lane);
        d2 *= 2;
        for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, c < n ? rdf(e, &o->a, c, lane) - d2 * rdf(e, &o->b, c, lane) : 0.0f, wm);
        break;
    }
    case OP_FREFRACT: {
        int n = o->imm ? o->imm : 3;
        float eta = rdf(e, &o->c, 0, lane);
        float d2 = 0;
        for (int k = 0; k < n; k++) d2 += rdf(e, &o->a, k, lane) * rdf(e, &o->a, k, lane);
        float dn = 0;
        for (int k = 0; k < n; k++) dn += rdf(e, &o->a, k, lane) * rdf(e, &o->b, k, lane);
        float k2 = 1 - eta * eta * (1 - dn * dn / (d2 ? d2 : 1));
        for (int c = 0; c < 4; c++) {
            float v = 0;
            if (k2 < 0) v = 0;
            else v = eta * rdf(e, &o->a, c, lane) - (eta * dn / (d2 ? sqrtf(d2) : 1) + sqrtf(k2)) * rdf(e, &o->b, c, lane);
            wrf(e, &o->d, c, lane, c < n ? v : 0.0f, wm);
        }
        break;
    }
    case OP_FFACE: {
        int n = o->imm ? o->imm : 3;
        float d2 = 0;
        for (int k = 0; k < n; k++) d2 += rdf(e, &o->b, k, lane) * rdf(e, &o->c, k, lane);
        for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, c < n ? (d2 < 0 ? rdf(e, &o->a, c, lane) : -rdf(e, &o->a, c, lane)) : 0.0f, wm);
        break;
    }
    case OP_F2I: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, (int)truncf(rdf(e, &o->a, c, lane)), wm); break;
    case OP_F2U: for (int c = 0; c < 4; c++) { float v = rdf(e, &o->a, c, lane); wri(e, &o->d, c, lane, v < 0 ? 0 : (int)v, wm); } break;
    case OP_I2F: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, (float)rdi(e, &o->a, c, lane), wm); break;
    case OP_U2F: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, 0, 0), wrf(e, &o->d, c, lane, (float)(unsigned)rdi(e, &o->a, c, lane), wm); break;
    case OP_B2F: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, rdi(e, &o->a, c, lane) ? 1.0f : 0.0f, wm); break;
    case OP_F2B: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, rdf(e, &o->a, c, lane) != 0 ? 1 : 0, wm); break;
    case OP_IADD: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, rdi(e, &o->a, c, lane) + rdi(e, &o->b, c, lane), wm); break;
    case OP_ISUB: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, rdi(e, &o->a, c, lane) - rdi(e, &o->b, c, lane), wm); break;
    case OP_IMUL: case OP_UMUL: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, rdi(e, &o->a, c, lane) * rdi(e, &o->b, c, lane), wm); break;
    case OP_IDIV: for (int c = 0; c < 4; c++) { int d2 = rdi(e, &o->b, c, lane); wri(e, &o->d, c, lane, d2 ? rdi(e, &o->a, c, lane) / d2 : 0, wm); } break;
    case OP_UDIV: for (int c = 0; c < 4; c++) { unsigned d2 = (unsigned)rdi(e, &o->b, c, lane); wri(e, &o->d, c, lane, d2 ? (int)((unsigned)rdi(e, &o->a, c, lane) / d2) : 0, wm); } break;
    case OP_IMOD: for (int c = 0; c < 4; c++) { int d2 = rdi(e, &o->b, c, lane); wri(e, &o->d, c, lane, d2 ? rdi(e, &o->a, c, lane) % d2 : 0, wm); } break;
    case OP_IAND: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, rdi(e, &o->a, c, lane) & rdi(e, &o->b, c, lane), wm); break;
    case OP_IOR: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, rdi(e, &o->a, c, lane) | rdi(e, &o->b, c, lane), wm); break;
    case OP_IXOR: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, rdi(e, &o->a, c, lane) ^ rdi(e, &o->b, c, lane), wm); break;
    case OP_INOT: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, ~rdi(e, &o->a, c, lane), wm); break;
    case OP_ISHL: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, (int)((unsigned)rdi(e, &o->a, c, lane) << (rdi(e, &o->b, c, lane) & 31)), wm); break;
    case OP_ISHR: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, rdi(e, &o->a, c, lane) >> (rdi(e, &o->b, c, lane) & 31), wm); break;
    case OP_INEG: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, -rdi(e, &o->a, c, lane), wm); break;
    case OP_ILT: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, rdi(e, &o->a, c, lane) < rdi(e, &o->b, c, lane) ? 1 : 0, wm); break;
    case OP_IGT: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, rdi(e, &o->a, c, lane) > rdi(e, &o->b, c, lane) ? 1 : 0, wm); break;
    case OP_ILE: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, rdi(e, &o->a, c, lane) <= rdi(e, &o->b, c, lane) ? 1 : 0, wm); break;
    case OP_IGE: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, rdi(e, &o->a, c, lane) >= rdi(e, &o->b, c, lane) ? 1 : 0, wm); break;
    case OP_IEQ: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, rdi(e, &o->a, c, lane) == rdi(e, &o->b, c, lane) ? 1 : 0, wm); break;
    case OP_INE: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, rdi(e, &o->a, c, lane) != rdi(e, &o->b, c, lane) ? 1 : 0, wm); break;
    case OP_ULT: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, (unsigned)rdi(e, &o->a, c, lane) < (unsigned)rdi(e, &o->b, c, lane) ? 1 : 0, wm); break;
    case OP_UGT: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, (unsigned)rdi(e, &o->a, c, lane) > (unsigned)rdi(e, &o->b, c, lane) ? 1 : 0, wm); break;
    case OP_ULE: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, (unsigned)rdi(e, &o->a, c, lane) <= (unsigned)rdi(e, &o->b, c, lane) ? 1 : 0, wm); break;
    case OP_UGE: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, (unsigned)rdi(e, &o->a, c, lane) >= (unsigned)rdi(e, &o->b, c, lane) ? 1 : 0, wm); break;
    case OP_UEQ: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, (unsigned)rdi(e, &o->a, c, lane) == (unsigned)rdi(e, &o->b, c, lane) ? 1 : 0, wm); break;
    case OP_UNE: for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, (unsigned)rdi(e, &o->a, c, lane) != (unsigned)rdi(e, &o->b, c, lane) ? 1 : 0, wm); break;
    case OP_UMIN: for (int c = 0; c < 4; c++) { unsigned a2 = (unsigned)rdi(e, &o->a, c, lane), b2 = (unsigned)rdi(e, &o->b, c, lane); wri(e, &o->d, c, lane, (int)(a2 < b2 ? a2 : b2), wm); } break;
    case OP_UMAX: for (int c = 0; c < 4; c++) { unsigned a2 = (unsigned)rdi(e, &o->a, c, lane), b2 = (unsigned)rdi(e, &o->b, c, lane); wri(e, &o->d, c, lane, (int)(a2 > b2 ? a2 : b2), wm); } break;
    case OP_IMIN: for (int c = 0; c < 4; c++) { int a2 = rdi(e, &o->a, c, lane), b2 = rdi(e, &o->b, c, lane); wri(e, &o->d, c, lane, a2 < b2 ? a2 : b2, wm); } break;
    case OP_IMAX: for (int c = 0; c < 4; c++) { int a2 = rdi(e, &o->a, c, lane), b2 = rdi(e, &o->b, c, lane); wri(e, &o->d, c, lane, a2 > b2 ? a2 : b2, wm); } break;
    case OP_ICLAMP: for (int c = 0; c < 4; c++) {
        int v = rdi(e, &o->a, c, lane), lo = rdi(e, &o->b, c, lane), hi = rdi(e, &o->c, c, lane);
        wri(e, &o->d, c, lane, v < lo ? lo : v > hi ? hi : v, wm);
    } break;
    case OP_IABS: for (int c = 0; c < 4; c++) { int v = rdi(e, &o->a, c, lane); wri(e, &o->d, c, lane, v < 0 ? -v : v, wm); } break;
    case OP_ISIGN: for (int c = 0; c < 4; c++) { int v = rdi(e, &o->a, c, lane); wri(e, &o->d, c, lane, v > 0 ? 1 : v < 0 ? -1 : 0, wm); } break;
    case OP_SEL: {
        int cond = rdi(e, &o->c, 0, lane);
        for (int c = 0; c < 4; c++) {
            float v = cond ? rdf(e, &o->b, c, lane) : rdf(e, &o->a, c, lane);
            wrf(e, &o->d, c, lane, v, wm);
        }
        break;
    }
    case OP_SELI: {
        int cond = rdi(e, &o->c, 0, lane);
        for (int c = 0; c < 4; c++) {
            int v = cond ? rdi(e, &o->b, c, lane) : rdi(e, &o->a, c, lane);
            wri(e, &o->d, c, lane, v, wm);
        }
        break;
    }
    case OP_LANE: {
        int i2 = rdi(e, &o->b, 0, lane);
        if (i2 < 0) i2 = 0;
        if (i2 > 3) i2 = 3;
        float v = rdf(e, &o->a, i2, lane);
        for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, v, wm);
        break;
    }
    case OP_SETLANE: {
        int i2 = rdi(e, &o->b, 0, lane);
        if (i2 < 0) i2 = 0;
        if (i2 > 3) i2 = 3;
        wrf(e, &o->d, i2, lane, rdf(e, &o->a, 0, lane), 0xF);
        break;
    }
    case OP_COLX: {
        int i2 = rdi(e, &o->b, 0, lane);
        int grp = o->a.space == WGS_TEMP ? 1 : 4;
        gl_opnd col = o->a;
        col.reg = (uint16_t)(o->a.reg + i2 * grp);
        col.idxreg = 255;
        for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, rdf(e, &col, c, lane), wm);
        break;
    }
    case OP_SETCOL: {
        int i2 = rdi(e, &o->b, 0, lane);
        int grp = o->d.space == WGS_TEMP ? 1 : 4;
        for (int c = 0; c < 4; c++) {
            gl_opnd dd = o->d;
            dd.reg = (uint16_t)(o->d.reg + i2 * grp);
            wrf(e, &dd, c, lane, rdf(e, &o->a, c, lane), wm);
        }
        break;
    }
    case OP_DDX: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, qddx(e, &o->a, c, lane), wm); break;
    case OP_DDY: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, qddy(e, &o->a, c, lane), wm); break;
    case OP_FWID: for (int c = 0; c < 4; c++) {
        float dx = fabsf(qddx(e, &o->a, c, lane)), dy = fabsf(qddy(e, &o->a, c, lane));
        wrf(e, &o->d, c, lane, dx > dy ? dx : dy, wm);
    } break;
    case OP_FISNAN: for (int c = 0; c < 4; c++) { float v = rdf(e, &o->a, c, lane); wrf(e, &o->d, c, lane, v != v ? 1.0f : 0.0f, wm); } break;
    case OP_FISINF: for (int c = 0; c < 4; c++) { float v = rdf(e, &o->a, c, lane); wrf(e, &o->d, c, lane, v == v && v * 2 == v && v != 0 ? 1.0f : 0.0f, wm); } break;
    case OP_FRND: for (int c = 0; c < 4; c++) { float v = rdf(e, &o->a, c, lane); wrf(e, &o->d, c, lane, floorf(v + 0.5f), wm); } break;
    case OP_FTRUNC: for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, truncf(rdf(e, &o->a, c, lane)), wm); break;
    case OP_DETM: {
        float m[4][4];
        int n = o->imm;
        int grp = o->a.space == WGS_TEMP ? 1 : 4;
        for (int j = 0; j < n; j++)
            for (int i = 0; i < n; i++) {
                gl_opnd col = o->a;
                col.reg = (uint16_t)(o->a.reg + j * grp);
                col.idxreg = 255;
                m[j][i] = rdf(e, &col, i, lane);
            }
        float det = 0;
        if (n == 2) det = m[0][0] * m[1][1] - m[0][1] * m[1][0];
        else if (n == 3) det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
                             - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
                             + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
        else if (n == 4) {
            // cofactor expansion over row 0
            float s[3][3];
            #define M3(nr, nc) s[(nr)][(nc)]
            for (int k = 0; k < 4; k++) {
                int sr = 0;
                for (int i2 = 1; i2 < 4; i2++) {
                    int sc = 0;
                    for (int j2 = 0; j2 < 4; j2++) {
                        if (j2 == k) continue;
                        M3(sr, sc++) = m[i2][j2];
                    }
                    sr++;
                }
                float d3 = M3(0,0) * (M3(1,1) * M3(2,2) - M3(1,2) * M3(2,1))
                         - M3(0,1) * (M3(1,0) * M3(2,2) - M3(1,2) * M3(2,0))
                         + M3(0,2) * (M3(1,0) * M3(2,1) - M3(1,1) * M3(2,0));
                det += (k & 1 ? -1.0f : 1.0f) * m[0][k] * d3;
            }
            #undef M3
        }
        for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, det, wm);
        break;
    }
    case OP_INVM: {
        float m[4][4], inv[4][4];
        int n = o->imm;
        int grp = o->a.space == WGS_TEMP ? 1 : 4;
        for (int j = 0; j < n; j++)
            for (int i = 0; i < n; i++) {
                gl_opnd col = o->a;
                col.reg = (uint16_t)(o->a.reg + j * grp);
                col.idxreg = 255;
                m[j][i] = rdf(e, &col, i, lane);
            }
        if (n == 2) {
            float det = m[0][0] * m[1][1] - m[0][1] * m[1][0];
            float id2 = det ? 1.0f / det : 0;
            inv[0][0] = m[1][1] * id2; inv[0][1] = -m[0][1] * id2;
            inv[1][0] = -m[1][0] * id2; inv[1][1] = m[0][0] * id2;
        } else if (n == 3) {
            float a2 = m[0][0], b2 = m[0][1], c2 = m[0][2];
            float d2 = m[1][0], e2 = m[1][1], f2 = m[1][2];
            float g2 = m[2][0], h2 = m[2][1], i2 = m[2][2];
            float det = a2 * (e2 * i2 - f2 * h2) - b2 * (d2 * i2 - f2 * g2) + c2 * (d2 * h2 - e2 * g2);
            float id2 = det ? 1.0f / det : 0;
            inv[0][0] = (e2 * i2 - f2 * h2) * id2; inv[0][1] = (c2 * h2 - b2 * i2) * id2; inv[0][2] = (b2 * f2 - c2 * e2) * id2;
            inv[1][0] = (f2 * g2 - d2 * i2) * id2; inv[1][1] = (a2 * i2 - c2 * g2) * id2; inv[1][2] = (c2 * d2 - a2 * f2) * id2;
            inv[2][0] = (d2 * h2 - e2 * g2) * id2; inv[2][1] = (b2 * g2 - a2 * h2) * id2; inv[2][2] = (a2 * e2 - b2 * d2) * id2;
        } else if (n == 4) {
            // Gauss-Jordan with partial pivoting
            float a2[4][8];
            for (int i2 = 0; i2 < 4; i2++)
                for (int j2 = 0; j2 < 4; j2++) { a2[i2][j2] = m[i2][j2]; a2[i2][4 + j2] = i2 == j2 ? 1 : 0; }
            for (int col2 = 0; col2 < 4; col2++) {
                int piv = col2;
                for (int r2 = col2 + 1; r2 < 4; r2++)
                    if (fabsf(a2[r2][col2]) > fabsf(a2[piv][col2])) piv = r2;
                if (fabsf(a2[piv][col2]) < 1e-20f) continue;
                if (piv != col2)
                    for (int j2 = 0; j2 < 8; j2++) { float t = a2[col2][j2]; a2[col2][j2] = a2[piv][j2]; a2[piv][j2] = t; }
                float d2 = a2[col2][col2];
                for (int j2 = 0; j2 < 8; j2++) a2[col2][j2] /= d2;
                for (int r2 = 0; r2 < 4; r2++) {
                    if (r2 == col2) continue;
                    float f2 = a2[r2][col2];
                    if (f2 == 0) continue;
                    for (int j2 = 0; j2 < 8; j2++) a2[r2][j2] -= f2 * a2[col2][j2];
                }
            }
            for (int i2 = 0; i2 < 4; i2++)
                for (int j2 = 0; j2 < 4; j2++) inv[j2][i2] = a2[i2][4 + j2];   // inverse columns
        } else {
            for (int i2 = 0; i2 < 4; i2++) for (int j2 = 0; j2 < 4; j2++) inv[i2][j2] = i2 == j2 ? 1 : 0;
        }
        for (int j = 0; j < n; j++)
            for (int i = 0; i < n; i++) {
                gl_opnd dd = o->d;
                dd.reg = (uint16_t)(o->d.reg + j * (o->d.space == WGS_TEMP ? 1 : 4));
                dd.idxreg = 255;
                wrf(e, &dd, i, lane, inv[j][i], wm);
            }
        break;
    }
    case OP_JMP: return o->imm;
    case OP_JZ: return rdi(e, &o->a, 0, lane) == 0 ? o->imm : -1;
    case OP_JNZ: return rdi(e, &o->a, 0, lane) != 0 ? o->imm : -1;
    case OP_RET: return -2;
    case OP_DISCARD: e->disc[lane] = 1; break;
    case OP_TEX2D: case OP_TEX3D: case OP_TEXARR: case OP_TEXCUBE:
    case OP_TEX2DSH: case OP_TEXCUBESH: case OP_TEXARRSH:
    case OP_TEX2DLOD: case OP_TEX3DLOD: case OP_TEXARRLOD: case OP_TEXCUBELOD:
    case OP_TEX2DBIAS: case OP_TEX3DBIAS: case OP_TEXARRBIAS: case OP_TEXCUBEBIAS:
    case OP_TEX2DGRAD: case OP_TEX3DGRAD: case OP_TEXARRGRAD: case OP_TEXCUBEGRAD:
    case OP_FETCH2D: case OP_FETCH3D: case OP_FETCHARR: case OP_FETCHCUBE: case OP_FETCH2DLOD: case OP_FETCHARRLOD:
    case OP_TEXSIZE: case OP_QUERYLOD: {
        struct wgl_samplereq q;
        memset(&q, 0, sizeof q);
        int simp = o->imm & 0xFFFF;
        gl_opnd sop;
        memset(&sop, 0, sizeof sop);
        sop.space = WGS_UNII;
        sop.reg = (uint16_t)simp;
        sop.swiz = SWXYZ;
        sop.idxreg = 255;
        sop.iscale = 1;
        int unit = rdi(e, &sop, 0, lane);
        if (unit < 0) unit = 0;
        if (unit >= WGL_MAX_TEX_UNITS) unit = WGL_MAX_TEX_UNITS - 1;
        q.tex = e->tex[unit];
        q.samp = e->samp[unit];
        for (int c = 0; c < 4; c++) q.coord[c] = rdf(e, &o->a, c, lane);
        int opv = o->op;
        if (opv == OP_TEXSIZE) {
            if (!q.tex) { for (int c = 0; c < 4; c++) wri(e, &o->d, c, lane, 0, wm); break; }
            q.target = 0;
            q.variant = 12;
            q.lod = (float)rdi(e, &o->a, 0, lane);
            wgl_tex_sample(&q);
            wri(e, &o->d, 0, lane, (int)q.out[0], wm);
            wri(e, &o->d, 1, lane, (int)q.out[1], wm);
            wri(e, &o->d, 2, lane, (int)q.out[2], wm);
            break;
        }
        if (!q.tex) { for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, 0, wm); break; }
        switch (opv) {
        case OP_TEX2D: q.target = 0; q.variant = 0; break;
        case OP_TEX3D: q.target = 1; q.variant = 0; break;
        case OP_TEXARR: q.target = 2; q.variant = 0; break;
        case OP_TEXCUBE: q.target = 3; q.variant = 0; break;
        case OP_TEX2DSH: q.target = 0; q.variant = 4; break;
        case OP_TEXCUBESH: q.target = 3; q.variant = 4; break;
        case OP_TEXARRSH: q.target = 2; q.variant = 4; break;
        case OP_TEX2DLOD: q.target = 0; q.variant = 1; break;
        case OP_TEX3DLOD: q.target = 1; q.variant = 1; break;
        case OP_TEXARRLOD: q.target = 2; q.variant = 1; break;
        case OP_TEXCUBELOD: q.target = 3; q.variant = 1; break;
        case OP_TEX2DBIAS: q.target = 0; q.variant = 3; break;
        case OP_TEX3DBIAS: q.target = 1; q.variant = 3; break;
        case OP_TEXARRBIAS: q.target = 2; q.variant = 3; break;
        case OP_TEXCUBEBIAS: q.target = 3; q.variant = 3; break;
        case OP_TEX2DGRAD: case OP_TEX3DGRAD: case OP_TEXARRGRAD: case OP_TEXCUBEGRAD:
            q.variant = 2;
            q.target = opv == OP_TEX2DGRAD ? 0 : opv == OP_TEX3DGRAD ? 1 : opv == OP_TEXARRGRAD ? 2 : 3;
            for (int c = 0; c < 4; c++) { q.dx[c] = rdf(e, &o->b, c, lane); q.dy[c] = rdf(e, &o->c, c, lane); }
            break;
        case OP_FETCH2D: q.target = 0; q.variant = 10; break;
        case OP_FETCH3D: q.target = 1; q.variant = 10; break;
        case OP_FETCHARR: q.target = 2; q.variant = 10; break;
        case OP_FETCHCUBE: q.target = 3; q.variant = 10; break;
        case OP_FETCH2DLOD: q.target = 0; q.variant = 11; break;
        case OP_FETCHARRLOD: q.target = 2; q.variant = 11; break;
        }
        if (q.variant == 0) {
            // implicit lod: quad gradients of the coordinate
            for (int c = 0; c < 4; c++) { q.dx[c] = qddx(e, &o->a, c, lane); q.dy[c] = qddy(e, &o->a, c, lane); }
        } else if (q.variant == 1 || q.variant == 3 || q.variant == 10 || q.variant == 11) {
            q.lod = rdf(e, &o->b, 0, lane);
        }
        q.off[0] = (o->imm >> 16) & 15;
        q.off[1] = (o->imm >> 20) & 15;
        q.off[2] = (o->imm >> 24) & 15;
        if (q.off[0] > 7) q.off[0] -= 16;
        if (q.off[1] > 7) q.off[1] -= 16;
        if (q.off[2] > 7) q.off[2] -= 16;
        wgl_tex_sample(&q);
        for (int c = 0; c < 4; c++) wrf(e, &o->d, c, lane, q.out[c], wm);
        break;
    }
    default: break;
    }
    return -1;
}

// ---- drivers ---------------------------------------------------------------------------
// run a full program for one invocation set; returns 1 when all lanes halted
static void run_stream(struct wgl_execs* e, struct gl_ir* ir, int* pc4) {
    int nops = ir->nops;
    for (;;) {
        int any = 0;
        for (int l = 0; l < e->nl; l++)
            if (pc4[l] >= 0 && pc4[l] < nops) { any = 1; break; }
        if (!any) return;
        // execute the minimum pc group
        int target = -1;
        for (int l = 0; l < e->nl; l++)
            if (pc4[l] >= 0 && pc4[l] < nops && (target < 0 || pc4[l] < target)) target = pc4[l];
        for (int l = 0; l < e->nl; l++) {
            if (pc4[l] != target) continue;
            const gl_irop* o = &ir->ops[target];
            int nx = exec_op(e, o, l);
            pc4[l] = nx >= 0 ? nx : (nx == -2 ? nops : target + 1);
        }
    }
}

void wgl_vs_run(struct gl_prog* p, struct wgl_execs* e, const float* udata, const int* idata,
                const float* ubof, const int* uboi, float* out_pos, float* out_psize) {
    e->nl = 1;
    e->p = p;
    e->udata = udata;
    e->idata = idata;
    e->ubof = ubof;
    e->uboi = uboi;
    e->consts = p->vir->consts;
    e->disc[0] = 0;
    int pc = 0;
    run_stream(e, p->vir, &pc);
    // results: position from pos_reg, point size, varyings stay in var[]
    for (int c = 0; c < 4; c++) out_pos[c] = e->fr[(p->pos_reg * 4 + c) * e->nl];
    *out_psize = e->fr[(p->psize_reg * 4) * e->nl];
}

void wgl_fs_run(struct gl_prog* p, struct wgl_execs* e, const float* udata, const int* idata,
                const float* ubof, const int* uboi,
                const float* fc, const float* pcd, int frontfacing,
                float* out_color, float* out_depth, int* depth_written, int* any_disc) {
    e->nl = 4;   // fragment quads always run 4 lanes
    e->p = p;
    e->udata = udata;
    e->idata = idata;
    e->ubof = ubof;
    e->uboi = uboi;
    e->consts = p->fir->consts;
    // the rasterizer hands fc/pcd lane-major (fc[lane*4 + component]); the SPEC registers
    // are component-major (sp[which][component*nl + lane], see the WGS_SPEC fetch above)
    for (int l = 0; l < 4; l++) {
        for (int c = 0; c < 4; c++) e->sp[0][c * 4 + l] = fc[l * 4 + c];
        for (int c = 0; c < 2; c++) e->sp[1][c * 4 + l] = pcd[l * 4 + c];
        e->sp[2][0 * 4 + l] = frontfacing ? 1.0f : 0.0f;
        e->disc[l] = 0;
    }
    int pc4[4] = { 0, 0, 0, 0 };
    run_stream(e, p->fir, pc4);
    for (int att = 0; att < WGL_MAX_ATTS; att++) {
        if (p->color_out[att] < 0) continue;
        for (int l = 0; l < 4; l++)
            for (int c = 0; c < 4; c++)
                out_color[(att * 4 + l) * 4 + c] = e->fr[(p->color_out[att] * 4 + c) * 4 + l];
    }
    *depth_written = 0;
    if (p->fdepth_reg >= 0) {
        // did the shader write gl_FragDepth? we cannot know statically; treat a nonzero-reg
        // equal to the fragcoord w default as unwritten — instead the caller passes the
        // interpolated depth and we always take the register (shaders that never write it
        // leave 0 which would be wrong) — so: only when the shader declared gl_FragDepth
        // writes do we use it; declared-but-unwritten writes 0s, which is the shader's bug.
        *depth_written = 1;
        for (int l = 0; l < 4; l++) out_depth[l] = e->fr[(p->fdepth_reg * 4) * 4 + l];
    }
    *any_disc = e->disc[0] | e->disc[1] | e->disc[2] | e->disc[3];
}
