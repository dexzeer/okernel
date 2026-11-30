// CSS Grid layout (subset: explicit/implicit tracks, repeat/minmax/fr,
// template areas, line/span placement, row-flow auto placement).
#include "lay_int.h"

#define MAXTRACK 256
#define MAXGI 2048

enum { TK_FIXED, TK_PCT, TK_FR, TK_AUTO, TK_MINC, TK_MAXC, TK_FITC };
struct track { uint8_t mink, maxk; int32_t minv, maxv; int32_t size; };

struct gitem { int box; int c0, c1, r0, r1; };

static int parse_size(const char* s, int len, uint8_t* kind, int32_t* val, int32_t fs) {
    const char* t = s; int tl = len;
    cv_trim(&t, &tl);
    if (w_ieq(t, tl, "auto")) { *kind = TK_AUTO; *val = 0; return 1; }
    if (w_ieq(t, tl, "min-content")) { *kind = TK_MINC; *val = 0; return 1; }
    if (w_ieq(t, tl, "max-content")) { *kind = TK_MAXC; *val = 0; return 1; }
    int32_t m; int u;
    if (!cv_number(t, tl, &m, &u)) return 0;
    if (u == tl) { *kind = TK_FIXED; *val = w_muldiv(m, 64, 1000); return 1; }
    if (t[u] == '%') { *kind = TK_PCT; *val = m / 10; return 1; }
    int un = cv_unit(t + u, tl - u);
    if (un == U_FR) { *kind = TK_FR; *val = m; return 1; }
    if (un == U_PX) { *kind = TK_FIXED; *val = w_muldiv(m, 64, 1000); return 1; }
    if (un == U_EM || un == U_REM) { *kind = TK_FIXED; *val = w_muldiv(m, un == U_REM ? PX(16) : fs, 1000); return 1; }
    if (un == U_CH) { *kind = TK_FIXED; *val = w_muldiv(m, fs / 2, 1000); return 1; }
    if (un == U_PT) { *kind = TK_FIXED; *val = w_muldiv(m, 256, 3000); return 1; }
    if (un == U_VW || un == U_VH) { *kind = TK_FIXED; *val = w_muldiv(m, PX(1280), 100000); return 1; }
    return 0;
}

static int parse_track(const char* s, int len, struct track* t, int32_t fs) {
    const char* x = s; int xl = len;
    cv_trim(&x, &xl);
    memset(t, 0, sizeof *t);
    if (w_ieq_prefix(x, xl, "minmax(") && x[xl - 1] == ')') {
        int pos = 0; const char* a; int al; const char* b; int bl;
        const char* in = x + 7; int il = xl - 8;
        if (!cv_next_comma(in, il, &pos, &a, &al) || !cv_next_comma(in, il, &pos, &b, &bl)) return 0;
        if (!parse_size(a, al, &t->mink, &t->minv, fs)) return 0;
        if (!parse_size(b, bl, &t->maxk, &t->maxv, fs)) return 0;
        if (t->mink == TK_FR) { t->mink = TK_AUTO; t->minv = 0; }
        return 1;
    }
    if (w_ieq_prefix(x, xl, "fit-content(") && x[xl - 1] == ')') {
        uint8_t k; int32_t v;
        if (!parse_size(x + 12, xl - 13, &k, &v, fs)) return 0;
        t->mink = TK_AUTO;
        t->maxk = TK_FITC;
        t->maxv = v;
        return 1;
    }
    if (w_ieq_prefix(x, xl, "calc(")) {
        t->mink = t->maxk = TK_AUTO;
        return 1;
    }
    uint8_t k; int32_t v;
    if (!parse_size(x, xl, &k, &v, fs)) return 0;
    if (k == TK_FR) { t->mink = TK_AUTO; t->maxk = TK_FR; t->maxv = v; return 1; }
    t->mink = t->maxk = k;
    t->minv = t->maxv = v;
    return 1;
}

// A <fixed-size> track: fixed/pct breadth, minmax(fixed, anything), or fit-content(fixed).
static int fixed_track(const struct track* t) {
    if (t->mink == TK_FIXED || t->mink == TK_PCT) return 1;   // minmax(<fixed-breadth>, anything)
    if (t->maxk == TK_FITC) return 1;               // fit-content(<fixed-breadth>)
    if (t->maxk != TK_FIXED && t->maxk != TK_PCT && t->maxk != TK_FR) return 0;
    return 0;
}

// Parse a track list into tracks (expanding repeat()).
// hyp/hypmn: per-group-entry hypothetical sizes (max/min-content contributions) for an
// intrinsic auto-repeat group, computed by the caller per css-grid-3 3.1.1; NULL = none.
// rep_start/rep_nr: on return, the index and track count of the intrinsic auto-repeat
// group in the parsed list, or -1/0. An auto-repeat group (one with any non-fixed
// track) must be the last entry of the list, with only fixed tracks before it
// (css-grid-1 <auto-track-list>); anything else invalidates the whole declaration.
static int parse_track_list(const char* s, int len, struct track* out, int max, int32_t avail,
                            int32_t gap, int32_t fs, int* auto_fit,
                            const int32_t* hyp, const int32_t* hypmn, int* rep_start, int* rep_nr) {
    int n = 0;
    int pos = 0;
    const char* c; int cl;
    int ar_seen = 0;
    *auto_fit = 0;
    if (rep_start) { *rep_start = -1; *rep_nr = 0; }
    if (len <= 0) return 0;
    if (w_ieq(s, len, "none") || w_ieq_prefix(s, len, "subgrid") || w_ieq_prefix(s, len, "masonry")) return 0;
    while (cv_next(s, len, &pos, &c, &cl)) {
        if (cl > 0 && c[0] == '[') {
            // named lines: skip to ']'
            while (cl > 0 && c[cl - 1] != ']' && pos < len) { if (!cv_next(s, len, &pos, &c, &cl)) break; }
            continue;
        }
        if (w_ieq_prefix(c, cl, "repeat(") && c[cl - 1] == ')') {
            const char* in = c + 7; int il = cl - 8;
            int p2 = 0; const char* cnt; int cntl;
            if (!cv_next_comma(in, il, &p2, &cnt, &cntl)) continue;
            const char* rest = in + p2; int rl = il - p2;
            if (rl < 0) rl = 0;
            struct track rt[32];
            int nr = 0, q = 0;
            const char* tk; int tkl;
            while (nr < 32 && cv_next(rest, rl, &q, &tk, &tkl)) {
                if (tkl > 0 && tk[0] == '[') continue;
                if (parse_track(tk, tkl, &rt[nr], fs)) nr++;
            }
            if (!nr) continue;
            int times = 1, af_start = 0;
            if (w_ieq(cnt, cntl, "auto-fill") || w_ieq(cnt, cntl, "auto-fit")) {
                if (w_ieq(cnt, cntl, "auto-fit")) { *auto_fit = 1; af_start = n; }
                int allfixed = 1;
                for (int k = 0; k < nr; k++) if (!fixed_track(&rt[k])) { allfixed = 0; break; }
                if (!allfixed) {
                    // <auto-repeat>: every track before it must be fixed (and nothing
                    // may follow it; checked below), else the declaration is invalid
                    if (ar_seen) return 0;
                    for (int k = 0; k < n; k++) if (!fixed_track(&out[k])) return 0;
                    ar_seen = 1;
                }
                int32_t one = 0;
                for (int k = 0; k < nr; k++) {
                    int32_t v = rt[k].maxk == TK_FIXED ? rt[k].maxv : rt[k].mink == TK_FIXED ? rt[k].minv : 0;
                    if (rt[k].maxk == TK_PCT) v = w_muldiv(avail, rt[k].maxv, 10000);
                    if (rt[k].mink == TK_FIXED && rt[k].minv > v) v = rt[k].minv;
                    if (rt[k].mink == TK_PCT) { int32_t pv = w_muldiv(avail, rt[k].minv, 10000); if (pv > v) v = pv; }
                    if (hyp) {
                        // css-grid-3 3.1.1: intrinsic entries take their resolved
                        // hypothetical size (max- or min-content contribution)
                        int32_t hv = hypmn && rt[k].maxk == TK_MINC ? hypmn[k] : hyp[k];
                        if (hv > v) v = hv;
                        if (rt[k].maxk == TK_FITC && v > rt[k].maxv) v = rt[k].maxv;
                    } else if (!allfixed) {
                        v = 0;                      // no measurement yet: one repetition
                    }
                    one += v + gap;
                }
                times = one > 0 && avail > 0 ? (avail + gap) / one : 1;
                if (times < 1) times = 1;
                if (!allfixed && hyp && rep_start) { *rep_start = n; *rep_nr = nr; }
            } else {
                int32_t m; int u;
                if (cv_number(cnt, cntl, &m, &u)) times = m / 1000;
                if (times < 1) times = 1;
            }
            if (nr > 0 && times > 0 && n + nr * times > max) times = (max - n) / nr;
            if (times < 1) times = 1;
            for (int t = 0; t < times; t++)
                for (int k = 0; k < nr && n < max; k++) out[n++] = rt[k];
            if (*auto_fit == 1) *auto_fit = (af_start + 1) * 4096 + times * nr;
            continue;
        }
        if (ar_seen) return 0;                      // nothing but line names may follow an auto-repeat
        if (n < max && parse_track(c, cl, &out[n], fs)) n++;
    }
    return n;
}

// grid-template-areas -> rectangles per name
struct garea { char name[32]; int r0, r1, c0, c1; };

static int parse_areas(const char* s, int len, struct garea* out, int max, int* rows, int* cols) {
    int na = 0, r = 0, maxc = 0;
    int i = 0;
    while (i < len) {
        while (i < len && s[i] != '"' && s[i] != '\'') i++;
        if (i >= len) break;
        char q = s[i++];
        int st = i;
        while (i < len && s[i] != q) i++;
        const char* row = s + st;
        int rl = i - st;
        i++;
        int p = 0, c = 0;
        const char* tk; int tl;
        while (cv_next(row, rl, &p, &tk, &tl)) {
            int dot = 1;
            for (int k = 0; k < tl; k++) if (tk[k] != '.') dot = 0;
            if (!dot) {
                int f = -1;
                for (int k = 0; k < na; k++)
                    if ((int)strlen(out[k].name) == tl && !memcmp(out[k].name, tk, tl)) { f = k; break; }
                if (f < 0 && na < max) {
                    f = na++;
                    int cl2 = tl < 31 ? tl : 31;
                    memcpy(out[f].name, tk, cl2);
                    out[f].name[cl2] = 0;
                    out[f].r0 = r; out[f].c0 = c; out[f].r1 = r + 1; out[f].c1 = c + 1;
                } else if (f >= 0) {
                    if (r + 1 > out[f].r1) out[f].r1 = r + 1;
                    if (c + 1 > out[f].c1) out[f].c1 = c + 1;
                    if (c < out[f].c0) out[f].c0 = c;
                }
            }
            c++;
        }
        if (c > maxc) maxc = c;
        r++;
    }
    *rows = r;
    *cols = maxc;
    return na;
}

static int32_t track_fixed_min(const struct track* t, int32_t avail) {
    if (t->mink == TK_FIXED) return t->minv;
    if (t->mink == TK_PCT) return w_muldiv(avail, t->minv, 10000);
    return 0;
}

// line value -> (start, end) for an axis with `explicit` tracks
static void resolve_lines(int16_t s, int16_t e, int explicit, int* a, int* b, int* is_auto) {
    *is_auto = 0;
    int span = 1;
    int sa = 0, ea = 0;
    int sv = s, ev = e;
    if (sv > 1000) { span = sv - 1000; sv = 0; }
    if (ev > 1000) { span = ev - 1000; ev = 0; }
    if (sv < 0) sv = explicit + 1 + sv + 1;
    if (ev < 0) ev = explicit + 1 + ev + 1;
    if (sv > 0) sa = sv - 1; else sa = -1;
    if (ev > 0) ea = ev - 1; else ea = -1;
    if (sa >= 0 && ea >= 0) { if (ea <= sa) ea = sa + 1; *a = sa; *b = ea; return; }
    if (sa >= 0) { *a = sa; *b = sa + span; return; }
    if (ea >= 0) { *b = ea; *a = ea - span; if (*a < 0) { *a = 0; *b = span; } return; }
    *is_auto = 1;
    *a = 0;
    *b = span;
}

struct gstate {
    struct track cols[MAXTRACK], rows[MAXTRACK];
    int ncols, nrows;
    struct gitem items[MAXGI];
    int nitems;
    uint8_t occ[MAXTRACK * 64];   // occupancy (rows * ncols), rows capped
    uint8_t coll_c[MAXTRACK], coll_r[MAXTRACK];   // auto-fit collapsed tracks
    int af_c, af_r;               // auto-fit ranges: (start+1)*4096+count, 0 = none
};

// ---- subgrid (css-grid-2) ------------------------------------------------------

// 1 = the track list is "subgrid" (named lines around it are fine)
static int tracklist_subgrid(const char* s, int len) {
    if (len <= 0) return 0;
    int pos = 0, found = 0;
    const char* c; int cl;
    while (cv_next(s, len, &pos, &c, &cl)) {
        if (cl > 0 && c[0] == '[') continue;
        if (w_ieq(c, cl, "subgrid")) { found = 1; continue; }
        return 0;
    }
    return found;
}

// a subgrid child of a grid container: its subgridded axes use the parent's
// tracks (its own placement, contributions and geometry are handled in
// lay_grid; g holds its items' placement in its own line numbers)
struct sgchild {
    int box;
    int pc0, pc1, pr0, pr1;   // its area in the parent's grid
    uint8_t subc, subr;       // the subgridded axes
    uint8_t pinned;           // its area is definite (contributions pinned to tracks)
    struct gstate* g;
};

#define MAXSG 64

static struct sgchild* sg_find(struct sgchild* scs, int nsc, int box) {
    for (int i = 0; i < nsc; i++) if (scs[i].box == box) return &scs[i];
    return 0;
}

// window width of the columns [c0, c1) (collapsed tracks contribute nothing
// and lose their gutters)
static int32_t sg_span_w(struct gstate* g, int nc, const uint8_t* coll, int32_t gapc, int c0, int c1) {
    int32_t w = 0;
    for (int c = c0; c < c1 && c < nc; c++) {
        if (c > c0 && !coll[c] && !coll[c - 1]) w += gapc;
        w += coll[c] ? 0 : g->cols[c].size;
    }
    return w;
}

static int32_t sg_item_marg(const struct lbox* b, int side) {
    const struct wlen* m = &b->st->margin[side];
    if (m->t == WL_AUTO) return 0;
    return wl_resolve(*m, 0, 0);
}

// a box's outer parts on one side: margin + border + padding (style values,
// usable before the box's own layout resolved b->b/p)
static int32_t sg_box_side(const struct wstyle* st, int side) {
    const struct wlen* m = &st->margin[side];
    int32_t v = m->t == WL_AUTO ? 0 : wl_resolve(*m, 0, 0);
    v += st->bw[side];
    v += wl_resolve(st->padding[side], 0, 0);
    return v;
}

static int grid_place(struct wlayout* L, int bi, struct gstate* g, int32_t content_w, int32_t gapc,
                      int force_cols, int force_rows, int no_abs) {
    struct lbox* gb = &L->b[bi];
    const struct wstyle* s = gb->st;
    int32_t fs = s->font_size;
    int af;
    const char* cs = s->grid_cols ? css_str(L->ss, s->grid_cols, s->grid_cols_len) : "";
    g->ncols = parse_track_list(cs, s->grid_cols ? s->grid_cols_len : 0, g->cols, MAXTRACK, content_w, gapc, fs, &af, 0, 0, 0, 0);
    g->af_c = af;
    const char* rs = s->grid_rows ? css_str(L->ss, s->grid_rows, s->grid_rows_len) : "";
    g->nrows = parse_track_list(rs, s->grid_rows ? s->grid_rows_len : 0, g->rows, MAXTRACK, (gb->flags & BF_HEIGHT_DEF) ? gb->h - gb->b[0] - gb->b[2] - gb->p[0] - gb->p[2] : -1, 0, fs, &af, 0, 0, 0, 0);
    g->af_r = af;
    struct garea areas[64];
    int arows = 0, acols = 0, na = 0;
    if (s->grid_areas)
        na = parse_areas(css_str(L->ss, s->grid_areas, s->grid_areas_len), s->grid_areas_len, areas, 64, &arows, &acols);
    // a subgridded axis clamps the subgrid's own template areas to the span
    if (na > 0) {
        if (force_rows > 0 && arows > force_rows) {
            for (int i = 0; i < na; i++) {
                if (areas[i].r1 > force_rows) areas[i].r1 = force_rows;
                if (areas[i].r0 >= force_rows) areas[i].r0 = force_rows - 1;
            }
            arows = force_rows;
        }
        if (force_cols > 0 && acols > force_cols) {
            for (int i = 0; i < na; i++) {
                if (areas[i].c1 > force_cols) areas[i].c1 = force_cols;
                if (areas[i].c0 >= force_cols) areas[i].c0 = force_cols - 1;
            }
            acols = force_cols;
        }
    }
    int explicit_cols = g->ncols > acols ? g->ncols : acols;
    int explicit_rows = g->nrows > arows ? g->nrows : arows;
    struct track autot;
    memset(&autot, 0, sizeof autot);
    autot.mink = autot.maxk = TK_AUTO;
    struct track autoc = autot, autor = autot;
    if (s->grid_auto_cols) {
        struct track tt[4]; int a2;
        if (parse_track_list(css_str(L->ss, s->grid_auto_cols, s->grid_auto_cols_len), s->grid_auto_cols_len, tt, 4, content_w, 0, fs, &a2, 0, 0, 0, 0) > 0) autoc = tt[0];
    }
    if (s->grid_auto_rows) {
        struct track tt[4]; int a2;
        if (parse_track_list(css_str(L->ss, s->grid_auto_rows, s->grid_auto_rows_len), s->grid_auto_rows_len, tt, 4, -1, 0, fs, &a2, 0, 0, 0, 0) > 0) autor = tt[0];
    }
    // a subgrid pre-pass forces the track count of the subgridded axis to the
    // span of the child's area in the parent grid (template areas on the
    // subgrid itself clamp to the span)
    if (force_cols > 0) explicit_cols = force_cols;
    if (force_rows > 0) explicit_rows = force_rows;
    while (g->ncols < explicit_cols && g->ncols < MAXTRACK) g->cols[g->ncols++] = autoc;
    if (g->ncols == 0) g->cols[g->ncols++] = autoc;
    int ncols = g->ncols;
    int maxrows = (int)(sizeof g->occ / ncols);
    if (maxrows > MAXTRACK) maxrows = MAXTRACK;
    memset(g->occ, 0, sizeof g->occ);
    g->nitems = 0;
    int cur_r = 0, cur_c = 0;
    int used_rows = explicit_rows;
    int flow_col = s->grid_auto_flow_col, dense = s->grid_auto_flow_dense;
    // item placement (css-grid-1 8.5): fully definite items first, then items
    // locked to one axis, then the cursor walk for the rest
    for (int phase = 0; phase < 3; phase++) {
        for (int c = gb->first; c >= 0 && g->nitems < MAXGI; c = L->b[c].next) {
            struct lbox* cb = &L->b[c];
            if (cb->flags & BF_ABS) {
                if (phase == 0 && !no_abs) {
                    cb->sx = gb->pax + gb->b[3] + gb->p[3];
                    cb->sy = gb->pay + gb->b[0] + gb->p[0];
                    // the hypothetical grid area (css-grid-1 9.2): definite
                    // placement lines only; resolved to px once tracks are sized
                    cb->gax_set = 0;
                    const struct wstyle* as = cb->st;
                    int ac0, ac1, ar0, ar1, aca, ara;
                    resolve_lines(as->gc_start, as->gc_end, explicit_cols, &ac0, &ac1, &aca);
                    resolve_lines(as->gr_start, as->gr_end, explicit_rows, &ar0, &ar1, &ara);
                    if (!aca && !ara) {
                        if (ac1 > explicit_cols) ac1 = explicit_cols;
                        if (ar1 > explicit_rows) ar1 = explicit_rows;
                        if (ac0 < 0) ac0 = 0;
                        if (ar0 < 0) ar0 = 0;
                        if (ac1 <= ac0) ac1 = ac0 + 1;
                        if (ar1 <= ar0) ar1 = ar0 + 1;
                        cb->gax = ac0; cb->gaw = ac1; cb->gay = ar0; cb->gah = ar1;
                        cb->gax_set = 1;
                    }
                    lay_abs_register(L, c);
                }
                continue;
            }
            const struct wstyle* is = cb->st;
            int c0, c1, r0, r1, cauto, rauto;
            int named = 0;
            if (is->grid_area_name && na) {
                const char* nm = css_str(L->ss, is->grid_area_name, is->grid_area_name_len);
                for (int k = 0; k < na; k++)
                    if ((int)strlen(areas[k].name) == is->grid_area_name_len &&
                        !memcmp(areas[k].name, nm, is->grid_area_name_len)) {
                        c0 = areas[k].c0; c1 = areas[k].c1; r0 = areas[k].r0; r1 = areas[k].r1;
                        named = 1;
                        break;
                    }
            }
            if (!named) {
                resolve_lines(is->gc_start, is->gc_end, explicit_cols, &c0, &c1, &cauto);
                resolve_lines(is->gr_start, is->gr_end, explicit_rows, &r0, &r1, &rauto);
            }
            int cdef = named || !cauto, rdef = named || !rauto;
            if (phase == 0 && !(cdef && rdef)) continue;
            if (phase == 1) {
                if (cdef && rdef) continue;        // both definite: phase 0
                if (!flow_col && !rdef) continue;  // row flow: locked to a row
                if (flow_col && !cdef) continue;   // column flow: locked to a column
            }
            if (phase == 2 && cdef && rdef) continue;
            if (c1 > ncols) {
                // implicit columns
                while (g->ncols < c1 && g->ncols < MAXTRACK) g->cols[g->ncols++] = autoc;
                ncols = g->ncols;
                maxrows = (int)(sizeof g->occ / ncols);
                if (maxrows > MAXTRACK) maxrows = MAXTRACK;
            }
            if (c1 > ncols) { c1 = ncols; if (c0 >= c1) c0 = c1 - 1; }
            if (!cdef || !rdef) {
                int cspan = c1 - c0, rspan = r1 - r0;
                if (cspan > ncols) cspan = ncols;
                int found = 0;
                if (cdef) {
                    // definite columns, find the topmost row that fits
                    for (int rr = 0; rr + rspan <= maxrows && !found; rr++) {
                        int ok = 1;
                        for (int r2 = rr; r2 < rr + rspan && ok; r2++)
                            for (int k = c0; k < c1 && ok; k++)
                                if (r2 >= maxrows || g->occ[r2 * ncols + k]) ok = 0;
                        if (ok) { r0 = rr; r1 = rr + rspan; found = 1; }
                    }
                } else if (rdef) {
                    // definite row, find a column run from the cursor
                    if (dense) cur_c = 0;
                    for (int cc = cur_c; cc + cspan <= ncols && !found; cc++) {
                        int ok = 1;
                        for (int rr = r0; rr < r1 && ok; rr++)
                            for (int k = cc; k < cc + cspan; k++) if (rr < maxrows && g->occ[rr * ncols + k]) ok = 0;
                        if (ok) { c0 = cc; c1 = cc + cspan; found = 1; }
                    }
                    if (found) cur_c = c1;
                } else if (!flow_col) {
                    // row flow: walk the cursor over rows/columns
                    if (dense) { cur_r = 0; cur_c = 0; }
                    int rr = cur_r;
                    for (; rr < maxrows && !found; rr++) {
                        for (int cc = (rr == cur_r ? cur_c : 0); cc + cspan <= ncols; cc++) {
                            int ok = 1;
                            for (int r2 = rr; r2 < rr + rspan && ok; r2++)
                                for (int k = cc; k < cc + cspan; k++)
                                    if (r2 >= maxrows || g->occ[r2 * ncols + k]) { ok = 0; break; }
                            if (ok) { c0 = cc; c1 = cc + cspan; r0 = rr; r1 = rr + rspan; found = 1; break; }
                        }
                    }
                    if (found) { cur_r = r0; cur_c = c1; if (cur_c >= ncols) { cur_c = 0; cur_r++; } }
                } else {
                    // column flow: walk the cursor down columns; the implicit
                    // row count is the rows defined by the explicit template
                    // and definite placements (one row otherwise), so items
                    // wrap to the next column instead of stacking down
                    if (dense) { cur_r = 0; cur_c = 0; }
                    int mrows = used_rows > 1 ? used_rows : 1;
                    int cc = cur_c;
                    for (; cc < ncols && !found; cc++) {
                        for (int rr = (cc == cur_c ? cur_r : 0); rr + rspan <= mrows; rr++) {
                            int ok = 1;
                            for (int r2 = rr; r2 < rr + rspan && ok; r2++)
                                for (int k = cc; k < cc + cspan; k++)
                                    if (r2 >= maxrows || g->occ[r2 * ncols + k]) { ok = 0; break; }
                            if (ok) { c0 = cc; c1 = cc + cspan; r0 = rr; r1 = rr + rspan; found = 1; break; }
                        }
                    }
                    if (found) { cur_c = c0; cur_r = r1; if (cur_r >= maxrows) { cur_r = 0; cur_c++; } }
                }
                if (!found) {
                    // implicit track growth: a locked row item opens a column,
                    // the cursor walks open a row (row flow) or a column
                    if (rdef && !flow_col) {
                        c0 = ncols;
                        while (g->ncols < c0 + cspan && g->ncols < MAXTRACK) g->cols[g->ncols++] = autoc;
                        ncols = g->ncols;
                        maxrows = (int)(sizeof g->occ / ncols);
                        if (maxrows > MAXTRACK) maxrows = MAXTRACK;
                        c1 = c0 + cspan;
                    } else if (!flow_col) {
                        c0 = 0; c1 = cspan;
                        r0 = used_rows; r1 = r0 + rspan;
                    } else {
                        c0 = ncols; c1 = c0 + cspan;
                        while (g->ncols < c1 && g->ncols < MAXTRACK) g->cols[g->ncols++] = autoc;
                        ncols = g->ncols;
                        maxrows = (int)(sizeof g->occ / ncols);
                        if (maxrows > MAXTRACK) maxrows = MAXTRACK;
                        r0 = 0; r1 = rspan;
                    }
                }
            }
            if (r1 > maxrows) r1 = maxrows;
            if (r0 >= r1) r0 = r1 - 1;
            if (r0 < 0) { r0 = 0; r1 = 1; }
            for (int rr = r0; rr < r1; rr++)
                for (int k = c0; k < c1 && k < ncols; k++) g->occ[rr * ncols + k] = 1;
            if (r1 > used_rows) used_rows = r1;
            struct gitem* gi = &g->items[g->nitems++];
            gi->box = c; gi->c0 = c0; gi->c1 = c1; gi->r0 = r0; gi->r1 = r1;
        }
    }
    while (g->nrows < used_rows && g->nrows < MAXTRACK) g->rows[g->nrows++] = autor;
    fprintf(stderr, "[place] ncols=%d nrows=%d nitems=%d first=%d\n", g->ncols, g->nrows, g->nitems, gb->first);
    return g->ncols;
}

// sizing context: extra per-track contributions from subgrid items, and the
// subgrid children themselves (whose own intrinsic spread must not apply)
struct gsize_ctx { const int32_t* exmin, *exmax; const struct sgchild* scs; int nsc; };

static int sg_is_child(const struct gsize_ctx* sx, int box) {
    for (int i = 0; sx && i < sx->nsc; i++)
        if (sx->scs[i].box == box && sx->scs[i].subc && sx->scs[i].pinned) return 1;
    return 0;
}

// re-run the "stretch auto tracks" pass after auto-fit collapse: the free
// space is recomputed against the non-collapsed tracks' window only
static void stretch_cols(struct wlayout* L, struct gstate* g, int32_t content_w, int32_t gapc) {
    int nc = g->ncols;
    int nnc = 0, nauto = 0;
    int32_t sum = 0;
    for (int i = 0; i < nc; i++) {
        if (g->coll_c[i]) continue;
        sum += g->cols[i].size;
        nnc++;
        if (g->cols[i].maxk == TK_AUTO) nauto++;
    }
    int32_t free = content_w - sum - gapc * W_MAX(nnc - 1, 0);
    fprintf(stderr, "[stretch] cw=%d gap=%d nnc=%d nauto=%d sum=%d free=%d\n", content_w, gapc, nnc, nauto, sum, free);
    fprintf(stderr, "[stretch] cw=%d gap=%d nnc=%d nauto=%d sum=%d free=%d\n", content_w, gapc, nnc, nauto, sum, free);
    if (free <= 0 || !nauto) return;
    int32_t each = free / nauto, rem = free - each * nauto;
    for (int i = 0; i < nc; i++) if (g->cols[i].maxk == TK_AUTO && !g->coll_c[i]) g->cols[i].size += each;
    if (rem > 0)
        for (int i = 0; i < nc; i++) if (g->cols[i].maxk == TK_AUTO && !g->coll_c[i]) { g->cols[i].size += rem; break; }
    return;
}

static void size_columns(struct wlayout* L, struct gstate* g, int32_t content_w, int32_t gap, int intrinsic_max,
                         int32_t* mn_out, int32_t* mx_out, int mt, const struct gsize_ctx* sx) {
    int nc = g->ncols;
    int32_t minc[MAXTRACK], maxc[MAXTRACK];
    for (int i = 0; i < nc; i++) { minc[i] = 0; maxc[i] = 0; }
    // contributions of single-column items
    for (int k = 0; k < g->nitems; k++) {
        struct gitem* gi = &g->items[k];
        if (gi->c1 - gi->c0 != 1) continue;
        if (sg_is_child(sx, gi->box)) continue;
        int32_t a, z;
        lay_intrinsic(L, gi->box, &a, &z);
        struct lbox* cb = &L->b[gi->box];
        // a replaced item with a ratio and a definite row transfers the row
        // size to the inline axis (css-sizing-4 5.1) when stretch alignment
        // applies to its used size
        int32_t trr = lay_replaced_ratio(L, gi->box);
        if (cb->kind == LB_REPLACED && trr > 0 &&
            cb->st->width.t != WL_LEN && cb->st->height.t != WL_LEN &&
            !(cb->st->contain & CT_SIZE) && gi->r1 - gi->r0 == 1 &&
            g->rows[gi->r0].maxk == TK_FIXED) {
            int as = cb->st->align_self == AL_AUTO ? AL_NORMAL : cb->st->align_self;
            if ((as == AL_STRETCH || as == AL_NORMAL) &&
                !(cb->st->margin[0].t == WL_AUTO || cb->st->margin[2].t == WL_AUTO)) {
                int32_t rsz = g->rows[gi->r0].maxk == TK_FIXED ? (g->rows[gi->r0].minv > g->rows[gi->r0].maxv ? g->rows[gi->r0].minv : g->rows[gi->r0].maxv) : 0;
                int32_t extra = wl_resolve(cb->st->padding[1], 0, 0) + wl_resolve(cb->st->padding[3], 0, 0) + cb->st->bw[1] + cb->st->bw[3];
                int32_t tw = w_muldiv(rsz, trr, 1000) + extra;
                if (tw > a) a = tw;
                if (tw > z) z = tw;
            }
        }
        // margin-trim: the first/last column item's adjoining margin does
        // not count toward the track size
        int32_t m1px = (cb->st->margin[1].t == WL_LEN && !cb->st->margin[1].pct) ? cb->st->margin[1].px : 0;
        int32_t m3px = (cb->st->margin[3].t == WL_LEN && !cb->st->margin[3].pct) ? cb->st->margin[3].px : 0;
        int32_t mm = m1px + m3px;
        if ((mt & MT_INLINE_END) && gi->c1 == nc) mm -= m1px;
        if ((mt & MT_INLINE_START) && gi->c0 == 0) mm -= m3px;
        if (mm < 0) mm = 0;
        if (a + mm > minc[gi->c0]) minc[gi->c0] = a + mm;
        if (z + mm > maxc[gi->c0]) maxc[gi->c0] = z + mm;
    }
    // multi-column items: spread the excess evenly
    for (int k = 0; k < g->nitems; k++) {
        struct gitem* gi = &g->items[k];
        int span = gi->c1 - gi->c0;
        if (span <= 1) continue;
        if (sg_is_child(sx, gi->box)) continue;
        int32_t a, z;
        lay_intrinsic(L, gi->box, &a, &z);
        int32_t have = gap * (span - 1), havez = gap * (span - 1);
        for (int c = gi->c0; c < gi->c1; c++) { have += minc[c]; havez += maxc[c]; }
        if (a > have) for (int c = gi->c0; c < gi->c1; c++) minc[c] += (a - have) / span;
        if (z > havez) for (int c = gi->c0; c < gi->c1; c++) maxc[c] += (z - havez) / span;
    }
    // subgrid items: their contributions land on their own tracks (max merge)
    if (sx && sx->exmin)
        for (int i = 0; i < nc; i++) {
            if (sx->exmin[i] > minc[i]) minc[i] = sx->exmin[i];
            if (sx->exmax && sx->exmax[i] > maxc[i]) maxc[i] = sx->exmax[i];
        }
    // base sizes
    int32_t total_gap = gap * (nc - 1);
    if (mn_out) {
        int32_t a = total_gap, z = total_gap;
        for (int i = 0; i < nc; i++) {
            struct track* t = &g->cols[i];
            int32_t fmin = t->mink == TK_FIXED ? t->minv : 0;
            int32_t lo = t->mink == TK_FIXED ? fmin : minc[i];
            int32_t hi = t->maxk == TK_FIXED ? t->maxv : maxc[i];
            if (hi < lo) hi = lo;
            a += lo;
            z += hi;
        }
        *mn_out = a;
        *mx_out = z;
        (void)intrinsic_max;
        return;
    }
    int32_t used = total_gap;
    int64_t frsum = 0;
    for (int i = 0; i < nc; i++) {
        struct track* t = &g->cols[i];
        int32_t sz;
        switch (t->maxk) {
        case TK_FIXED: sz = t->maxv; if (t->mink == TK_FIXED && t->minv > sz) sz = t->minv; break;
        case TK_PCT: sz = w_muldiv(content_w, t->maxv, 10000); break;
        case TK_MINC: sz = minc[i]; break;
        case TK_MAXC: sz = maxc[i]; break;
        case TK_FITC: { int32_t lim = t->maxv; sz = maxc[i] < lim ? maxc[i] : lim; if (sz < minc[i]) sz = minc[i]; break; }
        case TK_FR: sz = track_fixed_min(t, content_w); if (t->mink == TK_AUTO && minc[i] > sz) sz = minc[i]; frsum += t->maxv; break;
        default: sz = t->mink == TK_FIXED ? t->minv : minc[i]; break; // auto
        }
        if (t->mink == TK_FIXED && sz < t->minv) sz = t->minv;
        if (t->mink == TK_PCT) { int32_t pv = w_muldiv(content_w, t->minv, 10000); if (sz < pv) sz = pv; }
        t->size = sz;
        if (t->maxk != TK_FR) used += sz;
    }
    // fr distribution (with min-content floors)
    if (frsum > 0) {
        uint8_t fixed[MAXTRACK];
        for (int i = 0; i < nc; i++) fixed[i] = g->cols[i].maxk != TK_FR;
        for (int iter = 0; iter < 8; iter++) {
            int32_t free = content_w - used;
            int64_t fs = 0;
            for (int i = 0; i < nc; i++) if (!fixed[i]) fs += g->cols[i].maxv;
            if (fs <= 0) break;
            if (fs < 1000) fs = 1000; // sum of fr < 1 uses only that fraction
            int changed = 0;
            for (int i = 0; i < nc; i++) {
                if (fixed[i]) continue;
                int32_t want = free > 0 ? w_div64((int64_t)free * g->cols[i].maxv, (int32_t)fs) : 0;
                int32_t floor_ = g->cols[i].size;
                if (want < floor_) {
                    fixed[i] = 1;
                    used += floor_;
                    changed = 1;
                }
            }
            if (!changed) {
                for (int i = 0; i < nc; i++)
                    if (!fixed[i]) g->cols[i].size = free > 0 ? w_div64((int64_t)free * g->cols[i].maxv, (int32_t)fs) : g->cols[i].size;
                break;
            }
        }
    } else {
        // no fr: stretch auto tracks into leftover space
        int32_t free = content_w - used;
        int nauto = 0;
        for (int i = 0; i < nc; i++) if (g->cols[i].maxk == TK_AUTO) nauto++;
        if (free > 0 && nauto) {
            // stretch: auto tracks fill the container, free space split equally
            // (the align-content: normal stretch ignores the growth limits)
            int32_t each = free / nauto;
            for (int i = 0; i < nc; i++) if (g->cols[i].maxk == TK_AUTO) g->cols[i].size += each;
        }
    }
}

// margin-trim: child margins adjoining the container's edges are zero. Must
// be re-applied after every lay_box: it re-resolves margins from style.
static void grid_trim_item(struct wlayout* L, struct gstate* g, const struct wstyle* s, struct gitem* gi) {
    int mt = s->margin_trim;
    if (!mt) return;
    struct lbox* cb = &L->b[gi->box];
    if ((mt & MT_BLOCK_START) && gi->r0 == 0) cb->m[0] = 0;
    if ((mt & MT_BLOCK_END) && gi->r1 >= g->nrows) cb->m[2] = 0;
    if ((mt & MT_INLINE_START) && gi->c0 == 0) cb->m[3] = 0;
    if ((mt & MT_INLINE_END) && gi->c1 >= g->ncols) cb->m[1] = 0;
}

// Lay out a subgrid child of the grid container `bi` at the parent's column
// geometry (colx must be final). A column-subgrid child also gets its own
// rows sized from its items and its geometry set (except the final y, which
// needs the parent's rowy — sg_finish). A row-subgrid child keeps its own
// columns; its items' heights contribute to the parent's rowh one by one
// (span-1 here; spanning rows are grown by the caller after the item loop).
// inline contribution of a subgrid child to the parent's tracks: a definite
// width clamps it to the outer size (the content overflows instead)
static void sg_child_contrib(struct wlayout* L, int box, int32_t* a, int32_t* z) {
    struct lbox* sb = &L->b[box];
    const struct wstyle* st = sb->st;
    if (st->width.t == WL_LEN) {
        int32_t extra = sb->p[1] + sb->p[3] + sb->b[1] + sb->b[3];
        int32_t w = wl_resolve(st->width, 0, 0) + (st->box_sizing == BX_BORDER ? 0 : extra);
        *a = *z = w;
        return;
    }
    lay_intrinsic(L, box, a, z);
    if (st->max_w.t == WL_LEN) {
        int32_t m = wl_resolve(st->max_w, 0, 0) + (st->box_sizing == BX_BORDER ? 0 : sb->p[1] + sb->p[3] + sb->b[1] + sb->b[3]);
        if (*z > m) *z = m;
        if (*a > m) *a = m;
    }
    if (st->min_w.t == WL_LEN) {
        int32_t m = wl_resolve(st->min_w, 0, 0) + (st->box_sizing == BX_BORDER ? 0 : sb->p[1] + sb->p[3] + sb->b[1] + sb->b[3]);
        if (*a < m) *a = m;
        if (*z < m) *z = m;
    }
}

static void sg_child(struct wlayout* L, int bi, struct gstate* g, struct sgchild* sc,
                     int32_t w, int32_t gapc, int32_t* rowh, int nr, const int32_t* colx, int nc,
                     const uint8_t* coll_c, int32_t cleft, int32_t ctop, int32_t fh) {
    struct lbox* chb = &L->b[sc->box];
    const struct wstyle* chs = chb->st;
    lb_resolve_box_sides(L, sc->box, w);
    chb = &L->b[sc->box];
    int js_c = chb->st->justify_self == AL_AUTO ? L->b[bi].st->justify_items : chb->st->justify_self;
    if (js_c == AL_WM_START) js_c = AL_START;
    else if (js_c == AL_WM_END) js_c = AL_END;
    // the child's border-box width: a definite width wins; stretch fills the
    // window; keyword/auto widths shrink to fit
    int32_t cw = w - chb->m[1] - chb->m[3];
    int32_t extra_w = chb->p[1] + chb->p[3] + chb->b[1] + chb->b[3];
    if (chb->st->width.t == WL_LEN) {
        cw = wl_resolve(chb->st->width, w, 0) + (chs->box_sizing == BX_BORDER ? 0 : extra_w);
    } else if (chb->st->width.t == WL_MIN || chb->st->width.t == WL_MAX || chb->st->width.t == WL_FIT) {
        int32_t mn2, mx2;
        lay_intrinsic(L, sc->box, &mn2, &mx2);
        cw = chb->st->width.t == WL_MIN ? mn2 : chb->st->width.t == WL_MAX ? mx2 : lay_shrink_width(L, sc->box, w - chb->m[1] - chb->m[3]);
    } else if ((js_c != AL_STRETCH && js_c != AL_NORMAL && js_c != AL_AUTO) || chb->kind == LB_REPLACED) {
        cw = lay_shrink_width(L, sc->box, w - chb->m[1] - chb->m[3]);
    }
    if (cw < 0) cw = 0;
    chb->w = cw;
    chb->flags |= BF_LAID;      // the child is laid out manually here
    // provisional absolute origin (fixed up in sg_finish once rowy is known)
    chb->pax = L->b[bi].pax + cleft + colx[sc->pc0];
    chb->pay = L->b[bi].pay + ctop;
    chb->lparent = bi;
    // its own column geometry when the inline axis is NOT subgridded
    int32_t colx_c[MAXTRACK + 1];
    int own_cols = 0;
    int32_t gapc_c = 0;
    if (!sc->subc) {
        int32_t cwid = cw - chb->b[1] - chb->b[3] - chb->p[1] - chb->p[3];
        if (cwid < 0) cwid = 0;
        gapc_c = wl_resolve(chs->column_gap, cwid, 0);
        size_columns(L, sc->g, cwid, gapc_c, 0, 0, 0, chs->margin_trim, 0);
        own_cols = sc->g->ncols;
        if (own_cols < 1) own_cols = 1;
        int32_t x = 0;
        for (int i = 0; i < own_cols; i++) { colx_c[i] = x; x += sc->g->cols[i].size + gapc_c; }
        colx_c[own_cols] = x - gapc_c;
    }
    // abs children of the child box: register now (the pre-pass skipped them)
    for (int c2 = chb->first; c2 >= 0; c2 = L->b[c2].next) {
        if (!(L->b[c2].flags & BF_ABS)) continue;
        L->b[c2].sx = chb->pax + chb->b[3] + chb->p[3];
        L->b[c2].sy = chb->pay + chb->b[0] + chb->p[0];
        lay_abs_register(L, c2);
    }
    // lay out its items; the inline positions are final here
    for (int q = 0; q < sc->g->nitems; q++) {
        struct gitem* si = &sc->g->items[q];
        struct lbox* sb = &L->b[si->box];
        int32_t wi, xoff;
        if (sc->subc) {
            int c0 = sc->pc0 + si->c0, c1 = sc->pc0 + si->c1;
            if (c1 > nc) { c1 = nc; if (c0 >= c1) c0 = c1 - 1; }
            if (c0 < sc->pc0) c0 = sc->pc0;
            if (c1 <= c0) c1 = c0 + 1;
            wi = sg_span_w(g, nc, coll_c, gapc, c0, c1);
            // the child's own border/padding sit at the edges of its span
            if (c0 == sc->pc0) wi -= chb->b[3] + chb->p[3];
            if (c1 == sc->pc1) wi -= chb->b[1] + chb->p[1];
            xoff = colx[c0] - colx[sc->pc0];
        } else {
            int c0 = si->c0, c1 = si->c1;
            if (c1 > own_cols) { c1 = own_cols; if (c0 >= c1) c0 = c1 - 1; }
            if (c1 <= c0) c1 = c0 + 1;
            wi = 0;
            for (int c = c0; c < c1; c++) { if (c > c0) wi += gapc_c; wi += sc->g->cols[c].size; }
            xoff = colx_c[c0];
        }
        if (wi < 0) wi = 0;
        lb_resolve_box_sides(L, si->box, wi);
        sb = &L->b[si->box];
        const struct wstyle* is2 = sb->st;
        int js = is2->justify_self == AL_AUTO ? chs->justify_items : is2->justify_self;
        int32_t fwi = -1;
        int32_t avail = wi - sb->m[1] - sb->m[3];
        if (is2->width.t != WL_LEN && sb->kind != LB_REPLACED) {
            if (js == AL_STRETCH || js == AL_NORMAL || js == AL_AUTO) fwi = avail;
            else fwi = lay_shrink_width(L, si->box, avail);
        }
        sb->pax = chb->pax + xoff;
        sb->pay = chb->pay;
        sb->cbh = -1;
        lay_box(L, si->box, wi, fwi, -1);
        sb = &L->b[si->box];
        if (js == AL_WM_START) js = AL_START;
        else if (js == AL_WM_END) js = AL_END;
        int32_t fx = wi - sb->w - sb->m[1] - sb->m[3];
        if (fx < 0) fx = 0;
        sb->x = chb->b[3] + chb->p[3] + xoff + sb->m[3];
        if (js == AL_CENTER) sb->x += fx / 2;
        else if (js == AL_END || js == AL_RIGHT) sb->x += fx;
        sb->lparent = sc->box;
    }
    if (sc->subr) {
        // the rows are the parent's: the items' margin-box heights contribute
        // to the parent's rows one by one
        for (int q = 0; q < sc->g->nitems; q++) {
            struct gitem* si = &sc->g->items[q];
            struct lbox* sb = &L->b[si->box];
            if (si->r1 - si->r0 != 1) continue;
            int r0 = sc->pr0 + si->r0;
            if (r0 >= nr) r0 = nr - 1;
            if (r0 < 0) continue;
            int32_t h = sb->h + sb->m[0] + sb->m[2];
            if (h > rowh[r0]) rowh[r0] = h;
        }
        // the child's own box parts along the stacking edges
        if (sc->pr0 < nr) rowh[sc->pr0] += chb->m[0] + chb->b[0] + chb->p[0];
        if (sc->pr1 - 1 >= 0 && sc->pr1 - 1 < nr) rowh[sc->pr1 - 1] += chb->m[2] + chb->b[2] + chb->p[2];
        chb->h = 0;    // final in sg_finish
        return;
    }
    // the child's own rows: its row template + implicit tracks (grid_place
    // grew the placement to sc->g->nrows with grid-auto-rows)
    struct track rowt[MAXTRACK];
    int nrc = 0, af;
    const char* rs = chs->grid_rows ? css_str(L->ss, chs->grid_rows, chs->grid_rows_len) : "";
    nrc = parse_track_list(rs, chs->grid_rows ? chs->grid_rows_len : 0, rowt, MAXTRACK, -1, 0, chs->font_size, &af, 0, 0, 0, 0);
    struct track autor;
    memset(&autor, 0, sizeof autor);
    autor.mink = autor.maxk = TK_AUTO;
    if (chs->grid_auto_rows) {
        struct track tt[4]; int a2;
        if (parse_track_list(css_str(L->ss, chs->grid_auto_rows, chs->grid_auto_rows_len), chs->grid_auto_rows_len, tt, 4, -1, 0, chs->font_size, &a2, 0, 0, 0, 0) > 0) autor = tt[0];
    }
    while (nrc < sc->g->nrows && nrc < MAXTRACK) rowt[nrc++] = autor;
    while (nrc < 1 && nrc < MAXTRACK) rowt[nrc++] = autor;
    if (nrc > MAXTRACK) nrc = MAXTRACK;
    int32_t gapr_c = wl_resolve(chs->row_gap, 0, 0);
    int32_t bpv2 = chb->b[0] + chb->b[2] + chb->p[0] + chb->p[2];
    int32_t rowh_c[MAXTRACK];
    for (int r = 0; r < nrc; r++) {
        struct track* t = &rowt[r];
        rowh_c[r] = t->maxk == TK_FIXED ? (t->minv > t->maxv ? t->minv : t->maxv) : 0;
    }
    for (int q = 0; q < sc->g->nitems; q++) {
        struct gitem* si = &sc->g->items[q];
        struct lbox* sb = &L->b[si->box];
        if (si->r1 - si->r0 != 1) continue;
        int r0 = si->r0 < nrc ? si->r0 : nrc - 1;
        struct track* t = &rowt[r0];
        if (t->maxk == TK_FIXED) continue;
        int32_t h = sb->h + sb->m[0] + sb->m[2];
        if (h > rowh_c[r0]) rowh_c[r0] = h;
    }
    for (int q = 0; q < sc->g->nitems; q++) {
        struct gitem* si = &sc->g->items[q];
        struct lbox* sb = &L->b[si->box];
        if (si->r1 - si->r0 <= 1) continue;
        int r0 = si->r0 < nrc ? si->r0 : nrc - 1;
        int r1 = si->r1 <= nrc ? si->r1 : nrc;
        if (r1 <= r0) r1 = r0 + 1;
        int32_t h = sb->h + sb->m[0] + sb->m[2];
        int32_t have = gapr_c * (r1 - r0 - 1);
        for (int r = r0; r < r1; r++) have += rowh_c[r];
        struct track* t = &rowt[r1 - 1];
        if (h > have && t->maxk != TK_FIXED) rowh_c[r1 - 1] += h - have;
    }
    // stacking-axis self alignment within each item's row area
    // a forced border-box height (align-self stretch into the parent's row area)
    // stretches the child's own auto rows first (align-content: normal = stretch)
    if (fh > 0 && chs->height.t != WL_LEN && nrc > 0) {
        int32_t inner_c = fh - bpv2;
        if (inner_c < 0) inner_c = 0;
        int32_t total_c2 = 0;
        for (int r = 0; r < nrc; r++) total_c2 += rowh_c[r];
        total_c2 += nrc > 1 ? gapr_c * (nrc - 1) : 0;
        int32_t afree_c = inner_c - total_c2;
        if (afree_c > 0) {
            int ac_c = chs->align_content;
            if (ac_c == AL_WM_START) ac_c = AL_START;
            else if (ac_c == AL_WM_END) ac_c = AL_END;
            if (ac_c == AL_NORMAL || ac_c == AL_STRETCH) {
                int nauto = 0;
                for (int r = 0; r < nrc; r++) if (rowt[r].maxk == TK_AUTO) nauto++;
                if (nauto > 0) {
                    int32_t each = afree_c / nauto;
                    for (int r = 0; r < nrc; r++) if (rowt[r].maxk == TK_AUTO) rowh_c[r] += each;
                    afree_c -= each * nauto;
                    if (afree_c > 0) {
                        each = afree_c / nauto;
                        for (int r = 0; r < nrc; r++) if (rowt[r].maxk == TK_AUTO) rowh_c[r] += each;
                    }
                }
            }
        }
    }
    int32_t rowy_c[MAXTRACK + 1];
    {
        int32_t y = 0;
        for (int r = 0; r < nrc; r++) { rowy_c[r] = y; y += rowh_c[r] + gapr_c; }
        rowy_c[nrc] = y - (nrc ? gapr_c : 0);
    }
    // stacking-axis self alignment within each item's row area
    for (int q = 0; q < sc->g->nitems; q++) {
        struct gitem* si = &sc->g->items[q];
        struct lbox* sb = &L->b[si->box];
        int r0 = si->r0 < nrc ? si->r0 : nrc - 1;
        int r1 = si->r1 <= nrc ? si->r1 : nrc;
        if (r1 <= r0) r1 = r0 + 1;
        int32_t area = gapr_c * (r1 - r0 - 1);
        for (int r = r0; r < r1; r++) area += rowh_c[r];
        int as = sb->st->align_self == AL_AUTO ? chs->align_items : sb->st->align_self;
        if (as == AL_WM_START) as = AL_START;
        else if (as == AL_WM_END) as = AL_END;
        sb->y = chb->b[0] + chb->p[0] + rowy_c[r0] + sb->m[0];
        sb->lparent = sc->box;
        int32_t fy = area - sb->h - sb->m[0] - sb->m[2];
        if (fy < 0) fy = 0;
        if (as == AL_CENTER) sb->y += fy / 2;
        else if (as == AL_END) sb->y += fy;
        else if ((as == AL_STRETCH || as == AL_NORMAL) && sb->st->height.t != WL_LEN && sb->kind != LB_REPLACED && fy > 0) {
            int32_t want = area - sb->m[0] - sb->m[2];
            if (want > sb->h) lay_box(L, si->box, sb->w, sb->w, want);
            sb = &L->b[si->box];
        }
    }
    // the child's border-box height and its baseline (first row-0 item)
    int32_t total = 0;
    for (int r = 0; r < nrc; r++) total += rowh_c[r] + (r ? gapr_c : 0);
    int32_t bpv = bpv2;
    chb->h = total + bpv;
    if (chs->height.t == WL_LEN)
        chb->h = wl_resolve(chs->height, 0, 0) + (chs->box_sizing == BX_BORDER ? 0 : bpv);
    else {
        if (chs->min_h.t == WL_LEN) {
            int32_t m = wl_resolve(chs->min_h, 0, 0) + (chs->box_sizing == BX_BORDER ? 0 : bpv);
            if (chb->h < m) chb->h = m;
        }
        if (chs->max_h.t == WL_LEN) {
            int32_t m = wl_resolve(chs->max_h, 0, 0) + (chs->box_sizing == BX_BORDER ? 0 : bpv);
            if (chb->h > m) chb->h = m;
        }
    }
    chb->cbh = chb->h - bpv;
    chb->baseline = -1;
    for (int q = 0; q < sc->g->nitems; q++) {
        struct gitem* si = &sc->g->items[q];
        struct lbox* sb = &L->b[si->box];
        if (si->r0 != 0 || sb->baseline < 0) continue;
        chb->baseline = sb->y + sb->baseline;
        break;
    }
}

// Final positions of a subgrid child and its items, once the parent's rowy
// is computed (row-subgrid children take their height from the parent's rows).
static void sg_finish(struct wlayout* L, int bi, struct sgchild* sc, const struct gstate* g,
                      int32_t* rowh, int nr, const int32_t* colx, int nc, const uint8_t* coll_r,
                      const uint8_t* coll_c, const int32_t* rowy, int32_t gapr, int32_t gapc, int32_t cleft, int32_t ctop) {
    struct lbox* chb = &L->b[sc->box];
    const struct wstyle* chs = chb->st;
    chb->x = cleft + colx[sc->pc0] + chb->m[3];
    if (sc->subr) {
        // the child's height comes from the parent's rows it spans; the row
        // sizes already include the child's own box parts (and margins), so
        // the border box is the row area minus the margins
        int32_t ch2 = 0;
        for (int r = sc->pr0; r < sc->pr1 && r < nr; r++) {
            if (r > sc->pr0 && !coll_r[r] && !coll_r[r - 1]) ch2 += gapr;
            ch2 += coll_r[r] ? 0 : rowh[r];
        }
        chb->h = ch2 - chb->m[0] - chb->m[2];
        if (chb->h < 0) chb->h = 0;
        int32_t bp = chb->b[0] + chb->b[2] + chb->p[0] + chb->p[2];
        int32_t mnh = chs->min_h.t == WL_LEN ? wl_resolve(chs->min_h, ch2, 0) + bp : 0;
        int32_t mxh = chs->max_h.t == WL_LEN ? wl_resolve(chs->max_h, ch2, 0) + bp : 0;
        if (chb->h < mnh) chb->h = mnh;
        if (mxh > 0 && chb->h > mxh) chb->h = mxh;
        chb->cbh = chb->h - bp;
        chb->y = ctop + rowy[sc->pr0] + chb->m[0];
        // the items' final y (and stretch within their parent-row area)
        for (int q = 0; q < sc->g->nitems; q++) {
            struct gitem* si = &sc->g->items[q];
            struct lbox* sb = &L->b[si->box];
            int r0 = sc->pr0 + si->r0, r1 = sc->pr0 + si->r1;
            if (r1 > nr) r1 = nr;
            if (r0 >= r1) { r0 = r1 - 1; if (r0 < 0) continue; }
            int32_t area = gapr * (r1 - r0 - 1);
            for (int r = r0; r < r1; r++) area += coll_r[r] ? 0 : rowh[r];
            int as = sb->st->align_self == AL_AUTO ? chs->align_items : sb->st->align_self;
            if (as == AL_WM_START) as = AL_START;
            else if (as == AL_WM_END) as = AL_END;
            sb->y = chb->b[0] + chb->p[0] + (rowy[r0] - rowy[sc->pr0]) + sb->m[0];
            int32_t fy = area - sb->h - sb->m[0] - sb->m[2];
            if (fy < 0) fy = 0;
            if (as == AL_CENTER) sb->y += fy / 2;
            else if (as == AL_END) sb->y += fy;
            else if ((as == AL_STRETCH || as == AL_NORMAL) && sb->st->height.t != WL_LEN && sb->kind != LB_REPLACED && fy > 0) {
                int32_t want = area - sb->m[0] - sb->m[2];
                if (want > sb->h) { lay_box(L, si->box, sb->w, sb->w, want); sb = &L->b[si->box]; }
            }
            sb->pax = chb->pax + sb->x;
            sb->pay = chb->pay + sb->y;
        }
    } else {
        int32_t area = 0;
        for (int r = sc->pr0; r < sc->pr1 && r < nr; r++) {
            if (r > sc->pr0 && !coll_r[r] && !coll_r[r - 1]) area += gapr;
            area += coll_r[r] ? 0 : rowh[r];
        }
        if (area < 0) area = 0;
        chb->y = ctop + rowy[sc->pr0] + chb->m[0];
        // align-self in the parent's block axis: stretch to the row area
        // (the child's own auto rows take the extra space), center/end shift
        int as2 = chs->align_self == AL_AUTO ? L->b[bi].st->align_items : chs->align_self;
        if (as2 == AL_WM_START) as2 = AL_START;
        else if (as2 == AL_WM_END) as2 = AL_END;
        int trh = chs->aspect_ratio > 0 && chs->width.t == WL_LEN && !(chs->contain & CT_SIZE);
        if ((as2 == AL_STRETCH || as2 == AL_NORMAL) && chs->height.t != WL_LEN &&
            chb->kind != LB_REPLACED && !trh) {
            int32_t want = area - chb->m[0] - chb->m[2];
            if (want > chb->h) {
                sg_child(L, bi, g, sc, chb->w + chb->m[1] + chb->m[3], gapc, 0, nr,
                         colx, nc, coll_c, cleft, ctop, want);
            }
        }
        chb = &L->b[sc->box];
        if (as2 == AL_CENTER) chb->y += (area - chb->h - chb->m[0] - chb->m[2]) / 2;
        else if (as2 == AL_END || as2 == AL_RIGHT)
            chb->y += area - chb->h - chb->m[0] - chb->m[2];
        for (int q = 0; q < sc->g->nitems; q++) {
            struct gitem* si = &sc->g->items[q];
            struct lbox* sb = &L->b[si->box];
            sb->pax = chb->pax + sb->x;
            sb->pay = chb->pay + sb->y;
        }
    }
    chb->pax = L->b[bi].pax + chb->x;
    chb->pay = L->b[bi].pay + chb->y;
    // abs children of the child: static positions are final now
    if (chb->flags & BF_POSITIONED) {
        int any = 0;
        for (int a = chb->abs_head; a >= 0; a = L->b[a].abs_next) {
            L->b[a].sx = chb->pax + chb->b[3] + chb->p[3];
            L->b[a].sy = chb->pay + chb->b[0] + chb->p[0];
            any = 1;
        }
        if (any) lay_abs_children(L, sc->box);
    }
    (void)chs;
    (void)g;
    (void)nc;
    (void)colx;
    (void)cleft;
}

void lay_grid(struct wlayout* L, int bi, int32_t content_w, int32_t* content_h) {
    struct gstate* g = (struct gstate*)w_malloc(sizeof(struct gstate));
    if (!g) { *content_h = 0; return; }
    struct lbox* gb = &L->b[bi];
    const struct wstyle* s = gb->st;
    int32_t inner_h = (gb->flags & BF_HEIGHT_DEF) ? gb->h - gb->b[0] - gb->b[2] - gb->p[0] - gb->p[2] : -1;
    int32_t gapc = wl_resolve(s->column_gap, content_w, 0);
    // a percentage row gap resolves against the content-box height; when the
    // height is indefinite a definite min-height is the basis
    int32_t hbasis = 0;
    if (inner_h > 0) hbasis = inner_h;
    else if (s->min_h.t == WL_LEN) {
        hbasis = s->min_h.px;
        if (s->box_sizing == BX_BORDER) hbasis -= gb->b[0] + gb->b[2] + gb->p[0] + gb->p[2];
        if (hbasis < 0) hbasis = 0;
    }
    int32_t gapr = wl_resolve(s->row_gap, hbasis, 0);
    grid_place(L, bi, g, content_w, gapc, 0, 0, 0);
    int nc = g->ncols;
    // subgrid children (css-grid-2): collect them, place their items within
    // the parent's span, and compute their per-track inline contributions
    struct sgchild scs[MAXSG];
    int nsc = 0;
    int32_t exmin[MAXTRACK], exmax[MAXTRACK];
    memset(exmin, 0, sizeof exmin);
    memset(exmax, 0, sizeof exmax);
    for (int k = 0; k < g->nitems && nsc < MAXSG; k++) {
        struct gitem* gi = &g->items[k];
        struct lbox* cb = &L->b[gi->box];
        if (cb->fc != FC_GRID) continue;
        if (cb->st->wmode != s->wmode) continue;    // orthogonal subgrids: not supported
        const struct wstyle* cs2 = cb->st;
        int subc = tracklist_subgrid(cs2->grid_cols ? css_str(L->ss, cs2->grid_cols, cs2->grid_cols_len) : "",
                                     cs2->grid_cols ? cs2->grid_cols_len : 0);
        int subr = tracklist_subgrid(cs2->grid_rows ? css_str(L->ss, cs2->grid_rows, cs2->grid_rows_len) : "",
                                     cs2->grid_rows ? cs2->grid_rows_len : 0);
        if (!subc && !subr) continue;
        struct sgchild* sc = &scs[nsc];
        sc->box = gi->box;
        sc->pc0 = gi->c0; sc->pc1 = gi->c1 < nc ? gi->c1 : nc;
        sc->pr0 = gi->r0; sc->pr1 = gi->r1;
        if (sc->pc1 - sc->pc0 < 1) continue;
        if (sc->pr1 - sc->pr0 < 1) { sc->pr0 = gi->r0; sc->pr1 = gi->r0 + 1; }
        sc->subc = (uint8_t)subc;
        sc->pinned = 1;
        sc->subr = (uint8_t)subr;
        sc->g = (struct gstate*)w_malloc(sizeof(struct gstate));
        if (!sc->g) continue;
        nsc++;
        grid_place(L, sc->box, sc->g, content_w, gapc,
                   subc ? sc->pc1 - sc->pc0 : 0, subr ? sc->pr1 - sc->pr0 : 0, 1);
        if (subc) {
            // the subgrid's own margin/border/padding contribute at the edges
            // of its span (its items' contributions cover the content only)
            struct lbox* sb = &L->b[sc->box];
            int32_t lo = sg_box_side(sb->st, 3);
            int32_t hi = sg_box_side(sb->st, 1);
            int pc1e = sc->pc1 < nc ? sc->pc1 : nc;
            exmin[sc->pc0] += lo;
            exmax[sc->pc0] += lo;
            exmin[pc1e - 1] += hi;
            exmax[pc1e - 1] += hi;
        }
        if (!subc) continue;
        for (int q = 0; q < sc->g->nitems; q++) {
            struct gitem* si = &sc->g->items[q];
            int32_t a, z;
            sg_child_contrib(L, si->box, &a, &z);
            struct lbox* sb = &L->b[si->box];
            int32_t m1px = sg_item_marg(sb, 1), m3px = sg_item_marg(sb, 3);
            int32_t mm = m1px + m3px;
            int span = si->c1 - si->c0;
            int pc = sc->pc0 + si->c0;
            if (pc + span > nc) span = nc - pc;
            if (span < 1) continue;
            if (span == 1) {
                if (a + mm > exmin[pc]) exmin[pc] = a + mm;
                if (z + mm > exmax[pc]) exmax[pc] = z + mm;
            } else {
                int32_t have = gapc * (span - 1), havez = gapc * (span - 1);
                for (int c = pc; c < pc + span; c++) { have += exmin[c]; havez += exmax[c]; }
                if (a + mm > have) for (int c = pc; c < pc + span; c++) exmin[c] += (a + mm - have) / span;
                if (z + mm > havez) for (int c = pc; c < pc + span; c++) exmax[c] += (z + mm - havez) / span;
            }
        }
    }
    // the subgrids' own margin/border/padding contribute at the edges of their
    // spans (their items' contributions cover the content only)
    for (int i = 0; i < nsc; i++) {
        if (!scs[i].subc) continue;
        struct lbox* sb = &L->b[scs[i].box];
        int32_t lo = sg_box_side(sb->st, 3);
        int32_t hi = sg_box_side(sb->st, 1);
        int pc1e = scs[i].pc1 < nc ? scs[i].pc1 : nc;
        exmin[scs[i].pc0] += lo;
        exmax[scs[i].pc0] += lo;
        exmin[pc1e - 1] += hi;
        exmax[pc1e - 1] += hi;
    }
    struct gsize_ctx sx;
    memset(&sx, 0, sizeof sx);
    if (nsc) { sx.exmin = exmin; sx.exmax = exmax; sx.scs = scs; sx.nsc = nsc; }
    size_columns(L, g, content_w, gapc, 0, 0, 0, s->margin_trim, nsc ? &sx : 0);
    nc = g->ncols;
    int nr = g->nrows;
    // auto-fit: tracks not covered by any item collapse to zero size and
    // lose their gutters (a single gutter remains between the non-collapsed
    // tracks either side of a collapsed run)
    {
        uint8_t usedt[MAXTRACK];
        memset(g->coll_c, 0, sizeof g->coll_c);
        memset(g->coll_r, 0, sizeof g->coll_r);
        if (g->af_c) {
            int st = g->af_c / 4096 - 1, cnt = g->af_c % 4096;
            memset(usedt, 0, sizeof usedt);
            for (int k = 0; k < g->nitems; k++)
                for (int c = g->items[k].c0; c < g->items[k].c1 && c < nc; c++) usedt[c] = 1;
            int collapsed = 0;
            for (int i = st; i < st + cnt && i < nc; i++) if (!usedt[i]) { g->coll_c[i] = 1; g->cols[i].size = 0; collapsed++; }
            // stretch: collapsed tracks are removed from the window including
            // their gutters, so the remaining auto tracks still fill the container
            if (collapsed) stretch_cols(L, g, content_w, gapc);
        }
        if (g->af_r) {
            int st = g->af_r / 4096 - 1, cnt = g->af_r % 4096;
            memset(usedt, 0, sizeof usedt);
            for (int k = 0; k < g->nitems; k++)
                for (int r = g->items[k].r0; r < g->items[k].r1 && r < nr; r++) usedt[r] = 1;
            int collapsed = 0;
            for (int i = st; i < st + cnt && i < nr; i++) if (!usedt[i]) { g->coll_r[i] = 1; g->rows[i].size = 0; collapsed++; }
        }
    }
    // justify-content: distribute the non-collapsed tracks in the inline axis
    int32_t jc_shift = 0, jc_between = 0;
    {
        int32_t sumw = 0; int nnc = 0;
        for (int i = 0; i < nc; i++) if (!g->coll_c[i]) { sumw += g->cols[i].size; nnc++; }
        if (content_w > sumw && nnc > 0) {
            int32_t jfree = content_w - sumw;
            int ngap = nnc - 1;   // gaps follow visible (non-collapsed) tracks
            int jc = s->justify_content;
            if (jc == AL_WM_START) jc = AL_START;
            else if (jc == AL_WM_END) jc = AL_END;
            if (jc == AL_STRETCH || jc == AL_NORMAL) {
                // auto tracks stretch equally into the free space
                int32_t nauto = 0;
                for (int i = 0; i < nc; i++) if (g->cols[i].maxk == TK_AUTO && !g->coll_c[i]) nauto++;
                jfree -= (nnc - 1) * gapc;
                if (nauto > 0) {
                    int32_t each = jfree / nauto;
                    for (int i = 0; i < nc; i++) if (g->cols[i].maxk == TK_AUTO && !g->coll_c[i]) g->cols[i].size += each;
                    jfree -= each * nauto;
                    if (jfree > 0) {
                        int32_t each2 = jfree / nauto;
                        for (int i = 0; i < nc; i++) if (g->cols[i].maxk == TK_AUTO && !g->coll_c[i]) g->cols[i].size += each2;
                    }
                }
            }
            if (jc == AL_CENTER) jc_shift = jfree / 2;
            else if (jc == AL_END || jc == AL_RIGHT) jc_shift = jfree;
            else if (jc == AL_SPACE_BETWEEN && nnc > 1) jc_between = (jfree - ngap * gapc) / (nnc - 1);
            else if (jc == AL_SPACE_AROUND) { jc_between = (jfree - ngap * gapc) / nnc; jc_shift = jc_between / 2; }
            else if (jc == AL_SPACE_EVENLY) { jc_between = (jfree - ngap * gapc) / (nnc + 1); jc_shift = jc_between; }
        }
    }
    int32_t colx[MAXTRACK + 1];
    {
        int32_t x = jc_shift; int lastn = -1;
        for (int i = 0; i < nc; i++) {
            if (g->coll_c[i]) { colx[i] = x; continue; }
            if (lastn >= 0) x += gapc + jc_between;
            colx[i] = x;
            x += g->cols[i].size;
            lastn = i;
        }
        colx[nc] = x;
    }
    // lay out items at their column widths -> row heights
    int32_t rowh[MAXTRACK];
    int32_t cleft0 = gb->b[3] + gb->p[3], ctop0 = gb->b[0] + gb->p[0];
    for (int r = 0; r < nr; r++) {
        struct track* t = &g->rows[r];
        rowh[r] = t->maxk == TK_FIXED ? t->maxv : (t->maxk == TK_PCT && inner_h >= 0) ? w_muldiv(inner_h, t->maxv, 10000) : 0;
        if (t->mink == TK_FIXED && rowh[r] < t->minv) rowh[r] = t->minv;
        if (g->coll_r[r]) rowh[r] = 0;
    }
    for (int k = 0; k < g->nitems; k++) {
        struct gitem* gi = &g->items[k];
        struct lbox* cb = &L->b[gi->box];
        int32_t w = 0;
        for (int c = gi->c0; c < gi->c1 && c < nc; c++) { if (c > gi->c0 && !g->coll_c[c] && !g->coll_c[c - 1]) w += gapc; w += g->coll_c[c] ? 0 : g->cols[c].size; }
        if (gi->c1 > nc) w = colx[nc] - colx[gi->c0];
        struct sgchild* sc = sg_find(scs, nsc, gi->box);
        if (sc) {
            sg_child(L, bi, g, sc, w, gapc, rowh, nr, colx, nc, g->coll_c, cleft0, ctop0, 0);
            cb = &L->b[gi->box];
        } else {
        lb_resolve_box_sides(L, gi->box, w);
        cb = &L->b[gi->box];
        grid_trim_item(L, g, s, gi);
        int js = cb->st->justify_self == AL_AUTO ? s->justify_items : cb->st->justify_self;
        int32_t fw = -1;
        int32_t avail = w - cb->m[1] - cb->m[3];
        if (cb->st->width.t != WL_LEN && cb->kind != LB_REPLACED) {
            // a definite block size and a ratio make the inline size
            // transferred: stretch does not apply (css-sizing-4 5.1)
            int tr = cb->st->aspect_ratio > 0 && cb->st->height.t == WL_LEN && !(cb->st->contain & CT_SIZE);
            if (!tr && (js == AL_STRETCH || js == AL_NORMAL || js == AL_AUTO)) fw = avail;
            else fw = lay_shrink_width(L, gi->box, avail);
        }
        cb->pax = gb->pax + gb->b[3] + gb->p[3] + colx[gi->c0];
        cb->pay = gb->pay + gb->b[0] + gb->p[0];
        cb->cbh = -1;
        lay_box(L, gi->box, w, fw, -1);
        cb = &L->b[gi->box];
        grid_trim_item(L, g, s, gi);
        }
        if (gi->r1 - gi->r0 == 1) {
            struct track* t = &g->rows[gi->r0];
            if (!(sc && sc->subr) && t->maxk != TK_FIXED && !(t->maxk == TK_PCT && inner_h >= 0)) {
                int32_t h = cb->h + cb->m[0] + cb->m[2];
                if (h > rowh[gi->r0]) rowh[gi->r0] = h;
            }
        }
    }
    // subgrid items spanning several of the parent's rows: grow the last row
    for (int i = 0; i < nsc; i++) {
        struct sgchild* sc = &scs[i];
        if (!sc->subr) continue;
        for (int q = 0; q < sc->g->nitems; q++) {
            struct gitem* si = &sc->g->items[q];
            if (si->r1 - si->r0 <= 1) continue;
            struct lbox* sb = &L->b[si->box];
            int r0 = sc->pr0 + si->r0, r1 = sc->pr0 + si->r1;
            if (r1 > nr) r1 = nr;
            if (r0 >= r1) { r0 = r1 - 1; if (r0 < 0) continue; }
            int32_t h = sb->h + sb->m[0] + sb->m[2];
            int32_t have = gapr * (r1 - r0 - 1);
            for (int r = r0; r < r1; r++) have += rowh[r];
            if (h > have) rowh[r1 - 1] += h - have;
        }
    }
    // spanning items: grow the last row they span
    for (int k = 0; k < g->nitems; k++) {
        struct gitem* gi = &g->items[k];
        if (gi->r1 - gi->r0 <= 1) continue;
        struct lbox* cb = &L->b[gi->box];
        int32_t h = cb->h + cb->m[0] + cb->m[2];
        int32_t have = gapr * (gi->r1 - gi->r0 - 1);
        for (int r = gi->r0; r < gi->r1; r++) have += rowh[r];
        if (h > have) rowh[gi->r1 - 1] += h - have;
    }
    // baseline self-alignment (css-align-3 8.3, css-grid-1 10.5): items of a
    // row sharing 'baseline' align their shared first/last baselines; the
    // shift can grow an auto row. Orthogonal items fall back to align-self.
    int32_t bshift[MAXGI];
    int8_t btype[MAXGI];
    memset(btype, -1, sizeof btype);
    for (int r = 0; r < nr; r++) {
        int32_t topf = -0x7fffffff, topl = -0x7fffffff;
        for (int k = 0; k < g->nitems; k++) {
            struct gitem* gi = &g->items[k];
            if (gi->r0 != r || gi->r1 != r + 1) continue;
            struct lbox* cb = &L->b[gi->box];
            const struct wstyle* is = cb->st;
            if (is->wmode != s->wmode || cb->kind == LB_REPLACED) continue;
            int a = is->align_self == AL_AUTO ? s->align_items : is->align_self;
            if (a != AL_BASELINE && a != AL_LAST_BASELINE) continue;
            if (a == AL_BASELINE ? cb->baseline < 0 : cb->last_baseline < 0) continue;
            int32_t off = cb->m[0] + (a == AL_BASELINE ? cb->baseline : cb->last_baseline);
            if (a == AL_BASELINE) { if (off > topf) topf = off; }
            else if (off > topl) topl = off;
        }
        if (topf < -0x40000000 && topl < -0x40000000) continue;
        int32_t grow = 0;
        for (int k = 0; k < g->nitems; k++) {
            struct gitem* gi = &g->items[k];
            if (gi->r0 != r || gi->r1 != r + 1) continue;
            struct lbox* cb = &L->b[gi->box];
            const struct wstyle* is = cb->st;
            int a = is->align_self == AL_AUTO ? s->align_items : is->align_self;
            if ((a != AL_BASELINE && a != AL_LAST_BASELINE) || is->wmode != s->wmode || cb->kind == LB_REPLACED) continue;
            int32_t rel = a == AL_BASELINE ? cb->baseline : cb->last_baseline;
            int32_t top = a == AL_BASELINE ? topf : topl;
            if (rel < 0) continue;
            btype[k] = (int8_t)(a == AL_BASELINE ? 0 : 1);
            bshift[k] = top - (cb->m[0] + rel);
            int32_t need = bshift[k] + cb->h + cb->m[2];
            if (need > grow) grow = need;
        }
        if (grow > rowh[r] && g->rows[r].maxk == TK_AUTO) rowh[r] = grow;
    }
    // fr rows with a definite height
    if (inner_h >= 0) {
        int64_t frs = 0;
        int32_t used = gapr * (nr - 1);
        for (int r = 0; r < nr; r++) { if (g->rows[r].maxk == TK_FR) frs += g->rows[r].maxv; else used += rowh[r]; }
        if (frs > 0 && inner_h > used) {
            for (int r = 0; r < nr; r++)
                if (g->rows[r].maxk == TK_FR) {
                    int32_t v = w_div64((int64_t)(inner_h - used) * g->rows[r].maxv, (int32_t)(frs < 1000 ? 1000 : frs));
                    if (v > rowh[r]) rowh[r] = v;
                }
        }
    }
    // align-content: stretch auto rows, then distribute rows in a definite content box
    int32_t ac_shift = 0, ac_between = 0;
    if (inner_h >= 0 && nr > 0) {
        int32_t total_h = 0; int lastn = -1, nncr = 0;
        for (int r = 0; r < nr; r++) {
            if (g->coll_r[r]) continue;
            if (lastn >= 0) total_h += gapr;
            total_h += rowh[r];
            lastn = r; nncr++;
        }
        int32_t afree = inner_h - total_h;
        if (afree > 0) {
            int ac = s->align_content;
            if (ac == AL_WM_START) ac = AL_START;
            else if (ac == AL_WM_END) ac = AL_END;
            if (ac == AL_NORMAL || ac == AL_STRETCH) {
                // auto rows stretch equally (align-content: normal = stretch)
                int32_t nauto = 0;
                for (int r = 0; r < nr; r++) if (g->rows[r].maxk == TK_AUTO && !g->coll_r[r]) nauto++;
                if (nauto > 0) {
                    int32_t each = afree / nauto;
                    for (int r = 0; r < nr; r++) if (g->rows[r].maxk == TK_AUTO && !g->coll_r[r]) rowh[r] += each;
                    afree -= each * nauto;
                }
                if (afree > 0 && nauto > 0) {   // remainder beyond equal split
                    int32_t each2 = afree / nauto;
                    for (int r = 0; r < nr; r++) if (g->rows[r].maxk == TK_AUTO && !g->coll_r[r]) rowh[r] += each2;
                }
            } else {
                if (ac == AL_CENTER) ac_shift = afree / 2;
                else if (ac == AL_END) ac_shift = afree;
                else if (ac == AL_SPACE_BETWEEN && nncr > 1) ac_between = afree / (nncr - 1);
                else if (ac == AL_SPACE_AROUND) { ac_between = afree / (nncr > 0 ? nncr : 1); ac_shift = ac_between / 2; }
                else if (ac == AL_SPACE_EVENLY) { ac_between = afree / (nncr + 1); ac_shift = ac_between; }
            }
        }
    }
    int32_t rowy[MAXTRACK + 1];
    {
        int32_t y = ac_shift; int lastn = -1; int ncidx = 0;
        for (int r = 0; r < nr; r++) {
            if (g->coll_r[r]) { rowy[r] = y; continue; }
            if (lastn >= 0) y += gapr + ac_between;
            rowy[r] = y;
            y += rowh[r];
            lastn = r; ncidx++;
        }
        rowy[nr] = lastn >= 0 ? rowy[lastn] + rowh[lastn] : ac_shift;
    }
    // place + align
    gb = &L->b[bi];
    int32_t cleft = gb->b[3] + gb->p[3], ctop = gb->b[0] + gb->p[0];
    // abspos children with a definite grid area: the area is their containing
    // block (and the static position, when insets are auto)
    for (int ai = gb->abs_head; ai >= 0; ai = L->b[ai].abs_next) {
        struct lbox* ab = &L->b[ai];
        if (!ab->gax_set) continue;
        int c0 = ab->gax, c1 = ab->gaw, r0 = ab->gay, r1 = ab->gah;
        if (c0 < 0 || r0 < 0 || c0 > nc || r0 > nr) continue;
        if (c1 > nc) c1 = nc;
        if (r1 > nr) r1 = nr;
        if (c1 <= c0) c1 = c0 + 1;
        if (r1 <= r0) r1 = r0 + 1;
        int32_t ax = cleft + colx[c0];
        int32_t ay = ctop + rowy[r0];
        int32_t aw = ((c1 >= nc ? colx[nc] : colx[c1] - gapc) - colx[c0]);
        int32_t ah = ((r1 >= nr ? rowy[nr] : rowy[r1] - gapr) - rowy[r0]);
        if (aw < 0) aw = 0;
        if (ah < 0) ah = 0;
        ab->gax = ax; ab->gay = ay; ab->gaw = aw; ab->gah = ah;
        ab->sx = gb->pax + ax;
        ab->sy = gb->pay + ay;
    }
    // subgrid children: final positions (they skip the normal loop below)
    for (int i = 0; i < nsc; i++)
        sg_finish(L, bi, &scs[i], g, rowh, nr, colx, nc, g->coll_r, g->coll_c, rowy, gapr, gapc, cleft, ctop);
    for (int k = 0; k < g->nitems; k++) {
        struct gitem* gi = &g->items[k];
        struct lbox* cb = &L->b[gi->box];
        int32_t cw = 0;
        for (int c = gi->c0; c < gi->c1 && c < nc; c++) { if (c > gi->c0 && !g->coll_c[c] && !g->coll_c[c - 1]) cw += gapc; cw += g->coll_c[c] ? 0 : g->cols[c].size; }
        if (gi->c1 > nc) cw = colx[nc] - colx[gi->c0];
        int32_t ch = 0;
        for (int r = gi->r0; r < gi->r1 && r < nr; r++) { if (r > gi->r0 && !g->coll_r[r] && !g->coll_r[r - 1]) ch += gapr; ch += rowh[r]; }
        if (gi->r1 > nr) ch = rowy[nr] - rowy[gi->r0];
        if (ch < 0) ch = 0;
        int as = cb->st->align_self == AL_AUTO ? s->align_items : cb->st->align_self;
        int js = cb->st->justify_self == AL_AUTO ? s->justify_items : cb->st->justify_self;
        if (sg_find(scs, nsc, gi->box)) {
            // the child box and its items are already placed
            cb->lparent = bi;
            if (gb->baseline < 0 && cb->baseline >= 0 && gi->r0 == 0)
                gb->baseline = cb->y + cb->baseline;
            continue;
        }
        // a definite inline size and a ratio make the block size transferred:
        // stretch does not apply (css-sizing-4 5.1)
        int trh = cb->st->aspect_ratio > 0 && cb->st->width.t == WL_LEN && !(cb->st->contain & CT_SIZE);
        // auto block margins absorb the free space, so the item does not stretch
        int am0 = cb->st->margin[0].t == WL_AUTO, am2 = cb->st->margin[2].t == WL_AUTO;
        int am1 = cb->st->margin[1].t == WL_AUTO, am3 = cb->st->margin[3].t == WL_AUTO;
        // a percentage height resolves against the (now definite) row area, which
        // equals the stretch size, so it stretches like an auto height
        if ((as == AL_STRETCH || as == AL_NORMAL) && !(am0 || am2) && (cb->st->height.t != WL_LEN || cb->st->height.pct) && cb->kind != LB_REPLACED && !trh) {
            int32_t want = ch - cb->m[0] - cb->m[2];
            if (want > cb->h) lay_box(L, gi->box, cw, cb->w, want);
            cb = &L->b[gi->box];
            grid_trim_item(L, g, s, gi);
        }
        if (js == AL_WM_START) js = AL_START;
        else if (js == AL_WM_END) js = AL_END;
        if (as == AL_WM_START) as = AL_START;
        else if (as == AL_WM_END) as = AL_END;
        // replaced items: a stretched axis takes the track size, the other
        // follows the aspect ratio (css-sizing-4 transferred size suggestion);
        // a definite CSS size always wins; normal behaves as start for replaced
        if (cb->kind == LB_REPLACED) {
            int32_t ratio = lay_replaced_ratio(L, gi->box);
            int aw = cb->st->width.t != WL_LEN, ah = cb->st->height.t != WL_LEN;
            int as_ex = (as == AL_STRETCH) && !(cb->st->margin[0].t == WL_AUTO || cb->st->margin[2].t == WL_AUTO);
            int js_ex = (js == AL_STRETCH) && !(cb->st->margin[1].t == WL_AUTO || cb->st->margin[3].t == WL_AUTO);
            int32_t fwv = -1, fhv = -1;
            if (as_ex && js_ex) { if (aw) fwv = cw - cb->m[1] - cb->m[3]; if (ah) fhv = ch - cb->m[0] - cb->m[2]; }
            else if (as_ex) {
                if (ah) fhv = ch - cb->m[0] - cb->m[2];
                if (aw && ratio > 0) fwv = w_muldiv(ch - cb->m[0] - cb->m[2], ratio, 1000);
            } else if (js_ex) {
                if (aw) fwv = cw - cb->m[1] - cb->m[3];
                if (ah && ratio > 0) fhv = w_muldiv(cw - cb->m[1] - cb->m[3], 1000, ratio);
            }
            if (fwv >= 0 || fhv >= 0) {
                lay_box(L, gi->box, cw, fwv, fhv);
                cb = &L->b[gi->box];
                grid_trim_item(L, g, s, gi);
            }
        }
        // auto margins absorb the free space in the alignment context before
        // align-self/justify-self are applied (css-align-3 5.2); with free
        // space <= 0 they are 0 and the alignment applies
        int32_t ox = cb->m[3], oy = cb->m[0];
        if (btype[k] >= 0) {          // baseline-aligned: the shift sets the y
            oy = bshift[k];
            as = AL_START;
        }
        int32_t fx = cw - cb->w - cb->m[1] - cb->m[3];
        int32_t fy = ch - cb->h - cb->m[0] - cb->m[2];
        if (fx > 0 && (am1 || am3)) {
            ox = (am1 && am3) ? fx / 2 : am3 ? fx : 0;
            js = AL_START;
        }
        if (fy > 0 && (am0 || am2)) {
            oy = (am0 && am2) ? fy / 2 : am0 ? fy : 0;
            as = AL_START;
        }
        if (js == AL_CENTER) ox += fx / 2;
        else if (js == AL_END || js == AL_RIGHT) ox += fx;
        if (as == AL_CENTER) oy += fy / 2;
        else if (as == AL_END) oy += fy;
        cb->x = cleft + colx[gi->c0] + ox;
        cb->y = ctop + rowy[gi->r0] + oy;
        cb->lparent = bi;
        cb->pax = gb->pax + cb->x;
        cb->pay = gb->pay + cb->y;
        if (gb->baseline < 0 && cb->baseline >= 0 && gi->r0 == 0) gb->baseline = cb->y + cb->baseline;
    }
    *content_h = rowy[nr];
    for (int i = 0; i < nsc; i++) w_free(scs[i].g);
    w_free(g);
}

void lay_grid_intrinsic(struct wlayout* L, int bi, int32_t* mn, int32_t* mx) {
    struct gstate* g = (struct gstate*)w_malloc(sizeof(struct gstate));
    if (!g) { *mn = *mx = 0; return; }
    const struct wstyle* s = L->b[bi].st;
    int32_t gapc = (s->column_gap.t == WL_LEN && !s->column_gap.pct) ? s->column_gap.px : 0;
    // placement with an "infinite" width so auto-fill yields one repetition
    grid_place(L, bi, g, 0, gapc, 0, 0, 0);
    int nc0 = g->ncols;
    // subgrid children contribute per-track (their own placement pre-pass)
    struct sgchild scs[MAXSG];
    int nsc = 0;
    int32_t exmin[MAXTRACK], exmax[MAXTRACK];
    memset(exmin, 0, sizeof exmin);
    memset(exmax, 0, sizeof exmax);
    for (int k = 0; k < g->nitems && nsc < MAXSG; k++) {
        struct gitem* gi = &g->items[k];
        struct lbox* cb = &L->b[gi->box];
        if (cb->fc != FC_GRID) continue;
        if (cb->st->wmode != s->wmode) continue;
        const struct wstyle* cs2 = cb->st;
        int subc = tracklist_subgrid(cs2->grid_cols ? css_str(L->ss, cs2->grid_cols, cs2->grid_cols_len) : "",
                                     cs2->grid_cols ? cs2->grid_cols_len : 0);
        int subr = tracklist_subgrid(cs2->grid_rows ? css_str(L->ss, cs2->grid_rows, cs2->grid_rows_len) : "",
                                     cs2->grid_rows ? cs2->grid_rows_len : 0);
        if (!subc && !subr) continue;
        struct sgchild* sc = &scs[nsc];
        sc->box = gi->box;
        sc->pc0 = gi->c0; sc->pc1 = gi->c1 < nc0 ? gi->c1 : nc0;
        sc->pr0 = gi->r0; sc->pr1 = gi->r1;
        if (sc->pc1 - sc->pc0 < 1) continue;
        if (sc->pr1 - sc->pr0 < 1) { sc->pr0 = gi->r0; sc->pr1 = gi->r0 + 1; }
        sc->subc = (uint8_t)subc;
        sc->pinned = 1;
        sc->subr = (uint8_t)subr;
        sc->g = (struct gstate*)w_malloc(sizeof(struct gstate));
        if (!sc->g) continue;
        nsc++;
        grid_place(L, sc->box, sc->g, 0, gapc, subc ? sc->pc1 - sc->pc0 : 0, subr ? sc->pr1 - sc->pr0 : 0, 1);
        if (!subc) continue;
        for (int q = 0; q < sc->g->nitems; q++) {
            struct gitem* si = &sc->g->items[q];
            int32_t a, z;
            sg_child_contrib(L, si->box, &a, &z);
            struct lbox* sb = &L->b[si->box];
            int32_t mm = sg_item_marg(sb, 1) + sg_item_marg(sb, 3);
            int span = si->c1 - si->c0;
            int pc = sc->pc0 + si->c0;
            if (pc + span > nc0) span = nc0 - pc;
            if (span < 1) continue;
            if (span == 1) {
                if (a + mm > exmin[pc]) exmin[pc] = a + mm;
                if (z + mm > exmax[pc]) exmax[pc] = z + mm;
            } else {
                int32_t have = gapc * (span - 1), havez = gapc * (span - 1);
                for (int c = pc; c < pc + span; c++) { have += exmin[c]; havez += exmax[c]; }
                if (a + mm > have) for (int c = pc; c < pc + span; c++) exmin[c] += (a + mm - have) / span;
                if (z + mm > havez) for (int c = pc; c < pc + span; c++) exmax[c] += (z + mm - havez) / span;
            }
        }
    }
    // the subgrids' own margin/border/padding contribute at the edges of their
    // spans (their items' contributions cover the content only)
    for (int i = 0; i < nsc; i++) {
        if (!scs[i].subc) continue;
        struct lbox* sb = &L->b[scs[i].box];
        int32_t lo = sg_box_side(sb->st, 3);
        int32_t hi = sg_box_side(sb->st, 1);
        int pc1e = scs[i].pc1 < nc0 ? scs[i].pc1 : nc0;
        exmin[scs[i].pc0] += lo;
        exmax[scs[i].pc0] += lo;
        exmin[pc1e - 1] += hi;
        exmax[pc1e - 1] += hi;
    }
    struct gsize_ctx sx;
    memset(&sx, 0, sizeof sx);
    if (nsc) { sx.exmin = exmin; sx.exmax = exmax; sx.scs = scs; sx.nsc = nsc; }
    int32_t a = 0, z = 0;
    size_columns(L, g, 0, gapc, 1, &a, &z, s->margin_trim, nsc ? &sx : 0);
    for (int i = 0; i < nsc; i++) w_free(scs[i].g);
    w_free(g);
    *mn = a;
    *mx = z;
}

// ---- grid-lanes (masonry, css-grid-3) -----------------------------------------

// Masonry layout for one lane axis. col_lanes: the lanes are the columns (the
// items pack downward, each item's inline size stretches to its spanned
// tracks); otherwise the lanes are the rows (the items pack rightward, each
// item's block size stretches to its spanned rows).
void lay_lanes(struct wlayout* L, int bi, int32_t content_w, int32_t* content_h) {
    struct gstate* g = (struct gstate*)w_malloc(sizeof(struct gstate));
    if (!g) { *content_h = 0; return; }
    struct lbox* gb = &L->b[bi];
    const struct wstyle* s = gb->st;
    int32_t fs = s->font_size;
    int32_t inner_h = (gb->flags & BF_HEIGHT_DEF) ? gb->h - gb->b[0] - gb->b[2] - gb->p[0] - gb->p[2] : -1;
    int32_t gapc = wl_resolve(s->column_gap, content_w, 0);
    int32_t gapr = wl_resolve(s->row_gap, inner_h > 0 ? inner_h : 0, 0);
    int af;
    const char* cs = s->grid_cols ? css_str(L->ss, s->grid_cols, s->grid_cols_len) : "";
    g->ncols = parse_track_list(cs, s->grid_cols ? s->grid_cols_len : 0, g->cols, MAXTRACK, content_w, 0, fs, &af, 0, 0, 0, 0);
    const char* rs = s->grid_rows ? css_str(L->ss, s->grid_rows, s->grid_rows_len) : "";
    g->nrows = parse_track_list(rs, s->grid_rows ? s->grid_rows_len : 0, g->rows, MAXTRACK, inner_h, 0, fs, &af, 0, 0, 0, 0);
    struct track autoc;
    memset(&autoc, 0, sizeof autoc);
    autoc.mink = autoc.maxk = TK_AUTO;
    int col_lanes = 1;
    if (!s->grid_cols && s->grid_rows) col_lanes = 0;   // only a row template: the lanes are the rows
    // grid-lanes-direction: [row|column] [fill-reverse || track-reverse]?
    int fill_rev = 0, track_rev = 0;
    if (s->lanes_dir) {
        const char* dv = css_str(L->ss, s->lanes_dir, s->lanes_dir_len);
        int dl = s->lanes_dir_len, dp = 0;
        while (dp < dl) {
            while (dp < dl && (dv[dp] == ' ' || dv[dp] == '\t')) dp++;
            int ws = dp;
            while (dp < dl && dv[dp] != ' ' && dv[dp] != '\t') dp++;
            int wl = dp - ws;
            if (wl <= 0) break;
            if ((wl == 3 && !memcmp(dv + ws, "row", 3))) col_lanes = 0;
            else if ((wl == 6 && !memcmp(dv + ws, "column", 6))) col_lanes = 1;
            else if (wl == 12 && !memcmp(dv + ws, "fill-reverse", 12)) fill_rev = 1;
            else if (wl == 13 && !memcmp(dv + ws, "track-reverse", 13)) track_rev = 1;
        }
    }
    while (g->ncols < 1 && g->ncols < MAXTRACK) g->cols[g->ncols++] = autoc;
    while (g->nrows < 1 && g->nrows < MAXTRACK) g->rows[g->nrows++] = autoc;
    int lanes = (col_lanes ? g->ncols : g->nrows);
    if (lanes > MAXTRACK) lanes = MAXTRACK;

    struct litem { int box, lane, span, off; int32_t stack, hdef; };
    struct litem its[MAXGI];
    int nits = 0;
    for (int c = gb->first; c >= 0 && nits < MAXGI; c = L->b[c].next) {
        struct lbox* cb = &L->b[c];
        if (cb->flags & BF_ABS) {
            cb->sx = gb->pax + gb->b[3] + gb->p[3];
            cb->sy = gb->pay + gb->b[0] + gb->p[0];
            lay_abs_register(L, c);
            continue;
        }
        const struct wstyle* is = cb->st;
        int a0, a1, aauto;
        if (col_lanes) resolve_lines(is->gc_start, is->gc_end, g->ncols, &a0, &a1, &aauto);
        else resolve_lines(is->gr_start, is->gr_end, g->nrows, &a0, &a1, &aauto);
        its[nits].box = c;
        its[nits].lane = aauto ? -1 : a0;
        its[nits].span = a1 - a0;
        if (its[nits].span < 1) its[nits].span = 1;
        if (its[nits].lane >= 0) {      // definite lanes: clamp into range; -1 stays "auto"
            if (its[nits].lane >= lanes) its[nits].lane = lanes - 1;
            if (its[nits].lane + its[nits].span > lanes) its[nits].lane = lanes - its[nits].span;
            if (its[nits].lane < 0) its[nits].lane = 0;
        }
        its[nits].stack = 0;
        its[nits].hdef = -1;
        nits++;
    }
    // 'order' (css-flexbox): stable insertion sort like the flex container
    for (int k = 1; k < nits; k++) {
        struct litem t = its[k];
        int32_t ko = L->b[t.box].st->order;
        int j = k - 1;
        while (j >= 0 && L->b[its[j].box].st->order > ko) { its[j + 1] = its[j]; j--; }
        its[j + 1] = t;
    }
    // track sizing: a span-1 item may land in any lane, so its intrinsic
    // contribution spreads across all of them
    g->nitems = 0;
    for (int k = 0; k < nits && k < MAXGI; k++) {
        g->items[k].box = its[k].box;
        g->items[k].c0 = 0;
        g->items[k].c1 = g->ncols;   // every item may occupy any lane window
        g->items[k].r0 = g->items[k].r1 = 0;
        g->nitems++;
    }
    // subgrid children (css-grid-2): a classic grid child whose inline axis is
    // subgridded uses the lanes as its tracks (column lanes only)
    struct sgchild scs[MAXSG];
    int nsc = 0;
    struct sgchild* lane_sc[MAXGI];
    for (int k = 0; k < nits; k++) lane_sc[k] = 0;
    int32_t exmin[MAXTRACK], exmax[MAXTRACK];
    memset(exmin, 0, sizeof exmin);
    memset(exmax, 0, sizeof exmax);
    uint8_t ncoll[MAXTRACK];
    memset(ncoll, 0, sizeof ncoll);
    int32_t cleft0 = gb->b[3] + gb->p[3], ctop0 = gb->b[0] + gb->p[0];
    if (col_lanes) {
        for (int k = 0; k < nits && nsc < MAXSG; k++) {
            struct lbox* cb = &L->b[its[k].box];
            if (cb->fc != FC_GRID) continue;
            if (cb->st->wmode != s->wmode) continue;    // orthogonal subgrids: not supported, keep the old path
            const struct wstyle* cs2 = cb->st;
            if (!tracklist_subgrid(cs2->grid_cols ? css_str(L->ss, cs2->grid_cols, cs2->grid_cols_len) : "",
                                   cs2->grid_cols ? cs2->grid_cols_len : 0)) continue;
            struct sgchild* sc = &scs[nsc];
            sc->box = its[k].box;
            sc->pc0 = its[k].lane >= 0 ? its[k].lane : 0;
            sc->pc1 = sc->pc0 + its[k].span;
            if (sc->pc1 > g->ncols) sc->pc1 = g->ncols;
            if (sc->pc1 - sc->pc0 < 1) { sc->pc0 = 0; sc->pc1 = 1; }
            sc->pr0 = sc->pr1 = 0;
            sc->subc = 1;
            sc->subr = 0;
            sc->pinned = (uint8_t)(its[k].lane >= 0);
            sc->g = (struct gstate*)w_malloc(sizeof(struct gstate));
            if (!sc->g) continue;
            lane_sc[k] = sc;
            nsc++;
            grid_place(L, sc->box, sc->g, content_w, gapc, sc->pc1 - sc->pc0, 0, 1);
            if (its[k].lane < 0) continue;    // auto lane: the spread model stays
            for (int q = 0; q < sc->g->nitems; q++) {
                struct gitem* si = &sc->g->items[q];
                int32_t a, z;
                sg_child_contrib(L, si->box, &a, &z);
                struct lbox* sb = &L->b[si->box];
                int32_t mm = sg_item_marg(sb, 1) + sg_item_marg(sb, 3);
                int pc = sc->pc0 + si->c0;
                int span = si->c1 - si->c0;
                if (pc + span > g->ncols) span = g->ncols - pc;
                if (span < 1) continue;
                if (span == 1) {
                    if (a + mm > exmin[pc]) exmin[pc] = a + mm;
                    if (z + mm > exmax[pc]) exmax[pc] = z + mm;
                } else {
                    int32_t have = gapc * (span - 1), havez = gapc * (span - 1);
                    for (int c = pc; c < pc + span; c++) { have += exmin[c]; havez += exmax[c]; }
                    if (a + mm > have) for (int c = pc; c < pc + span; c++) exmin[c] += (a + mm - have) / span;
                    if (z + mm > havez) for (int c = pc; c < pc + span; c++) exmax[c] += (z + mm - havez) / span;
                }
            }
        }
    }
    struct gsize_ctx sx;
    memset(&sx, 0, sizeof sx);
    if (nsc) { sx.exmin = exmin; sx.exmax = exmax; sx.scs = scs; sx.nsc = nsc; }
    size_columns(L, g, content_w, gapc, 0, 0, 0, s->margin_trim, nsc ? &sx : 0);
    int nl = g->ncols;
    int32_t lx[MAXTRACK + 1];
    {
        int32_t x = 0;
        for (int i = 0; i < nl; i++) { lx[i] = x; x += g->cols[i].size + gapc; }
        lx[nl] = x - gapc;
    }
    // lay out every item once to learn its stacking-axis size
    int32_t dum[1] = { 0 };
    for (int k = 0; k < nits; k++) {
        struct lbox* cb = &L->b[its[k].box];
        if (lane_sc[k]) {
            // subgrid child: lay it at the pinned (or first) lane window to
            // learn its stacking size; re-laid at the final lane after packing
            if (its[k].lane < 0) { lane_sc[k]->pc0 = 0; lane_sc[k]->pc1 = its[k].span > nl ? nl : its[k].span; }
            int32_t w = lx[lane_sc[k]->pc1 > nl ? nl : lane_sc[k]->pc1] - lx[lane_sc[k]->pc0];
            sg_child(L, bi, g, lane_sc[k], w, gapc, dum, 0, lx, nl, ncoll, cleft0, ctop0, 0);
            cb = &L->b[its[k].box];
            its[k].stack = cb->h + cb->m[0] + cb->m[2];
            continue;
        }
        int32_t w = 0;
        if (col_lanes) {
            int c0 = its[k].lane >= 0 ? its[k].lane : 0;
            if (c0 + its[k].span > nl) c0 = nl - its[k].span;
            if (c0 < 0) c0 = 0;
            w = lx[c0 + its[k].span > nl ? nl : c0 + its[k].span] - lx[c0];
            lb_resolve_box_sides(L, its[k].box, w);
            cb = &L->b[its[k].box];
            int32_t fw = (cb->st->width.t != WL_LEN && cb->kind != LB_REPLACED) ? w - cb->m[1] - cb->m[3] : -1;
            lay_box(L, its[k].box, w, fw, -1);
            cb = &L->b[its[k].box];
            its[k].stack = cb->h + cb->m[0] + cb->m[2];
        } else {
            lb_resolve_box_sides(L, its[k].box, content_w);
            cb = &L->b[its[k].box];
            lay_box(L, its[k].box, -1, -1, -1);
            cb = &L->b[its[k].box];
            its[k].stack = cb->w + cb->m[1] + cb->m[3];
        }
    }
    // pack (css-grid-3 "Grid Lanes Layout and Placement Algorithm"):
    // each auto item goes to the first line >= the auto-placement cursor whose
    // window's end extent is smallest (ties within fit-tolerance count)
    int32_t gap = col_lanes ? gapr : gapc;      // the stacking-axis gutter
    int32_t tol = s->fit_tol_set ? s->fit_tol : s->font_size;   // fit-tolerance: normal = 1em
    int dense = s->grid_auto_flow_dense;
    int32_t tsz[MAXTRACK];   // resolved grid-axis track sizes (dense sizing check)
    for (int i = 0; i < lanes; i++) {
        const struct track* t = col_lanes ? &g->cols[i] : &g->rows[i];
        tsz[i] = t->maxk == TK_FIXED ? t->maxv : 0;
    }
    int32_t end[MAXTRACK];
    for (int i = 0; i < lanes; i++) end[i] = 0;
    int cur = 0;                                 // auto-placement cursor: the previous item's last line
    for (int k = 0; k < nits; k++) {
        int span = its[k].span, ln = its[k].lane;
        int32_t send[MAXTRACK];
        for (int i = 0; i < lanes; i++) send[i] = end[i];
        int ocur = cur;
        if (ln < 0) {
            // fit-tolerance: normal = 1em — all lines within this distance of
            // the smallest max_pos are "tied"
            int32_t best = 0x7fffffff;
            for (int t = 0; t + span <= lanes; t++) {
                int32_t m2 = 0;
                for (int c = t; c < t + span; c++) if (end[c] > m2) m2 = end[c];
                if (m2 < best) best = m2;
            }
            int cand[MAXTRACK], ncand = 0;
            for (int t = 0; t + span <= lanes; t++) {
                int32_t m2 = 0;
                for (int c = t; c < t + span; c++) if (end[c] > m2) m2 = end[c];
                if (m2 <= best + tol && ncand < MAXTRACK) cand[ncand++] = t;
            }
            ln = -1;
            for (int i = 0; i < ncand; i++) if (cand[i] >= cur) { ln = cand[i]; break; }
            if (ln < 0 && ncand) ln = cand[0];
        }
        int32_t mx = 0;
        for (int c = ln; c < ln + span; c++) if (end[c] > mx) mx = end[c];
        int32_t y = mx > 0 ? mx + gap : 0;
        if (dense && ln >= 0) {
            // dense: backfill a skipped space — an earlier gap (left behind by
            // spanning items) that fits the item as sized now, in a track set
            // whose total used size matches the chosen one; ties within
            // fit-tolerance go start-most. The cursor and running positions
            // are rewound (the normal placement's push is undone).
            int32_t want = 0;
            for (int c = ln; c < ln + span; c++) want += tsz[c];
            int bl = -1, by = 0;
            for (int t = 0; t + span <= lanes; t++) {
                int32_t tot = 0;
                for (int c = t; c < t + span; c++) tot += tsz[c];
                if (tot != want) continue;
                // earliest position in tracks [t,t+span) with gap clearance
                // from every item already placed there
                int32_t p = 0;
                for (int pass = 0; pass < 4; pass++) {
                    int moved = 0;
                    for (int j = 0; j < k; j++) {
                        if (its[j].lane + its[j].span <= t || its[j].lane >= t + span) continue;
                        int32_t oe = its[j].off + its[j].stack;
                        if (its[j].off < p + its[k].stack + gap && oe + gap > p) {
                            int32_t np = oe + gap;
                            if (np > p) { p = np; moved = 1; }
                        }
                    }
                    if (!moved) break;
                }
                if (p + its[k].stack > y) continue;   // not higher than the normal slot
                if (bl < 0 || p < by - tol || (p <= by + tol && t < bl)) { bl = t; by = p; }
            }
            if (bl >= 0) {
                ln = bl; y = by;
                for (int i = 0; i < lanes; i++) end[i] = send[i];   // rewind the push
            } else {
                cur = ln + span;   // no backfill: the cursor advances as normal
            }
        } else if (ln >= 0) {
            cur = ln + span;
        }
        for (int c = ln; c < ln + span; c++) if (y + its[k].stack > end[c]) end[c] = y + its[k].stack;
        its[k].lane = ln;
        its[k].off = (int)y;
    }
    int32_t maxend = 0;
    for (int i = 0; i < lanes; i++) if (end[i] > maxend) maxend = end[i];
    // subgrid children: their lane is final now — lay their items in it
    for (int k = 0; k < nits; k++) {
        if (!lane_sc[k]) continue;
        struct sgchild* sc = lane_sc[k];
        sc->pc0 = its[k].lane;
        sc->pc1 = sc->pc0 + its[k].span;
        if (sc->pc1 > nl) sc->pc1 = nl;
        int32_t w = lx[sc->pc1 > nl ? nl : sc->pc1] - lx[sc->pc0];
        sg_child(L, bi, g, sc, w, gapc, dum, 0, lx, nl, ncoll, cleft0, ctop0, 0);
    }
    // stacking-axis self-alignment (css-grid-3 "Stacking-axis Self Alignment"):
    // the stacking axis behaves like implicit auto-sized tracks: an item's
    // alignment container runs from its position to the next distinct
    // stacking position (minus the gap), or to the stacking extent for the
    // last items
    {
        int32_t H = 0;
        for (int i = 0; i < lanes; i++) if (end[i] > H) H = end[i];
        int32_t poff[MAXGI];   // packing positions, snapshotted: the loop
        for (int k = 0; k < nits; k++) poff[k] = its[k].off;   // mutates off
        for (int k = 0; k < nits; k++) {
            if (lane_sc[k]) continue;      // the subgrid child's stacking axis is its own rows
            // the item's alignment container: [its position, the next distinct
            // stacking position - gap); for the last item in its track the
            // container extends to the container's stacking extent
            int last_in_track = 1;
            int32_t next = -1;
            for (int j = 0; j < nits; j++) {
                if (j == k) continue;
                if (poff[j] > poff[k] && (next < 0 || poff[j] < next)) next = poff[j];
                int lo = its[j].lane > its[k].lane ? its[j].lane : its[k].lane;
                int hb = (its[j].lane + its[j].span < its[k].lane + its[k].span) ? its[j].lane + its[j].span : its[k].lane + its[k].span;
                if (lo < hb && poff[j] > poff[k]) last_in_track = 0;
            }
            int32_t hext = col_lanes ? (inner_h >= 0 ? inner_h : maxend) : (content_w >= 0 ? content_w : maxend);
            if (hext < maxend) hext = maxend;
            int32_t hi = last_in_track ? hext : (next >= 0 ? next - gap : hext);
            int32_t room = hi - poff[k] - its[k].stack;
            struct lbox* cb0 = &L->b[its[k].box];
            int al, hauto;
            if (col_lanes) {
                al = cb0->st->align_self == AL_AUTO ? s->align_items : cb0->st->align_self;
                hauto = cb0->st->height.t != WL_LEN;
            } else {
                al = cb0->st->justify_self == AL_AUTO ? s->justify_items : cb0->st->justify_self;
                hauto = cb0->st->width.t != WL_LEN;
            }
            if (s->wmode == WM_HTB) {   // horizontal-tb: logical start/end are the physical top/bottom
                if (al == AL_WM_START) al = AL_START;
                else if (al == AL_WM_END) al = AL_END;
            }
            if (al == AL_FLOW_START) al = fill_rev ? AL_END : AL_START;   // flow follows placement direction
            else if (al == AL_FLOW_END) al = fill_rev ? AL_START : AL_END;
            if (room < 0) room = 0;    // a spanning item overflowing its slot never moves
            // fill-reverse mirrors the stacking positions into the container's
            // extent: the mirrored container runs [E-hi, E-off); start/end keep
            // their meaning inside it
            if (al == AL_CENTER) its[k].off = fill_rev ? hext - hi + room / 2 : poff[k] + room / 2;
            else if (al == AL_END) its[k].off = fill_rev ? hext - poff[k] - its[k].stack : poff[k] + room;
            else if ((al == AL_STRETCH || al == AL_NORMAL) && hauto && cb0->kind != LB_REPLACED && room > 0) {
                // stretch to fill: re-layout with the definite stacking size
                if (col_lanes) {
                    int32_t need = its[k].stack + room - cb0->m[0] - cb0->m[2];
                    lay_box(L, its[k].box, cb0->w, -1, need);
                    its[k].stack += room;
                    its[k].hdef = need;
                } else {
                    // row lanes: the inline stretch re-lays the item at the slot width
                    int32_t need = its[k].stack + room - cb0->m[1] - cb0->m[3];
                    lb_resolve_box_sides(L, its[k].box, need);
                    cb0 = &L->b[its[k].box];
                    int32_t fw = cb0->kind != LB_REPLACED ? need - cb0->m[1] - cb0->m[3] : -1;
                    lay_box(L, its[k].box, need, fw, -1);
                    cb0 = &L->b[its[k].box];
                    its[k].stack += room;
                }
                if (fill_rev) its[k].off = hext - hi;
            } else if (fill_rev && (al == AL_START || al == AL_STRETCH || al == AL_NORMAL)) {
                its[k].off = hext - hi;
            }
        }
    }
    // track-reverse renders the lanes in reverse order: remap each item's lane
    // index to its visual slot (the span start moves to the other end)
    if (track_rev) {
        int ln = col_lanes ? nl : g->nrows;
        for (int k = 0; k < nits; k++)
            if (its[k].lane >= 0) its[k].lane = ln - its[k].lane - its[k].span;
    }
    // place + align
    gb = &L->b[bi];
    int32_t cleft = gb->b[3] + gb->p[3], ctop = gb->b[0] + gb->p[0];
    int32_t rowh[MAXTRACK];
    for (int i = 0; i < g->nrows; i++) {
        struct track* t = &g->rows[i];
        rowh[i] = t->maxk == TK_FIXED ? t->maxv : (t->maxk == TK_PCT && inner_h >= 0) ? w_muldiv(inner_h, t->maxv, 10000) : 0;
        if (t->mink == TK_FIXED && rowh[i] < t->minv) rowh[i] = t->minv;
    }
    for (int k = 0; k < nits; k++) {
        struct lbox* cb = &L->b[its[k].box];
        if (col_lanes && lane_sc[k]) {
            // subgrid child: already laid out in its final lane; just position
            cb->x = cleft + lx[its[k].lane];
            cb->y = ctop + its[k].off;
            cb->lparent = bi;
            cb->pax = gb->pax + cb->x;
            cb->pay = gb->pay + cb->y;
            if (gb->baseline < 0 && cb->baseline >= 0 && k == 0)
                gb->baseline = cb->y + cb->baseline;
            continue;
        }
        if (col_lanes) {
            int c1w = its[k].lane + its[k].span > nl ? nl : its[k].lane + its[k].span;
            int32_t w = lx[c1w] - lx[its[k].lane] - (c1w < nl ? gapc : 0);
            // re-layout already done at the packed lane's width? the packing
            // chose lanes after the layout pass at the provisional lane; redo
            // if the packed window differs from the provisional one
            int c0p = its[k].lane;
            int32_t wp;
            { int c1w = c0p + its[k].span > nl ? nl : c0p + its[k].span; wp = lx[c1w] - lx[c0p] - (c1w < nl ? gapc : 0); }
            lb_resolve_box_sides(L, its[k].box, wp);
            cb = &L->b[its[k].box];
            int32_t fw = (cb->st->width.t != WL_LEN && cb->kind != LB_REPLACED) ? wp - cb->m[1] - cb->m[3] : -1;
            lay_box(L, its[k].box, wp, fw, its[k].hdef);
            cb = &L->b[its[k].box];
            cb->x = cleft + lx[its[k].lane] + cb->m[3];
            cb->y = ctop + its[k].off + cb->m[0];
        } else {
            // the block size stretches to the spanned rows' tracks
            int32_t rh = 0;
            int r0 = its[k].lane;
            if (r0 + its[k].span > g->nrows) r0 = g->nrows - its[k].span;
            if (r0 < 0) r0 = 0;
            for (int r = r0; r < r0 + its[k].span; r++) rh += rowh[r];
            rh += gapr * (its[k].span - 1);
            int32_t need = rh - cb->m[0] - cb->m[2];
            if ((cb->st->height.t != WL_LEN || need > cb->h) && cb->kind != LB_REPLACED && need > 0)
                lay_box(L, its[k].box, cb->w, -1, need);
            cb = &L->b[its[k].box];
            int32_t ry = 0;
            for (int r = 0; r < r0; r++) ry += rowh[r] + gapr;
            cb->y = ctop + ry + cb->m[0];
            cb->x = cleft + its[k].off + cb->m[3];
        }
        cb->lparent = bi;
        cb->pax = gb->pax + cb->x;
        cb->pay = gb->pay + cb->y;
        if (gb->baseline < 0 && cb->baseline >= 0 && k == 0)
            gb->baseline = cb->y + cb->baseline;
    }
    if (col_lanes) *content_h = maxend;
    else {
        int32_t rowtotal = 0;
        for (int i = 0; i < g->nrows; i++) rowtotal += rowh[i];
        rowtotal += g->nrows > 1 ? gapr * (g->nrows - 1) : 0;
        *content_h = rowtotal;
    }
    for (int i = 0; i < nsc; i++) w_free(scs[i].g);
    w_free(g);
}

void lay_lanes_intrinsic(struct wlayout* L, int bi, int32_t* mn, int32_t* mx) {
    struct gstate* g = (struct gstate*)w_malloc(sizeof(struct gstate));
    if (!g) { *mn = *mx = 0; return; }
    const struct wstyle* s = L->b[bi].st;
    int32_t fs = s->font_size;
    int col_lanes = 1;
    if (!s->grid_cols && s->grid_rows) col_lanes = 0;
    if (s->lanes_dir) {
        const char* dv = css_str(L->ss, s->lanes_dir, s->lanes_dir_len);
        int dl = s->lanes_dir_len, dp = 0;
        while (dp < dl) {
            while (dp < dl && (dv[dp] == ' ' || dv[dp] == '\t')) dp++;
            int ws = dp;
            while (dp < dl && dv[dp] != ' ' && dv[dp] != '\t') dp++;
            int wl = dp - ws;
            if (wl <= 0) break;
            if (wl == 3 && !memcmp(dv + ws, "row", 3)) col_lanes = 0;
            else if (wl == 6 && !memcmp(dv + ws, "column", 6)) col_lanes = 1;
        }
    }
    if (!col_lanes) {
        // the stacking-axis intrinsic (css-grid-3 5): the packing range under
        // an unconstrained stacking axis — pack the items with the placement
        // algorithm and take the endmost outer edge
        int32_t gap = s->row_gap.t == 0 && s->row_gap.px == 0 && s->row_gap.pct == 0 ? 0 : 0;
        (void)gap;
        int32_t stack[MAXGI];
        int ln[MAXGI], span[MAXGI], nn = 0;
        int lanes = 0;
        {
            const char* rs = s->grid_rows ? css_str(L->ss, s->grid_rows, s->grid_rows_len) : "";
            struct track rt[MAXTRACK];
            int afit = 0;
            lanes = parse_track_list(rs, s->grid_rows ? s->grid_rows_len : 0, rt, MAXTRACK, -1, 0, fs, &afit, 0, 0, 0, 0);
            if (lanes < 1) lanes = 1;
        }
        int32_t gapr = wl_resolve(s->row_gap, -1, 0);
        int32_t tol = s->fit_tol_set ? s->fit_tol : fs;
        for (int c = L->b[bi].first; c >= 0 && nn < MAXGI; c = L->b[c].next) {
            struct lbox* cb = &L->b[c];
            if (cb->flags & BF_ABS) continue;
            int a0, a1, aauto;
            resolve_lines(cb->st->gr_start, cb->st->gr_end, lanes, &a0, &a1, &aauto);
            stack[nn] = 0; ln[nn] = aauto ? -1 : a0; span[nn] = a1 - a0 > 0 ? a1 - a0 : 1;
            if (ln[nn] >= 0) {
                if (ln[nn] >= lanes) ln[nn] = lanes - 1;
                if (ln[nn] + span[nn] > lanes) ln[nn] = lanes - span[nn];
                if (ln[nn] < 0) ln[nn] = 0;
            }
            lb_resolve_box_sides(L, c, -1);
            lay_box(L, c, -1, -1, -1);
            cb = &L->b[c];
            stack[nn] = cb->w + cb->m[1] + cb->m[3];
            nn++;
        }
        int32_t end[MAXTRACK];
        for (int i = 0; i < lanes; i++) end[i] = 0;
        int cur = 0;
        int32_t maxend = 0;
        for (int k = 0; k < nn; k++) {
            int sp = span[k], l = ln[k];
            if (l < 0) {
                int32_t best = 0x7fffffff;
                for (int t = 0; t + sp <= lanes; t++) {
                    int32_t m2 = 0;
                    for (int c = t; c < t + sp; c++) if (end[c] > m2) m2 = end[c];
                    if (m2 < best) best = m2;
                }
                int cand[MAXTRACK], ncand = 0;
                for (int t = 0; t + sp <= lanes; t++) {
                    int32_t m2 = 0;
                    for (int c = t; c < t + sp; c++) if (end[c] > m2) m2 = end[c];
                    if (m2 <= best + tol && ncand < MAXTRACK) cand[ncand++] = t;
                }
                l = -1;
                for (int i = 0; i < ncand; i++) if (cand[i] >= cur) { l = cand[i]; break; }
                if (l < 0 && ncand) l = cand[0];
            }
            int32_t mxp = 0;
            for (int c = l; c < l + sp; c++) if (end[c] > mxp) mxp = end[c];
            int32_t y = mxp > 0 ? mxp + gapr : 0;
            for (int c = l; c < l + sp; c++) if (y + stack[k] > end[c]) end[c] = y + stack[k];
            cur = l + sp;
            if (end[l + sp - 1] > maxend) maxend = end[l + sp - 1];
        }
        *mn = *mx = maxend;
        w_free(g);
        return;
    }
    int af;
    const char* cs = s->grid_cols ? css_str(L->ss, s->grid_cols, s->grid_cols_len) : "";
    // a definite available width (shrink-to-fit) drives auto-repeat counting
    // (css-grid-1 7.1.4): the repetitions fill the definite size
    int32_t av = L->b[bi].shrink_avail > 0 ? L->b[bi].shrink_avail : 0;
    g->ncols = parse_track_list(cs, s->grid_cols ? s->grid_cols_len : 0, g->cols, MAXTRACK, av, 0, fs, &af, 0, 0, 0, 0);
    while (g->ncols < 1 && g->ncols < MAXTRACK) { g->cols[g->ncols].mink = g->cols[g->ncols].maxk = TK_AUTO; g->cols[g->ncols].minv = g->cols[g->ncols].maxv = 0; g->ncols++; }
    struct lbox* gb = &L->b[bi];
    g->nitems = 0;
    for (int c = gb->first; c >= 0 && g->nitems < MAXGI; c = L->b[c].next) {
        if (L->b[c].flags & BF_ABS) continue;
        g->items[g->nitems].box = c;
        g->items[g->nitems].c0 = 0;
        g->items[g->nitems].c1 = g->ncols;
        g->items[g->nitems].r0 = g->items[g->nitems].r1 = 0;
        g->nitems++;
    }
    size_columns(L, g, av, 0, 1, mn, mx, s->margin_trim, 0);
    w_free(g);
}

