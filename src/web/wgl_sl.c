// wgl_sl.c — GLSL ES front end for the software GL engine: a real preprocessor (object and
// function-like #define, #if/#ifdef with expression evaluation, #extension/#version/#error),
// lexer and recursive-descent parser covering the GLSL ES 1.00 and 3.00 grammars, producing the
// AST of wgl_parse.h. Stage-dependent semantics (attribute vs in, varying vs out) are resolved by
// wgl_ir.c, which knows which stage it is lowering.
#include "wgl_parse.h"

// ---------------------------------------------------------------- small utils
static int sl_str_eq(const char* a, const char* b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static void* sl_alloc(struct gl_ast* a, size_t n) { void* p = w_malloc(n); if (p) memset(p, 0, n); else a->nerrs++; return p; }

static void sl_err(struct gl_ast* a, int line, const char* msg) {
    a->nerrs++;
    if (!a->log[0]) {
        size_t l = 0;
        const char* p = "line ";
        while (*p && l < sizeof a->log - 2) a->log[l++] = *p++;
        char num[16]; int v = line, i = 15; num[i] = 0;
        do { num[--i] = (char)('0' + v % 10); v /= 10; } while (v);
        for (const char* q = num; *q && l < sizeof a->log - 2; q++) a->log[l++] = *q;
        p = ": ";
        while (*p && l < sizeof a->log - 2) a->log[l++] = *p++;
        for (const char* q = msg; *q && l < sizeof a->log - 2; q++) a->log[l++] = *q;
        a->log[l] = 0;
    }
}

// ---------------------------------------------------------------- type helpers
int gt_scalar(const struct gtype* t) { return t->dim <= 1 && !t->cols && t->base <= TB_VOID && t->base != TB_STRUCT; }
int gt_vec(const struct gtype* t) { return t->dim >= 2 && !t->cols && (t->base == TB_FLOAT || t->base == TB_INT || t->base == TB_UINT || t->base == TB_BOOL); }
int gt_mat(const struct gtype* t) { return t->cols >= 2; }
int gt_ncomp(const struct gtype* t) {
    if (gt_mat(t)) return t->dim * t->cols;
    if (t->dim) return t->dim;
    return 1;
}
int gt_sampler_target(const struct gtype* t) {
    switch (t->base) {
    case TB_SAMP2D: case TB_SAMP2DSH: return 0;
    case TB_SAMP3D: return 1;
    case TB_SAMP2DARR: case TB_SAMP2DARRSH: return 2;
    case TB_SAMPCUBE: case TB_SAMPCUBESH: return 3;
    }
    return -1;
}
int gt_same(const struct gtype* a, const struct gtype* b) {
    if (a->base != b->base || a->dim != b->dim || a->cols != b->cols || a->is_array != b->is_array) return 0;
    if (a->is_array && a->arrn != b->arrn) return 0;
    if (a->base == TB_STRUCT && a->struct_id != b->struct_id) return 0;
    return 1;
}

// ---------------------------------------------------------------- lexer
enum { T_ID, T_NUMF, T_NUMI, T_NUMU, T_OP, T_NL, T_EOF };
struct tok { int k, op, line, si, hide, ws; double f; long long iv; };

struct sl {
    struct gl_ast* a;
    char* strp; int strp_len, strp_cap;
    struct tok* toks; int ntok, toks_cap;
    int line;
    struct macro { int name; int nparams; int* ptok; struct tok* body; int nbody; int fnlike; int gen; }* macs;
    int nmacs, macs_cap;
    int cppgen;
};

static int sl_intern(struct sl* s, const char* p, int n) {
    int off = 0;
    while (off < s->strp_len) {
        const char* q = s->strp + off;
        int ql = 0;
        while (q[ql]) ql++;
        if (ql == n && !memcmp(q, p, (size_t)n)) return off;
        off += ql + 1;
    }
    if (s->strp_len + n + 1 > s->strp_cap) {
        int nc = s->strp_cap * 2 + 4096;
        char* np = sl_alloc(s->a, (size_t)nc);
        if (!np) return -1;
        memcpy(np, s->strp, (size_t)s->strp_len);
        w_free(s->strp);
        s->strp = np;
        s->strp_cap = nc;
    }
    memcpy(s->strp + s->strp_len, p, (size_t)n);
    s->strp[s->strp_len + n] = 0;
    off = s->strp_len;
    s->strp_len += n + 1;
    return off;
}
#define STRS(s, si) ((s)->strp + (si))

static int sl_isid0(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int sl_isid(int c) { return sl_isid0(c) || (c >= '0' && c <= '9'); }

static void sl_push(struct sl* s, struct tok t) {
    if (s->ntok >= s->toks_cap) {
        int nc = s->toks_cap * 2 + 1024;
        struct tok* nt = sl_alloc(s->a, (size_t)nc * sizeof(struct tok));
        if (!nt) return;
        memcpy(nt, s->toks, (size_t)s->ntok * sizeof(struct tok));
        w_free(s->toks);
        s->toks = nt;
        s->toks_cap = nc;
    }
    s->toks[s->ntok++] = t;
}

// multi-char operator table, longest first
struct opdef { const char* s; int code; };
static const struct opdef sl_ops[] = {
    { "<<=", OPX_SHLA }, { ">>=", OPX_SHRA }, { "<<", OPX_SHL }, { ">>", OPX_SHR },
    { "<=", OPX_LE }, { ">=", OPX_GE }, { "==", OPX_EQ }, { "!=", OPX_NE },
    { "&&", OPX_LAND }, { "||", OPX_LOR }, { "^^", OPX_LXOR }, { "++", OPX_INC }, { "--", OPX_DEC },
    { "+=", OPX_ADDA }, { "-=", OPX_SUBA }, { "*=", OPX_MULA }, { "/=", OPX_DIVA }, { "%=", OPX_MODA },
    { "&=", OPX_ANDA }, { "|=", OPX_ORA }, { "^=", OPX_XORA }, { 0, 0 },
};

static void sl_lex(struct sl* s, const char* src, size_t len) {
    size_t i = 0;
    s->line = 1;
    int hadws = 0;   // whitespace/comment before the next token ('#define F(x)' vs 'F (x)')
    while (i < len) {
        char c = src[i];
        if (c == '\n') {
            struct tok t; memset(&t, 0, sizeof t);
            t.k = T_NL; t.line = s->line++;
            sl_push(s, t);
            hadws = 0;
            i++;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f') { i++; hadws = 1; continue; }
        if (c == '\\' && i + 1 < len && src[i + 1] == '\n') { i += 2; s->line++; hadws = 1; continue; }
        if (c == '/' && i + 1 < len && src[i + 1] == '/') { while (i < len && src[i] != '\n') i++; hadws = 1; continue; }
        if (c == '/' && i + 1 < len && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(src[i] == '*' && src[i + 1] == '/')) { if (src[i] == '\n') s->line++; i++; }
            i = i + 2 <= len ? i + 2 : len;
            hadws = 1;
            continue;
        }
        if (sl_isid0(c)) {
            size_t j = i;
            while (j < len && sl_isid(src[j])) j++;
            struct tok t; memset(&t, 0, sizeof t);
            t.k = T_ID;
            t.ws = hadws;
            hadws = 0;
            t.si = sl_intern(s, src + i, (int)(j - i));
            t.line = s->line;
            sl_push(s, t);
            i = j;
            continue;
        }
        if ((c >= '0' && c <= '9') || (c == '.' && i + 1 < len && src[i + 1] >= '0' && src[i + 1] <= '9')) {
            size_t j = i;
            int isf = 0, isu = 0, ishex = 0;
            if (c == '0' && i + 1 < len && (src[i + 1] == 'x' || src[i + 1] == 'X')) {
                j = i + 2; ishex = 1;
                while (j < len && ((src[j] >= '0' && src[j] <= '9') || (src[j] >= 'a' && src[j] <= 'f') || (src[j] >= 'A' && src[j] <= 'F'))) j++;
            } else {
                while (j < len && src[j] >= '0' && src[j] <= '9') j++;
                if (j < len && src[j] == '.') { isf = 1; j++; while (j < len && src[j] >= '0' && src[j] <= '9') j++; }
                if (j < len && (src[j] == 'e' || src[j] == 'E')) {
                    size_t k2 = j + 1;
                    if (k2 < len && (src[k2] == '+' || src[k2] == '-')) k2++;
                    if (k2 < len && src[k2] >= '0' && src[k2] <= '9') { isf = 1; j = k2; while (j < len && src[j] >= '0' && src[j] <= '9') j++; }
                }
            }
            if (j < len && (src[j] == 'f' || src[j] == 'F')) { isf = 1; j++; }
            if (j < len && (src[j] == 'u' || src[j] == 'U')) { isu = 1; j++; }
            struct tok t; memset(&t, 0, sizeof t);
            t.ws = hadws; hadws = 0; t.line = s->line;
            if (isu) {
                t.k = T_NUMU; t.iv = 0;
                if (ishex) { for (size_t k = i + 2; k < j; k++) { int d = src[k]; int v = d >= '0' && d <= '9' ? d - '0' : (d | 32) - 'a' + 10; t.iv = t.iv * 16 + v; } }
                else { for (size_t k = i; k < j; k++) { if (src[k] == 'u' || src[k] == 'U') break; t.iv = t.iv * 10 + (src[k] - '0'); } }
            } else if (isf) {
                t.k = T_NUMF;
                double v = 0;
                size_t k = i;
                for (; k < j && src[k] >= '0' && src[k] <= '9'; k++) v = v * 10 + (src[k] - '0');
                if (k < j && src[k] == '.') { k++; double sc = 0.1; for (; k < j && src[k] >= '0' && src[k] <= '9'; k++, sc *= 0.1) v += (src[k] - '0') * sc; }
                if (k < j && (src[k] == 'e' || src[k] == 'E')) {
                    k++;
                    int sg = 1;
                    if (k < j && src[k] == '+') k++;
                    else if (k < j && src[k] == '-') { sg = -1; k++; }
                    int ev = 0;
                    for (; k < j && src[k] >= '0' && src[k] <= '9'; k++) ev = ev * 10 + (src[k] - '0');
                    while (ev--) v *= sg > 0 ? 10.0 : 0.1;
                }
                t.f = v;
            } else {
                t.k = T_NUMI; t.iv = 0;
                if (ishex) { for (size_t k = i + 2; k < j; k++) { int d = src[k]; int v = d >= '0' && d <= '9' ? d - '0' : (d | 32) - 'a' + 10; t.iv = t.iv * 16 + v; } }
                else if (c == '0' && j > i + 1) { for (size_t k = i + 1; k < j; k++) t.iv = t.iv * 8 + (src[k] - '0'); }
                else { for (size_t k = i; k < j; k++) t.iv = t.iv * 10 + (src[k] - '0'); }
            }
            sl_push(s, t);
            i = j;
            continue;
        }
        {
            int oplen = 0, op = 0;
            for (int o = 0; sl_ops[o].s; o++) {
                int n = 0;
                while (sl_ops[o].s[n]) n++;
                if (i + (size_t)n <= len && !memcmp(src + i, sl_ops[o].s, (size_t)n)) { op = sl_ops[o].code; oplen = n; break; }
            }
            if (!oplen) { op = (unsigned char)c; oplen = 1; }
            struct tok t; memset(&t, 0, sizeof t);
            t.k = T_OP; t.op = op; t.ws = hadws; hadws = 0; t.line = s->line;
            sl_push(s, t);
            i += (size_t)oplen;
        }
    }
    struct tok e; memset(&e, 0, sizeof e);
    e.k = T_EOF; e.line = s->line;
    sl_push(s, e);
}

// ---------------------------------------------------------------- preprocessor
static int mac_find(struct sl* s, int name) {
    for (int i = 0; i < s->nmacs; i++) if (s->macs[i].name == name) return i;
    return -1;
}

struct cppout { struct tok* t; int n, cap; };
static void cpp_put(struct sl* s, struct cppout* o, struct tok t) {
    (void)s;
    if (o->n >= o->cap) {
        int nc = o->cap * 2 + 256;
        struct tok* nn = (struct tok*)w_malloc((size_t)nc * sizeof(struct tok));
        if (!nn) return;
        memcpy(nn, o->t, (size_t)o->n * sizeof(struct tok));
        w_free(o->t);
        o->t = nn;
        o->cap = nc;
    }
    o->t[o->n++] = t;
}

static void cpp_run(struct sl* s, struct tok* in, int n, struct cppout* o, int depth) {
    if (depth > 48) { for (int i = 0; i < n; i++) cpp_put(s, o, in[i]); return; }
    int i = 0;
    while (i < n) {
        struct tok t = in[i];
        if (t.k != T_ID) { cpp_put(s, o, t); i++; continue; }
        int mi = mac_find(s, t.si);
        if (mi < 0 || s->macs[mi].gen == t.hide) { cpp_put(s, o, t); i++; continue; }
        struct macro* M = &s->macs[mi];
        if (!M->fnlike) {
            struct tok* bt = (struct tok*)w_malloc((size_t)(M->nbody ? M->nbody : 1) * sizeof(struct tok));
            if (!bt) { cpp_put(s, o, t); i++; continue; }
            for (int j = 0; j < M->nbody; j++) { bt[j] = M->body[j]; bt[j].hide = M->gen; }
            cpp_run(s, bt, M->nbody, o, depth + 1);
            w_free(bt);
            i++;
            continue;
        }
        // function-like: needs '(' (possibly after newlines in the invocation stream)
        int k = i + 1;
        while (k < n && in[k].k == T_NL) k++;
        if (k >= n || in[k].k != T_OP || in[k].op != '(') { cpp_put(s, o, t); i++; continue; }
        int argstart[32], argend[32], nargs = 0, lv = 0, j = k;
        argstart[0] = k + 1;
        while (j < n) {
            if (in[j].k == T_OP && in[j].op == '(') lv++;
            else if (in[j].k == T_OP && in[j].op == ')') { lv--; if (!lv) break; }
            else if (in[j].k == T_OP && in[j].op == ',' && lv == 1 && nargs < 31) { argend[nargs++] = j; argstart[nargs] = j + 1; }
            j++;
        }
        if (j >= n) { cpp_put(s, o, t); i++; continue; }
        argend[nargs++] = j;
        struct tok* bt = (struct tok*)w_malloc((size_t)(M->nbody + 256) * sizeof(struct tok));
        if (!bt) { cpp_put(s, o, t); i++; continue; }
        int bn = 0;
        for (int b = 0; b < M->nbody && bn < M->nbody + 255; b++) {
            struct tok btok = M->body[b];
            int pi = -1;
            if (btok.k == T_ID)
                for (int p = 0; p < M->nparams; p++) if (M->ptok[p] == btok.si) { pi = p; break; }
            if (pi < 0 || pi >= nargs) { btok.hide = M->gen; bt[bn++] = btok; }
            else for (int q = argstart[pi]; q < argend[pi] && bn < M->nbody + 255; q++) { struct tok at = in[q]; at.hide = M->gen; bt[bn++] = at; }
        }
        cpp_run(s, bt, bn, o, depth + 1);
        w_free(bt);
        i = j + 1;
    }
}

// integer constant expression over an expanded token array
struct cpp_ev { struct tok* t; int n, i; int ok; };
static long long cpp_bin(struct cpp_ev* e, int minp);
static int cpp_isop(struct cpp_ev* e, int op) { return e->i < e->n && e->t[e->i].k == T_OP && e->t[e->i].op == op; }
static int cpp_eat(struct cpp_ev* e, int op) { if (cpp_isop(e, op)) { e->i++; return 1; } return 0; }

static long long cpp_prim(struct cpp_ev* e) {
    if (e->i >= e->n) { e->ok = 0; return 0; }
    struct tok* t = &e->t[e->i];
    if (t->k == T_NUMI || t->k == T_NUMU) { e->i++; return t->iv; }
    if (t->k == T_NUMF) { e->i++; return (long long)t->f; }
    if (t->k == T_OP && t->op == '(') { e->i++; long long v = cpp_bin(e, 1); cpp_eat(e, ')'); return v; }
    if (t->k == T_OP && (t->op == '!' || t->op == '~' || t->op == '-' || t->op == '+')) {
        e->i++;
        long long v = cpp_prim(e);
        if (t->op == '!') return !v;
        if (t->op == '~') return ~v;
        if (t->op == '-') return -v;
        return v;
    }
    if (t->k == T_ID) {
        e->i++;
        if (cpp_isop(e, '(') && t->si >= 0) {
            const char* nm = "?";
            (void)nm;
            // "defined(X)" / "defined X" was expanded with X as text; handle defined()
            // by checking the next token(s) — we rely on the caller having kept identifiers.
        }
        return 0;   // undefined identifier: 0 (lenient, like most lenient GLSL preprocessors)
    }
    e->ok = 0;
    e->i++;
    return 0;
}
static long long cpp_bin(struct cpp_ev* e, int minp) {
    static const struct { int op, prec; } tbl[] = {
        { OPX_LOR, 1 }, { OPX_LAND, 2 }, { '|', 3 }, { '^', 4 }, { '&', 5 },
        { OPX_EQ, 6 }, { OPX_NE, 6 }, { '<', 7 }, { '>', 7 }, { OPX_LE, 7 }, { OPX_GE, 7 },
        { OPX_SHL, 8 }, { OPX_SHR, 8 }, { '+', 9 }, { '-', 9 }, { '*', 10 }, { '/', 10 }, { '%', 10 },
    };
    long long l = cpp_prim(e);
    for (;;) {
        if (e->i >= e->n || e->t[e->i].k != T_OP) break;
        int op = e->t[e->i].op, prec = -1;
        for (unsigned u = 0; u < sizeof tbl / sizeof tbl[0]; u++) if (tbl[u].op == op) prec = tbl[u].prec;
        if (prec < minp || prec < 1) break;
        e->i++;
        long long r = cpp_bin(e, prec + 1);
        switch (op) {
        case OPX_LOR: l = l || r; break;
        case OPX_LAND: l = l && r; break;
        case '|': l = l | r; break;
        case '^': l = l ^ r; break;
        case '&': l = l & r; break;
        case OPX_EQ: l = l == r; break;
        case OPX_NE: l = l != r; break;
        case '<': l = l < r; break;
        case '>': l = l > r; break;
        case OPX_LE: l = l <= r; break;
        case OPX_GE: l = l >= r; break;
        case OPX_SHL: l = (long long)((unsigned long long)l << (r & 63)); break;
        case OPX_SHR: l = (long long)((unsigned long long)l >> (r & 63)); break;
        case '+': l = l + r; break;
        case '-': l = l - r; break;
        case '*': l = l * r; break;
        case '/': l = r ? l / r : 0; break;
        case '%': l = r ? l % r : 0; break;
        }
    }
    if (cpp_isop(e, '?')) {
        e->i++;
        long long a = cpp_bin(e, 1);
        if (cpp_eat(e, ':')) { long long b = cpp_bin(e, 1); l = l ? a : b; }
    }
    return l;
}

static int cpp_eval_int(struct sl* s, struct tok* in, int n) {
    struct cppout o; memset(&o, 0, sizeof o);
    // defined(X) must be resolved BEFORE macro expansion
    struct tok* pre = (struct tok*)w_malloc((size_t)(n ? n : 1) * sizeof(struct tok));
    int pn = 0;
    for (int i = 0; i < n; i++) {
        if (in[i].k == T_ID && sl_str_eq(STRS(s, in[i].si), "defined")) {
            i++;
            int name = -1;
            if (i < n && in[i].k == T_OP && in[i].op == '(') {
                i++;
                if (i < n && in[i].k == T_ID) name = in[i].si;
                while (i < n && !(in[i].k == T_OP && in[i].op == ')')) i++;
            } else if (i < n && in[i].k == T_ID) name = in[i].si;
            struct tok t; memset(&t, 0, sizeof t);
            t.k = T_NUMI; t.iv = name >= 0 && mac_find(s, name) >= 0 ? 1 : 0;
            pre[pn++] = t;
        } else pre[pn++] = in[i];
    }
    struct cppout ex; memset(&ex, 0, sizeof ex);
    cpp_run(s, pre, pn, &ex, 0);
    w_free(pre);
    struct cpp_ev ev = { ex.t, ex.n, 0, 1 };
    long long v = cpp_bin(&ev, 1);
    if (ex.t) w_free(ex.t);
    (void)s;
    return (int)(v != 0);
}

// process the whole token stream (with NL tokens): expand macros, evaluate directives
static void cpp_filter(struct sl* s, struct tok* in, int n) {
    struct cppout out; memset(&out, 0, sizeof out);
    struct cframe { int parent_active, taken, active; } frames[64];
    int skn = 0;
    frames[0].parent_active = frames[0].taken = frames[0].active = 0;
    int active = 1;
    int i = 0;
    while (i < n) {
        int ls = i;
        while (i < n && in[i].k != T_NL) i++;
        int le = i;
        int hadnl = (i < n);
        int line = in[ls < le ? le - 1 : ls].line;
        if (hadnl) i++;
        if (ls < le && in[ls].k == T_OP && in[ls].op == '#') {
            int j = ls + 1;
            while (j < le && in[j].k == T_NL) j++;
            if (j < le && in[j].k == T_ID) {
                const char* d = STRS(s, in[j].si);
                if (sl_str_eq(d, "ifdef") || sl_str_eq(d, "ifndef") || sl_str_eq(d, "if")) {
                    if (skn < 63) {
                        int want = 0;
                        if (sl_str_eq(d, "if")) {
                            want = active && cpp_eval_int(s, in + j + 1, le - j - 1);
                        } else {
                            int name = j + 1 < le && in[j + 1].k == T_ID ? in[j + 1].si : -1;
                            int has = name >= 0 && mac_find(s, name) >= 0;
                            want = active && (sl_str_eq(d, "ifdef") ? has : !has);
                        }
                        frames[skn].parent_active = active;
                        frames[skn].taken = want;
                        frames[skn].active = want;
                        skn++;
                        active = want;
                    }
                } else if (sl_str_eq(d, "elif")) {
                    if (skn > 0 && frames[skn - 1].parent_active) {
                        if (frames[skn - 1].taken) { frames[skn - 1].active = 0; active = 0; }
                        else {
                            int want = cpp_eval_int(s, in + j + 1, le - j - 1);
                            frames[skn - 1].taken = want;
                            frames[skn - 1].active = want;
                            active = want;
                        }
                    } else if (skn > 0) active = 0;
                } else if (sl_str_eq(d, "else")) {
                    if (skn > 0 && frames[skn - 1].parent_active) {
                        active = !frames[skn - 1].taken;
                        frames[skn - 1].taken = 1;
                        frames[skn - 1].active = active;
                    } else if (skn > 0) active = 0;
                } else if (sl_str_eq(d, "endif")) {
                    if (skn > 0) { skn--; active = skn > 0 ? frames[skn - 1].active : 1; }
                } else if (active) {
                    if (sl_str_eq(d, "define")) {
                        int name = j + 1 < le && in[j + 1].k == T_ID ? in[j + 1].si : -1;
                        if (name >= 0 && s->nmacs < s->macs_cap) {
                            if (s->nmacs >= s->macs_cap) { s->macs_cap *= 2; }
                            if (s->nmacs < s->macs_cap) {
                                struct macro* M = &s->macs[s->nmacs];
                                int k = j + 2;
                                M->name = name; M->fnlike = 0; M->gen = ++s->cppgen;
                                M->nparams = 0; M->ptok = 0; M->nbody = 0; M->body = 0;
                                // function-like only when '(' directly follows the name (no whitespace)
                                if (k < le && in[k].k == T_OP && in[k].op == '(' && in[k].ws == 0) {
                                    M->fnlike = 1;
                                    k++;
                                    int pbuf[16], np = 0;
                                    while (k < le) {
                                        if (in[k].k == T_OP && in[k].op == ')') { k++; break; }
                                        if (in[k].k == T_ID && np < 16) pbuf[np++] = in[k].si;
                                        k++;
                                    }
                                    M->nparams = np;
                                    M->ptok = (int*)w_malloc((size_t)(np ? np : 1) * sizeof(int));
                                    if (M->ptok) memcpy(M->ptok, pbuf, (size_t)np * sizeof(int));
                                }
                                int bs = k;
                                M->nbody = le - bs > 0 ? le - bs : 0;
                                M->body = (struct tok*)w_malloc((size_t)(M->nbody ? M->nbody : 1) * sizeof(struct tok));
                                if (M->body && M->nbody) memcpy(M->body, in + bs, (size_t)M->nbody * sizeof(struct tok));
                                s->nmacs++;
                            }
                        }
                    } else if (sl_str_eq(d, "undef")) {
                        int name = j + 1 < le && in[j + 1].k == T_ID ? in[j + 1].si : -1;
                        int mi = mac_find(s, name);
                        if (mi >= 0) s->macs[mi].name = -1;
                    } else if (sl_str_eq(d, "error")) {
                        sl_err(s->a, line, "#error directive");
                    } else if (sl_str_eq(d, "version")) {
                        if (j + 1 < le && in[j + 1].k == T_NUMI) s->a->version = (int)in[j + 1].iv;
                    }
                    // #extension / #pragma / #line: accepted and ignored
                }
            }
            continue;
        }
        if (active && le > ls) {
            struct cppout ex; memset(&ex, 0, sizeof ex);
            cpp_run(s, in + ls, le - ls, &ex, 0);
            for (int q = 0; q < ex.n; q++) cpp_put(s, &out, ex.t[q]);
            if (ex.t) w_free(ex.t);
        }
        if (hadnl) {
            struct tok t; memset(&t, 0, sizeof t);
            t.k = T_NL; t.line = line;
            cpp_put(s, &out, t);
        }
    }
    struct tok e; memset(&e, 0, sizeof e);
    e.k = T_EOF;
    cpp_put(s, &out, e);
    w_free(in);
    s->toks = out.t;
    s->ntok = out.n;
    s->toks_cap = out.cap;
}

// ---------------------------------------------------------------- parser
enum {
    KW_ATTRIBUTE, KW_VARYING, KW_UNIFORM, KW_CONST, KW_IN, KW_OUT, KW_INOUT, KW_CENTROID, KW_FLAT,
    KW_SMOOTH, KW_NOPERSP, KW_BREAK, KW_CONTINUE, KW_DO, KW_FOR, KW_WHILE, KW_IF, KW_ELSE,
    KW_DISCARD, KW_RETURN, KW_STRUCT, KW_VOID, KW_PRECISION, KW_HIGH, KW_MED, KW_LOW, KW_TRUE,
    KW_FALSE, KW_SWITCH, KW_CASE, KW_DEFAULT, KW_LAYOUT, KW_INVARIANT, KW_COHERENT, KW_VOLATILE,
    KW_RESTRICT, KW_READONLY, KW_WRITEONLY, KW_SHARED, KW_NK
};
static const char* kw_names[] = {
    "attribute", "varying", "uniform", "const", "in", "out", "inout", "centroid", "flat",
    "smooth", "noperspective", "break", "continue", "do", "for", "while", "if", "else",
    "discard", "return", "struct", "void", "precision", "highp", "mediump", "lowp", "true",
    "false", "switch", "case", "default", "layout", "invariant", "coherent", "volatile",
    "restrict", "readonly", "writeonly", "shared", 0
};
enum {
    TY_VOID, TY_FLOAT, TY_INT, TY_UINT, TY_BOOL, TY_VEC2, TY_VEC3, TY_VEC4, TY_IVEC2, TY_IVEC3,
    TY_IVEC4, TY_UVEC2, TY_UVEC3, TY_UVEC4, TY_BVEC2, TY_BVEC3, TY_BVEC4, TY_MAT2, TY_MAT3,
    TY_MAT4, TY_MAT2X3, TY_MAT2X4, TY_MAT3X2, TY_MAT3X4, TY_MAT4X2, TY_MAT4X3,
    TY_SAMPLER2D, TY_SAMPLER3D, TY_SAMPLERCUBE, TY_SAMPLER2DARR, TY_SAMPLER2DSH,
    TY_SAMPLERCUBESH, TY_SAMPLER2DARRSH, TY_NTY
};
static const char* ty_names[] = {
    "void", "float", "int", "uint", "bool", "vec2", "vec3", "vec4", "ivec2", "ivec3", "ivec4",
    "uvec2", "uvec3", "uvec4", "bvec2", "bvec3", "bvec4", "mat2", "mat3", "mat4", "mat2x3",
    "mat2x4", "mat3x2", "mat3x4", "mat4x2", "mat4x3",
    "sampler2D", "sampler3D", "samplerCube", "sampler2DArray", "sampler2DShadow",
    "samplerCubeShadow", "sampler2DArrayShadow", 0
};

struct pars {
    struct sl* s;
    struct gl_ast* a;
    int p;
    struct tok* t;
    int kwtab[KW_NK], tytab[TY_NTY];
};

static struct gnode* pn_expr(struct pars* P);
static struct gnode* pn_assign(struct pars* P);
static struct gnode* pn_stmt(struct pars* P);
static struct gnode* pn_expr(struct pars* P);
static struct gnode* pn_assign(struct pars* P);
static struct gnode* pn_stmt(struct pars* P);
static int pn_type_spec(struct pars* P, struct gtype* out, int allow_void);
static int pn_prec(struct pars* P, struct gtype* t);

static struct gnode* node(struct pars* P, int k) {
    // chunked arena: blocks are never moved, so gnode* held across nested parsing stay valid
    struct gnblock* b = P->a->pool;
    if (!b || b->n >= GN_ARENA) {
        b = (struct gnblock*)w_malloc(sizeof(struct gnblock));
        if (!b) { P->a->nerrs++; return 0; }
        memset(b, 0, sizeof *b);
        b->next = P->a->pool;
        P->a->pool = b;
    }
    struct gnode* n = &b->nodes[b->n++];
    P->a->npool++;
    memset(n, 0, sizeof *n);
    n->k = (uint8_t)k;
    n->line = P->t[P->p].line;
    n->sid = -1;
    n->loc = n->bind = -1;
    return n;
}
static struct tok* tk(struct pars* P) { return &P->t[P->p]; }
static int pk(struct pars* P) { return P->t[P->p].k; }
static int pop(struct pars* P) { return P->t[P->p].k == T_OP ? P->t[P->p].op : -1; }
static int peek_op(struct pars* P, int ahead) { return P->t[P->p + ahead].k == T_OP ? P->t[P->p + ahead].op : -1; }
static int pkw(struct pars* P) {
    if (pk(P) != T_ID) return -1;
    for (int i = 0; i < KW_NK; i++) if (P->t[P->p].si == P->kwtab[i]) return i;
    return -1;
}
static int pty(struct pars* P) {
    if (pk(P) != T_ID) return -1;
    for (int i = 0; i < TY_NTY; i++) if (P->t[P->p].si == P->tytab[i]) return i;
    return -1;
}
static void padv(struct pars* P) { if (pk(P) != T_EOF) P->p++; }
static int pact(struct pars* P, int op) { if (pop(P) == op) { padv(P); return 1; } return 0; }
static int pactkw(struct pars* P, int kw) { if (pkw(P) == kw) { padv(P); return 1; } return 0; }
static int pn_isname(struct pars* P) { return pk(P) == T_ID && pty(P) < 0 && pkw(P) < 0; }
static int pn_isname_at(struct pars* P, int ahead) {
    struct tok* t = &P->t[P->p + ahead];
    if (t->k != T_ID) return 0;
    for (int i = 0; i < KW_NK; i++) if (t->si == P->kwtab[i]) return 0;
    for (int i = 0; i < TY_NTY; i++) if (t->si == P->tytab[i]) return 0;
    return 1;
}

// the chunk lists are LIFO (new blocks pushed at the head) while indexes fill in
// allocation order, so the block holding index i is the (nblocks-1-i/16)-th from the head
static int gl_blocks(void* head, size_t goff) {
    int n = 0;
    for (void* b = head; b; b = *(void**)((char*)b + goff)) n++;
    return n;
}
struct gl_struct* glsl_struct(struct gl_ast* a, int i) {
    if (i < 0 || i >= a->nstructs) return 0;
    int skip = gl_blocks(a->sblocks, offsetof(struct gstblock, next)) - 1 - i / 16;
    if (skip < 0) return 0;
    struct gstblock* b = a->sblocks;
    while (skip-- > 0) b = b->next;
    return &b->structs[i % 16];
}
struct gl_fndecl* glsl_fn(struct gl_ast* a, int i) {
    if (i < 0 || i >= a->nfns) return 0;
    int skip = gl_blocks(a->fblocks, offsetof(struct gfblock, next)) - 1 - i / 16;
    if (skip < 0) return 0;
    struct gfblock* b = a->fblocks;
    while (skip-- > 0) b = b->next;
    return &b->fns[i % 16];
}

static struct gnode* pn_newconst(struct pars* P, int k, double f, long long iv) {
    struct gnode* n = node(P, k);
    if (!n) return 0;
    if (k == GN_FCONST) n->fval = f; else n->ival = (int)iv;
    struct gtype t; memset(&t, 0, sizeof t);
    t.base = k == GN_ICONST ? TB_INT : k == GN_UCONST ? TB_UINT : k == GN_BCONST ? TB_BOOL : TB_FLOAT;
    t.dim = 1;
    n->t = t;
    return n;
}

static int pn_base_type(struct pars* P, int ty, struct gtype* t) {
    memset(t, 0, sizeof *t);
    switch (ty) {
    case TY_VOID: t->base = TB_VOID; t->dim = 1; return 1;
    case TY_FLOAT: case TY_INT: case TY_UINT: case TY_BOOL:
        t->base = ty == TY_FLOAT ? TB_FLOAT : ty == TY_INT ? TB_INT : ty == TY_UINT ? TB_UINT : TB_BOOL;
        t->dim = 1; return 1;
    case TY_VEC2: case TY_VEC3: case TY_VEC4: t->base = TB_FLOAT; t->dim = (uint8_t)(ty - TY_VEC2 + 2); return 1;
    case TY_IVEC2: case TY_IVEC3: case TY_IVEC4: t->base = TB_INT; t->dim = (uint8_t)(ty - TY_IVEC2 + 2); return 1;
    case TY_UVEC2: case TY_UVEC3: case TY_UVEC4: t->base = TB_UINT; t->dim = (uint8_t)(ty - TY_UVEC2 + 2); return 1;
    case TY_BVEC2: case TY_BVEC3: case TY_BVEC4: t->base = TB_BOOL; t->dim = (uint8_t)(ty - TY_BVEC2 + 2); return 1;
    case TY_MAT2: t->base = TB_FLOAT; t->dim = 2; t->cols = 2; return 1;
    case TY_MAT3: t->base = TB_FLOAT; t->dim = 3; t->cols = 3; return 1;
    case TY_MAT4: t->base = TB_FLOAT; t->dim = 4; t->cols = 4; return 1;
    case TY_MAT2X3: t->base = TB_FLOAT; t->dim = 3; t->cols = 2; return 1;
    case TY_MAT2X4: t->base = TB_FLOAT; t->dim = 4; t->cols = 2; return 1;
    case TY_MAT3X2: t->base = TB_FLOAT; t->dim = 2; t->cols = 3; return 1;
    case TY_MAT3X4: t->base = TB_FLOAT; t->dim = 4; t->cols = 3; return 1;
    case TY_MAT4X2: t->base = TB_FLOAT; t->dim = 2; t->cols = 4; return 1;
    case TY_MAT4X3: t->base = TB_FLOAT; t->dim = 3; t->cols = 4; return 1;
    case TY_SAMPLER2D: t->base = TB_SAMP2D; t->dim = 1; return 1;
    case TY_SAMPLER3D: t->base = TB_SAMP3D; t->dim = 1; return 1;
    case TY_SAMPLERCUBE: t->base = TB_SAMPCUBE; t->dim = 1; return 1;
    case TY_SAMPLER2DARR: t->base = TB_SAMP2DARR; t->dim = 1; return 1;
    case TY_SAMPLER2DSH: t->base = TB_SAMP2DSH; t->dim = 1; return 1;
    case TY_SAMPLERCUBESH: t->base = TB_SAMPCUBESH; t->dim = 1; return 1;
    case TY_SAMPLER2DARRSH: t->base = TB_SAMP2DARRSH; t->dim = 1; return 1;
    }
    return 0;
}

static int pn_layout(struct pars* P, int* loc, int* binding, int* std140) {
    *loc = -1; *binding = -1; *std140 = 0;
    if (!pactkw(P, KW_LAYOUT)) return 1;
    if (!pact(P, '(')) { sl_err(P->a, tk(P)->line, "expected ( after layout"); return 0; }
    for (;;) {
        if (pk(P) != T_ID) { sl_err(P->a, tk(P)->line, "expected layout qualifier"); return 0; }
        const char* q = STRS(P->s, tk(P)->si);
        padv(P);
        if (sl_str_eq(q, "std140")) *std140 = 1;
        else if (sl_str_eq(q, "location")) {
            if (pact(P, '=')) { if (pk(P) == T_NUMI) { *loc = (int)tk(P)->iv; padv(P); } }
        } else if (sl_str_eq(q, "binding")) {
            if (pact(P, '=')) { if (pk(P) == T_NUMI) { *binding = (int)tk(P)->iv; padv(P); } }
        }
        if (pact(P, ',')) continue;
        if (pact(P, ')')) break;
        sl_err(P->a, tk(P)->line, "expected , or ) in layout");
        return 0;
    }
    return 1;
}

static struct gnode* pn_initlist(struct pars* P) {
    if (!(pk(P) == T_OP && pop(P) == '{')) return 0;
    struct gnode* n = node(P, GN_INITLIST);
    if (!n) return 0;
    padv(P);
    if (pact(P, '}')) return n;
    struct gnode** tail = &n->c1;
    for (;;) {
        struct gnode* e = pn_assign(P);
        if (!e) return 0;
        *tail = e;
        tail = &e->next;
        if (pact(P, ',')) { if (pact(P, '}')) break; continue; }
        if (pact(P, '}')) break;
        sl_err(P->a, tk(P)->line, "expected , or }");
        return 0;
    }
    return n;
}

static struct gnode* pn_primary(struct pars* P) {
    int k = pk(P);
    if (k == T_NUMI) { struct gnode* n = pn_newconst(P, GN_ICONST, 0, tk(P)->iv); padv(P); return n; }
    if (k == T_NUMU) { struct gnode* n = pn_newconst(P, GN_UCONST, 0, tk(P)->iv); padv(P); return n; }
    if (k == T_NUMF) { struct gnode* n = pn_newconst(P, GN_FCONST, tk(P)->f, 0); padv(P); return n; }
    if (pkw(P) == KW_TRUE || pkw(P) == KW_FALSE) { struct gnode* n = pn_newconst(P, GN_BCONST, 0, pkw(P) == KW_TRUE); padv(P); return n; }
    if (pact(P, '(')) {
        struct gnode* e = pn_expr(P);
        if (!e) return 0;
        if (!pact(P, ')')) { sl_err(P->a, tk(P)->line, "expected )"); return 0; }
        return e;
    }
    if (k == T_ID) {
        int ty = pty(P);
        if (ty >= 0 || pkw(P) == KW_VOID) {
            // constructor / cast
            struct gnode* call = node(P, GN_CALL);
            if (!call) return 0;
            struct gtype t;
            if (ty >= 0) pn_base_type(P, ty, &t);
            else { memset(&t, 0, sizeof t); t.base = TB_VOID; t.dim = 1; }
            call->op = 1;   // constructor
            call->t = t;
            padv(P);
            if (!pact(P, '(')) { sl_err(P->a, tk(P)->line, "expected ( after type constructor"); return 0; }
            if (!pact(P, ')')) {
                struct gnode** tail = &call->c1;
                for (;;) {
                    struct gnode* e = pn_assign(P);
                    if (!e) return 0;
                    *tail = e;
                    tail = &e->next;
                    if (pact(P, ',')) continue;
                    if (pact(P, ')')) break;
                    sl_err(P->a, tk(P)->line, "expected , or ) in TYPE-CTOR-call");
                    return 0;
                }
            }
            return call;
        }
        // struct-name constructor?
        for (int i = 0; i < P->a->nstructs; i++) {
            if (glsl_struct(P->a, i)->name && P->t[P->p].si >= 0 && sl_str_eq(glsl_struct(P->a, i)->name, STRS(P->s, P->t[P->p].si))) {
                if (peek_op(P, 1) == '(') {
                    struct gnode* call = node(P, GN_CALL);
                    if (!call) return 0;
                    call->op = 2;   // struct constructor
                    call->sid = (int16_t)i;
                    struct gtype t; memset(&t, 0, sizeof t);
                    t.base = TB_STRUCT; t.dim = 1; t.struct_id = (int16_t)i;
                    call->t = t;
                    padv(P); padv(P);
                    if (!pact(P, ')')) {
                        struct gnode** tail = &call->c1;
                        for (;;) {
                            struct gnode* e = pn_assign(P);
                            if (!e) return 0;
                            *tail = e;
                            tail = &e->next;
                            if (pact(P, ',')) continue;
                            if (pact(P, ')')) break;
                            sl_err(P->a, tk(P)->line, "expected , or ) in STRUCT-CTOR-call");
                            return 0;
                        }
                    }
                    return call;
                }
                break;
            }
        }
        if (pkw(P) >= 0) { sl_err(P->a, tk(P)->line, "unexpected keyword"); return 0; }
        struct gnode* id = node(P, GN_IDENT);
        if (!id) return 0;
        id->name = STRS(P->s, tk(P)->si);
        id->sid = tk(P)->si;
        padv(P);
        return id;
    }
    sl_err(P->a, tk(P)->line, "unexpected token");
    return 0;
}

static struct gnode* pn_postfix(struct pars* P) {
    struct gnode* e = pn_primary(P);
    if (!e) return 0;
    for (;;) {
        int op = pop(P);
        if (op == '[') {
            padv(P);
            struct gnode* n = node(P, GN_INDEX);
            if (!n) return 0;
            n->c1 = e;
            n->c2 = pn_expr(P);
            if (!n->c2) return 0;
            if (!pact(P, ']')) { sl_err(P->a, tk(P)->line, "expected ]"); return 0; }
            e = n;
        } else if (op == '(' && (e->k == GN_IDENT)) {
            struct gnode* call = node(P, GN_CALL);
            if (!call) return 0;
            call->name = e->name;
            call->sid = e->sid;
            padv(P);
            if (!pact(P, ')')) {
                struct gnode** tail = &call->c1;
                for (;;) {
                    struct gnode* a2 = pn_assign(P);
                    if (!a2) return 0;
                    *tail = a2;
                    tail = &a2->next;
                    if (pact(P, ',')) continue;
                    if (pact(P, ')')) break;
                    sl_err(P->a, tk(P)->line, "expected , or ) in FN-call");
                    return 0;
                }
            }
            e = call;
        } else if (op == '(' && e->k == GN_FIELDSEL && e->c1 && e->c1->k == GN_IDENT && sl_str_eq(e->name, "length")) {
            padv(P);
            if (!pact(P, ')')) { sl_err(P->a, tk(P)->line, "expected )"); return 0; }
            e->op = 'L';
            continue;
        } else if (op == '.') {
            padv(P);
            if (pk(P) != T_ID) { sl_err(P->a, tk(P)->line, "expected member name"); return 0; }
            struct gnode* n = node(P, GN_FIELDSEL);
            if (!n) return 0;
            n->c1 = e;
            n->name = STRS(P->s, tk(P)->si);
            n->sid = tk(P)->si;
            padv(P);
            e = n;
        } else if (op == OPX_INC || op == OPX_DEC) {
            padv(P);
            struct gnode* n = node(P, GN_INCDEC);
            if (!n) return 0;
            n->op = (uint8_t)op;
            n->c1 = e;
            e = n;
        } else break;
    }
    return e;
}

static struct gnode* pn_unary(struct pars* P) {
    int op = pop(P);
    if (op == '!' || op == '-' || op == '+' || op == '~' || op == OPX_INC || op == OPX_DEC) {
        padv(P);
        struct gnode* e = pn_unary(P);
        if (!e) return 0;
        if (op == '+') return e;
        struct gnode* n = node(P, op == OPX_INC || op == OPX_DEC ? GN_INCDEC : GN_UN);
        if (!n) return 0;
        n->op = (uint8_t)op;
        n->c1 = e;
        return n;
    }
    return pn_postfix(P);
}

static struct gnode* pn_bin(struct pars* P, int minp) {
    static const struct { int op, prec; } tbl[] = {   // higher = tighter (C convention)
        { OPX_LOR, 1 }, { OPX_LXOR, 2 }, { OPX_LAND, 3 }, { '|', 4 }, { '^', 5 }, { '&', 6 },
        { OPX_EQ, 7 }, { OPX_NE, 7 }, { '<', 8 }, { '>', 8 }, { OPX_LE, 8 }, { OPX_GE, 8 },
        { OPX_SHL, 9 }, { OPX_SHR, 9 }, { '+', 10 }, { '-', 10 }, { '*', 11 }, { '/', 11 }, { '%', 11 },
    };
    struct gnode* l = pn_unary(P);
    if (!l) return 0;
    for (;;) {
        int op = pop(P), prec = -1;
        for (unsigned u = 0; u < sizeof tbl / sizeof tbl[0]; u++) if (tbl[u].op == op) prec = tbl[u].prec;
        if (prec < minp || prec < 1) break;
        padv(P);
        struct gnode* r = pn_bin(P, prec + 1);
        if (!r) return 0;
        struct gnode* n = node(P, GN_BIN);
        if (!n) return 0;
        n->op = (uint8_t)op;
        n->c1 = l;
        n->c2 = r;
        l = n;
    }
    return l;
}

static struct gnode* pn_assign(struct pars* P) {
    struct gnode* l = pn_bin(P, 1);
    if (!l) return 0;
    int op = pop(P);
    if (op == '?') {
        padv(P);
        struct gnode* a = pn_assign(P);
        if (!a) return 0;
        if (!pact(P, ':')) { sl_err(P->a, tk(P)->line, "expected :"); return 0; }
        struct gnode* b = pn_assign(P);
        if (!b) return 0;
        struct gnode* n = node(P, GN_TERN);
        if (!n) return 0;
        n->c1 = l; n->c2 = a; n->c3 = b;
        return n;
    }
    if (op == '=' || (op >= OPX_ADDA && op <= OPX_ORA)) {
        padv(P);
        struct gnode* r = pn_assign(P);
        if (!r) return 0;
        struct gnode* n = node(P, GN_ASGN);
        if (!n) return 0;
        n->op = (uint8_t)op;
        n->c1 = l;
        n->c2 = r;
        return n;
    }
    return l;
}

static struct gnode* pn_expr(struct pars* P) {
    struct gnode* e = pn_assign(P);
    if (!e) return 0;
    if (pop(P) == ',') {
        padv(P);
        struct gnode* rest = pn_expr(P);
        if (!rest) return 0;
        struct gnode* n = node(P, GN_SEQ);
        if (!n) return 0;
        n->c1 = e;
        n->c2 = rest;
        return n;
    }
    return e;
}

static int pn_type_spec(struct pars* P, struct gtype* out, int allow_void) {
    memset(out, 0, sizeof *out);
    pn_prec(P, out);              // leading precision qualifier: "highp float f(...)"
    int ty = pty(P);
    if (ty >= 0) return pn_base_type(P, ty, out) ? (padv(P), 1) : 0;
    if (pkw(P) == KW_VOID) {
        if (!allow_void) { sl_err(P->a, tk(P)->line, "void not allowed here"); return 0; }
        out->base = TB_VOID;
        out->dim = 1;
        padv(P);
        return 1;
    }
    if (pkw(P) == KW_STRUCT) {
        padv(P);
        const char* name = 0;
        int sid = -1;
        if (pn_isname(P)) { name = STRS(P->s, tk(P)->si); padv(P); }
        if (pact(P, '{')) {
            struct gstblock* sb = P->a->sblocks;
            if (!sb || sb->n >= 16) {
                sb = (struct gstblock*)w_malloc(sizeof(struct gstblock));
                if (!sb) { P->a->nerrs++; return 0; }
                memset(sb, 0, sizeof *sb);
                sb->next = P->a->sblocks;
                P->a->sblocks = sb;
            }
            if (P->a->nstructs >= 256) { sl_err(P->a, tk(P)->line, "too many structs"); return 0; }
            sid = P->a->nstructs++;
            struct gl_struct* st = &sb->structs[sb->n++];
            memset(st, 0, sizeof *st);
            st->name = name;
            struct gl_structf* flds = 0;
            int nf = 0, cap = 0;
            while ((pk(P) != T_OP || pop(P) != '}') && pk(P) != T_EOF) {
                struct gtype ft;
                if (!pn_type_spec(P, &ft, 0)) return 0;
                pn_prec(P, &ft);
                for (;;) {
                    if (!pn_isname(P)) { sl_err(P->a, tk(P)->line, "expected field name"); return 0; }
                    if (nf >= cap) {
                        cap = cap * 2 + 8;
                        struct gl_structf* np = (struct gl_structf*)w_malloc((size_t)cap * sizeof(struct gl_structf));
                        if (!np) { P->a->nerrs++; return 0; }
                        if (flds) { memcpy(np, flds, (size_t)nf * sizeof(struct gl_structf)); w_free(flds); }
                        flds = np;
                    }
                    struct gl_structf* f = &flds[nf++];
                    f->name = STRS(P->s, tk(P)->si);
                    f->t = ft;
                    padv(P);
                    if (pact(P, '[')) {
                        if (pk(P) == T_NUMI) { f->t.is_array = 1; f->t.arrn = (uint16_t)tk(P)->iv; padv(P); }
                        if (!pact(P, ']')) { sl_err(P->a, tk(P)->line, "expected ]"); return 0; }
                    }
                    if (pact(P, ',')) continue;
                    break;
                }
                if (!pact(P, ';')) { sl_err(P->a, tk(P)->line, "expected ; in struct"); return 0; }
            }
            padv(P);
            st->f = flds;
            st->n = nf;
            if (!name) { out->base = TB_STRUCT; out->dim = 1; out->struct_id = (int16_t)sid; return 1; }
            // fall through to named-type lookup below
        }
        if (name) {
            for (int i = 0; i < P->a->nstructs; i++)
                if (glsl_struct(P->a, i)->name && sl_str_eq(glsl_struct(P->a, i)->name, name)) {
                    out->base = TB_STRUCT; out->dim = 1; out->struct_id = (int16_t)i;
                    return 1;
                }
        }
        sl_err(P->a, tk(P)->line, "unknown struct type");
        return 0;
    }
    // named struct type
    if (pn_isname(P)) {
        for (int i = 0; i < P->a->nstructs; i++)
            if (glsl_struct(P->a, i)->name && sl_str_eq(glsl_struct(P->a, i)->name, STRS(P->s, tk(P)->si))) {
                out->base = TB_STRUCT; out->dim = 1; out->struct_id = (int16_t)i;
                padv(P);
                return 1;
            }
    }
    return 0;
}

static int pn_prec(struct pars* P, struct gtype* t) {
    int kw = pkw(P);
    if (kw == KW_HIGH) { t->prec = 2; padv(P); return 1; }
    if (kw == KW_MED) { t->prec = 1; padv(P); return 1; }
    if (kw == KW_LOW) { t->prec = 0; padv(P); return 1; }
    return 1;
}

// record an IO declaration into the ast (kind = IO_*)
static void io_add(struct pars* P, const char* name, struct gtype t, int loc, int kind) {
    if (P->a->n_io >= 160) return;
    struct gl_io* io = &P->a->io[P->a->n_io++];
    memset(io, 0, sizeof *io);
    int l = 0;
    while (name[l] && l < 63) { io->name[l] = name[l]; l++; }
    io->t = t;
    io->loc = loc;
    io->kind = kind;
}

static void uni_add(struct pars* P, const char* name, struct gtype t) {
    if (P->a->n_u >= 128) return;
    struct gl_unidecl* u = &P->a->u[P->a->n_u++];
    memset(u, 0, sizeof *u);
    int l = 0;
    while (name[l] && l < 63) { u->name[l] = name[l]; l++; }
    u->t = t;
}

static void cvar_add(struct pars* P, const char* name, struct gtype t, float* fv, int* iv) {
    if (P->a->n_cvar >= 64) return;
    struct gl_cu* c = &P->a->cvar[P->a->n_cvar++];
    memset(c, 0, sizeof *c);
    int l = 0;
    while (name[l] && l < 63) { c->name[l] = name[l]; l++; }
    c->t = t;
    for (int i = 0; i < 4; i++) { c->fv[i] = fv[i]; c->iv[i] = iv[i]; }
}

static struct gnode* pn_declaration(struct pars* P, int semicolon_required) {
    int loc = -1, binding = -1, std140 = 0;
    if (!pn_layout(P, &loc, &binding, &std140)) return 0;
    int q = pkw(P);
    int stor = -1;    // 0 const, 1 uniform, 2 attr/100-varying-in-vs... resolved by kind below
    int iokind = -1;
    if (q == KW_CONST) { stor = 0; padv(P); q = pkw(P); }
    else if (q == KW_UNIFORM) { stor = 1; padv(P); q = pkw(P); }
    else if (q == KW_ATTRIBUTE) { iokind = IO_ATTR; stor = 2; padv(P); q = pkw(P); }
    else if (q == KW_VARYING) { iokind = IO_VARY100; stor = 2; padv(P); q = pkw(P); }
    else if (q == KW_IN && P->a->version >= 300) { iokind = IO_IN300; stor = 2; padv(P); q = pkw(P); }
    else if (q == KW_OUT && P->a->version >= 300) { iokind = IO_OUT300; stor = 2; padv(P); q = pkw(P); }
    if (q == KW_FLAT) { padv(P); q = pkw(P); }
    else if (q == KW_CENTROID || q == KW_SMOOTH || q == KW_NOPERSP || q == KW_INVARIANT ||
             q == KW_COHERENT || q == KW_VOLATILE || q == KW_RESTRICT || q == KW_READONLY ||
             q == KW_WRITEONLY || q == KW_SHARED) { padv(P); q = pkw(P); }

    // interface block: storage-qual Name { members } [instance] ;
    if ((stor == 1 || stor == 2) && pop(P) == '{') {
        padv(P);
        if (P->a->nstructs >= 256) { sl_err(P->a, tk(P)->line, "too many structs"); return 0; }
        int sid = P->a->nstructs++;
        struct gl_struct* st = glsl_struct(P->a, sid);
        memset(st, 0, sizeof *st);
        const char* bname = 0;
        if (pn_isname(P)) { bname = STRS(P->s, tk(P)->si); padv(P); }
        struct gl_structf* flds = 0;
        int nf = 0, cap = 0;
        while ((pk(P) != T_OP || pop(P) != '}') && pk(P) != T_EOF) {
            struct gtype ft;
            if (!pn_type_spec(P, &ft, 0)) return 0;
            pn_prec(P, &ft);
            for (;;) {
                if (!pn_isname(P)) { sl_err(P->a, tk(P)->line, "expected block member"); return 0; }
                if (nf >= cap) {
                    cap = cap * 2 + 8;
                    struct gl_structf* np = (struct gl_structf*)w_malloc((size_t)cap * sizeof(struct gl_structf));
                    if (!np) { P->a->nerrs++; return 0; }
                    if (flds) { memcpy(np, flds, (size_t)nf * sizeof(struct gl_structf)); w_free(flds); }
                    flds = np;
                }
                struct gl_structf* f = &flds[nf++];
                f->name = STRS(P->s, tk(P)->si);
                f->t = ft;
                padv(P);
                if (pact(P, '[')) {
                    if (pk(P) == T_NUMI) { f->t.is_array = 1; f->t.arrn = (uint16_t)tk(P)->iv; padv(P); }
                    if (!pact(P, ']')) { sl_err(P->a, tk(P)->line, "expected ]"); return 0; }
                }
                if (pact(P, ',')) continue;
                break;
            }
            if (!pact(P, ';')) { sl_err(P->a, tk(P)->line, "expected ; in block"); return 0; }
        }
        padv(P);
        st->name = bname;
        st->f = flds;
        st->n = nf;
        const char* iname = 0;
        if (pn_isname(P)) { iname = STRS(P->s, tk(P)->si); padv(P); }
        if (pact(P, '[')) { if (pk(P) == T_NUMI) padv(P); pact(P, ']'); }
        if (!pact(P, ';')) { sl_err(P->a, tk(P)->line, "expected ; after block"); return 0; }
        if (stor == 1) {
            if (P->a->n_ubo < 8) {
                struct gl_ubodecl* ub = &P->a->ubo[P->a->n_ubo++];
                memset(ub, 0, sizeof *ub);
                const char* bn = bname ? bname : (iname ? iname : "block");
                int l = 0;
                while (bn[l] && l < 63) { ub->name[l] = bn[l]; l++; }
                ub->binding = binding >= 0 ? binding : P->a->n_ubo - 1;
                ub->sid = sid;
                ub->named = iname != 0;
            }
        } else {
            for (int m = 0; m < nf; m++) {
                char full[64];
                int fl = 0;
                if (iname) { const char* q2 = iname; while (*q2 && fl < 60) full[fl++] = *q2++; full[fl++] = '.'; }
                const char* mn = flds[m].name;
                while (*mn && fl < 63) full[fl++] = *mn++;
                full[fl] = 0;
                io_add(P, full, flds[m].t, loc, iokind);
            }
        }
        struct gnode* n = node(P, GN_INVOKE);
        if (n) n->t.base = TB_VOID;
        return n;
    }

    struct gtype base;
    if (!pn_type_spec(P, &base, stor == -1)) return 0;
    pn_prec(P, &base);
    if (iokind == IO_ATTR || iokind == IO_VARY100 || iokind == IO_IN300 || iokind == IO_OUT300) base.flat = 1;
    // (flat is re-derived per declarator below from the parsed qualifier — none parsed here; keep 0)
    if (iokind >= 0) base.flat = 0;

    if (stor == -1 && pop(P) == ';') {
        // precision statement (or bare type — treat as precision)
        padv(P);
        struct gnode* n = node(P, GN_PREC);
        if (!n) return 0;
        n->t = base;
        return n;
    }

    struct gnode* n = node(P, GN_DECL);
    if (!n) return 0;
    n->sid = (int16_t)stor;
    struct gnode** tail = &n->c1;
    for (;;) {
        if (!pn_isname(P)) { sl_err(P->a, tk(P)->line, "expected identifier"); return 0; }
        struct gnode* d = node(P, GN_DECLR);
        if (!d) return 0;
        d->name = STRS(P->s, tk(P)->si);
        d->sid = tk(P)->si;
        d->t = base;
        d->loc = loc;
        d->bind = binding;
        padv(P);
        if (pact(P, '[')) {
            d->t.is_array = 1;
            if (!(pk(P) == T_OP && pop(P) == ']')) {
                struct gnode* sz = pn_expr(P);
                if (!sz) return 0;
                d->c1 = sz;
            } else d->t.arrn = 0;
            if (!pact(P, ']')) { sl_err(P->a, tk(P)->line, "expected ]"); return 0; }
        }
        if (pact(P, '=')) {
            struct gnode* in = pn_initlist(P);
            if (!in) in = pn_assign(P);
            if (!in) return 0;
            d->c2 = in;
        }
        *tail = d;
        tail = &d->next;
        if (stor == 1) uni_add(P, d->name, d->t);
        else if (iokind >= 0) io_add(P, d->name, d->t, d->loc, iokind);
        else if (stor == 0 && d->c2) {
            float fv[4] = { 0, 0, 0, 0 };
            int iv[4] = { 0, 0, 0, 0 };
            struct gtype vt;
            if (glsl_const_eval(P->a, d->c2, fv, iv, &vt)) cvar_add(P, d->name, d->t, fv, iv);
        }
        if (pact(P, ',')) continue;
        break;
    }
    if (semicolon_required && !pact(P, ';')) { sl_err(P->a, tk(P)->line, "expected ;"); return 0; }
    return n;
}

static struct gnode* pn_function(struct pars* P) {
    struct gtype ret;
    if (!pn_type_spec(P, &ret, 1)) return 0;
    pn_prec(P, &ret);
    if (!pn_isname(P)) { sl_err(P->a, tk(P)->line, "expected function name"); return 0; }
    struct gnode* n = node(P, GN_FN);
    if (!n) return 0;
    n->name = STRS(P->s, tk(P)->si);
    n->t = ret;
    padv(P);
    if (!pact(P, '(')) { sl_err(P->a, tk(P)->line, "expected ("); return 0; }
    struct gnode** tail = &n->c1;
    if (pkw(P) == KW_VOID && peek_op(P, 1) == ')') padv(P);
    if (pop(P) != ')') {
        for (;;) {
            // qualifiers in either order: [const] [in|out|inout] type [const] is not legal but
            // three.js emits "const in float x", so both slots accept const here
            if (pkw(P) == KW_CONST) padv(P);
            int q = pkw(P), pq = 0;
            if (q == KW_IN) { padv(P); q = pkw(P); }
            else if (q == KW_OUT) { pq = 1; padv(P); q = pkw(P); }
            else if (q == KW_INOUT) { pq = 2; padv(P); q = pkw(P); }
            if (pkw(P) == KW_CONST) padv(P);
            struct gtype pt;
            if (!pn_type_spec(P, &pt, 0)) return 0;
            pn_prec(P, &pt);
            const char* pname = 0;
            if (pn_isname(P)) { pname = STRS(P->s, tk(P)->si); padv(P); }
            if (pact(P, '[')) {
                pt.is_array = 1;
                if (pk(P) == T_NUMI) { pt.arrn = (uint16_t)tk(P)->iv; padv(P); }
                if (!pact(P, ']')) { sl_err(P->a, tk(P)->line, "expected ]"); return 0; }
            }
            struct gnode* prm = node(P, GN_PARAM);
            if (!prm) return 0;
            prm->t = pt;
            prm->op = (uint8_t)pq;
            prm->name = pname;
            *tail = prm;
            tail = &prm->next;
            if (pact(P, ',')) continue;
            break;
        }
        if (!pact(P, ')')) { sl_err(P->a, tk(P)->line, "expected )"); return 0; }
    } else padv(P);
    // record/merge prototype
    int fi = -1;
    for (int i = 0; i < P->a->nfns; i++) {
        if (sl_str_eq(glsl_fn(P->a, i)->name, n->name) && glsl_fn(P->a, i)->np == -1) fi = i;
    }
    // count params
    int np = 0;
    for (struct gnode* q2 = n->c1; q2; q2 = q2->next) np++;
    for (int i = 0; i < P->a->nfns && fi < 0; i++) {
        struct gl_fndecl* fd = glsl_fn(P->a, i);
        if (!sl_str_eq(fd->name, n->name)) continue;
        if (fd->np != np) continue;
        int same = 1;
        struct gnode* q2 = n->c1;
        for (int p2 = 0; p2 < np && same; p2++, q2 = q2->next) if (!gt_same(&fd->ps[p2].t, &q2->t)) same = 0;
        if (same) fi = i;
    }
    if (fi < 0) {
        struct gfblock* fb = P->a->fblocks;
        if (!fb || fb->n >= 16) {
            fb = (struct gfblock*)w_malloc(sizeof(struct gfblock));
            if (!fb) { P->a->nerrs++; return 0; }
            memset(fb, 0, sizeof *fb);
            fb->next = P->a->fblocks;
            P->a->fblocks = fb;
        }
        if (P->a->nfns >= 256) { sl_err(P->a, n->line, "too many functions"); return 0; }
        fi = P->a->nfns++;
        struct gl_fndecl* fd = &fb->fns[fb->n++];
        memset(fd, 0, sizeof *fd);
        fd->name = n->name;
        fd->ret = ret;
        fd->line = n->line;
        fd->np = np;
        fd->ps = (struct gl_fnparam*)w_malloc((size_t)(np ? np : 1) * sizeof(struct gl_fnparam));
        if (!fd->ps) { P->a->nerrs++; return 0; }
        int i2 = 0;
        for (struct gnode* q2 = n->c1; q2; q2 = q2->next, i2++) { fd->ps[i2].name = q2->name; fd->ps[i2].t = q2->t; fd->ps[i2].qual = q2->op; }
    } else {
        struct gl_fndecl* fd = glsl_fn(P->a, fi);
        if (!fd->body) { fd->ret = ret; fd->np = np; }
    }
    if (pop(P) == '{') {
        glsl_fn(P->a, fi)->body = pn_stmt(P);
        if (!glsl_fn(P->a, fi)->body) return 0;
    } else if (!pact(P, ';')) { sl_err(P->a, tk(P)->line, "expected ; or { after prototype"); return 0; }
    return n;
}

static struct gnode* pn_stmt(struct pars* P) {
    int op = pop(P);
    if (op == '{') {
        padv(P);
        struct gnode* n = node(P, GN_BLOCK);
        if (!n) return 0;
        struct gnode** tail = &n->c1;
        while (pop(P) != '}' && pk(P) != T_EOF) {
            struct gnode* st = pn_stmt(P);
            if (!st) return 0;
            *tail = st;
            tail = &st->next;
        }
        if (!pact(P, '}')) { sl_err(P->a, tk(P)->line, "expected }"); return 0; }
        return n;
    }
    if (pkw(P) == KW_IF) {
        padv(P);
        if (!pact(P, '(')) { sl_err(P->a, tk(P)->line, "expected ("); return 0; }
        struct gnode* n = node(P, GN_IF);
        if (!n) return 0;
        n->c1 = pn_expr(P);
        if (!n->c1) return 0;
        if (!pact(P, ')')) { sl_err(P->a, tk(P)->line, "expected )"); return 0; }
        n->c2 = pn_stmt(P);
        if (!n->c2) return 0;
        if (pactkw(P, KW_ELSE)) { n->c3 = pn_stmt(P); if (!n->c3) return 0; }
        return n;
    }
    if (pkw(P) == KW_FOR) {
        padv(P);
        if (!pact(P, '(')) { sl_err(P->a, tk(P)->line, "expected ("); return 0; }
        struct gnode* n = node(P, GN_FOR);
        if (!n) return 0;
        if (pop(P) == ';') padv(P);
        else if (pty(P) >= 0 || pkw(P) == KW_CONST) {
            n->c1 = pn_declaration(P, 1);
            if (!n->c1) return 0;
        } else { n->c1 = pn_expr(P); if (!n->c1) return 0; if (!pact(P, ';')) { sl_err(P->a, tk(P)->line, "expected ;"); return 0; } }
        if (pop(P) != ';') { n->c2 = pn_expr(P); if (!n->c2) return 0; }
        if (!pact(P, ';')) { sl_err(P->a, tk(P)->line, "expected ;"); return 0; }
        if (pop(P) != ')') { n->c3 = pn_expr(P); if (!n->c3) return 0; }
        if (!pact(P, ')')) { sl_err(P->a, tk(P)->line, "expected )"); return 0; }
        n->c4 = pn_stmt(P);
        if (!n->c4) return 0;
        return n;
    }
    if (pkw(P) == KW_WHILE) {
        padv(P);
        if (!pact(P, '(')) { sl_err(P->a, tk(P)->line, "expected ("); return 0; }
        struct gnode* n = node(P, GN_WHILE);
        if (!n) return 0;
        n->c1 = pn_expr(P);
        if (!n->c1) return 0;
        if (!pact(P, ')')) { sl_err(P->a, tk(P)->line, "expected )"); return 0; }
        n->c2 = pn_stmt(P);
        if (!n->c2) return 0;
        return n;
    }
    if (pkw(P) == KW_DO) {
        padv(P);
        struct gnode* n = node(P, GN_DO);
        if (!n) return 0;
        n->c1 = pn_stmt(P);
        if (!n->c1) return 0;
        if (!pactkw(P, KW_WHILE)) { sl_err(P->a, tk(P)->line, "expected while"); return 0; }
        if (!pact(P, '(')) { sl_err(P->a, tk(P)->line, "expected ("); return 0; }
        n->c2 = pn_expr(P);
        if (!n->c2) return 0;
        if (!pact(P, ')')) { sl_err(P->a, tk(P)->line, "expected )"); return 0; }
        if (!pact(P, ';')) { sl_err(P->a, tk(P)->line, "expected ;"); return 0; }
        return n;
    }
    if (pkw(P) == KW_RETURN) {
        padv(P);
        struct gnode* n = node(P, GN_RET);
        if (!n) return 0;
        if (pop(P) != ';') { n->c1 = pn_expr(P); if (!n->c1) return 0; }
        if (!pact(P, ';')) { sl_err(P->a, tk(P)->line, "expected ;"); return 0; }
        return n;
    }
    if (pkw(P) == KW_BREAK) { padv(P); if (!pact(P, ';')) { sl_err(P->a, tk(P)->line, "expected ;"); return 0; } struct gnode* n = node(P, GN_BREAK); if (n) n->t.base = TB_VOID; return n; }
    if (pkw(P) == KW_CONTINUE) { padv(P); if (!pact(P, ';')) { sl_err(P->a, tk(P)->line, "expected ;"); return 0; } struct gnode* n = node(P, GN_CONT); if (n) n->t.base = TB_VOID; return n; }
    if (pkw(P) == KW_DISCARD) { padv(P); if (!pact(P, ';')) { sl_err(P->a, tk(P)->line, "expected ;"); return 0; } struct gnode* n = node(P, GN_DISCARD); if (n) n->t.base = TB_VOID; return n; }
    if (pkw(P) == KW_PRECISION) {
        padv(P);
        struct gtype pq;                       // consume the precision qualifier keyword
        pq.dim = 1;
        if (pkw(P) == KW_HIGH || pkw(P) == KW_MED || pkw(P) == KW_LOW) {
            pq.base = TB_FLOAT;
            pn_prec(P, &pq);
        }
        struct gtype t;
        if (!pn_type_spec(P, &t, 0)) { sl_err(P->a, tk(P)->line, "expected type after precision"); return 0; }
        if (!pact(P, ';')) { sl_err(P->a, tk(P)->line, "expected ;"); return 0; }
        struct gnode* n = node(P, GN_PREC);
        if (!n) return 0;
        n->t = t;
        return n;
    }
    if (pkw(P) == KW_SWITCH) {
        padv(P);
        if (!pact(P, '(')) { sl_err(P->a, tk(P)->line, "expected ("); return 0; }
        struct gnode* n = node(P, GN_SWITCH);
        if (!n) return 0;
        n->c1 = pn_expr(P);
        if (!n->c1) return 0;
        if (!pact(P, ')')) { sl_err(P->a, tk(P)->line, "expected )"); return 0; }
        if (!pact(P, '{')) { sl_err(P->a, tk(P)->line, "expected {"); return 0; }
        struct gnode** tail = &n->c2;
        while (pop(P) != '}' && pk(P) != T_EOF) {
            struct gnode* item;
            if (pactkw(P, KW_CASE)) {
                item = node(P, GN_CASE);
                if (!item) return 0;
                item->c1 = pn_expr(P);
                if (!item->c1) return 0;
                if (!pact(P, ':')) { sl_err(P->a, tk(P)->line, "expected :"); return 0; }
            } else if (pactkw(P, KW_DEFAULT)) {
                item = node(P, GN_CASE);
                if (!item) return 0;
                item->op = 1;
                if (!pact(P, ':')) { sl_err(P->a, tk(P)->line, "expected :"); return 0; }
            } else {
                item = pn_stmt(P);
                if (!item) return 0;
            }
            *tail = item;
            tail = &item->next;
        }
        padv(P);
        return n;
    }
    if (op == ';') { padv(P); struct gnode* n = node(P, GN_EXPRSTMT); if (n) n->t.base = TB_VOID; return n; }
    int ty = pty(P), kw = pkw(P);
    if (ty >= 0 || kw == KW_CONST || kw == KW_STRUCT || kw == KW_HIGH || kw == KW_MED || kw == KW_LOW) {
        return pn_declaration(P, 1);
    }
    // a user struct's name leading "Name ident" is a declaration (local "ReflectedLight rl;")
    if (pk(P) == T_ID && pn_isname(P) && pn_isname_at(P, 1)) {
        for (int i = 0; i < P->a->nstructs; i++) {
            struct gl_struct* st = glsl_struct(P->a, i);
            if (st->name && P->t[P->p].si >= 0 && sl_str_eq(st->name, STRS(P->s, P->t[P->p].si)))
                return pn_declaration(P, 1);
        }
    }
    struct gnode* e = pn_expr(P);
    if (!e) return 0;
    if (!pact(P, ';')) { sl_err(P->a, tk(P)->line, "expected ;"); return 0; }
    struct gnode* n = node(P, GN_EXPRSTMT);
    if (!n) return 0;
    n->c1 = e;
    return n;
}

static struct gnode* pn_decl(struct pars* P, int allow_fn) {
    if (pkw(P) == KW_PRECISION) return pn_stmt(P);
    // named struct used as a variable type: `Light l;` — struct-name path
    int save = P->p;
    int is_structdef = pkw(P) == KW_STRUCT;
    if (is_structdef && pn_isname_at(P, 1) && peek_op(P, 2) == '{') is_structdef = 2;   // definition+decl
    if (!is_structdef) {
        struct gtype t;
        if ((pty(P) >= 0 || pkw(P) == KW_VOID || pkw(P) == KW_STRUCT || pkw(P) == KW_HIGH || pkw(P) == KW_MED || pkw(P) == KW_LOW) && pn_type_spec(P, &t, 1)) {
            pn_prec(P, &t);
            if (pk(P) == T_ID && peek_op(P, 1) == '(') {
                P->p = save;
                if (allow_fn) return pn_function(P);
            }
        }
        P->p = save;
    } else P->p = save;
    return pn_declaration(P, 1);
}

static void pn_toplevel(struct pars* P) {
    struct gnode* unit = node(P, GN_UNIT);
    if (!unit) return;
    P->a->unit = unit;
    struct gnode** tail = &unit->c1;
    while (pk(P) != T_EOF) {
        struct gnode* d = pn_decl(P, 1);
        if (!d) { sl_err(P->a, P->t[P->p].line, "parse error at top level"); return; }
        *tail = d;
        tail = &d->next;
    }
}

// ---------------------------------------------------------------- const evaluation (with const-variable lookup)
static int cvar_lookup(struct gl_ast* a, const char* name, struct gl_cu** out) {
    for (int i = 0; i < a->n_cvar; i++)
        if (sl_str_eq(a->cvar[i].name, name)) { *out = &a->cvar[i]; return 1; }
    return 0;
}

int glsl_const_eval(struct gl_ast* a, struct gnode* n, float* outv, int* outi, struct gtype* outt) {
    if (!n) return 0;
    float lv[4] = { 0, 0, 0, 0 }, rv[4] = { 0, 0, 0, 0 };
    int li[4] = { 0, 0, 0, 0 }, ri[4] = { 0, 0, 0, 0 };
    struct gtype lt, rt;
    switch (n->k) {
    case GN_ICONST:
        if (outt) { memset(outt, 0, sizeof *outt); outt->base = TB_INT; outt->dim = 1; }
        if (outi) outi[0] = n->ival;
        if (outv) outv[0] = (float)n->ival;
        return 1;
    case GN_UCONST:
        if (outt) { memset(outt, 0, sizeof *outt); outt->base = TB_UINT; outt->dim = 1; }
        if (outi) outi[0] = n->ival;
        if (outv) outv[0] = (float)(unsigned)n->ival;
        return 1;
    case GN_FCONST:
        if (outt) { memset(outt, 0, sizeof *outt); outt->base = TB_FLOAT; outt->dim = 1; }
        if (outv) outv[0] = (float)n->fval;
        if (outi) outi[0] = (int)n->fval;
        return 1;
    case GN_BCONST:
        if (outt) { memset(outt, 0, sizeof *outt); outt->base = TB_BOOL; outt->dim = 1; }
        if (outi) outi[0] = n->ival;
        if (outv) outv[0] = (float)n->ival;
        return 1;
    case GN_IDENT: {
        struct gl_cu* c = 0;
        if (n->name && cvar_lookup(a, n->name, &c)) {
            if (outt) *outt = c->t;
            if (outv) for (int i = 0; i < 4; i++) outv[i] = c->fv[i];
            if (outi) for (int i = 0; i < 4; i++) outi[i] = c->iv[i];
            return 1;
        }
        // built-in max constants: gl_MaxVertexAttribs etc.
        if (n->name && n->name[0] == 'g' && n->name[1] == 'l' && n->name[2] == '_') {
            static const struct { const char* n; int v; } maxc[] = {
                { "gl_MaxVertexAttribs", 16 }, { "gl_MaxVertexUniformVectors", 1024 },
                { "gl_MaxVaryingVectors", 32 }, { "gl_MaxVertexTextureImageUnits", 16 },
                { "gl_MaxCombinedTextureImageUnits", 32 }, { "gl_MaxTextureImageUnits", 16 },
                { "gl_MaxFragmentUniformVectors", 1024 }, { "gl_MaxDrawBuffers", 8 },
                { "gl_MaxTextureSize", 4096 }, { "gl_MaxCubeMapTextureSize", 4096 },
                { "gl_MaxRenderbufferSize", 4096 }, { "gl_MaxViewportDims", 4096 },
                { "gl_MaxVertexOutputVectors", 32 }, { "gl_MaxFragmentInputVectors", 32 },
                { "gl_MinProgramTexelOffset", -8 }, { "gl_MaxProgramTexelOffset", 8 },
                { "gl_MaxTextureUnits", 16 }, { "gl_MaxFragmentUniformComponents", 4096 },
                { "gl_MaxVertexUniformComponents", 4096 }, { 0, 0 }
            };
            for (int i = 0; maxc[i].n; i++)
                if (sl_str_eq(maxc[i].n, n->name)) {
                    if (outt) { memset(outt, 0, sizeof *outt); outt->base = TB_INT; outt->dim = 1; }
                    if (outi) outi[0] = maxc[i].v;
                    if (outv) outv[0] = (float)maxc[i].v;
                    return 1;
                }
        }
        return 0;
    }
    case GN_BIN: {
        if (!glsl_const_eval(a, n->c1, lv, li, &lt) || !glsl_const_eval(a, n->c2, rv, ri, &rt)) return 0;
        float l0 = lv[0], r0 = rv[0];
        int li0 = li[0], ri0 = ri[0];
        int isf = lt.base == TB_FLOAT || rt.base == TB_FLOAT;
        if (outt) { memset(outt, 0, sizeof *outt); outt->base = isf ? TB_FLOAT : lt.base; outt->dim = 1; }
        switch (n->op) {
        case '+': if (outv) outv[0] = isf ? l0 + r0 : 0; if (outi) outi[0] = isf ? 0 : li0 + ri0; if (isf && outi) outi[0] = (int)(l0 + r0); return 1;
        case '-': if (isf) { if (outv) outv[0] = l0 - r0; if (outi) outi[0] = (int)(l0 - r0); } else { if (outi) outi[0] = li0 - ri0; if (outv) outv[0] = (float)outi[0]; } return 1;
        case '*': if (isf) { if (outv) outv[0] = l0 * r0; if (outi) outi[0] = (int)(l0 * r0); } else { if (outi) outi[0] = li0 * ri0; if (outv) outv[0] = (float)outi[0]; } return 1;
        case '/': if (isf) { if (outv) outv[0] = r0 ? l0 / r0 : 0; if (outi) outi[0] = (int)(r0 ? l0 / r0 : 0); } else { if (outi) outi[0] = ri0 ? li0 / ri0 : 0; if (outv) outv[0] = (float)outi[0]; } return 1;
        case '%': if (outi) outi[0] = ri0 ? li0 % ri0 : 0; if (outv) outv[0] = (float)(outi ? outi[0] : 0); return 1;
        case OPX_SHL: if (outi) outi[0] = (int)((unsigned)li0 << (ri0 & 31)); if (outv) outv[0] = (float)(outi ? outi[0] : 0); return 1;
        case OPX_SHR: if (outi) outi[0] = li0 >> (ri0 & 31); if (outv) outv[0] = (float)(outi ? outi[0] : 0); return 1;
        case '&': if (outi) outi[0] = li0 & ri0; if (outv) outv[0] = (float)(outi ? outi[0] : 0); return 1;
        case '|': if (outi) outi[0] = li0 | ri0; if (outv) outv[0] = (float)(outi ? outi[0] : 0); return 1;
        case '^': if (outi) outi[0] = li0 ^ ri0; if (outv) outv[0] = (float)(outi ? outi[0] : 0); return 1;
        case '<': if (outi) outi[0] = isf ? l0 < r0 : li0 < ri0; if (outv) outv[0] = (float)(outi ? outi[0] : 0); if (outt) outt->base = TB_BOOL; return 1;
        case '>': if (outi) outi[0] = isf ? l0 > r0 : li0 > ri0; if (outv) outv[0] = (float)(outi ? outi[0] : 0); if (outt) outt->base = TB_BOOL; return 1;
        case OPX_LE: if (outi) outi[0] = isf ? l0 <= r0 : li0 <= ri0; if (outv) outv[0] = (float)(outi ? outi[0] : 0); if (outt) outt->base = TB_BOOL; return 1;
        case OPX_GE: if (outi) outi[0] = isf ? l0 >= r0 : li0 >= ri0; if (outv) outv[0] = (float)(outi ? outi[0] : 0); if (outt) outt->base = TB_BOOL; return 1;
        case OPX_EQ: if (outi) outi[0] = isf ? l0 == r0 : li0 == ri0; if (outv) outv[0] = (float)(outi ? outi[0] : 0); if (outt) outt->base = TB_BOOL; return 1;
        case OPX_NE: if (outi) outi[0] = isf ? l0 != r0 : li0 != ri0; if (outv) outv[0] = (float)(outi ? outi[0] : 0); if (outt) outt->base = TB_BOOL; return 1;
        case OPX_LAND: if (outi) outi[0] = (li0 != 0) && (ri0 != 0); if (outv) outv[0] = (float)(outi ? outi[0] : 0); return 1;
        case OPX_LOR: if (outi) outi[0] = (li0 != 0) || (ri0 != 0); if (outv) outv[0] = (float)(outi ? outi[0] : 0); return 1;
        }
        return 0;
    }
    case GN_UN: {
        if (!glsl_const_eval(a, n->c1, lv, li, &lt)) return 0;
        if (outt) *outt = lt;
        switch (n->op) {
        case '-': if (outv) outv[0] = -lv[0]; if (outi) outi[0] = -li[0]; return 1;
        case '!': if (outi) outi[0] = !li[0]; if (outv) outv[0] = (float)outi[0]; return 1;
        case '~': if (outi) outi[0] = ~li[0]; if (outv) outv[0] = (float)outi[0]; return 1;
        case '+': if (outv) outv[0] = lv[0]; if (outi) outi[0] = li[0]; return 1;
        }
        return 0;
    }
    case GN_TERN: {
        if (!glsl_const_eval(a, n->c1, lv, li, &lt)) return 0;
        return glsl_const_eval(a, li[0] ? n->c2 : n->c3, outv, outi, outt);
    }
    case GN_CALL: {
        struct gtype t = n->t;
        float vals[16]; int ivals[16]; int nvals = 0;
        for (struct gnode* q = n->c1; q; q = q->next) {
            float v[4] = { 0, 0, 0, 0 };
            int iv[4] = { 0, 0, 0, 0 };
            struct gtype vt;
            if (!glsl_const_eval(a, q, v, iv, &vt)) return 0;
            int c = gt_ncomp(&vt);
            for (int i = 0; i < c && nvals < 16; i++) { vals[nvals] = v[i]; ivals[nvals] = iv[i]; nvals++; }
        }
        if (outt) *outt = t;
        if (outv) for (int i = 0; i < 4; i++) outv[i] = i < nvals ? vals[i] : (nvals ? vals[0] : 0);
        if (outi) for (int i = 0; i < 4; i++) outi[i] = i < nvals ? ivals[i] : (nvals ? ivals[0] : 0);
        return 1;
    }
    case GN_FIELDSEL: {
        if (!glsl_const_eval(a, n->c1, lv, li, &lt)) return 0;
        const char* f = n->name;
        int sel[4], ns = 0;
        for (; f[ns] && ns < 4; ns++) {
            char c = f[ns];
            sel[ns] = (c == 'x' || c == 'r' || c == 's') ? 0 : (c == 'y' || c == 'g' || c == 't') ? 1 : (c == 'z' || c == 'b' || c == 'p') ? 2 : 3;
        }
        if (outt) { *outt = lt; outt->dim = (uint8_t)ns; outt->cols = 0; }
        if (outv) for (int i = 0; i < ns; i++) outv[i] = lv[sel[i]];
        if (outi) for (int i = 0; i < ns; i++) outi[i] = li[sel[i]];
        return 1;
    }
    }
    return 0;
}

// ---------------------------------------------------------------- driver
struct gl_ast* glsl_parse(const char* src, size_t len, char* log, int logn) {
    if (log && logn) log[0] = 0;
    struct gl_ast* a = (struct gl_ast*)w_malloc(sizeof(struct gl_ast));
    if (!a) return 0;
    memset(a, 0, sizeof *a);
    a->version = 100;

    struct sl* s = (struct sl*)w_malloc(sizeof(struct sl));
    if (!s) { w_free(a); return 0; }
    memset(s, 0, sizeof *s);
    s->a = a;
    s->macs = (struct macro*)w_malloc(64 * sizeof(struct macro));
    if (!s->macs) { w_free(s); glsl_ast_free(a); return 0; }
    s->macs_cap = 64;

    sl_lex(s, src, len);
    if (!a->nerrs) cpp_filter(s, s->toks, s->ntok);
    // strip newlines: directives are already processed and the parser is newline-insensitive
    if (!a->nerrs) {
        int w2 = 0;
        for (int r2 = 0; r2 < s->ntok; r2++)
            if (s->toks[r2].k != T_NL) s->toks[w2++] = s->toks[r2];
        s->ntok = w2;
        // pad with T_EOF so the parser's short look-aheads (peek_op / pn_isname_at) never
        // read past the array on nearly-consumed streams
        if (s->ntok + 8 > s->toks_cap) {
            int nc = s->ntok + 8;
            struct tok* nt = (struct tok*)w_malloc((size_t)nc * sizeof(struct tok));
            if (!nt) a->nerrs++;
            else { memcpy(nt, s->toks, (size_t)s->ntok * sizeof(struct tok)); w_free(s->toks); s->toks = nt; s->toks_cap = nc; }
        }
        if (!a->nerrs)
            for (int z = 0; z < 8; z++) { memset(&s->toks[s->ntok + z], 0, sizeof(struct tok)); s->toks[s->ntok + z].k = T_EOF; }
    }
    if (!a->nerrs) {
        struct pars P;
        memset(&P, 0, sizeof P);
        P.s = s;
        P.a = a;
        P.t = s->toks;
        P.p = 0;
        for (int i = 0; i < KW_NK; i++) P.kwtab[i] = sl_intern(s, kw_names[i], (int)strlen(kw_names[i]));
        for (int i = 0; i < TY_NTY; i++) P.tytab[i] = sl_intern(s, ty_names[i], (int)strlen(ty_names[i]));
        pn_toplevel(&P);
    }

    // hand the string pool to the ast (names live in it)
    a->strp = s->strp;
    a->strp_len = s->strp_len;
    a->strp_cap = s->strp_cap;
    s->strp = 0;

    if (a->nerrs) {
        if (log && logn) { size_t l = 0; while (a->log[l] && l < (size_t)logn - 1) { log[l] = a->log[l]; l++; } log[l] = 0; }
        if (s->toks) w_free(s->toks);
        if (s->macs) w_free(s->macs);
        w_free(s);
        glsl_ast_free(a);
        return 0;
    }
    if (s->toks) w_free(s->toks);
    if (s->macs) w_free(s->macs);
    w_free(s);
    return a;
}

void glsl_ast_free(struct gl_ast* a) {
    if (!a) return;
    {
        struct gnblock* b = a->pool;
        while (b) { struct gnblock* nx = b->next; w_free(b); b = nx; }
        a->pool = 0;
    }
    {
        struct gstblock* b = a->sblocks;
        while (b) {
            for (int i = 0; i < b->n; i++) if (b->structs[i].f) w_free(b->structs[i].f);
            b = b->next;
        }
    }
    {
        struct gfblock* b = a->fblocks;
        while (b) {
            for (int i = 0; i < b->n; i++) if (b->fns[i].ps) w_free(b->fns[i].ps);
            struct gfblock* nx = b->next;
            w_free(b);
            b = nx;
        }
    }
    if (a->strp) w_free(a->strp);
    w_free(a);
}
