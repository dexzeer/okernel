// Cascade + computed values.
#include "css_int.h"
#include "wdom.h"
#include "wjs.h"
#include "wurl.h"
#include "font.h"
#include "colortab.h"

// ---- UA stylesheet ------------------------------------------------------------

static const char UA_CSS[] =
"html,address,blockquote,body,center,dialog,div,figure,figcaption,footer,form,header,hr,"
"legend,listing,main,p,plaintext,pre,search,xmp,details,summary,article,aside,h1,h2,h3,h4,h5,h6,"
"hgroup,nav,section,dir,dd,dl,dt,menu,ol,ul,fieldset,optgroup,frameset,frame{display:block}"
"head,link,meta,script,style,title,template,base,basefont,datalist,noembed,noframes,param,rp,"
"area,[hidden],input[type=hidden],option,embed[hidden],source,track{display:none}"
"dialog:not([open]){display:none}"
"input[type=hidden i]{display:none!important}"
"li{display:list-item}"
"table{display:table}caption{display:table-caption}colgroup{display:table-column-group}"
"col{display:table-column}thead{display:table-header-group}tbody{display:table-row-group}"
"tfoot{display:table-footer-group}tr{display:table-row}td,th{display:table-cell}"
"img,video,canvas,iframe,embed,object,svg,input,button,select,textarea,meter,progress{display:inline-block}"
"html{color:canvastext;font-family:serif;font-size:medium;line-height:normal}"
"body{margin:8px}"
"p,blockquote,figure,dl,ol,ul,menu,dir,pre,listing,xmp,plaintext{margin-block-start:1em;margin-block-end:1em}"
"blockquote,figure{margin-left:40px;margin-right:40px}"
"dd{margin-left:40px}"
"ol,ul,menu,dir{padding-left:40px}"
"ol{list-style-type:decimal}ul,menu,dir{list-style-type:disc}"
"ul ul,ol ul,ul ol,ol ol,ul menu,ol menu,menu ul,menu ol,dl dl{margin-top:0;margin-bottom:0}"
"ul ul,ol ul,menu ul,ul menu{list-style-type:circle}"
"ul ul ul,ul ol ul,ol ul ul,ol ol ul{list-style-type:square}"
"h1{font-size:2em;margin-top:.67em;margin-bottom:.67em}"
"h2{font-size:1.5em;margin-top:.83em;margin-bottom:.83em}"
"h3{font-size:1.17em;margin-top:1em;margin-bottom:1em}"
"h4{margin-top:1.33em;margin-bottom:1.33em}"
"h5{font-size:.83em;margin-top:1.67em;margin-bottom:1.67em}"
"h6{font-size:.67em;margin-top:2.33em;margin-bottom:2.33em}"
"h1,h2,h3,h4,h5,h6,th,b,strong{font-weight:bold}"
"article h1,aside h1,nav h1,section h1{font-size:1.5em;margin-top:.83em;margin-bottom:.83em}"
"article article h1,article aside h1,article nav h1,article section h1,aside article h1,"
"aside aside h1,aside nav h1,aside section h1,nav article h1,nav aside h1,nav nav h1,"
"nav section h1,section article h1,section aside h1,section nav h1,section section h1"
"{font-size:1.17em;margin-top:1em;margin-bottom:1em}"
"b,strong{font-weight:bolder}"
"i,cite,em,var,dfn,address{font-style:italic}"
"code,kbd,samp,tt,pre,listing,xmp,plaintext{font-family:monospace}"
"pre,listing,xmp,plaintext{white-space:pre}"
"textarea{white-space:pre-wrap}"
"nobr{white-space:nowrap}"
"small{font-size:smaller}big{font-size:larger}"
"sub{vertical-align:sub;font-size:smaller}sup{vertical-align:super;font-size:smaller}"
"u,ins{text-decoration:underline}s,strike,del{text-decoration:line-through}"
"abbr[title],acronym[title]{text-decoration:underline dotted}"
"a:link{color:#0000EE;text-decoration:underline;cursor:pointer}"
"mark{background-color:yellow;color:black}"
"center{text-align:-webkit-center}"
"hr{color:gray;border-style:inset;border-width:1px;margin-top:.5em;margin-bottom:.5em;"
"margin-left:auto;margin-right:auto;overflow:hidden}"
"table{border-spacing:2px;border-collapse:separate;box-sizing:border-box;text-indent:0}"
"td,th{padding:1px}"
"thead,tbody,tfoot,tr{vertical-align:middle}"
"td,th{vertical-align:inherit}"
"th{text-align:center}"
"caption{text-align:center}"
"fieldset{margin-left:2px;margin-right:2px;padding:.35em .75em .625em;border:2px groove #c0c0c0}"
"legend{padding-left:2px;padding-right:2px}"
"iframe{border:2px inset #767676}"
"input,select,button,textarea{font-family:sans-serif;font-size:13.333px;color:black;"
"letter-spacing:normal;word-spacing:normal;line-height:normal;text-transform:none;"
"text-indent:0;text-align:start;font-weight:normal;font-style:normal}"
"input,textarea,select{border:1px solid #767676;border-radius:2px;background-color:white;"
"padding:1px 2px}"
"textarea{font-family:monospace}"
"select{padding:0 0 0 4px}"
"button,input[type=submit],input[type=button],input[type=reset]{border:1px solid #767676;"
"border-radius:3px;background-color:#efefef;padding:1px 6px;text-align:center}"
"input[type=checkbox],input[type=radio]{border:1px solid #767676;width:13px;height:13px;"
"padding:0;margin:3px 3px 3px 4px}"
"input[type=radio]{border-radius:50%}"
"input[type=image]{border:0;padding:0;background-color:transparent}"
"details>summary:first-of-type{display:list-item;list-style-type:disclosure-closed;list-style-position:inside}"
"details[open]>summary:first-of-type{list-style-type:disclosure-open}"
"ruby{display:ruby}rt{display:ruby-text;font-size:50%}"
"bdo{unicode-bidi:bidi-override}bdo[dir=ltr]{direction:ltr}bdo[dir=rtl]{direction:rtl}"
"[dir=rtl]{direction:rtl;unicode-bidi:isolate}[dir=ltr]{direction:ltr;unicode-bidi:isolate}"
"q::before{content:open-quote}q::after{content:close-quote}"
"video{object-fit:contain}"
"svg:not(:root){overflow:hidden}"
"marquee{display:inline-block}"
"meter,progress{width:10em;height:1em;vertical-align:-0.2em}"
;

// Quirks-mode extras (HTML spec rendering section, tables)
static const char UA_QUIRKS_CSS[] =
"table{font-weight:normal;font-style:normal;font-variant:normal;font-size:medium;"
"line-height:normal;white-space:normal;text-align:start}"
"li{list-style-position:inside}";

static struct wsheet ua_sheet, ua_quirks;
static int ua_ready;

static void ua_init(void) {
    if (ua_ready) return;
    memset(&ua_sheet, 0, sizeof ua_sheet);
    memset(&ua_quirks, 0, sizeof ua_quirks);
    ua_sheet.origin = ua_quirks.origin = CSS_ORIGIN_UA;
    ua_sheet.outer_mq = ua_quirks.outer_mq = -1;
    csheet_parse(&ua_sheet, 0, UA_CSS, (int)sizeof(UA_CSS) - 1);
    csheet_parse(&ua_quirks, 0, UA_QUIRKS_CSS, (int)sizeof(UA_QUIRKS_CSS) - 1);
    ua_ready = 1;
}

// ---- structures -----------------------------------------------------------------

struct wcvar { uint32_t hash, name, nlen, val, vlen; uint8_t cyclic; };
struct wcvars { struct wcvars* parent; int n; struct wcvar v[]; };

struct ruleref {
    const struct wsheet* sh;
    int rule;
    uint32_t key;        // bucket key
    uint32_t order;      // global cascade order (sheet position, rule order)
    uint8_t origin;
    uint8_t nanc;        // required-ancestor hashes (ancestor Bloom filter)
    uint8_t multi;       // indexed under several keys (:is()/:where() alternatives): an element can reach it twice
    uint32_t anc[4];
};

// Ancestor Bloom filter: counts of (kind,atom) hashes of the elements on
// the current DFS path. A rule whose selector requires an ancestor with an
// id/class/tag absent from the filter cannot match.
#define BLOOM_BITS 4096
static uint8_t bloom[BLOOM_BITS];
static inline uint32_t bloom_hash(uint32_t key) { return key * 2654435761u; }
static inline void bloom_add(uint32_t h, int d) {
    bloom[h & (BLOOM_BITS - 1)] += (uint8_t)d;
    bloom[(h >> 12) & (BLOOM_BITS - 1)] += (uint8_t)d;
}
static inline int bloom_has(uint32_t h) {
    return bloom[h & (BLOOM_BITS - 1)] && bloom[(h >> 12) & (BLOOM_BITS - 1)];
}

#define MAX_SHEETS 64

struct wstyleset {
    struct wdom* d;
    struct wsheet* sheets[MAX_SHEETS];
    int nsheets;
    char doc_base[256];
    struct wsheet inl;       // inline style="" declarations (per pass)
    struct wsheet hints;     // presentational hints (per element)
    struct wsheet var_sh;    // var() substitution output (per element)
    // computed styles
    struct wstyle* styles;
    int nstyles, capstyles;
    int32_t* shash;
    int shcap;
    int32_t* node_style;
    int32_t* node_pseudo;    // 5 per node: before, after, marker, first-line, first-letter
    int node_cap;
    struct wbuf strpool;
    int32_t* strhash;
    int strhcap, nstr;
    struct wgrad* grads;
    int ngrad, capgrad;
    int64_t* m4;              // 3D transforms (16 int64 each, 16.16, row-major), interned by value
    int nm4, capm4;
    int32_t* m4h;             // open-addressed table: bucket -> pool index + 1 (0 empty)
    int capm4h;
    // custom property blocks (freed with the set)
    struct wcvars** vblocks;
    int nvb, capvb;
    // rule index
    struct ruleref* refs;
    int nrefs, caprefs;
    uint32_t* bkeys;          // open addressing: key -> (start, count)
    int32_t* bstart;
    int32_t* bcount;
    int bcap;
    int index_dirty;
    int univ_start, univ_count;
    // media query results per sheet (index aligned with sheets[] + 2 UA)
    uint8_t* mqres[MAX_SHEETS + 2];
    int vw, vh;
    // imports bookkeeping (URLs already satisfied)
    struct wbuf imports_done;
    // @font-face src URLs already fetched/registered
    struct wbuf fonts_done;
    // scratch
    struct ruleref** match;
    int nmatch, capmatch;
    // css animation: the list of animating nodes + per-node start clock. The interpolated values
    // are read per emit by css_anim_get (indexed by NODE: the computed styles are interned and
    // shared, so a driver write would leak into every element sharing the block).
    struct wanode { int32_t node; uint16_t atom; uint32_t start; }* anims;
    int nanim, capanim;
    uint32_t now_ms;         // the driver's clock, set by css_anim_tick
};

static int angle_of(const char* t, int tl, int32_t* out);   // fwd (transform parsing, below)

// record an animated element after a compute pass (reset start when the animation changes)
static void anim_record(struct wstyleset* ss, int node, const struct wstyle* s, uint32_t now) {
    for (int i = 0; i < ss->nanim; i++) {
        if (ss->anims[i].node == node) {
            if (ss->anims[i].atom != s->anim_name) { ss->anims[i].atom = s->anim_name; ss->anims[i].start = now; }
            return;
        }
    }
    if (ss->nanim >= ss->capanim) {
        int nc = ss->capanim ? ss->capanim * 2 : 8;
        struct wanode* na = (struct wanode*)w_realloc(ss->anims, (size_t)nc * sizeof(struct wanode));
        if (!na) return;
        ss->anims = na; ss->capanim = nc;
    }
    ss->anims[ss->nanim].node = node;
    ss->anims[ss->nanim].atom = s->anim_name;
    ss->anims[ss->nanim].start = now;
    ss->nanim++;
}

// the declaration of prop P in stop-range [decl, decl+ndecl) of sheet sh; 0 when absent
static const struct cdecl* kf_decl(const struct wsheet* sh, int decl, int ndecl, int prop) {
    for (int i = 0; i < ndecl; i++)
        if (sh->decls[decl + i].prop == (uint16_t)prop) return &sh->decls[decl + i];
    return 0;
}

// a stop's rotate angle in millidegrees (0 when the stop has no rotate; an implicit "from" is identity)
static int32_t kf_angle(const struct wsheet* sh, int decl, int ndecl) {
    const struct cdecl* d = kf_decl(sh, decl, ndecl, P_TRANSFORM);
    if (!d) return 0;
    const char* raw = sh->pool.p ? (const char*)sh->pool.p + d->raw : 0;   // raw text lives in the sheet pool
    int len = (int)d->rawlen;
    if (!raw || len <= 0) return 0;
    // find rotate(...)
    for (int i = 0; i + 7 <= len; i++) {
        if ((raw[i] == 'r' || raw[i] == 'R') && w_lower((unsigned char)raw[i+1]) == 'o' &&
            w_lower((unsigned char)raw[i+2]) == 't' && w_lower((unsigned char)raw[i+3]) == 'a' &&
            w_lower((unsigned char)raw[i+4]) == 't' && w_lower((unsigned char)raw[i+5]) == 'e' && raw[i+6] == '(') {
            const char* a = raw + i + 7;
            int al = len - (i + 7);
            int e = 0;
            while (e < al && a[e] != ')') e++;
            int32_t ang = 0;
            angle_of(a, e, &ang);
            return ang;
        }
    }
    return 0;
}

// a stop's translateY in LU (0 when absent)
static int32_t kf_ty(const struct wsheet* sh, int decl, int ndecl) {
    const struct cdecl* d = kf_decl(sh, decl, ndecl, P_TRANSFORM);
    if (!d) return 0;
    const char* raw = sh->pool.p ? (const char*)sh->pool.p + d->raw : 0;
    int len = (int)d->rawlen;
    if (!raw || len <= 0) return 0;
    for (int i = 0; i + 11 <= len; i++) {
        if ((raw[i] == 't' || raw[i] == 'T') && w_lower((unsigned char)raw[i+1]) == 'r' &&
            w_lower((unsigned char)raw[i+2]) == 'a' && w_lower((unsigned char)raw[i+3]) == 'n' &&
            w_lower((unsigned char)raw[i+4]) == 's' && w_lower((unsigned char)raw[i+5]) == 'l' &&
            w_lower((unsigned char)raw[i+6]) == 'a' && w_lower((unsigned char)raw[i+7]) == 't' &&
            w_lower((unsigned char)raw[i+8]) == 'e' && w_lower((unsigned char)raw[i+9]) == 'y' && raw[i+10] == '(') {
            const char* a = raw + i + 11;
            int al = len - (i + 11);
            int e = 0;
            while (e < al && a[e] != ')') e++;
            int32_t m; int u;
            if (!cv_number(a, e, &m, &u)) return 0;
            if (u < e && a[u] == 'p' && w_lower((unsigned char)a[u+1]) == 'x') return (int32_t)((int64_t)m * LU / 1000);   // cv_number is milli
            if (u == e) return (int32_t)((int64_t)m * LU / 1000);   // bare number: px
            return 0;                    // % / em etc.: not interpolated (rare)
        }
    }
    return 0;
}

// a stop's opacity in 0..255 (base when absent); P_OPACITY a is per-mille
static int kf_op(const struct wsheet* sh, int decl, int ndecl, int base) {
    const struct cdecl* d = kf_decl(sh, decl, ndecl, P_OPACITY);
    if (!d || d->kind != VK_NUM) return base;
    return (d->a * 255 + 500) / 1000;
}

// the interpolated animation overlay for one node (1 = animating now; *angle millideg,
// *dy LU, *alpha 0..255). Stateless on purpose: the DL emitter calls it per box.
int css_anim_get(const struct wstyleset* ss, int node, int32_t* angle, int32_t* dy, int* alpha) {
    *angle = 0; *dy = 0; *alpha = 255;
    int idx = -1;
    for (int i = 0; i < ss->nanim; i++) if (ss->anims[i].node == node) { idx = i; break; }
    if (idx < 0) return 0;
    const struct wstyle* s = 0;
    if (node < ss->node_cap && ss->node_style[node] >= 0) s = &ss->styles[ss->node_style[node]];
    if (!s || !s->anim_name || !s->anim_dur) {
        return 0;
    }
    int32_t t = (int32_t)(ss->now_ms - ss->anims[idx].start) - s->anim_delay;
    if (t < 0) return 0;
    int total = s->anim_dur * (s->anim_iter ? s->anim_iter : 1);
    int pos;
    if (!s->anim_iter || t < total) pos = t % s->anim_dur;   // infinite or still running
    else pos = s->anim_dur;                                  // finished: hold the last stop
    int pct = (int)w_div64((int64_t)pos * 1000, s->anim_dur);
    // collect this keyframes' stops across all sheets (later stops win at the same offset)
    const struct wsheet* lo_sh = 0; int lo_d = 0, lo_n = 0, lo_off = -1, lo_ord = -1;
    const struct wsheet* hi_sh = 0; int hi_d = 0, hi_n = 0, hi_off = 1001, hi_ord = -1;
    const struct wsheet* end_sh = 0; int end_d = 0, end_n = 0, end_off = -1, end_ord = -1;
    for (int i = 0; i < ss->nsheets; i++) {
        const struct wsheet* sh = ss->sheets[i];
        if (!sh) continue;
        for (int k = 0; k < sh->nkf; k++) {
            const struct ckf* f = &sh->kfs[k];
            if (f->atom != s->anim_name) continue;
            if (f->offset <= pct && (f->offset > lo_off || (f->offset == lo_off && f->order > lo_ord))) {
                lo_off = f->offset; lo_ord = f->order; lo_sh = sh; lo_d = f->decl; lo_n = f->ndecl;
            }
            if (f->offset >= pct && (f->offset < hi_off || (f->offset == hi_off && f->order > hi_ord))) {
                hi_off = f->offset; hi_ord = f->order; hi_sh = sh; hi_d = f->decl; hi_n = f->ndecl;
            }
            if (f->offset >= end_off && (f->offset > end_off || f->order > end_ord)) {
                end_off = f->offset; end_ord = f->order; end_sh = sh; end_d = f->decl; end_n = f->ndecl;
            }
        }
    }
    if (!lo_sh && !hi_sh) return 0;
    int32_t a0 = lo_sh ? kf_angle(lo_sh, lo_d, lo_n) : 0;
    int32_t a1 = hi_sh ? kf_angle(hi_sh, hi_d, hi_n) : a0;
    int32_t t0 = lo_sh ? kf_ty(lo_sh, lo_d, lo_n) : 0;
    int32_t t1 = hi_sh ? kf_ty(hi_sh, hi_d, hi_n) : t0;
    int o0 = lo_sh ? kf_op(lo_sh, lo_d, lo_n, s->opacity) : s->opacity;
    int o1 = hi_sh ? kf_op(hi_sh, hi_d, hi_n, s->opacity) : o0;
    int lo = lo_sh ? lo_off : 0, hi = hi_sh ? hi_off : 1000;
    if (hi <= lo) { *angle = a1; *dy = t1; *alpha = o1; }
    else {
        *angle = a0 + (int32_t)w_div64((int64_t)(a1 - a0) * (pct - lo), hi - lo);
        *dy = t0 + (int32_t)w_div64((int64_t)(t1 - t0) * (pct - lo), hi - lo);
        *alpha = o0 + (o1 - o0) * (pct - lo) / (hi - lo);
    }
    if (t >= total && s->anim_iter) {   // finished: the last stop wins outright
        if (end_sh) { *angle = kf_angle(end_sh, end_d, end_n); *dy = kf_ty(end_sh, end_d, end_n); *alpha = kf_op(end_sh, end_d, end_n, s->opacity); }
    }
    return 1;
}

// advance the clock; 1 = at least one node is still animating (the caller repaints)
int css_anim_tick(struct wstyleset* ss, uint32_t now) {
    ss->now_ms = now;
    int live = 0;
    int w = 0;
    for (int i = 0; i < ss->nanim; i++) {
        struct wanode* a = &ss->anims[i];
        const struct wstyle* s = 0;
        if (a->node < ss->node_cap && ss->node_style[a->node] >= 0) s = &ss->styles[ss->node_style[a->node]];
        if (!s || !s->anim_name || !s->anim_dur) {
            continue;   // style moved on: drop
        }
        int32_t t = (int32_t)(now - a->start) - s->anim_delay;
        if (t < 0) { live = 1; ss->anims[w++] = *a; continue; }
        if (s->anim_iter && t >= s->anim_dur * s->anim_iter) continue;   // finished: drop (the last paint holds the end value)
        live = 1;
        ss->anims[w++] = *a;
    }
    ss->nanim = w;
    return live;
}

int css_anim_active(struct wstyleset* ss, uint32_t now) { return css_anim_tick(ss, now) != 0; }

static const struct wsheet* sheet_at(const struct wstyleset* ss, int i, int* mqi) {
    // 0 = UA, 1 = UA quirks, 2.. = author sheets
    *mqi = i;
    if (i == 0) return &ua_sheet;
    if (i == 1) return &ua_quirks;
    return ss->sheets[i - 2];
}

// ---- string pool ----------------------------------------------------------------

static uint32_t sh_hash(const char* s, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= (unsigned char)s[i]; h *= 16777619u; }
    return h;
}

// Intern s into the computed-string pool; returns offset+1 (0 on failure).
static int32_t str_intern(struct wstyleset* ss, const char* s, int n) {
    if (n < 0) n = 0;
    if (ss->nstr * 2 >= ss->strhcap) {
        int nc = ss->strhcap ? ss->strhcap * 2 : 256;
        int32_t* nh = (int32_t*)w_malloc(nc * sizeof(int32_t));
        if (!nh) return 0;
        for (int i = 0; i < nc; i++) nh[i] = -1;
        for (int i = 0; i < ss->strhcap; i++) {
            int32_t o = ss->strhash[i];
            if (o < 0) continue;
            uint32_t len;
            memcpy(&len, ss->strpool.p + o, 4);
            uint32_t h = sh_hash(ss->strpool.p + o + 4, (int)len) & (nc - 1);
            while (nh[h] >= 0) h = (h + 1) & (nc - 1);
            nh[h] = o;
        }
        w_free(ss->strhash);
        ss->strhash = nh;
        ss->strhcap = nc;
    }
    uint32_t h = sh_hash(s, n) & (ss->strhcap - 1);
    while (ss->strhash[h] >= 0) {
        int32_t o = ss->strhash[h];
        uint32_t len;
        memcpy(&len, ss->strpool.p + o, 4);
        if ((int)len == n && !memcmp(ss->strpool.p + o + 4, s, n)) return o + 4 + 1;
        h = (h + 1) & (ss->strhcap - 1);
    }
    int32_t o = ss->strpool.len;
    uint32_t len = (uint32_t)n;
    wbuf_put(&ss->strpool, (const char*)&len, 4);
    wbuf_put(&ss->strpool, s, n);
    wbuf_putc(&ss->strpool, 0);
    ss->strhash[h] = o;
    ss->nstr++;
    return o + 4 + 1;
}

const char* css_str(const struct wstyleset* ss, int32_t ref, int32_t len) {
    (void)len;
    if (ref <= 0 || ref > ss->strpool.len) return "";
    return ss->strpool.p + ref - 1;
}

const struct wgrad* css_grad(const struct wstyleset* ss, int idx) {
    if (idx < 0 || idx >= ss->ngrad) return 0;
    return &ss->grads[idx];
}

void css_resolve_url(const char* base, const char* rel, int rlen, char* out, int cap) {
    if (wurl_resolve(base, rel, rlen, out, cap) < 0) {
        int n = rlen < cap - 1 ? rlen : cap - 1;
        if (n < 0) n = 0;
        memcpy(out, rel, n);
        out[n] = 0;
    }
}

// ---- set lifecycle ------------------------------------------------------------------

struct wstyleset* css_set_new(struct wdom* d) {
    ua_init();
    struct wstyleset* ss = (struct wstyleset*)w_calloc(1, sizeof(struct wstyleset));
    if (!ss) return 0;
    ss->d = d;
    ss->index_dirty = 1;
    ss->inl.origin = CSS_ORIGIN_AUTHOR;
    ss->hints.origin = CSS_ORIGIN_AUTHOR;
    ss->var_sh.origin = CSS_ORIGIN_AUTHOR;
    ss->inl.outer_mq = ss->hints.outer_mq = ss->var_sh.outer_mq = -1;
    return ss;
}

void css_set_doc_base(struct wstyleset* ss, const char* url) {
    int n = 0;
    while (url[n] && n < 255) { ss->doc_base[n] = url[n]; n++; }
    ss->doc_base[n] = 0;
    memcpy(ss->inl.base, ss->doc_base, sizeof ss->inl.base);
    memcpy(ss->hints.base, ss->doc_base, sizeof ss->hints.base);
}

int css_set_sheet_count(const struct wstyleset* ss) { return ss->nsheets; }

void css_set_free(struct wstyleset* ss) {
    if (!ss) return;
    for (int i = 0; i < ss->nsheets; i++) css_sheet_unref(ss->sheets[i]);
    csheet_free(&ss->inl);
    csheet_free(&ss->hints);
    csheet_free(&ss->var_sh);
    w_free(ss->styles); w_free(ss->shash); w_free(ss->node_style); w_free(ss->node_pseudo);
    wbuf_free(&ss->strpool); w_free(ss->strhash); w_free(ss->grads); w_free(ss->m4); w_free(ss->m4h);
    for (int i = 0; i < ss->nvb; i++) w_free(ss->vblocks[i]);
    w_free(ss->vblocks);
    w_free(ss->refs); w_free(ss->bkeys); w_free(ss->bstart); w_free(ss->bcount);
    for (int i = 0; i < MAX_SHEETS + 2; i++) w_free(ss->mqres[i]);
    wbuf_free(&ss->imports_done);
    wbuf_free(&ss->fonts_done);
    w_free(ss->match);
    w_free(ss);
}

void css_sheet_ref(struct wsheet* sh) { if (sh) sh->refs++; }
void css_sheet_unref(struct wsheet* sh) {
    if (!sh || --sh->refs > 0) return;
    csheet_free(sh);
    w_free(sh);
}

struct wsheet* css_set_sheet_at(struct wstyleset* ss, int at) { return at >= 0 && at < ss->nsheets ? ss->sheets[at] : 0; }

int css_set_add_shared(struct wstyleset* ss, struct wsheet* sh, int before_idx) {
    if (ss->nsheets >= MAX_SHEETS || !sh) return -1;
    int at = (before_idx < 0 || before_idx > ss->nsheets) ? ss->nsheets : before_idx;
    for (int i = ss->nsheets; i > at; i--) ss->sheets[i] = ss->sheets[i - 1];
    ss->sheets[at] = sh;
    sh->refs++;
    ss->nsheets++;
    ss->index_dirty = 1;
    return at;
}

int css_set_add_sheet(struct wstyleset* ss, const char* text, int len, const char* base_url,
                      int before_idx) {
    return css_set_add_sheet_ex(ss, text, len, base_url, before_idx, 0, 0);
}

int css_set_add_sheet_ex(struct wstyleset* ss, const char* text, int len, const char* base_url,
                         int before_idx, const char* media, int media_len) {
    return css_set_add_sheet_enc(ss, text, len, base_url, before_idx, media, media_len, 0);
}

int css_set_add_sheet_enc(struct wstyleset* ss, const char* text, int len, const char* base_url,
                          int before_idx, const char* media, int media_len, const char* enc) {
    if (ss->nsheets >= MAX_SHEETS) return -1;
    const char* alloc_text = 0;
    {   // charset: a BOM wins, then an ASCII @charset "label"; decode before parsing
        const unsigned char* u = (const unsigned char*)text;
        char label[64];
        int have_label = 0;
        if (len >= 3 && u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) { text += 3; len -= 3; }
        else if (len >= 2 && ((u[0] == 0xFF && u[1] == 0xFE) || (u[0] == 0xFE && u[1] == 0xFF))) {
            // the BOM decides (wcharset_decode reads it); no @charset override
        } else if (len >= 10 && !memcmp(text, "@charset ", 9)) {
            int i = 9;
            while (i < len && (text[i] == ' ' || text[i] == '\t')) i++;
            if (i < len && (text[i] == '"' || text[i] == '\'')) {
                char q = text[i];
                i++;
                int n = 0;
                while (i < len && text[i] != q && n < 63) label[n++] = text[i++];
                if (i < len && text[i] == q) {
                    i++;
                    label[n] = 0;
                    while (i < len && w_isspace((unsigned char)text[i])) i++;
                    if (i < len && text[i] == ';') {
                        i++;
                        have_label = 1;
                        text += i; len -= i;    // the @charset rule itself is not parsed
                    }
                }
            }
        }
        if (have_label || (enc && !alloc_text) || (len > 0 && (unsigned char)text[0] >= 0x80)) {
            int dl = 0;
            const char* lab = have_label ? label : enc;
            if (lab || (len > 0 && (unsigned char)text[0] >= 0x80)) {
                char* dec = wcharset_decode(text, len, lab, &dl, 0, 0);
                if (dec) { alloc_text = text = dec; len = dl; }
            }
        }
    }
    {   // an XHTML <style> wraps its CSS in a CDATA section: only the XML parser would take that away
        int i0 = 0;
        while (i0 < len && w_isspace((unsigned char)text[i0])) i0++;
        if (len - i0 >= 9 && !memcmp(text + i0, "<![CDATA[", 9)) {
            text += i0 + 9; len -= i0 + 9;
            int e = len;
            while (e > 0 && w_isspace((unsigned char)text[e - 1])) e--;
            if (e >= 3 && !memcmp(text + e - 3, "]]>", 3)) len = e - 3;
        }
    }
    struct wsheet* sh = (struct wsheet*)w_calloc(1, sizeof(struct wsheet));
    if (!sh) return -1;
    sh->origin = CSS_ORIGIN_AUTHOR;
    sh->outer_mq = -1;
    sh->refs = 1;
    if (media && media_len > 0) csheet_set_media(sh, media, media_len);
    const char* b = base_url && base_url[0] ? base_url : ss->doc_base;
    int n = 0;
    while (b[n] && n < 255) { sh->base[n] = b[n]; n++; }
    sh->base[n] = 0;
    csheet_parse(sh, &ss->d->atoms, text, len);
    if (alloc_text) w_free(alloc_text);
    int at = (before_idx < 0 || before_idx > ss->nsheets) ? ss->nsheets : before_idx;
    for (int i = ss->nsheets; i > at; i--) ss->sheets[i] = ss->sheets[i - 1];
    ss->sheets[at] = sh;
    ss->nsheets++;
    ss->index_dirty = 1;
    return at;
}

int css_set_pending_imports(struct wstyleset* ss, char urls[][256], int* before, int max) {
    int n = 0;
    for (int i = 0; i < ss->nsheets && n < max; i++) {
        const struct wsheet* sh = ss->sheets[i];
        const char* p = sh->imports.p;
        for (int k = 0; k < sh->nimports && n < max; k++) {
            int l = (int)strlen(p);
            // already done?
            int done = 0;
            for (int q = 0; q < ss->imports_done.len;) {
                const char* u = ss->imports_done.p + q;
                int ul = (int)strlen(u);
                if (ul == l && !memcmp(u, p, l)) { done = 1; break; }
                q += ul + 1;
            }
            if (!done) {
                int c = l < 255 ? l : 255;
                memcpy(urls[n], p, c);
                urls[n][c] = 0;
                before[n] = i;
                n++;
            }
            p += l + 1;
        }
    }
    return n;
}

void css_set_mark_import_done(struct wstyleset* ss, const char* url) {
    wbuf_put(&ss->imports_done, url, (int)strlen(url) + 1);
}

int css_set_pending_fontfaces(struct wstyleset* ss, char urls[][256], char fams[][64], int max) {
    int n = 0;
    for (int i = 0; i < ss->nsheets && n < max; i++) {
        const struct wsheet* sh = ss->sheets[i];
        const char* p = sh->fontfaces.p;
        for (int k = 0; k < sh->nfontfaces && n < max; k++) {
            const char* fam = p;
            int fl = (int)strlen(fam);
            const char* u = fam + fl + 1;
            int ul = (int)strlen(u);
            p = u + ul + 1;
            int done = 0;
            for (int q = 0; q < ss->fonts_done.len;) {
                const char* x = ss->fonts_done.p + q;
                int xl = (int)strlen(x);
                if (xl == ul && !memcmp(x, u, xl)) { done = 1; break; }
                q += xl + 1;
            }
            if (done) continue;
            int c = ul < 255 ? ul : 255;
            memcpy(urls[n], u, (size_t)c);
            urls[n][c] = 0;
            int cf = fl < 63 ? fl : 63;
            memcpy(fams[n], fam, (size_t)cf);
            fams[n][cf] = 0;
            n++;
        }
    }
    return n;
}

void css_set_mark_fontface_done(struct wstyleset* ss, const char* url) {
    wbuf_put(&ss->fonts_done, url, (int)strlen(url) + 1);
}

int css_collect_inline(struct wdom* d, char* out, int cap) {
    int o = 0;
    for (int i = d->n[0].first; i >= 0; i = wdom_next(d, i, 0)) {
        if (!wdom_is(d, i, T_style)) continue;
        int ml;
        const char* media = wdom_attr(d, i, A_media, &ml);
        (void)media;
        o += wdom_text_content(d, i, out + o, cap - o);
        if (o < cap - 1) out[o++] = '\n';
        out[o] = 0;
    }
    return o;
}

void css_stats(const struct wstyleset* ss, int* rules, int* styles, int* sheets) {
    int r = 0;
    for (int i = 0; i < ss->nsheets; i++) r += ss->sheets[i]->nrule;
    *rules = r;
    *styles = ss->nstyles;
    *sheets = ss->nsheets;
}

// ---- rule index -----------------------------------------------------------------------

static uint32_t rule_key(const struct wsheet* sh, int sel) {
    int i = sh->sels[sel].first;
    // find the last compound
    int last = i;
    for (int k = i; sh->parts[k].kind != SK_END; k++)
        if (sh->parts[k].kind == SK_COMB) last = k + 1;
    uint32_t cls = 0, tag = 0;
    for (int k = last; sh->parts[k].kind != SK_END && sh->parts[k].kind != SK_COMB; k++) {
        const struct cpart* p = &sh->parts[k];
        if (p->kind == SK_ID && p->atom) return (1u << 16) | p->atom;
        if (p->kind == SK_CLASS && !cls) cls = (2u << 16) | p->atom;
        if (p->kind == SK_TAG && !tag) tag = (3u << 16) | p->atom;
    }
    if (cls) return cls;
    if (tag) return tag;
    for (int k = last; sh->parts[k].kind != SK_END && sh->parts[k].kind != SK_COMB; k++)
        if (sh->parts[k].kind == SK_ATTR && sh->parts[k].atom) return (4u << 16) | sh->parts[k].atom;
    return 0;
}

#define RULE_MAX_KEYS 8
// Every bucket key a rule has to be filed under. Normally the one key of its rightmost compound; a compound with nothing
// to key on but `:root` (only the html element) or `:is()` / `:where()` lists (a framework stylesheet has hundreds of
// them) is filed under the keys of each alternative; anything else (`*`, `:not()`, `:hover` alone...) is universal.
// Returns the number of keys, 0 for universal.
static int rule_keys(const struct wsheet* sh, int sel, uint32_t* out, int max, int depth) {
    uint32_t k = rule_key(sh, sel);
    if (k) { out[0] = k; return 1; }
    if (depth > 3) return 0;
    int last = sh->sels[sel].first;
    for (int z = last; sh->parts[z].kind != SK_END; z++)
        if (sh->parts[z].kind == SK_COMB) last = z + 1;
    for (int z = last; sh->parts[z].kind != SK_END && sh->parts[z].kind != SK_COMB; z++) {
        const struct cpart* p = &sh->parts[z];
        if (p->kind != SK_PSEUDO) continue;
        if (p->op == PC_ROOT) { out[0] = (3u << 16) | T_html; return 1; }
        if ((p->op == PC_IS || p->op == PC_WHERE) && p->sub >= 0 && p->nsub > 0) {
            int n = 0;
            for (int a = 0; a < p->nsub; a++) {
                uint32_t ak[RULE_MAX_KEYS];
                int c = rule_keys(sh, p->sub + a, ak, RULE_MAX_KEYS, depth + 1);
                if (c == 0) { n = 0; break; }                    // one alternative that can match anything: universal
                for (int q = 0; q < c; q++) {
                    int dup = 0;
                    for (int w = 0; w < n; w++) if (out[w] == ak[q]) dup = 1;
                    if (dup) continue;
                    if (n >= max) { n = 0; a = p->nsub; break; }
                    out[n++] = ak[q];
                }
            }
            if (n > 0) return n;
        }
    }
    return 0;
}

// Hashes of ids/classes/tags that must appear on some ancestor: compounds
// whose right-hand combinator is descendant or child.
static int rule_ancestors(const struct wsheet* sh, int sel, uint32_t* out) {
    int n = 0;
    int i = sh->sels[sel].first;
    int st = i;
    for (int k = i;; k++) {
        int kind = sh->parts[k].kind;
        if (kind == SK_COMB || kind == SK_END) {
            if (kind == SK_COMB && (sh->parts[k].op == CB_DESC || sh->parts[k].op == CB_CHILD)) {
                for (int q = st; q < k && n < 4; q++) {
                    const struct cpart* p = &sh->parts[q];
                    if (p->kind == SK_ID && p->atom) out[n++] = bloom_hash((1u << 16) | p->atom);
                    else if (p->kind == SK_CLASS && p->atom) out[n++] = bloom_hash((2u << 16) | p->atom);
                    else if (p->kind == SK_TAG && p->atom) out[n++] = bloom_hash((3u << 16) | p->atom);
                }
            }
            if (kind == SK_END) break;
            st = k + 1;
        }
    }
    return n;
}

static int ref_cmp_key(const struct ruleref* a, const struct ruleref* b) {
    if (a->key != b->key) return a->key < b->key ? -1 : 1;
    return a->order < b->order ? -1 : a->order > b->order;
}

static void sort_refs(struct ruleref* r, int n) {
    // heap sort (n can be tens of thousands)
    for (int start = n / 2 - 1; start >= 0; start--) {
        int root = start;
        for (;;) {
            int child = 2 * root + 1;
            if (child >= n) break;
            if (child + 1 < n && ref_cmp_key(&r[child], &r[child + 1]) < 0) child++;
            if (ref_cmp_key(&r[root], &r[child]) >= 0) break;
            struct ruleref t = r[root]; r[root] = r[child]; r[child] = t;
            root = child;
        }
    }
    for (int end = n - 1; end > 0; end--) {
        struct ruleref t = r[0]; r[0] = r[end]; r[end] = t;
        int root = 0;
        for (;;) {
            int child = 2 * root + 1;
            if (child >= end) break;
            if (child + 1 < end && ref_cmp_key(&r[child], &r[child + 1]) < 0) child++;
            if (ref_cmp_key(&r[root], &r[child]) >= 0) break;
            struct ruleref t2 = r[root]; r[root] = r[child]; r[child] = t2;
            root = child;
        }
    }
}

static void build_index(struct wstyleset* ss) {
    int total = 0;
    int nsrc = ss->nsheets + 2;
    for (int i = 0; i < nsrc; i++) {
        if (i == 1 && !ss->d->quirks) continue;
        int m;
        const struct wsheet* sh = sheet_at(ss, i, &m);
        for (int r = 0; r < sh->nrule; r++) {
            uint32_t ks[RULE_MAX_KEYS];
            int c = rule_keys(sh, sh->rules[r].sel, ks, RULE_MAX_KEYS, 0);
            total += c > 1 ? c : 1;
        }
    }
    if (total > ss->caprefs) {
        w_free(ss->refs);
        ss->refs = (struct ruleref*)w_malloc((total + 1) * sizeof(struct ruleref));
        ss->caprefs = ss->refs ? total : 0;
        if (!ss->refs) { ss->nrefs = 0; return; }
    }
    int n = 0;
    for (int i = 0; i < nsrc; i++) {
        if (i == 1 && !ss->d->quirks) continue;
        int m;
        const struct wsheet* sh = sheet_at(ss, i, &m);
        for (int r = 0; r < sh->nrule; r++) {
            uint32_t ks[RULE_MAX_KEYS];
            int nk = rule_keys(sh, sh->rules[r].sel, ks, RULE_MAX_KEYS, 0);
            if (nk == 0) { ks[0] = 0; nk = 1; }
            for (int q = 0; q < nk; q++) {
                struct ruleref* rr = &ss->refs[n++];
                rr->sh = sh;
                rr->rule = r;
                rr->key = ks[q];
                rr->multi = nk > 1;
                rr->order = ((uint32_t)i << 22) | (sh->rules[r].order & 0x3FFFFF);
                rr->origin = (uint8_t)sh->origin;
                rr->nanc = (uint8_t)(sh->sels[sh->rules[r].sel].has_rel ? 0 :
                                     rule_ancestors(sh, sh->rules[r].sel, rr->anc));
            }
        }
    }
    ss->nrefs = n;
    sort_refs(ss->refs, n);
    // bucket table
    int nb = 0;
    for (int k = 0; k < n; k++) if (k == 0 || ss->refs[k].key != ss->refs[k - 1].key) nb++;
    int cap = 64;
    while (cap < nb * 2) cap *= 2;
    w_free(ss->bkeys); w_free(ss->bstart); w_free(ss->bcount);
    ss->bkeys = (uint32_t*)w_malloc(cap * sizeof(uint32_t));
    ss->bstart = (int32_t*)w_malloc(cap * sizeof(int32_t));
    ss->bcount = (int32_t*)w_malloc(cap * sizeof(int32_t));
    ss->bcap = cap;
    if (!ss->bkeys || !ss->bstart || !ss->bcount) { ss->bcap = 0; return; }
    for (int i = 0; i < cap; i++) ss->bkeys[i] = 0xFFFFFFFFu;
    ss->univ_start = 0; ss->univ_count = 0;
    for (int k = 0; k < n;) {
        int e = k;
        while (e < n && ss->refs[e].key == ss->refs[k].key) e++;
        uint32_t key = ss->refs[k].key;
        if (key == 0) { ss->univ_start = k; ss->univ_count = e - k; }
        else {
            uint32_t h = (key * 2654435761u) & (cap - 1);
            while (ss->bkeys[h] != 0xFFFFFFFFu) h = (h + 1) & (cap - 1);
            ss->bkeys[h] = key;
            ss->bstart[h] = k;
            ss->bcount[h] = e - k;
        }
        k = e;
    }
    ss->index_dirty = 0;
}

static int bucket(const struct wstyleset* ss, uint32_t key, int* start) {
    if (!ss->bcap) return 0;
    uint32_t h = (key * 2654435761u) & (ss->bcap - 1);
    while (ss->bkeys[h] != 0xFFFFFFFFu) {
        if (ss->bkeys[h] == key) { *start = ss->bstart[h]; return ss->bcount[h]; }
        h = (h + 1) & (ss->bcap - 1);
    }
    return 0;
}

// ---- media queries -----------------------------------------------------------------------

static int mq_len_px(const char* s, int len, int32_t* px_milli) {
    int32_t m; int u;
    cv_trim(&s, &len);
    if (!cv_number(s, len, &m, &u)) return 0;
    if (u == len) { *px_milli = m; return 1; }
    int un = cv_unit(s + u, len - u);
    if (un == U_PX) *px_milli = m;
    else if (un == U_EM || un == U_REM) *px_milli = m * 16;
    else if (un == U_PT) *px_milli = m * 4 / 3;
    else if (un == U_DPPX || un == U_X) *px_milli = m;
    else return 0;
    return 1;
}

static int mq_scripting;   // document scripting flag for the pass being evaluated
static int mq_scheme = 1;  // prefers-color-scheme: 1 = dark (default), 0 = light

static int mq_feature(const char* s, int len, int vw, int vh) {
    cv_trim(&s, &len);
    if (len >= 2 && s[0] == '(' && s[len - 1] == ')') { s++; len -= 2; cv_trim(&s, &len); }
    // range syntax: "width >= 600px", "600px <= width <= 900px"
    int op_at = -1;
    for (int i = 0; i < len; i++) if (s[i] == '<' || s[i] == '>' || (s[i] == '=' && (i == 0 || (s[i-1] != '<' && s[i-1] != '>')))) { op_at = i; break; }
    int colon = -1;
    for (int i = 0; i < len; i++) if (s[i] == ':') { colon = i; break; }
    if (op_at >= 0 && colon < 0) {
        // evaluate each comparison segment pairwise
        const char* toks[5]; int tl[5]; int nt = 0;
        int i = 0;
        while (i < len && nt < 5) {
            while (i < len && w_isspace((unsigned char)s[i])) i++;
            int st = i;
            if (s[i] == '<' || s[i] == '>' || s[i] == '=') {
                i++;
                if (i < len && s[i] == '=') i++;
            } else {
                while (i < len && !w_isspace((unsigned char)s[i]) && s[i] != '<' && s[i] != '>' && s[i] != '=') i++;
            }
            toks[nt] = s + st; tl[nt] = i - st; nt++;
        }
        int ok = 1;
        for (int k = 0; k + 2 < nt; k += 2) {
            const char* a = toks[k]; int al = tl[k];
            const char* op = toks[k + 1]; int ol = tl[k + 1];
            const char* b = toks[k + 2]; int bl = tl[k + 2];
            int32_t av, bv;
            int32_t W = vw * 1000, H = vh * 1000;
            if (w_ieq(a, al, "width")) av = W; else if (w_ieq(a, al, "height")) av = H;
            else if (!mq_len_px(a, al, &av)) return 0;
            if (w_ieq(b, bl, "width")) bv = W; else if (w_ieq(b, bl, "height")) bv = H;
            else if (!mq_len_px(b, bl, &bv)) return 0;
            if (ol == 1 && op[0] == '<') ok &= av < bv;
            else if (ol == 1 && op[0] == '>') ok &= av > bv;
            else if (ol == 2 && op[0] == '<') ok &= av <= bv;
            else if (ol == 2 && op[0] == '>') ok &= av >= bv;
            else if (op[0] == '=') ok &= av == bv;
        }
        return ok;
    }
    const char* name = s; int nl = colon >= 0 ? colon : len;
    cv_trim(&name, &nl);
    const char* val = colon >= 0 ? s + colon + 1 : 0;
    int vl = colon >= 0 ? len - colon - 1 : 0;
    if (val) cv_trim(&val, &vl);
    int32_t px;
    if (w_ieq(name, nl, "min-width")) return val && mq_len_px(val, vl, &px) && vw * 1000 >= px;
    if (w_ieq(name, nl, "max-width")) return val && mq_len_px(val, vl, &px) && vw * 1000 <= px;
    if (w_ieq(name, nl, "width")) return val && mq_len_px(val, vl, &px) && vw * 1000 == px;
    if (w_ieq(name, nl, "min-height")) return val && mq_len_px(val, vl, &px) && vh * 1000 >= px;
    if (w_ieq(name, nl, "max-height")) return val && mq_len_px(val, vl, &px) && vh * 1000 <= px;
    if (w_ieq(name, nl, "min-device-width")) return val && mq_len_px(val, vl, &px) && 1920000 >= px;
    if (w_ieq(name, nl, "max-device-width")) return val && mq_len_px(val, vl, &px) && 1920000 <= px;
    if (w_ieq(name, nl, "orientation"))
        return val && (w_ieq(val, vl, "landscape") ? vw >= vh : vw < vh);
    if (w_ieq(name, nl, "prefers-color-scheme")) return val && w_ieq(val, vl, mq_scheme ? "dark" : "light");
    if (w_ieq(name, nl, "prefers-reduced-motion")) return !val || w_ieq(val, vl, "no-preference");
    if (w_ieq(name, nl, "prefers-reduced-transparency") || w_ieq(name, nl, "prefers-contrast") ||
        w_ieq(name, nl, "forced-colors") || w_ieq(name, nl, "inverted-colors"))
        return val && (w_ieq(val, vl, "no-preference") || w_ieq(val, vl, "none"));
    if (w_ieq(name, nl, "hover") || w_ieq(name, nl, "any-hover")) return !val || w_ieq(val, vl, "hover");
    if (w_ieq(name, nl, "pointer") || w_ieq(name, nl, "any-pointer")) return !val || w_ieq(val, vl, "fine");
    if (w_ieq(name, nl, "color")) return 1;
    if (w_ieq(name, nl, "min-color")) return 1;
    if (w_ieq(name, nl, "monochrome") || w_ieq(name, nl, "grid")) return val && w_ieq(val, vl, "0");
    if (w_ieq(name, nl, "scripting"))
        return mq_scripting ? (!val || w_ieq(val, vl, "enabled")) : (val && w_ieq(val, vl, "none"));
    if (w_ieq(name, nl, "display-mode")) return val && w_ieq(val, vl, "browser");
    if (w_ieq(name, nl, "update")) return val && w_ieq(val, vl, "fast");
    if (w_ieq(name, nl, "-webkit-min-device-pixel-ratio") || w_ieq(name, nl, "min-resolution") ||
        w_ieq(name, nl, "min--moz-device-pixel-ratio")) {
        int32_t r;
        if (!val) return 0;
        if (w_ieq_prefix(val + vl - 3 > val ? val + vl - 3 : val, 3, "dpi")) {
            int32_t m; int u;
            return cv_number(val, vl, &m, &u) && m <= 96000;
        }
        return mq_len_px(val, vl, &r) && r <= 1000;
    }
    if (w_ieq(name, nl, "-webkit-max-device-pixel-ratio") || w_ieq(name, nl, "max-resolution")) return 1;
    if (w_ieq(name, nl, "min-aspect-ratio") || w_ieq(name, nl, "max-aspect-ratio") ||
        w_ieq(name, nl, "aspect-ratio")) {
        if (!val) return 0;
        int32_t a, b; int u, u2;
        int slash = -1;
        for (int i = 0; i < vl; i++) if (val[i] == '/') { slash = i; break; }
        if (!cv_number(val, slash >= 0 ? slash : vl, &a, &u)) return 0;
        b = 1000;
        if (slash >= 0) { const char* q = val + slash + 1; int ql = vl - slash - 1; cv_trim(&q, &ql); if (!cv_number(q, ql, &b, &u2)) return 0; }
        int64_t lhs = (int64_t)vw * b, rhs = (int64_t)vh * a;
        if (name[1] == 'i') return lhs >= rhs;
        if (name[1] == 'a') return lhs <= rhs;
        return lhs == rhs;
    }
    return 0;
}

static int mq_condition(const char* s, int len, int vw, int vh);

// one media query: [not|only] [type] [and (cond)]*  |  (cond) [and|or ...]
static int mq_query(const char* s, int len, int vw, int vh) {
    cv_trim(&s, &len);
    if (len <= 0) return 1;
    int neg = 0;
    if (w_ieq_prefix(s, len, "not ") && s[4 <= len ? 4 : 0] != '(') { neg = 1; s += 4; len -= 4; cv_trim(&s, &len); }
    else if (w_ieq_prefix(s, len, "only ")) { s += 5; len -= 5; cv_trim(&s, &len); }
    int r;
    if (s[0] != '(' && !(w_ieq_prefix(s, len, "not ") || w_ieq_prefix(s, len, "not("))) {
        // media type
        int i = 0;
        while (i < len && !w_isspace((unsigned char)s[i])) i++;
        int type_ok = w_ieq(s, i, "all") || w_ieq(s, i, "screen");
        if (!w_ieq(s, i, "all") && !w_ieq(s, i, "screen") && !w_ieq(s, i, "print") &&
            !w_ieq(s, i, "speech") && !w_ieq(s, i, "tv") && !w_ieq(s, i, "handheld") &&
            !w_ieq(s, i, "projection") && !w_ieq(s, i, "tty") && !w_ieq(s, i, "braille") &&
            !w_ieq(s, i, "embossed") && !w_ieq(s, i, "aural"))
            return 0; // unknown type: never matches (even with "not")
        const char* rest = s + i; int rl = len - i;
        cv_trim(&rest, &rl);
        if (rl > 0) {
            if (!w_ieq_prefix(rest, rl, "and")) return 0;
            rest += 3; rl -= 3;
            r = type_ok && mq_condition(rest, rl, vw, vh);
        } else r = type_ok;
    } else {
        r = mq_condition(s, len, vw, vh);
    }
    return neg ? !r : r;
}

static int mq_condition(const char* s, int len, int vw, int vh) {
    cv_trim(&s, &len);
    if (len <= 0) return 1;
    if (w_ieq_prefix(s, len, "not ") || w_ieq_prefix(s, len, "not(")) return !mq_condition(s + 3, len - 3, vw, vh);
    int depth = 0;
    for (int i = 0; i < len; i++) {
        if (s[i] == '(') depth++;
        else if (s[i] == ')') depth--;
        else if (!depth && i > 0 && w_isspace((unsigned char)s[i - 1])) {
            if (w_ieq_prefix(s + i, len - i, "and ") || w_ieq_prefix(s + i, len - i, "and("))
                return mq_condition(s, i, vw, vh) && mq_condition(s + i + 3, len - i - 3, vw, vh);
            if (w_ieq_prefix(s + i, len - i, "or ") || w_ieq_prefix(s + i, len - i, "or("))
                return mq_condition(s, i, vw, vh) || mq_condition(s + i + 2, len - i - 2, vw, vh);
        }
    }
    if (s[0] == '(' && s[len - 1] == ')') {
        const char* in = s + 1; int il = len - 2;
        cv_trim(&in, &il);
        if (il && (in[0] == '(' || w_ieq_prefix(in, il, "not"))) return mq_condition(in, il, vw, vh);
        return mq_feature(s, len, vw, vh);
    }
    return mq_feature(s, len, vw, vh);
}

static int mq_eval(const char* s, int len, int vw, int vh) {
    // \x01 joins nested conditions (all must hold)
    for (int i = 0; i < len; i++)
        if (s[i] == 1) return mq_eval(s, i, vw, vh) && mq_eval(s + i + 1, len - i - 1, vw, vh);
    int pos = 0; const char* q; int ql;
    int any = 0, count = 0;
    while (cv_next_comma(s, len, &pos, &q, &ql)) {
        count++;
        if (mq_query(q, ql, vw, vh)) any = 1;
    }
    return count ? any : 1;
}

void css_set_color_scheme(int dark) { mq_scheme = dark ? 1 : 0; }
int css_color_scheme(void) { return mq_scheme; }

int css_media_eval(const char* q, int len, int vw, int vh, int scripting) {
    int saved = mq_scripting;
    mq_scripting = scripting;
    int r = mq_eval(q, len, vw, vh);
    mq_scripting = saved;
    return r;
}

static void eval_mqs(struct wstyleset* ss) {
    mq_scripting = ss->d->scripting;
    for (int i = 0; i < ss->nsheets + 2; i++) {
        int m;
        const struct wsheet* sh = sheet_at(ss, i, &m);
        w_free(ss->mqres[i]);
        ss->mqres[i] = 0;
        if (!sh->nmq) continue;
        ss->mqres[i] = (uint8_t*)w_malloc(sh->nmq);
        if (!ss->mqres[i]) continue;
        for (int k = 0; k < sh->nmq; k++)
            ss->mqres[i][k] = (uint8_t)mq_eval(sh->pool.p + sh->mqs[k].raw, (int)sh->mqs[k].rawlen, ss->vw, ss->vh);
    }
}

static int rule_live(const struct wstyleset* ss, const struct ruleref* rr) {
    const struct crule* r = &rr->sh->rules[rr->rule];
    if (r->mq < 0) return 1;
    int si = (int)(rr->order >> 22);
    const uint8_t* res = si < MAX_SHEETS + 2 ? ss->mqres[si] : 0;
    return res ? res[r->mq] : 0;
}

// ---- initial style ------------------------------------------------------------------

#define CUR_COLOR 0x01000000u   // currentColor sentinel (resolved after compute)

static struct wstyle initial;
static int initial_ready;

static void initial_init(void) {
    memset(&initial, 0, sizeof initial);
    struct wstyle* s = &initial;
    s->display = D_INLINE;
    s->opacity = 255;
    s->z_auto = 1;
    s->width = s->height = s->min_w = s->min_h = wl_auto();
    s->max_w.t = s->max_h.t = WL_NONE;
    for (int i = 0; i < 4; i++) {
        s->margin[i] = wl_px(0);
        s->padding[i] = wl_px(0);
        s->inset[i] = wl_auto();
        s->bw[i] = 0;
        s->bs[i] = BS_NONE;
        s->bc[i] = CUR_COLOR;
        s->radius[i] = wl_px(0);
        s->clip[i] = 0;
        s->clip_auto[i] = 1;
    }
    s->color = 0xFF000000;
    s->bg_grad = -1;
    s->bi_grad = -1;
    for (int i = 0; i < 4; i++) {
        s->bi_slice[i].px = 0; s->bi_slice[i].pct = 10000; s->bi_slice[i].t = WL_LEN;          // 100%
        s->bi_width[i].px = 1000; s->bi_width[i].pct = 0; s->bi_width[i].t = WL_NONE;            // the number 1
        s->bi_outset[i].px = 0; s->bi_outset[i].pct = 0; s->bi_outset[i].t = WL_NONE;           // the number 0
    }
    s->bg_size[0] = s->bg_size[1] = wl_auto();
    s->bg_pos[0] = s->bg_pos[1] = wl_px(0);
    s->bg_origin = BGB_PADDING;
    s->object_pos[0].px = 0; s->object_pos[0].pct = 5000; s->object_pos[0].t = WL_LEN;
    s->object_pos[1] = s->object_pos[0];
    s->font_family = FAM_SERIF;
    s->font_weight = 400;
    s->font_size = PX(16);
    s->fs_default = 1;
    s->deco_color = CUR_COLOR;
    s->text_indent = wl_px(0);
    s->list_style_type = LS_DISC;
    s->flex_shrink = 1000;
    s->flex_basis = wl_auto();
    s->align_self = AL_AUTO;
    s->justify_self = AL_AUTO;
    s->row_gap = s->column_gap = wl_px(0);
    s->fill = 0xFF000000;
    s->stroke_none = 1;
    s->stroke_width = PX(1);
    s->outline_color = CUR_COLOR;
    s->translate_x = s->translate_y = wl_px(0);
    s->scale_x = s->scale_y = 65536;
    s->tfo_x = s->tfo_y = wl_px(0); s->tfo_x.pct = s->tfo_y.pct = 5000;
    s->tfo_z = wl_px(0);
    s->persp_x = s->persp_y = wl_px(0); s->persp_x.pct = s->persp_y.pct = 5000;
    s->tf_a = s->tf_d = 65536; s->tf_b = s->tf_c = s->tf_e = s->tf_f = 0;
    s->tf_gen = s->tf_decl = s->tfo_decl = s->tbox = 0;
    s->tf_persp = 0; s->tf3d = -1; s->tf_pstyle = 0; s->tf_backface = 0;
    s->cstyle_idx = -1;
    s->vertical_align = VA_BASELINE;
    initial_ready = 1;
}

// ---- computed value helpers -------------------------------------------------------------

struct cctx {
    struct wstyleset* ss;
    const struct wstyle* parent;
    struct wstyle* s;
    int el;
    int32_t root_fs;     // LU
    const struct wsheet* sh;  // sheet of the decl being computed (base URL)
};

// ch (advance of "0") and ex (x-height) in LU of the font the element uses at font size fs (the parent's font while the font
// size itself is being computed)
static int32_t font_unit(struct cctx* c, int32_t fs, int ex) {
    const struct wstyle* st = (fs == c->s->font_size || !c->parent) ? c->s : c->parent;
    struct wfont f;
    f.family = st->font_family == FAM_MONO ? WF_FAMILY_MONO : st->font_family == FAM_SERIF ? WF_FAMILY_SERIF : WF_FAMILY_SANS;
    f.bold = st->font_weight >= 600;
    f.italic = st->font_style != 0;
    f.webfont = (int16_t)st->webfont;
    int px = (fs + 32) >> 6;
    if (px < 1) px = 1;
    if (px > 400) px = 400;
    f.px = (uint16_t)px;
    int32_t v;
    if (ex) { struct wfmetrics m; wfont_metrics(&f, &m); v = m.xheight; if (v <= 0) v = fs / 2; return v; }
    v = wfont_advance(&f, '0');
    return v > 0 ? v : fs * 572 / 1000;
}

static int32_t unit_lu(struct cctx* c, int32_t milli, int unit, int32_t fs) {
    int32_t vw = c->ss->vw, vh = c->ss->vh;
    switch (unit) {
    case U_PX: return w_muldiv(milli, 64, 1000);
    case U_EM: return w_muldiv(milli, fs, 1000);
    case U_REM: return w_muldiv(milli, c->root_fs, 1000);
    case U_EX: return w_muldiv(milli, font_unit(c, fs, 1), 1000);
    case U_CH: return w_muldiv(milli, font_unit(c, fs, 0), 1000);
    case U_LH: return w_muldiv(milli, c->s->line_height > 0 ? c->s->line_height : fs * 12 / 10, 1000);
    case U_VW: return w_muldiv(milli, vw * 64, 100000);
    case U_VH: return w_muldiv(milli, vh * 64, 100000);
    case U_VMIN: return w_muldiv(milli, (vw < vh ? vw : vh) * 64, 100000);
    case U_VMAX: return w_muldiv(milli, (vw > vh ? vw : vh) * 64, 100000);
    case U_PT: return w_muldiv(milli, 256, 3000);
    case U_PC: return w_muldiv(milli, 1024, 1000);
    case U_IN: return w_muldiv(milli, 6144, 1000);
    case U_CM: return w_muldiv(milli, 6144 * 100, 254000);
    case U_MM: return w_muldiv(milli, 6144 * 10, 254000);
    case U_Q: return w_muldiv(milli, 6144 * 10, 1016000);
    }
    return 0;
}

// --- calc() ---
struct cv { int32_t px, pct, num; int is_len; int ok; };

struct calcp {
    struct cctx* c;
    const char* s;
    int len, i;
    int32_t fs;
    int32_t pct_basis;   // LU basis used to compare mixed min()/max() arguments
};

static struct cv calc_sum(struct calcp* p);

static void cp_ws(struct calcp* p) { while (p->i < p->len && w_isspace((unsigned char)p->s[p->i])) p->i++; }

static struct cv cv_err(void) { struct cv v = { 0, 0, 0, 0, 0 }; return v; }

static int32_t cv_flat(const struct calcp* p, struct cv v) {
    return v.px + (v.pct ? w_muldiv(p->pct_basis, v.pct, 10000) : 0);
}

static struct cv calc_args_minmax(struct calcp* p, int kind) {
    // kind: 0 min, 1 max, 2 clamp
    struct cv args[8];
    int n = 0;
    for (;;) {
        cp_ws(p);
        struct cv v = calc_sum(p);
        if (!v.ok) return cv_err();
        if (n < 8) args[n++] = v;
        cp_ws(p);
        if (p->i < p->len && p->s[p->i] == ',') { p->i++; continue; }
        break;
    }
    if (p->i >= p->len || p->s[p->i] != ')') return cv_err();
    p->i++;
    if (kind == 2) {
        if (n != 3) return cv_err();
        // clamp(min, val, max) = max(min, min(val, max))
        struct cv lo = args[0], v = args[1], hi = args[2];
        if (!v.is_len) {
            int32_t r = v.num;
            if (r > hi.num) r = hi.num;
            if (r < lo.num) r = lo.num;
            v.num = r;
            return v;
        }
        struct cv r = v;
        if (cv_flat(p, r) > cv_flat(p, hi)) r = hi;
        if (cv_flat(p, r) < cv_flat(p, lo)) r = lo;
        return r;
    }
    struct cv best = args[0];
    for (int k = 1; k < n; k++) {
        if (!best.is_len) {
            if ((kind == 0) ? args[k].num < best.num : args[k].num > best.num) best = args[k];
            continue;
        }
        int32_t a = cv_flat(p, args[k]), b = cv_flat(p, best);
        // same-unit comparison when both are pure percentages
        if (!args[k].px && !best.px && (args[k].pct || best.pct)) { a = args[k].pct; b = best.pct; }
        if ((kind == 0) ? a < b : a > b) best = args[k];
    }
    return best;
}

static struct cv calc_factor(struct calcp* p) {
    cp_ws(p);
    if (p->i >= p->len) return cv_err();
    const char* s = p->s + p->i;
    int rem = p->len - p->i;
    if (s[0] == '(') {
        p->i++;
        struct cv v = calc_sum(p);
        cp_ws(p);
        if (p->i < p->len && p->s[p->i] == ')') p->i++;
        return v;
    }
    if (w_ieq_prefix(s, rem, "calc(") || w_ieq_prefix(s, rem, "-webkit-calc(")) {
        p->i += s[0] == '-' ? 13 : 5;
        struct cv v = calc_sum(p);
        cp_ws(p);
        if (p->i < p->len && p->s[p->i] == ')') p->i++;
        return v;
    }
    if (w_ieq_prefix(s, rem, "min(")) { p->i += 4; return calc_args_minmax(p, 0); }
    if (w_ieq_prefix(s, rem, "max(")) { p->i += 4; return calc_args_minmax(p, 1); }
    if (w_ieq_prefix(s, rem, "clamp(")) { p->i += 6; return calc_args_minmax(p, 2); }
    int32_t m; int u;
    if (cv_number(s, rem, &m, &u)) {
        p->i += u;
        struct cv v = { 0, 0, 0, 0, 1 };
        if (p->i < p->len && p->s[p->i] == '%') { p->i++; v.pct = m / 10; v.is_len = 1; return v; }
        int ue = p->i;
        while (ue < p->len && w_isalpha((unsigned char)p->s[ue])) ue++;
        if (ue > p->i) {
            int un = cv_unit(p->s + p->i, ue - p->i);
            p->i = ue;
            if (un < 0 || un >= U_DEG) return cv_err();
            v.px = unit_lu(p->c, m, un, p->fs);
            v.is_len = 1;
            return v;
        }
        v.num = m;
        return v;
    }
    if (w_ieq_prefix(s, rem, "infinity")) { p->i += 8; struct cv v = { 0, 0, 0x3FFFFFFF, 0, 1 }; return v; }
    if (w_ieq_prefix(s, rem, "pi")) { p->i += 2; struct cv v = { 0, 0, 3142, 0, 1 }; return v; }
    if (s[0] == '-' && rem > 1 && !w_isdigit((unsigned char)s[1]) && s[1] != '.') {
        p->i++;
        struct cv v = calc_factor(p);
        v.px = -v.px; v.pct = -v.pct; v.num = -v.num;
        return v;
    }
    return cv_err();
}

static struct cv calc_prod(struct calcp* p) {
    struct cv a = calc_factor(p);
    for (;;) {
        if (!a.ok) return a;
        cp_ws(p);
        if (p->i >= p->len) return a;
        char op = p->s[p->i];
        if (op != '*' && op != '/') return a;
        p->i++;
        struct cv b = calc_factor(p);
        if (!b.ok) return cv_err();
        if (op == '*') {
            if (a.is_len && b.is_len) return cv_err();
            if (b.is_len) { struct cv t = a; a = b; b = t; }
            if (a.is_len) { a.px = w_muldiv(a.px, b.num, 1000); a.pct = w_muldiv(a.pct, b.num, 1000); }
            else a.num = w_muldiv(a.num, b.num, 1000);
        } else {
            if (b.is_len || b.num == 0) return cv_err();
            int32_t dv = b.num < 0 ? -b.num : b.num;
            int sg = b.num < 0 ? -1 : 1;
            if (a.is_len) { a.px = sg * w_muldiv(a.px, 1000, dv); a.pct = sg * w_muldiv(a.pct, 1000, dv); }
            else a.num = sg * w_muldiv(a.num, 1000, dv);
        }
    }
}

static struct cv calc_sum(struct calcp* p) {
    struct cv a = calc_prod(p);
    for (;;) {
        if (!a.ok) return a;
        cp_ws(p);
        if (p->i >= p->len) return a;
        char op = p->s[p->i];
        if (op != '+' && op != '-') return a;
        p->i++;
        struct cv b = calc_prod(p);
        if (!b.ok) return cv_err();
        int sg = op == '-' ? -1 : 1;
        if (a.is_len || b.is_len) {
            // number 0 + length is tolerated
            a.px += sg * b.px;
            a.pct += sg * b.pct;
            a.is_len = 1;
        } else a.num += sg * b.num;
    }
}

// Evaluate a calc()-family expression. Lengths -> (px LU, pct 1/100%);
// numbers -> *num (milli). Returns 1 on success.
static int calc_eval(struct cctx* c, const char* s, int len, int32_t fs, struct wlen* out,
                     int32_t* num) {
    struct calcp p;
    p.c = c; p.s = s; p.len = len; p.i = 0; p.fs = fs;
    p.pct_basis = c->ss->vw * 64; // heuristic basis for mixed min/max comparisons
    struct cv v = calc_factor(&p);
    if (!v.ok) return 0;
    if (out) { out->px = v.px; out->pct = v.pct; out->t = WL_LEN; if (!v.is_len) out->px = w_muldiv(v.num, 64, 1000); }
    if (num) *num = v.num;
    return 1;
}

// Resolve a length-ish decl into a wlen. fs = font size for em.
static int dlen(struct cctx* c, const struct cdecl* d, int32_t fs, struct wlen* out) {
    switch (d->kind) {
    case VK_AUTO: *out = wl_auto(); return 1;
    case VK_KW:
        out->px = 0; out->pct = 0; out->t = (uint8_t)d->a;
        if (d->a == WL_FIT && d->unit2 == 1) {      // fit-content(<length-percentage>)
            if (d->unit == 255) out->pct = (d->b / 10) | WL_FIT_ARG;
            else { out->px = unit_lu(c, d->b, d->unit, fs); out->pct = WL_FIT_ARG; }
        }
        return d->a <= WL_CONTENT;
    case VK_LEN: *out = wl_px(unit_lu(c, d->a, d->unit, fs)); return 1;
    case VK_PCT: out->px = 0; out->pct = d->a / 10; out->t = WL_LEN; return 1;
    case VK_NUM: *out = wl_px(w_muldiv(d->a, 64, 1000)); return 1;
    case VK_CALC: {
        const struct wsheet* sh = c->sh;
        return calc_eval(c, sh->pool.p + d->raw, (int)d->rawlen, fs, out, 0);
    }
    }
    return 0;
}

static const char* draw_of(struct cctx* c, const struct cdecl* d, int* len) {
    *len = (int)d->rawlen;
    return c->sh->pool.p + d->raw;
}

// ---- complex values ----------------------------------------------------------------

// One family item (lowercased, quotes stripped) -> FAM_* or -1 (unknown).
static int generic_of(const char* low, int* generic_mono) {
    if (!strcmp(low, "monospace")) { if (generic_mono) *generic_mono = 1; return FAM_MONO; }
    if (!strcmp(low, "ui-monospace") || w_strstr(low, "mono") || w_strstr(low, "courier") ||
        w_strstr(low, "consol") || w_strstr(low, "menlo") || w_strstr(low, "monaco") ||
        w_strstr(low, "code") || !strcmp(low, "fixed") || w_strstr(low, "terminal") ||
        w_strstr(low, "lucida console")) return FAM_MONO;
    if (!strcmp(low, "serif") || !strcmp(low, "ui-serif") || w_strstr(low, "times") ||
        w_strstr(low, "georgia") || w_strstr(low, "garamond") || w_strstr(low, "libertine") ||
        w_strstr(low, "palatino") || w_strstr(low, "cambria") || w_strstr(low, "baskerville") ||
        w_strstr(low, "noto serif") || w_strstr(low, "merriweather") || w_strstr(low, "charter") ||
        w_strstr(low, "book antiqua") || w_strstr(low, "linux libertine") || w_strstr(low, "lora") ||
        w_strstr(low, "source serif") || w_strstr(low, "pt serif") || w_strstr(low, "droid serif") ||
        w_strstr(low, "dejavu serif") || w_strstr(low, "liberation serif") || w_strstr(low, "iowan"))
        return FAM_SERIF;
    if (!strcmp(low, "sans-serif") || !strcmp(low, "system-ui") || !strcmp(low, "ui-sans-serif") ||
        !strcmp(low, "-apple-system") || !strcmp(low, "blinkmacsystemfont") ||
        w_strstr(low, "arial") || w_strstr(low, "helvetica") || w_strstr(low, "roboto") ||
        w_strstr(low, "segoe") || w_strstr(low, "verdana") || w_strstr(low, "sans") ||
        w_strstr(low, "inter") || w_strstr(low, "tahoma") || w_strstr(low, "trebuchet") ||
        w_strstr(low, "ubuntu") || w_strstr(low, "lato") || w_strstr(low, "montserrat") ||
        w_strstr(low, "lucida") || w_strstr(low, "calibri") || w_strstr(low, "geneva") ||
        w_strstr(low, "avenir") || w_strstr(low, "futura") || w_strstr(low, "poppins") ||
        w_strstr(low, "nunito") || w_strstr(low, "raleway") || w_strstr(low, "graphik") ||
        w_strstr(low, "sf pro") || w_strstr(low, "cantarell") || w_strstr(low, "oxygen") ||
        w_strstr(low, "fira") || w_strstr(low, "work") || w_strstr(low, "manrope") ||
        w_strstr(low, "public") || w_strstr(low, "ibm plex") || w_strstr(low, "reith") ||
        w_strstr(low, "geist") || w_strstr(low, "mona"))
        return FAM_SANS;
    if (!strcmp(low, "cursive") || !strcmp(low, "fantasy") || !strcmp(low, "emoji") ||
        !strcmp(low, "math") || !strcmp(low, "fangsong")) return FAM_SANS;
    return -1;
}

static int family_of(const char* s, int len, int* generic_mono) {
    int pos = 0; const char* f; int fl;
    *generic_mono = 0;
    while (cv_next_comma(s, len, &pos, &f, &fl)) {
        if (fl && (f[0] == '"' || f[0] == '\'')) { f++; fl -= 2; if (fl < 0) fl = 0; }
        char low[64];
        int n = 0;
        for (int i = 0; i < fl && n < 63; i++) low[n++] = (char)w_lower((unsigned char)f[i]);
        low[n] = 0;
        int r = generic_of(low, generic_mono);
        if (r >= 0) return r;
        // unknown family name: keep looking for a generic fallback
    }
    return -1;
}

// font-family list resolution: the first item that names a registered
// @font-face wins (wfont.webfont); otherwise the first recognized generic
// family becomes the embedded-face fallback (used until the webfont loads).
static void family_scan(const char* s, int len, int* gfam, int* wf) {
    int pos = 0; const char* f; int fl;
    *gfam = -1; *wf = 0;
    while (cv_next_comma(s, len, &pos, &f, &fl)) {
        if (fl && (f[0] == '"' || f[0] == '\'')) { f++; fl -= 2; if (fl < 0) fl = 0; }
        int w = wfont_find(f, fl);
        if (w > 0) { *wf = w; return; }
        char low[64];
        int n = 0;
        for (int i = 0; i < fl && n < 63; i++) low[n++] = (char)w_lower((unsigned char)f[i]);
        low[n] = 0;
        int r = generic_of(low, 0);
        if (r >= 0) { *gfam = r; return; }
    }
}

static int32_t grad_add(struct wstyleset* ss, const struct wgrad* g) {
    for (int i = ss->ngrad - 1; i >= 0 && i >= ss->ngrad - 64; i--)
        if (!memcmp(&ss->grads[i], g, sizeof *g)) return i;
    if (ss->ngrad >= ss->capgrad) {
        int nc = ss->capgrad ? ss->capgrad * 2 : 32;
        struct wgrad* ng = (struct wgrad*)w_realloc(ss->grads, nc * sizeof(struct wgrad));
        if (!ng) return -1;
        ss->grads = ng;
        ss->capgrad = nc;
    }
    ss->grads[ss->ngrad] = *g;
    return ss->ngrad++;
}

static int32_t angle_milli(const char* s, int len) {
    int32_t m; int u;
    if (!cv_number(s, len, &m, &u)) return 180000;
    int un = cv_unit(s + u, len - u);
    if (un == U_RAD) return w_div64((int64_t)m * 57296, 1000);
    if (un == U_TURN) return m * 360;
    if (un == U_GRAD) return m * 9 / 10;
    return m;
}

static int parse_gradient(struct cctx* c, const char* s, int len, struct wgrad* g) {
    memset(g, 0, sizeof *g);
    int p = 0;
    while (p < len && s[p] != '(') p++;
    if (p >= len || s[len - 1] != ')') return 0;
    const char* fn = s; int fl = p;
    g->repeating = w_ieq_prefix(fn, fl, "repeating");
    g->radial = (w_ieq(fn, fl, "radial-gradient") || w_ieq(fn, fl, "repeating-radial-gradient"));
    if (w_ieq(fn, fl, "conic-gradient")) g->radial = 1;
    if (!(w_ieq(fn, fl, "linear-gradient") || w_ieq(fn, fl, "-webkit-linear-gradient") ||
          w_ieq(fn, fl, "-moz-linear-gradient") || w_ieq(fn, fl, "repeating-linear-gradient") ||
          g->radial))
        return 0;
    int legacy = w_ieq(fn, fl, "-webkit-linear-gradient") || w_ieq(fn, fl, "-moz-linear-gradient");
    const char* a = s + p + 1;
    int al = len - p - 2;
    int pos = 0; const char* part; int pl;
    int first = 1;
    g->angle = 180000;
    while (cv_next_comma(a, al, &pos, &part, &pl)) {
        if (first) {
            first = 0;
            if (w_ieq_prefix(part, pl, "to ")) {
                const char* d = part + 3; int dl = pl - 3; cv_trim(&d, &dl);
                int top = 0, bottom = 0, left = 0, right = 0;
                int q = 0; const char* t; int tl;
                while (cv_next(d, dl, &q, &t, &tl)) {
                    if (w_ieq(t, tl, "top")) top = 1;
                    else if (w_ieq(t, tl, "bottom")) bottom = 1;
                    else if (w_ieq(t, tl, "left")) left = 1;
                    else if (w_ieq(t, tl, "right")) right = 1;
                }
                if (top && right) g->angle = -1000000;      // corner keywords: exact angle depends on the box, resolved at paint time
                else if (bottom && right) g->angle = -1000001;
                else if (bottom && left) g->angle = -1000003;
                else if (top && left) g->angle = -1000002;
                else if (top) g->angle = 0;
                else if (right) g->angle = 90000;
                else if (left) g->angle = 270000;
                else g->angle = 180000;
                continue;
            }
            int32_t m; int u;
            if (cv_number(part, pl, &m, &u) && u < pl && w_isalpha((unsigned char)part[u])) {
                g->angle = angle_milli(part, pl);
                if (legacy) g->angle = 90000 - g->angle;
                continue;
            }
            if (legacy && (w_ieq(part, pl, "top") || w_ieq(part, pl, "left") ||
                           w_ieq(part, pl, "right") || w_ieq(part, pl, "bottom"))) {
                g->angle = w_ieq(part, pl, "top") ? 180000 : w_ieq(part, pl, "left") ? 90000 :
                           w_ieq(part, pl, "right") ? 270000 : 0;
                continue;
            }
            if (g->radial) {
                // shape/size/position prelude: skip if it contains no color
                uint32_t col; int cur;
                int q = 0; const char* t; int tl;
                int has_color = 0;
                if (cv_next(part, pl, &q, &t, &tl) && cv_color(t, tl, &col, &cur)) has_color = 1;
                if (!has_color) continue;
            }
        }
        if (g->nstops >= CSS_MAX_STOPS) break;
        // "color [pos [pos]]" or "pos color"
        int q = 0; const char* t; int tl;
        uint32_t col = 0; int cur = 0, have_col = 0;
        int32_t sp[2]; int nsp = 0;
        while (cv_next(part, pl, &q, &t, &tl)) {
            uint32_t cc; int ccur;
            if (!have_col && cv_color(t, tl, &cc, &ccur)) { col = cc; cur = ccur; have_col = 1; continue; }
            int32_t m; int u;
            if (nsp < 2 && cv_number(t, tl, &m, &u)) {
                if (u < tl && t[u] == '%') sp[nsp++] = m / 10;
                else {
                    // absolute: encoded negative; clamp to +/- 2^30 LU so huge
                    // stop lengths (calc products) cannot overflow the int32
                    // encoding — positions far outside the gradient line act
                    // the same after clamping
                    int32_t lu = unit_lu(c, m, u < tl ? (cv_unit(t + u, tl - u) < 0 ? U_PX : cv_unit(t + u, tl - u)) : U_PX, c->s->font_size);
                    if (lu > (1 << 30)) lu = 1 << 30;
                    if (lu < -(1 << 30)) lu = -(1 << 30);
                    sp[nsp++] = -2 - lu;
                }
            }
        }
        if (!have_col) continue; // color hint: ignored
        if (cur) col = CUR_COLOR;
        g->color[g->nstops] = col;
        g->pos[g->nstops] = nsp ? sp[0] : -1;
        g->nstops++;
        if (nsp == 2 && g->nstops < CSS_MAX_STOPS) {
            g->color[g->nstops] = col;
            g->pos[g->nstops] = sp[1];
            g->nstops++;
        }
    }
    return g->nstops >= 1;
}

static void bg_image(struct cctx* c, const char* s, int len) {
    struct wstyle* st = c->s;
    cv_trim(&s, &len);
    st->bg_image = 0;
    st->bg_image_len = 0;
    st->bg_grad = -1;
    if (w_ieq(s, len, "none")) return;
    // first layer only
    int pos = 0; const char* layer; int ll;
    if (!cv_next_comma(s, len, &pos, &layer, &ll)) return;
    if (w_ieq_prefix(layer, ll, "image-set(") || w_ieq_prefix(layer, ll, "-webkit-image-set(")) {
        int k = 0;
        while (k < ll && layer[k] != '(') k++;
        const char* in = layer + k + 1; int il = ll - k - 2;
        int p2 = 0; const char* opt; int ol;
        if (!cv_next_comma(in, il, &p2, &opt, &ol)) return;
        int q = 0; const char* t; int tl;
        if (!cv_next(opt, ol, &q, &t, &tl)) return;
        if (t[0] == '"' || t[0] == '\'') {
            char buf[512];
            int n = 0;
            for (int i = 1; i < tl - 1 && n < 511; i++) buf[n++] = t[i];
            char abs[512];
            css_resolve_url(c->sh->base, buf, n, abs, sizeof abs);
            st->bg_image = str_intern(c->ss, abs, (int)strlen(abs));
            st->bg_image_len = (int32_t)strlen(abs);
            return;
        }
        layer = t; ll = tl;
    }
    if (w_ieq_prefix(layer, ll, "url(")) {
        const char* u = layer + 4;
        int ul = ll - 5;
        cv_trim(&u, &ul);
        if (ul >= 2 && (u[0] == '"' || u[0] == '\'')) { u++; ul -= 2; }
        if (ul <= 0) return;
        char abs[1024];
        if (w_ieq_prefix(u, ul, "data:")) {
            if (ul > 1023) return; // large inline images: not supported here
            memcpy(abs, u, ul);
            abs[ul] = 0;
        } else css_resolve_url(c->sh->base, u, ul, abs, sizeof abs);
        st->bg_image = str_intern(c->ss, abs, (int)strlen(abs));
        st->bg_image_len = (int32_t)strlen(abs);
        return;
    }
    struct wgrad g;
    if (parse_gradient(c, layer, ll, &g)) st->bg_grad = (int16_t)grad_add(c->ss, &g);
}

// ---- css <position> (background-position / object-position) -----------------
// component = [left|right|center] [offset]? | [top|bottom] [offset]? | offset
// offset = <length-percentage> | calc(...). Returns 1 when the value parsed.
struct poscomp { const char* kw; int kwl; const char* off; int offl; };

static int pos_is_offset(struct cctx* c, const char* s, int len, struct wlen* out) {
    cv_trim(&s, &len);
    if (!len) return 0;
    if (w_ieq_prefix(s, len, "calc(")) return calc_eval(c, s, len, c->s->font_size, out, 0);
    int32_t m; int u;
    if (!cv_number(s, len, &m, &u)) return 0;
    if (u < len && s[u] == '%') { out->px = 0; out->pct = m / 10; out->t = WL_LEN; return 1; }
    if (u < len) {
        int un = cv_unit(s + u, len - u);
        if (un < 0) return 0;
        *out = wl_px(unit_lu(c, m, un, c->s->font_size));
        return 1;
    }
    // unitless: only 0 is a valid <length-percentage>
    if (m == 0) { *out = wl_px(0); return 1; }
    return 0;
}

static void pos_value(struct cctx* c, const struct poscomp* cp, struct wlen* o) {
    if (w_ieq(cp->kw, cp->kwl, "left") || w_ieq(cp->kw, cp->kwl, "top")) {
        if (cp->off) { struct wlen d; if (pos_is_offset(c, cp->off, cp->offl, &d)) { o->px = d.px; o->pct = d.pct; o->t = WL_LEN; } }
        else *o = wl_px(0);
    } else if (w_ieq(cp->kw, cp->kwl, "right") || w_ieq(cp->kw, cp->kwl, "bottom")) {
        if (cp->off) { struct wlen d; if (pos_is_offset(c, cp->off, cp->offl, &d)) { o->px = -d.px; o->pct = 10000 - d.pct; o->t = WL_LEN; } }
        else { o->px = 0; o->pct = 10000; o->t = WL_LEN; }
    } else if (w_ieq(cp->kw, cp->kwl, "center")) {
        o->px = 0; o->pct = 5000; o->t = WL_LEN;
    } else {
        struct wlen d;
        if (cp->off && pos_is_offset(c, cp->off, cp->offl, &d)) { o->px = d.px; o->pct = d.pct; o->t = WL_LEN; }
        else *o = wl_px(0);
    }
}

// Parse the full <position> into out[0] (x) and out[1] (y). Missing axes = center.
static int position_parse(struct cctx* c, const char* raw, int len, struct wlen out[2]) {
    int pos = 0; const char* t; int tl;
    struct poscomp comps[2];
    int n = 0;
    memset(comps, 0, sizeof comps);
    while (cv_next(raw, len, &pos, &t, &tl)) {
        struct wlen v;
        if (w_ieq(t, tl, "left") || w_ieq(t, tl, "right") || w_ieq(t, tl, "top") ||
            w_ieq(t, tl, "bottom") || w_ieq(t, tl, "center")) {
            if (n >= 2) return 0;
            comps[n].kw = t; comps[n].kwl = tl; comps[n].off = 0; comps[n].offl = 0;
            if (!w_ieq(t, tl, "center")) {                 // center never takes an offset
                int save = pos; const char* t2; int t2l;
                if (cv_next(raw, len, &save, &t2, &t2l)) {
                    int32_t m; int u;
                    int isoff = w_ieq_prefix(t2, t2l, "calc(") ||
                                (cv_number(t2, t2l, &m, &u) &&
                                 (u < t2l ? (t2[u] == '%' || cv_unit(t2 + u, t2l - u) >= 0) : m == 0));
                    if (isoff) { comps[n].off = t2; comps[n].offl = t2l; pos = save; }
                }
            }
            n++;
        } else if (pos_is_offset(c, t, tl, &v)) {
            if (n >= 2) return 0;
            comps[n].kw = 0; comps[n].kwl = 0; comps[n].off = t; comps[n].offl = tl;
            n++;
        } else return 0;
    }
    if (!n) return 0;
    // axis kinds: 0 = bare length (horizontal), 1 = horizontal, 2 = vertical
    int kind[2] = {0, 0};
    for (int i = 0; i < n; i++) {
        if (!comps[i].kw) kind[i] = 0;
        else if (w_ieq(comps[i].kw, comps[i].kwl, "top") || w_ieq(comps[i].kw, comps[i].kwl, "bottom")) kind[i] = 2;
        else if (w_ieq(comps[i].kw, comps[i].kwl, "left") || w_ieq(comps[i].kw, comps[i].kwl, "right")) kind[i] = 1;
        else kind[i] = 3;                                    // center: either axis
    }
    if (n == 1) {
        // a lone vertical keyword positions y (x = center); anything else is x
        if (kind[0] == 2) { pos_value(c, &comps[0], &out[1]); out[0].px = 0; out[0].pct = 5000; out[0].t = WL_LEN; }
        else { pos_value(c, &comps[0], &out[0]); out[1].px = 0; out[1].pct = 5000; out[1].t = WL_LEN; }
        return 1;
    }
    // "top ..." / "center right ..." order: the vertical (or a leading center
    // before a horizontal keyword) component belongs to y -> swap into x,y
    int swap = n == 2 && ((kind[0] == 2 && kind[1] != 2) || (kind[0] == 3 && kind[1] == 1));
    const struct poscomp* xp = &comps[swap ? 1 : 0];
    const struct poscomp* yp = &comps[swap ? 0 : 1];
    // x gets left/right/center/length; y gets top/bottom/center/length
    if (xp->kw && (w_ieq(xp->kw, xp->kwl, "top") || w_ieq(xp->kw, xp->kwl, "bottom"))) return 0;
    if (yp->kw && (w_ieq(yp->kw, yp->kwl, "left") || w_ieq(yp->kw, yp->kwl, "right"))) return 0;
    pos_value(c, xp, &out[0]);
    pos_value(c, yp, &out[1]);
    return 1;
}

static void bg_pos_one(struct cctx* c, const char* s, int len, int axis) {
    cv_trim(&s, &len);
    struct wlen* o = &c->s->bg_pos[axis];
    // last component wins for 3/4-value syntax approximations
    int pos = 0; const char* t; int tl;
    const char* first = 0; int fl = 0;
    while (cv_next(s, len, &pos, &t, &tl)) { if (!first) { first = t; fl = tl; } }
    if (!first) return;
    if (w_ieq(first, fl, "left") || w_ieq(first, fl, "top")) *o = wl_px(0);
    else if (w_ieq(first, fl, "center")) { o->px = 0; o->pct = 5000; o->t = WL_LEN; }
    else if (w_ieq(first, fl, "right") || w_ieq(first, fl, "bottom")) { o->px = 0; o->pct = 10000; o->t = WL_LEN; }
    else {
        int32_t m; int u;
        if (cv_number(first, fl, &m, &u)) {
            if (u < fl && first[u] == '%') { o->px = 0; o->pct = m / 10; o->t = WL_LEN; }
            else {
                int un = u < fl ? cv_unit(first + u, fl - u) : U_PX;
                *o = wl_px(unit_lu(c, m, un < 0 ? U_PX : un, c->s->font_size));
            }
        } else if (w_ieq_prefix(first, fl, "calc(")) {
            calc_eval(c, first, fl, c->s->font_size, o, 0);
        }
    }
}

static void bg_size(struct cctx* c, const char* s, int len) {
    cv_trim(&s, &len);
    struct wstyle* st = c->s;
    st->bg_size_kind = BGS_AUTO;
    st->bg_size[0] = st->bg_size[1] = wl_auto();
    if (w_ieq(s, len, "cover")) { st->bg_size_kind = BGS_COVER; return; }
    if (w_ieq(s, len, "contain")) { st->bg_size_kind = BGS_CONTAIN; return; }
    int pos = 0; const char* t; int tl; int n = 0;
    while (n < 2 && cv_next(s, len, &pos, &t, &tl)) {
        struct cdecl d; memset(&d, 0, sizeof d);
        if (!w_ieq(t, tl, "auto")) {
            int32_t m; int u;
            if (cv_number(t, tl, &m, &u)) {
                if (u < tl && t[u] == '%') { st->bg_size[n].px = 0; st->bg_size[n].pct = m / 10; st->bg_size[n].t = WL_LEN; }
                else { int un = u < tl ? cv_unit(t + u, tl - u) : U_PX; st->bg_size[n] = wl_px(unit_lu(c, m, un < 0 ? U_PX : un, st->font_size)); }
                st->bg_size_kind = BGS_LEN;
            }
        }
        n++;
    }
}

static void box_shadow(struct cctx* c, const char* s, int len) {
    struct wstyle* st = c->s;
    st->has_shadow = 0;
    cv_trim(&s, &len);
    if (w_ieq(s, len, "none")) return;
    // use the first non-inset shadow (paint supports outer shadows)
    int pos = 0; const char* sh; int shl;
    while (cv_next_comma(s, len, &pos, &sh, &shl)) {
        int q = 0; const char* t; int tl;
        int32_t v[4]; int nv = 0;
        uint32_t col = 0xFF000000; int cur = 1, inset = 0;
        while (cv_next(sh, shl, &q, &t, &tl)) {
            if (w_ieq(t, tl, "inset")) { inset = 1; continue; }
            uint32_t cc; int ccur;
            int32_t m; int u;
            if (nv < 4 && cv_number(t, tl, &m, &u)) {
                int un = u < tl ? cv_unit(t + u, tl - u) : U_PX;
                v[nv++] = unit_lu(c, m, un < 0 ? U_PX : un, st->font_size);
                continue;
            }
            if (cv_color(t, tl, &cc, &ccur)) { col = cc; cur = ccur; }
        }
        if (nv < 2 || inset) continue;
        st->shadow_x = v[0];
        st->shadow_y = v[1];
        st->shadow_blur = nv > 2 ? v[2] : 0;
        st->shadow_spread = nv > 3 ? v[3] : 0;
        st->shadow_color = cur ? CUR_COLOR : col;
        st->shadow_inset = 0;
        st->has_shadow = 1;
        return;
    }
}

// ---- 3D transform matrices ----------------------------------------------------------------
// A transform list containing rotateX/rotateY/rotate3d/matrix3d/perspective() builds a 4x4
// (row-major, 16.16, css layout: x' = m0*x + m1*y + m2*z + m3, ...). Layout flattens the z = 0
// plane to a 2D homography, but a parent `perspective` consumes the z the transform produces,
// so the whole matrix is kept in the styleset pool (interned by value, s->tf3d indexes it).
struct wm4 { int64_t m[16]; };     // int64: a strong perspective times a large z overflows 16.16 int32

static void m4_ident(struct wm4* o) { memset(o, 0, sizeof *o); o->m[0] = o->m[5] = o->m[10] = o->m[15] = 65536; }

// a matrix entry beyond this is meaningless for a page and would overflow the products below
#define M4_IN  (1 << 30)
#define M4_OUT (1 << 26)

static int64_t m4_cl(int64_t v, int64_t lim) { return v > lim ? lim : v < -lim ? -lim : v; }

// o = a . b (b applies to the point first). Entries are clamped so a garbage matrix3d
// (1e38 in a coefficient) cannot overflow the int64 products.
static void m4_mul(struct wm4* o, const struct wm4* a, const struct wm4* b) {
    struct wm4 r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            int64_t s = 0;
            for (int k = 0; k < 4; k++)
                s += m4_cl(a->m[i * 4 + k], M4_IN) * m4_cl(b->m[k * 4 + j], M4_IN);
            r.m[i * 4 + j] = m4_cl(s >> 16, M4_OUT);
        }
    *o = r;
}

// A page can carry thousands of distinct 3D transforms, so the pool is hashed: a linear
// scan made interning quadratic (32k distinct matrices cost 1.4 s on a 0.18 s page).
static uint32_t m4_hash(const struct wm4* v) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 16; i++) {
        uint64_t x = (uint64_t)v->m[i];
        h = (h ^ (uint32_t)x) * 16777619u;
        h = (h ^ (uint32_t)(x >> 32)) * 16777619u;
    }
    return h;
}

// insert pool entry i into the table (capm4h is a power of two)
static void m4_hput(struct wstyleset* ss, int i) {
    uint32_t mask = (uint32_t)ss->capm4h - 1, b = m4_hash((const struct wm4*)&ss->m4[i * 16]) & mask;
    while (ss->m4h[b]) b = (b + 1) & mask;
    ss->m4h[b] = i + 1;
}

static void m4_hgrow(struct wstyleset* ss) {
    int nc = ss->capm4h ? ss->capm4h * 2 : 64;
    int32_t* n = (int32_t*)w_calloc((size_t)nc, sizeof(int32_t));
    if (!n) return;
    w_free(ss->m4h);
    ss->m4h = n; ss->capm4h = nc;
    for (int i = 0; i < ss->nm4; i++) m4_hput(ss, i);
}

static int m4_intern(struct wstyleset* ss, const struct wm4* v) {
    if (ss->capm4h) {
        uint32_t mask = (uint32_t)ss->capm4h - 1, b = m4_hash(v) & mask;
        while (ss->m4h[b]) {
            int idx = ss->m4h[b] - 1;
            if (!memcmp(&ss->m4[idx * 16], v->m, sizeof v->m)) return idx;
            b = (b + 1) & mask;
        }
    }
    if (ss->nm4 >= ss->capm4) {
        int nc = ss->capm4 ? ss->capm4 * 2 : 32;
        int64_t* n = (int64_t*)w_realloc(ss->m4, (size_t)nc * 16 * sizeof(int64_t));
        if (!n) return -1;
        ss->m4 = n; ss->capm4 = nc;
    }
    memcpy(&ss->m4[ss->nm4 * 16], v->m, sizeof v->m);
    int idx = ss->nm4++;
    if (!ss->capm4h || (ss->nm4 + 1) * 2 > ss->capm4h) m4_hgrow(ss);
    else m4_hput(ss, idx);
    return idx;
}

const int64_t* css_m4(const struct wstyleset* ss, int idx) {
    return (ss && idx >= 0 && idx < ss->nm4) ? &ss->m4[idx * 16] : 0;
}

int css_tf_flatten(const struct wstyleset* ss, const struct wstyle* s, int32_t ox, int32_t oy,
                   int32_t psx, int32_t psy, int32_t poffx, int32_t poffy,
                   int32_t persp, int32_t pox, int32_t poy, int32_t out[9], int* facing) {
    if (!s) return 0;
    const int64_t* src = s->tf3d >= 0 ? css_m4(ss, s->tf3d) : 0;
    if (!src) return 0;
    int32_t oz = wl_resolve(s->tfo_z, 0, 0);
    struct wm4 A;
    memcpy(A.m, src, sizeof A.m);
    // transform-origin: A = T(o) . A . T(-o). The conjugation must also fold the origin
    // into a perspective row already present in A (perspective() in the list, or a parent's
    // perspective): a shortcut that only shifts the translation column anchors the vanishing
    // point at the element's corner instead of its origin.
    {
        struct wm4 T1, T2;
        m4_ident(&T1); T1.m[3] = -ox; T1.m[7] = -oy; T1.m[11] = -oz;
        m4_ident(&T2); T2.m[3] =  ox; T2.m[7] =  oy; T2.m[11] =  oz;
        m4_mul(&A, &A, &T1);
        m4_mul(&A, &T2, &A);
    }
    // the parent's perspective projects the child's plane: A = T(po) . P . T(-po) . A
    if (persp > 0) {
        struct wm4 F, T1, T2;
        m4_ident(&F);
        int32_t dpx = persp >> 6;
        if (dpx < 1) dpx = 1;
        F.m[14] = -(int32_t)((int64_t)67108864 / dpx);   // w = 1 - z/d with z in LU, scaled so the row yields 16.16
        m4_ident(&T1); T1.m[3] = -pox; T1.m[7] = -poy;
        m4_ident(&T2); T2.m[3] = pox;  T2.m[7] = poy;
        m4_mul(&A, &T1, &A);      // A = T(-po) . A
        m4_mul(&A, &F, &A);       // A = F . T(-po) . A
        m4_mul(&A, &T2, &A);      // A = T(po) . F . T(-po) . A
    }
    // the ancestor axis-aligned paint transform: A = P . A . P^-1
    if (psx != 65536 || psy != 65536 || poffx || poffy) {
        int32_t sx = psx ? psx : 65536, sy = psy ? psy : 65536;
        struct wm4 P, Pi;
        m4_ident(&P);  P.m[0] = sx;  P.m[5] = sy;  P.m[3] = poffx; P.m[7] = poffy;
        m4_ident(&Pi); Pi.m[0] = (int32_t)w_div64((int64_t)65536 * 65536, sx);
        Pi.m[5] = (int32_t)w_div64((int64_t)65536 * 65536, sy);
        Pi.m[3] = -(int32_t)(((int64_t)Pi.m[0] * poffx) >> 16);
        Pi.m[7] = -(int32_t)(((int64_t)Pi.m[5] * poffy) >> 16);
        m4_mul(&A, &P, &A);
        m4_mul(&A, &A, &Pi);
    }
    if (facing) *facing = A.m[10] > 0 ? 1 : -1;      // the transformed z axis: > 0 is the front side
    for (int k = 0; k < 4; k++) {                    // keep the inverse well-conditioned
        if (A.m[k] > (1 << 20)) A.m[k] = 1 << 20;
        else if (A.m[k] < -(1 << 20)) A.m[k] = -(1 << 20);
    }
    // w = (g*x + h*y)/2^16 + i on the z = 0 plane: the z coefficient (m[14]) drops out
    for (int k = 0; k < 3; k++) {
        int64_t v = k < 2 ? A.m[12 + k] : A.m[15];
        if (v > (1 << 26)) v = 1 << 26;
        else if (v < -(1 << 26)) v = -(1 << 26);
        out[6 + k] = (int32_t)v;
    }
    out[0] = (int32_t)A.m[0]; out[1] = (int32_t)A.m[4]; out[2] = (int32_t)A.m[1];
    out[3] = (int32_t)A.m[5]; out[4] = (int32_t)A.m[3]; out[5] = (int32_t)A.m[7];
    if (!out[8]) out[8] = 65536;
    return 1;
}

// seed the 4x4 from the 2D state accumulated so far (the paint scale applies after the transform,
// the same S . TF order emit_tf_push uses)
static void m4_seed(struct wm4* M, const struct wstyle* st) {
    m4_ident(M);
    M->m[0] = (int32_t)(((int64_t)st->tf_a * st->scale_x) >> 16);
    M->m[1] = (int32_t)(((int64_t)st->tf_c * st->scale_x) >> 16);
    M->m[3] = (int32_t)(((int64_t)st->tf_e * st->scale_x) >> 16);
    M->m[4] = (int32_t)(((int64_t)st->tf_b * st->scale_y) >> 16);
    M->m[5] = (int32_t)(((int64_t)st->tf_d * st->scale_y) >> 16);
    M->m[7] = (int32_t)(((int64_t)st->tf_f * st->scale_y) >> 16);
}

// compose a css 2D affine (a,b,c,d,e,f; e/f in LU) into the 4x4: x' = a*x + c*y + e
static void m4_mul2d(struct wm4* M, int32_t ba, int32_t bb, int32_t bc, int32_t bd, int32_t be, int32_t bf) {
    struct wm4 F;
    m4_ident(&F);
    F.m[0] = ba; F.m[1] = bc; F.m[3] = be;
    F.m[4] = bb; F.m[5] = bd; F.m[7] = bf;
    m4_mul(M, M, &F);
}

// compose a translation (LU) into the 4x4
static void m4_mul_t(struct wm4* M, int32_t x, int32_t y, int32_t z) {
    struct wm4 F;
    m4_ident(&F);
    F.m[3] = x; F.m[7] = y; F.m[11] = z;
    m4_mul(M, M, &F);
}

static uint32_t m4_isqrt(uint64_t v) {
    uint64_t r = 0, b = 1ULL << 62;
    while (b > v) b >>= 2;
    while (b) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
        else r >>= 1;
        b >>= 2;
    }
    return (uint32_t)r;
}

// compose affine b (css matrix(a,b,c,d,e,f) argument order, applies first) into a
// Layout convention (css-transforms-1 6.1): x' = a*x + c*y + e, y' = b*x + d*y + f.
static void tf_mul(struct wstyle* st, int32_t ba, int32_t bb, int32_t bc, int32_t bd, int32_t be, int32_t bf) {
    int64_t A = st->tf_a, B = st->tf_b, C = st->tf_c, D = st->tf_d;
    int32_t a2 = (int32_t)(((int64_t)A * ba + (int64_t)C * bb) >> 16);
    int32_t c2 = (int32_t)(((int64_t)A * bc + (int64_t)C * bd) >> 16);
    int32_t b2 = (int32_t)(((int64_t)B * ba + (int64_t)D * bb) >> 16);
    int32_t d2 = (int32_t)(((int64_t)B * bc + (int64_t)D * bd) >> 16);
    int32_t e2 = (int32_t)((((int64_t)A * be + (int64_t)C * bf) >> 16) + st->tf_e);
    int32_t f2 = (int32_t)((((int64_t)B * be + (int64_t)D * bf) >> 16) + st->tf_f);
    st->tf_a = a2; st->tf_b = b2; st->tf_c = c2;
    st->tf_d = d2; st->tf_e = e2; st->tf_f = f2;
    st->tf_gen = 1;
}

// accumulate a length into a running translate: a list of huge translates overflows int32
static void wl_acc(struct wlen* acc, struct wlen v) {
    int64_t px = (int64_t)acc->px + v.px, pc = (int64_t)acc->pct + v.pct;
    acc->px = (int32_t)(px > (1 << 28) ? (1 << 28) : px < -(1 << 28) ? -(1 << 28) : px);
    acc->pct = (int32_t)(pc > (1 << 24) ? (1 << 24) : pc < -(1 << 24) ? -(1 << 24) : pc);
}

// One 2D function of a transform list: update the 2D state, and the 4x4 once a 3D function
// has appeared (after that the 2D fields are dead weight, s->tf3d carries the transform).
static void tf_op(struct wstyle* st, struct wm4* M, int* have3,
                  int32_t ba, int32_t bb, int32_t bc, int32_t bd, int32_t be, int32_t bf) {
    tf_mul(st, ba, bb, bc, bd, be, bf);
    if (*have3) m4_mul2d(M, ba, bb, bc, bd, be, bf);
}

// an angle token in milli-degrees (deg/rad/grad/turn; bare numbers = deg)
static int angle_of(const char* t, int tl, int32_t* out) {
    int32_t m; int u;
    if (!cv_number(t, tl, &m, &u)) return 0;
    if (u >= tl) { *out = m; return 1; }                       // bare: degrees
    if (tl - u == 3 && t[u] == 'd' && t[u+1] == 'e' && t[u+2] == 'g') { *out = m; return 1; }
    if (tl - u == 3 && t[u] == 'r' && t[u+1] == 'a' && t[u+2] == 'd') { *out = (int32_t)w_div64((int64_t)m * 57296, 1000); return 1; }
    if (tl - u == 4 && t[u] == 'g' && t[u+1] == 'r' && t[u+2] == 'a' && t[u+3] == 'd') { *out = (int32_t)w_div64((int64_t)m * 9, 10); return 1; }
    if (tl - u == 4 && t[u] == 't' && t[u+1] == 'u' && t[u+2] == 'r' && t[u+3] == 'n') { *out = (int32_t)w_div64((int64_t)m * 36, 100); return 1; }
    return 0;
}

// css animation apply: shorthand "name dur ease infinite" or the longhands. Name = the first
// identifier that is not a time/keyword; times = <n>s / <n>ms; "infinite"/N = iteration count.
// Direction/fill/timing-function keywords are accepted and ignored (linear and ease both step
// linearly here; the site's animations use linear and a 0.4 s ease).
static void anim_apply(struct cctx* c, const char* s, int len, int shorthand, int prop) {
    struct wstyle* st = c->s;
    if (shorthand) { st->anim_name = 0; st->anim_dur = 0; st->anim_delay = 0; st->anim_iter = 1; }
    int pos = 0;
    const char* t; int tl;
    while (cv_next(s, len, &pos, &t, &tl)) {
        cv_trim(&t, &tl);
        if (tl <= 0) continue;
        // time?
        int32_t m; int u;
        if (cv_number(t, tl, &m, &u)) {
            int ms = 0;
            if (u < tl && t[u] == 'm' && w_lower((unsigned char)t[u+1]) == 's') ms = m;
            else if (u < tl && w_lower((unsigned char)t[u]) == 's') ms = m;   // "1s" — cv_number keeps the integer part
            else if (u == tl && shorthand) { st->anim_iter = (uint16_t)(m > 0 ? (m > 65000 ? 0 : m) : 0); continue; }   // bare number: iterations
            else continue;
            if (ms > 65000) ms = 65000;
            if (st->anim_dur) st->anim_delay = (uint16_t)ms;
            else st->anim_dur = (uint16_t)ms;
            continue;
        }
        if (tl == 8 && w_ieq(t, tl, "infinite")) { st->anim_iter = 0; continue; }
        // an identifier: the name unless it is a known non-name keyword
        static const char* KW[] = { "linear", "ease", "ease-in", "ease-out", "ease-in-out",
            "step-start", "step-end", "steps", "cubic-bezier", "normal", "alternate",
            "reverse", "alternate-reverse", "none", "forwards", "backwards", "both",
            "running", "paused", 0 };
        int kw = 0;
        for (int k = 0; KW[k]; k++) if (w_ieq(t, tl, KW[k])) { kw = 1; break; }
        if (kw) continue;
        if (shorthand || prop == P_ANIM_NAME) {
            if (tl > 48) continue;
            char low[49];
            for (int k = 0; k < tl; k++) low[k] = (char)w_lower((unsigned char)t[k]);
            int atom = watom_intern(&c->ss->d->atoms, low, tl);
            if (atom > 0) st->anim_name = (uint16_t)atom;
        }
    }
}

static void transform(struct cctx* c, const char* s, int len) {
    struct wstyle* st = c->s;
    struct wm4 M; int have3 = 0;      // 4x4 accumulator: seeded by the first 3D function
    st->translate_x = st->translate_y = wl_px(0);
    st->tf_a = st->tf_d = 65536; st->tf_b = st->tf_c = st->tf_e = st->tf_f = 0;
    st->tf_gen = 0;
    st->tf3d = -1;
    st->tf_decl = 1;
    cv_trim(&s, &len);
    if (w_ieq(s, len, "none")) return;
    // "translate" property form: "x [y]"
    if (len && s[0] != 't' && s[0] != 'T' && s[0] != 'm' && s[0] != 's' && s[0] != 'r' && s[0] != 'p') {
        int q = 0; const char* t; int tl; int n = 0;
        while (n < 2 && cv_next(s, len, &q, &t, &tl)) {
            struct cdecl d; memset(&d, 0, sizeof d);
            struct wlen w;
            int32_t m; int u;
            if (cv_number(t, tl, &m, &u)) {
                if (u < tl && t[u] == '%') { w.px = 0; w.pct = m / 10; w.t = WL_LEN; }
                else { int un = u < tl ? cv_unit(t + u, tl - u) : U_PX; w = wl_px(unit_lu(c, m, un < 0 ? U_PX : un, st->font_size)); }
                if (n == 0) st->translate_x = w; else st->translate_y = w;
            }
            n++;
        }
        return;
    }
    int pos = 0; const char* fn; int fl;
    int32_t rot_sum = 0;   // composed rotation, for the html paint fold below
    while (cv_next(s, len, &pos, &fn, &fl)) {
        int p = 0;
        while (p < fl && fn[p] != '(') p++;
        if (p >= fl) continue;
        const char* name = fn; int nl = p;
        const char* args = fn + p + 1; int al = fl - p - 2;
        if (al < 0) continue;
        struct wlen a[3]; int na = 0;
        int q = 0; const char* t; int tl;
        while (na < 3 && cv_next_comma(args, al, &q, &t, &tl)) {
            int32_t m; int u;
            a[na] = wl_px(0);
            if (w_ieq_prefix(t, tl, "calc(")) calc_eval(c, t, tl, st->font_size, &a[na], 0);
            else if (cv_number(t, tl, &m, &u)) {
                if (u < tl && t[u] == '%') { a[na].px = 0; a[na].pct = m / 10; a[na].t = WL_LEN; }
                else { int un = u < tl ? cv_unit(t + u, tl - u) : U_PX; a[na] = wl_px(unit_lu(c, m, un < 0 ? U_PX : un, st->font_size)); }
            }
            na++;
        }
        if (w_ieq(name, nl, "translate") || w_ieq(name, nl, "translate3d")) {
            int32_t z = 0;
            if (na >= 3 && w_ieq(name, nl, "translate3d")) z = wl_resolve(a[2], 0, 0);
            if (z && !have3) { m4_seed(&M, st); have3 = 1; }
            if (have3) {
                // a percentage cannot be resolved here (the box size is a layout fact), so it
                // stays in the layout offset, which shifts the whole layer: exact when the
                // translate is the leftmost function, an approximation otherwise
                int32_t tx = 0, ty = 0;
                if (na >= 1) { tx = a[0].px; wl_acc(&st->translate_x, (struct wlen){ 0, a[0].pct }); }
                if (na >= 2) { ty = a[1].px; wl_acc(&st->translate_y, (struct wlen){ 0, a[1].pct }); }
                if (tx || ty || z) m4_mul_t(&M, tx, ty, z);
            } else {
                if (na >= 1) wl_acc(&st->translate_x, a[0]);
                if (na >= 2) wl_acc(&st->translate_y, a[1]);
            }
        } else if (w_ieq(name, nl, "translatez")) {
            int32_t z = na >= 1 ? wl_resolve(a[0], 0, 0) : 0;
            if (z) {
                if (!have3) { m4_seed(&M, st); have3 = 1; }
                m4_mul_t(&M, 0, 0, z);
            }
        } else if (w_ieq(name, nl, "translatex")) {
            if (na >= 1) wl_acc(&st->translate_x, a[0]);
        } else if (w_ieq(name, nl, "translatey")) {
            if (na >= 1) wl_acc(&st->translate_y, a[0]);
        } else if (w_ieq(name, nl, "scale") || w_ieq(name, nl, "scale3d")) {
            // scale(x [y]) / scale3d(x,y,z): unitless numbers (the args were
            // parsed as lengths above, so re-parse them here as numbers)
            int32_t mv[3]; int nm = 0;
            int q2 = 0; const char* t2; int tl2;
            while (nm < 3 && cv_next_comma(args, al, &q2, &t2, &tl2)) {
                int32_t m; int u;
                if (!cv_number(t2, tl2, &m, &u)) return;
                if (u == tl2) mv[nm++] = m;                     // a number: milli (1000 = 1.0)
                else if (u == tl2 - 1 && t2[u] == '%') mv[nm++] = m / 100;   // a percentage: milli of the factor
                else return;
            }
            if (nm >= 3 && mv[2] != 1000 && !have3) { m4_seed(&M, st); have3 = 1; }
            if (have3) {
                struct wm4 F; m4_ident(&F);
                int32_t sx = nm >= 1 ? mv[0] : 1000, sy = nm >= 2 ? mv[1] : sx, sz = nm >= 3 ? mv[2] : 1000;
                F.m[0] = (int32_t)((int64_t)sx * 65536 / 1000);
                F.m[5] = (int32_t)((int64_t)sy * 65536 / 1000);
                F.m[10] = (int32_t)((int64_t)sz * 65536 / 1000);
                m4_mul(&M, &M, &F);
            } else {
                if (nm >= 1) st->scale_x = w_muldiv(st->scale_x, mv[0], 1000);
                if (nm >= 2) st->scale_y = w_muldiv(st->scale_y, mv[1], 1000);
                else if (nm == 1) st->scale_y = st->scale_x;
            }
        } else if (w_ieq(name, nl, "scalex")) {
            int32_t m; int u;
            if (na >= 1 && cv_number(args, al, &m, &u)) st->scale_x = w_muldiv(st->scale_x, m, 1000);
        } else if (w_ieq(name, nl, "scaley")) {
            int32_t m; int u;
            if (na >= 1 && cv_number(args, al, &m, &u)) st->scale_y = w_muldiv(st->scale_y, m, 1000);
        } else if (w_ieq(name, nl, "scalez")) {
            int32_t m; int u;
            if (na >= 1 && cv_number(args, al, &m, &u) && m != 1000) {
                if (!have3) { m4_seed(&M, st); have3 = 1; }
                struct wm4 F; m4_ident(&F);
                F.m[10] = (int32_t)((int64_t)m * 65536 / 1000);
                m4_mul(&M, &M, &F);
            }
        } else if (w_ieq(name, nl, "perspective")) {
            // perspective(d): w = 1 - z/d (css-transforms-2 6.2); z is 16.16 px, so the
            // coefficient is 16.16 of 1/px
            int32_t dpx = 0;
            int32_t m; int u;
            if (w_ieq_prefix(args, al, "calc(")) {
                struct wlen w; if (calc_eval(c, args, al, st->font_size, &w, 0)) dpx = w.px >> 6;
            } else if (cv_number(args, al, &m, &u)) {
                int un = u < al ? cv_unit(args + u, al - u) : U_PX;
                dpx = unit_lu(c, m, un < 0 ? U_PX : un, st->font_size) >> 6;
            }
            if (dpx < 1) dpx = 1;
            if (dpx > 65536) dpx = 65536;
            struct wm4 F; m4_ident(&F);
            F.m[14] = -(int32_t)((int64_t)67108864 / dpx);   // w = 1 - z/d, z in LU (row yields 16.16)
            if (!have3) { m4_seed(&M, st); have3 = 1; }
            m4_mul(&M, &M, &F);
        } else if (w_ieq(name, nl, "matrix3d")) {
            // matrix3d(): 16 numbers, column-major (css-transforms-2 6.1) — the css matrix
            // m41/m42/m43 are px, the rest are unitless
            int32_t mv[16]; int nm = 0;
            int q2 = 0; const char* t2; int tl2;
            while (nm < 16 && cv_next_comma(args, al, &q2, &t2, &tl2)) {
                int32_t m; int u;
                if (!cv_number(t2, tl2, &m, &u) || u != tl2) return;
                mv[nm++] = m;
            }
            if (nm == 16) {
                struct wm4 F;
                for (int r = 0; r < 4; r++)
                    for (int k = 0; k < 4; k++) {
                        int32_t v = mv[k * 4 + r];
                        // the w row: the linear coefficients are per px but the painter's x,y
                        // are LU, so they carry 65536 (16.16) x 65536 / 64 (px -> LU) = 2^26;
                        // the constant is a plain 16.16 value (w = 1 at identity)
                        F.m[r * 4 + k] = (r < 3 && k == 3)
                            ? (int32_t)((int64_t)v * PX(1) / 1000)              // the translation column: px -> LU
                            : (r == 3)
                                ? (int32_t)((int64_t)v * (k == 3 ? 65536 : 67108864) / 1000)
                                : (int32_t)((int64_t)v * 65536 / 1000);
                    }
                if (!have3) { m4_seed(&M, st); have3 = 1; }
                m4_mul(&M, &M, &F);
            }
        } else if (w_ieq(name, nl, "matrix")) {
            // matrix(a,b,c,d,e,f): translation and pure scale (b = c = 0, a/d > 0);
            // anything else (rotation/skew) is unsupported: the whole op is skipped
            int32_t mv[6]; int nm = 0;
            int q2 = 0; const char* t2; int tl2;
            while (nm < 6 && cv_next_comma(args, al, &q2, &t2, &tl2)) {
                int32_t m; int u;
                if (!cv_number(t2, tl2, &m, &u) || u != tl2) return;
                mv[nm++] = m;
            }
            if (nm == 6) {
                if (mv[1] != 0 || mv[2] != 0) {
                    // general matrix (rotation/skew): kept for svg painting
                    int32_t m6[6];
                    for (int k = 0; k < 6; k++) m6[k] = (int32_t)w_div64((int64_t)mv[k] * 65536, 1000);
                    tf_op(st, &M, &have3, m6[0], m6[1], m6[2], m6[3], m6[4], m6[5]);
                } else {
                    // axis-aligned (negative a/d are 180-degree mirrors)
                    wl_acc(&st->translate_x, (struct wlen){ w_muldiv(mv[4], 65536, 1000), 0 });
                    wl_acc(&st->translate_y, (struct wlen){ w_muldiv(mv[5], 65536, 1000), 0 });
                    st->scale_x = w_muldiv(st->scale_x, mv[0], 1000);
                    st->scale_y = w_muldiv(st->scale_y, mv[3], 1000);
                }
            }
        } else if (w_ieq(name, nl, "rotate")) {
            // rotate(a) or rotate(a, cx, cy) (the svg-compatible 3-arg form)
            int32_t ang = 0;
            int q2 = 0; const char* t2; int tl2;
            if (!cv_next_comma(args, al, &q2, &t2, &tl2) || !angle_of(t2, tl2, &ang)) return;
            int32_t sn = sin_deg[(ang / 1000 % 360 + 360) % 360];
            int32_t cs = sin_deg[((ang / 1000 + 90) % 360 + 360) % 360];
            int32_t ra = cs, rb = sn, rc = -sn, rd = cs, re = 0, rf = 0;
            int32_t cx = 0, cy = 0, have_c = 0;
            if (cv_next_comma(args, al, &q2, &t2, &tl2)) {
                int32_t m3; int u3;
                if (!cv_number(t2, tl2, &m3, &u3)) return;
                cx = w_div64((int64_t)m3 * 65536, 1000);
                if (!cv_next_comma(args, al, &q2, &t2, &tl2)) return;
                if (!cv_number(t2, tl2, &m3, &u3)) return;
                cy = w_div64((int64_t)m3 * 65536, 1000);
                have_c = 1;
            }
            if (have_c) tf_op(st, &M, &have3, 65536, 0, 0, 65536, -cx, -cy);
            tf_op(st, &M, &have3, ra, rb, rc, rd, re, rf);
            if (have_c) tf_op(st, &M, &have3, 65536, 0, 0, 65536, cx, cy);
            rot_sum = (int32_t)(((int64_t)rot_sum + ang) % 360000);
        } else if (w_ieq(name, nl, "skewx")) {
            int32_t ang = 0;
            int q2 = 0; const char* t2; int tl2;
            if (!cv_next_comma(args, al, &q2, &t2, &tl2) || !angle_of(t2, tl2, &ang)) return;
            int32_t sn = sin_deg[(ang / 1000 % 360 + 360) % 360];
            int32_t cs = sin_deg[((ang / 1000 + 90) % 360 + 360) % 360];
            tf_op(st, &M, &have3, 65536, 0, cs ? (int32_t)w_div64((int64_t)sn * 65536, cs) : 0, 65536, 0, 0);   // matrix(1,0,tan,1)
        } else if (w_ieq(name, nl, "skew")) {
            // skew(ax [, ay]) = skewX(ax) skewY(ay) (css-transforms-1 6.2): one composed matrix
            int32_t ang = 0, ang2 = 0;
            int q2 = 0; const char* t2; int tl2;
            if (!cv_next_comma(args, al, &q2, &t2, &tl2) || !angle_of(t2, tl2, &ang)) return;
            if (cv_next_comma(args, al, &q2, &t2, &tl2) && !angle_of(t2, tl2, &ang2)) return;
            int32_t sn = sin_deg[(ang / 1000 % 360 + 360) % 360];
            int32_t cs = sin_deg[((ang / 1000 + 90) % 360 + 360) % 360];
            int32_t tx = cs ? (int32_t)w_div64((int64_t)sn * 65536, cs) : 0;
            sn = sin_deg[(ang2 / 1000 % 360 + 360) % 360];
            cs = sin_deg[((ang2 / 1000 + 90) % 360 + 360) % 360];
            int32_t ty = cs ? (int32_t)w_div64((int64_t)sn * 65536, cs) : 0;
            // skewY(ay) . skewX(ax) = matrix(1+ty*tx, tx, ty, 1)
            tf_op(st, &M, &have3, 65536 + (int32_t)(((int64_t)ty * tx) >> 16), tx, ty, 65536, 0, 0);
        } else if (w_ieq(name, nl, "rotate3d")) {
            // rotate3d(x, y, z, a): a z-axis rotation is the 2D rotate (x = y = 0), any other
            // axis is Rodrigues' rotation about the normalized axis (css-transforms-2 6.2)
            int32_t v[3]; int nv = 0, have_a = 0, ang = 0;
            int q2 = 0; const char* t2; int tl2;
            while (cv_next_comma(args, al, &q2, &t2, &tl2)) {
                if (nv < 3) { int32_t m; int u; if (!cv_number(t2, tl2, &m, &u) || u != tl2) return; v[nv++] = m; }
                else { if (!angle_of(t2, tl2, &ang)) return; have_a = 1; }
            }
            if (nv == 3 && have_a) {
                int32_t sn = sin_deg[(ang / 1000 % 360 + 360) % 360];
                int32_t cs = sin_deg[((ang / 1000 + 90) % 360 + 360) % 360];
                if (v[0] == 0 && v[1] == 0) {
                    tf_op(st, &M, &have3, cs, sn, -sn, cs, 0, 0);
                    rot_sum = (int32_t)(((int64_t)rot_sum + ang) % 360000);
                } else {
                    // only the axis direction matters: clamp the components so the squared
                    // length cannot overflow int64 (rotate3d(1e9,1e9,1e9,a))
                    for (int k = 0; k < 3; k++) v[k] = (int32_t)m4_cl(v[k], 32767);
                    int64_t l2 = (int64_t)v[0] * v[0] + (int64_t)v[1] * v[1] + (int64_t)v[2] * v[2];
                    uint32_t len = m4_isqrt((uint64_t)l2);
                    if (len) {
                        int32_t ux = (int32_t)((int64_t)v[0] * 65536 / (int32_t)len);
                        int32_t uy = (int32_t)((int64_t)v[1] * 65536 / (int32_t)len);
                        int32_t uz = (int32_t)((int64_t)v[2] * 65536 / (int32_t)len);
                        int32_t C = 65536 - cs;
                        int32_t xx = (int32_t)(((int64_t)C * ux >> 16) * ux >> 16);
                        int32_t yy = (int32_t)(((int64_t)C * uy >> 16) * uy >> 16);
                        int32_t zz = (int32_t)(((int64_t)C * uz >> 16) * uz >> 16);
                        int32_t xy = (int32_t)(((int64_t)C * ux >> 16) * uy >> 16);
                        int32_t xz = (int32_t)(((int64_t)C * ux >> 16) * uz >> 16);
                        int32_t yz = (int32_t)(((int64_t)C * uy >> 16) * uz >> 16);
                        int32_t sx = (int32_t)(((int64_t)sn * ux) >> 16);
                        int32_t sy = (int32_t)(((int64_t)sn * uy) >> 16);
                        int32_t sz = (int32_t)(((int64_t)sn * uz) >> 16);
                        struct wm4 F;
                        m4_ident(&F);
                        F.m[0] = cs + xx;  F.m[1] = xy - sz;  F.m[2] = xz + sy;
                        F.m[4] = xy + sz;  F.m[5] = cs + yy;  F.m[6] = yz - sx;
                        F.m[8] = xz - sy;  F.m[9] = yz + sx;  F.m[10] = cs + zz;
                        if (!have3) { m4_seed(&M, st); have3 = 1; }
                        m4_mul(&M, &M, &F);
                    }
                }
            }
        } else if (w_ieq(name, nl, "rotatex")) {
            int32_t ang = 0;
            int q2 = 0; const char* t2; int tl2;
            if (!cv_next_comma(args, al, &q2, &t2, &tl2) || !angle_of(t2, tl2, &ang)) return;
            int32_t sn = sin_deg[(ang / 1000 % 360 + 360) % 360];
            int32_t cs = sin_deg[((ang / 1000 + 90) % 360 + 360) % 360];
            struct wm4 F;
            m4_ident(&F);
            F.m[5] = cs; F.m[6] = -sn; F.m[9] = sn; F.m[10] = cs;
            if (!have3) { m4_seed(&M, st); have3 = 1; }
            m4_mul(&M, &M, &F);
        } else if (w_ieq(name, nl, "rotatey")) {
            int32_t ang = 0;
            int q2 = 0; const char* t2; int tl2;
            if (!cv_next_comma(args, al, &q2, &t2, &tl2) || !angle_of(t2, tl2, &ang)) return;
            int32_t sn = sin_deg[(ang / 1000 % 360 + 360) % 360];
            int32_t cs = sin_deg[((ang / 1000 + 90) % 360 + 360) % 360];
            struct wm4 F;
            m4_ident(&F);
            F.m[0] = cs; F.m[2] = sn; F.m[8] = -sn; F.m[10] = cs;
            if (!have3) { m4_seed(&M, st); have3 = 1; }
            m4_mul(&M, &M, &F);
        } else if (w_ieq(name, nl, "rotatez")) {
            int32_t ang = 0;
            int q2 = 0; const char* t2; int tl2;
            if (!cv_next_comma(args, al, &q2, &t2, &tl2) || !angle_of(t2, tl2, &ang)) return;
            int32_t sn = sin_deg[(ang / 1000 % 360 + 360) % 360];
            int32_t cs = sin_deg[((ang / 1000 + 90) % 360 + 360) % 360];
            tf_op(st, &M, &have3, cs, sn, -sn, cs, 0, 0);
            rot_sum = (int32_t)(((int64_t)rot_sum + ang) % 360000);
        } else if (w_ieq(name, nl, "skewy")) {
            int32_t ang = 0;
            int q2 = 0; const char* t2; int tl2;
            if (!cv_next_comma(args, al, &q2, &t2, &tl2) || !angle_of(t2, tl2, &ang)) return;
            int32_t sn = sin_deg[(ang / 1000 % 360 + 360) % 360];
            int32_t cs = sin_deg[((ang / 1000 + 90) % 360 + 360) % 360];
            tf_op(st, &M, &have3, 65536, cs ? (int32_t)w_div64((int64_t)sn * 65536, cs) : 0, 0, 65536, 0, 0);   // matrix(1,tan,0,1)
        }
    }
    // axis-aligned total rotation folds into the html paint scale stack
    // (180 degrees +- the rounding of a radian-pi input)
    int32_t norm = ((rot_sum % 360000) + 360000) % 360000;
    if (!have3 && norm >= 180000 - 100 && norm <= 180000 + 100) {
        st->scale_x = -st->scale_x;
        st->scale_y = -st->scale_y;
    }
    if (have3) {
        int idx = m4_intern(c->ss, &M);
        st->tf3d = idx < 0 ? -1 : idx;
    }
}

static int16_t grid_line(struct cctx* c, const char* s, int len, int32_t* name, int32_t* nlen) {
    cv_trim(&s, &len);
    if (w_ieq(s, len, "auto") || !len) return 0;
    int span = 0;
    int32_t num = 0; int have = 0;
    int q = 0; const char* t; int tl;
    while (cv_next(s, len, &q, &t, &tl)) {
        if (w_ieq(t, tl, "span")) { span = 1; continue; }
        int32_t m; int u;
        if (cv_number(t, tl, &m, &u) && u == tl) { num = m / 1000; have = 1; continue; }
        // named line/area
        if (name && !*name) { *name = str_intern(c->ss, t, tl); *nlen = tl; }
    }
    if (span) return (int16_t)(1000 + (have ? (num > 0 ? num : 1) : 1));
    if (have) return (int16_t)(num > 999 ? 999 : num < -999 ? -999 : num);
    return 0;
}

// counter-reset / counter-increment / counter-set: the trimmed text is kept in the pool, the layout builder parses it
static void ctr_text(struct cctx* c, const char* s, int len, int32_t* off, int32_t* olen) {
    cv_trim(&s, &len);
    *off = 0; *olen = 0;
    if (!len || w_ieq(s, len, "none")) return;
    *off = str_intern(c->ss, s, len);
    *olen = len;
}

// counter()/counters() inside `content` travel as 0x01 'c'|'C' name 0x02 style 0x02 separator 0x03 and are expanded by the
// layout builder (lay_tree.c), which knows the counter values in scope
static int ctr_func(const char* t, int tl, char* buf, int o, int cap) {
    int plural = w_ieq_prefix(t, tl, "counters(");
    const char* a = t + (plural ? 9 : 8); int al = tl - (plural ? 10 : 9);
    if (al < 0) return o;
    const char* part[3]; int pl[3]; int np = 0, pos = 0; const char* p; int n;
    while (np < 3 && cv_next_comma(a, al, &pos, &p, &n)) { part[np] = p; pl[np] = n; np++; }
    if (!np || o + 8 + pl[0] > cap) return o;
    const char* sep = ""; int sepl = 0, sty = plural ? 2 : 1;
    if (plural) {
        if (np < 2) return o;
        sep = part[1]; sepl = pl[1];
        if (sepl >= 2 && (sep[0] == '"' || sep[0] == '\'')) { sep++; sepl -= 2; }
    }
    buf[o++] = 1; buf[o++] = plural ? 'C' : 'c';
    for (int i = 0; i < pl[0]; i++) buf[o++] = part[0][i];
    buf[o++] = 2;
    if (np > sty) for (int i = 0; i < pl[sty] && o < cap - 8; i++) buf[o++] = part[sty][i];
    buf[o++] = 2;
    for (int i = 0; i < sepl && o < cap - 4; i++) buf[o++] = sep[i];
    buf[o++] = 3;
    return o;
}

// content: build the generated text
static void gen_content(struct cctx* c, const char* s, int len) {
    struct wstyle* st = c->s;
    cv_trim(&s, &len);
    st->content = 0;
    st->content_len = 0;
    if (w_ieq(s, len, "none") || w_ieq(s, len, "normal")) return;
    char buf[512];
    int o = 0;
    int pos = 0; const char* t; int tl;
    int any = 0;
    while (cv_next(s, len, &pos, &t, &tl)) {
        if (tl == 1 && t[0] == '/') break; // alt text follows
        if (t[0] == '"' || t[0] == '\'') {
            any = 1;
            for (int i = 1; i < tl - 1 && o < 500; i++) {
                if (t[i] == '\\' && i + 1 < tl - 1) {
                    i++;
                    if (w_ishex((unsigned char)t[i])) {
                        uint32_t cp = 0;
                        int k = 0;
                        while (k < 6 && i < tl - 1 && w_ishex((unsigned char)t[i])) { cp = cp * 16 + w_hexval((unsigned char)t[i]); i++; k++; }
                        if (i < tl - 1 && t[i] == ' ') i++;
                        i--;
                        o += w_utf8_enc(cp == 0xA ? '\n' : cp, buf + o);
                    } else buf[o++] = t[i];
                    continue;
                }
                buf[o++] = t[i];
            }
            continue;
        }
        if (w_ieq_prefix(t, tl, "attr(")) {
            any = 1;
            const char* an = t + 5; int anl = tl - 6;
            cv_trim(&an, &anl);
            int vl;
            const char* v;
            char nm[64]; int nn = 0;
            for (int i = 0; i < anl && nn < 63 && an[i] != ',' && an[i] != ' '; i++) nm[nn++] = an[i];
            nm[nn] = 0;
            v = wdom_attr_s(c->ss->d, c->el, nm, &vl);
            if (v) for (int i = 0; i < vl && o < 500; i++) buf[o++] = v[i];
            continue;
        }
        if (w_ieq(t, tl, "open-quote")) { any = 1; o += w_utf8_enc(0x201C, buf + o); continue; }
        if (w_ieq(t, tl, "close-quote")) { any = 1; o += w_utf8_enc(0x201D, buf + o); continue; }
        if (w_ieq(t, tl, "no-open-quote") || w_ieq(t, tl, "no-close-quote")) { any = 1; continue; }
        if (w_ieq_prefix(t, tl, "counter(") || w_ieq_prefix(t, tl, "counters(")) { any = 1; o = ctr_func(t, tl, buf, o, 500); continue; }
        if (w_ieq_prefix(t, tl, "url(") || w_ieq_prefix(t, tl, "linear-gradient(")) { any = 1; continue; }
    }
    if (!any) return;
    st->content = str_intern(c->ss, buf, o);
    st->content_len = o;
}

static void aspect_ratio(struct cctx* c, const char* s, int len) {
    c->s->aspect_ratio = 0;
    cv_trim(&s, &len);
    if (w_ieq_prefix(s, len, "auto")) { s += 4; len -= 4; cv_trim(&s, &len); }
    if (!len) return;
    int slash = -1;
    for (int i = 0; i < len; i++) if (s[i] == '/') { slash = i; break; }
    int32_t a, b = 1000; int u;
    if (!cv_number(s, slash >= 0 ? slash : len, &a, &u)) return;
    if (slash >= 0) {
        const char* q = s + slash + 1; int ql = len - slash - 1; cv_trim(&q, &ql);
        if (!cv_number(q, ql, &b, &u) || b <= 0) return;
    }
    c->s->aspect_ratio = w_muldiv(a, 1000, b);
}

static uint32_t paint_color(const char* s, int len, int* none) {
    cv_trim(&s, &len);
    *none = 0;
    if (w_ieq(s, len, "none") || w_ieq_prefix(s, len, "url(")) { *none = 1; return 0; }
    uint32_t col; int cur;
    if (cv_color(s, len, &col, &cur)) return cur ? CUR_COLOR : col;
    if (w_ieq(s, len, "context-fill") || w_ieq(s, len, "context-stroke")) return CUR_COLOR;
    *none = 1;
    return 0;
}

// ---- custom properties -----------------------------------------------------------------

static const struct wcvar* var_find(const struct wcvars* v, const char* name, int nl) {
    uint32_t h = sh_hash(name, nl);
    for (; v; v = v->parent)
        for (int i = v->n - 1; i >= 0; i--)
            if (v->v[i].hash == h && (int)v->v[i].nlen == nl) return &v->v[i];
    return 0;
}

static int is_name_char_c(char c) {
    unsigned char u = (unsigned char)c;
    return w_isalnum(u) || c == '-' || c == '_' || u >= 0x80;
}

// Substitute var()/env() in s into out; returns 0 if a var is missing with
// no fallback (declaration invalid at computed-value time).
// a var() reference name may carry escapes (--\30 = "--0"); unescape into out
// and return its length, or the raw length when there are no escapes. CSS Syntax
// maps surrogate code points (and anything above U+10FFFF) to U+FFFD.
static int var_name_unescape(const char* s, int len, char* out, int cap) {
    int o = 0, esc = 0;
    for (int i = 0; i < len && o < cap - 4; i++) {
        if (s[i] == '\\' && i + 1 < len) {
            esc = 1;
            i++;
            if (w_ishex((unsigned char)s[i])) {
                uint32_t cp = 0;
                int k = 0;
                while (k < 6 && i < len && w_ishex((unsigned char)s[i])) { cp = cp * 16 + w_hexval((unsigned char)s[i]); i++; k++; }
                if (i < len && w_isspace((unsigned char)s[i])) i++;
                i--;
                if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
                o += w_utf8_enc(cp, out + o);
            } else {
                out[o++] = s[i];
            }
        } else {
            out[o++] = s[i];
        }
    }
    out[o] = 0;
    return esc ? o : -o;
}

static int var_subst(struct wstyleset* ss, const struct wcvars* vars, const char* s, int len,
                     struct wbuf* out, int depth) {
    if (depth > 12) return 0;
    int i = 0;
    while (i < len) {
        int isvar = (i + 4 <= len && w_ieq_prefix(s + i, len - i, "var(") &&
                     (i == 0 || !is_name_char_c(s[i - 1])));
        int isenv = (i + 4 <= len && w_ieq_prefix(s + i, len - i, "env(") &&
                     (i == 0 || !is_name_char_c(s[i - 1])));
        if (!isvar && !isenv) { wbuf_putc(out, s[i]); i++; continue; }
        int st = i + 4, depth2 = 1, j = st;
        while (j < len && depth2) {
            if (s[j] == '(') depth2++;
            else if (s[j] == ')') { if (--depth2 == 0) break; }
            j++;
        }
        // args [st, j)
        int comma = -1, d3 = 0;
        for (int k = st; k < j; k++) {
            if (s[k] == '(') d3++;
            else if (s[k] == ')') d3--;
            else if (s[k] == ',' && !d3) { comma = k; break; }
        }
        const char* nm = s + st; int nl = (comma >= 0 ? comma : j) - st;
        cv_trim(&nm, &nl);
        const struct wcvar* v = 0;
        char ub[256];
        int ul = var_name_unescape(nm, nl, ub, (int)sizeof ub);
        if (isvar) v = ul > 0 ? var_find(vars, ub, ul) : var_find(vars, nm, nl);
        int before = out->len, ok_out = 1;
        if (v && !v->cyclic) {
            if (v->vlen > 0) {
                if (!var_subst(ss, vars, ss->strpool.p + v->val, (int)v->vlen, out, depth + 1)) ok_out = 0;
            }
            // vlen == 0: a defined empty value substitutes as nothing
        } else if (comma >= 0) {          // undefined or cyclic: the fallback (if any) is used
            const char* fb = s + comma + 1; int fbl = j - comma - 1;
            cv_trim(&fb, &fbl);
            if (!var_subst(ss, vars, fb, fbl, out, depth + 1)) ok_out = 0;
        } else if (isenv) {
            wbuf_put(out, "0px", 3);
        } else {
            ok_out = 0;
        }
        if (!ok_out) { out->len = before; return 0; }
        // substitution preserves token boundaries: the substituted value is NOT
        // re-lexed together with adjacent identifier characters (var(--a)var(--b)
        // stays two idents — orange|red is not orangered, and var(--a)px is not a
        // dimension). A space where the substituted text's last char meets an
        // identifier char in the source keeps the tokens apart.
        if (out->len > before && is_name_char_c(out->p[out->len - 1]) &&
            j + 1 < len && is_name_char_c(s[j + 1]))
            wbuf_putc(out, ' ');
        i = j + 1;
    }
    return 1;
}

static struct wcvars* vars_block(struct wstyleset* ss, struct wcvars* parent, int n) {
    struct wcvars* b = (struct wcvars*)w_malloc(sizeof(struct wcvars) + n * sizeof(struct wcvar));
    if (!b) return 0;
    if (ss->nvb >= ss->capvb) {
        int nc = ss->capvb ? ss->capvb * 2 : 64;
        struct wcvars** nv = (struct wcvars**)w_realloc(ss->vblocks, nc * sizeof(*nv));
        if (!nv) { w_free(b); return 0; }
        ss->vblocks = nv;
        ss->capvb = nc;
    }
    ss->vblocks[ss->nvb++] = b;
    b->parent = parent;
    b->n = 0;
    return b;
}

// ---- cascade --------------------------------------------------------------------------

// ord = position in cascade order (see remap_logical: a physical and a logical
// declaration of the same side are only comparable through their source order).
struct slot { const struct cdecl* d; const struct wsheet* sh; uint32_t ord; };

static int match_cmp(const struct ruleref* a, const struct ruleref* b) {
    if (a->origin != b->origin) return a->origin < b->origin ? -1 : 1;
    uint32_t sa = a->sh->rules[a->rule].spec, sb = b->sh->rules[b->rule].spec;
    if (sa != sb) return sa < sb ? -1 : 1;
    return a->order < b->order ? -1 : a->order > b->order;
}

static void push_match(struct wstyleset* ss, struct ruleref* r) {
    if (r->multi)                               // filed under several keys: the same rule must not apply twice
        for (int i = 0; i < ss->nmatch; i++)
            if (ss->match[i]->sh == r->sh && ss->match[i]->rule == r->rule) return;
    if (ss->nmatch >= ss->capmatch) {
        int nc = ss->capmatch ? ss->capmatch * 2 : 256;
        struct ruleref** nm = (struct ruleref**)w_realloc(ss->match, nc * sizeof(*nm));
        if (!nm) return;
        ss->match = nm;
        ss->capmatch = nc;
    }
    ss->match[ss->nmatch++] = r;
}

static void collect_range(struct wstyleset* ss, int start, int count, int el) {
    for (int k = start; k < start + count; k++) {
        struct ruleref* rr = &ss->refs[k];
        int ok = 1;
        for (int a = 0; a < rr->nanc; a++) if (!bloom_has(rr->anc[a])) { ok = 0; break; }
        if (!ok) continue;
        if (!rule_live(ss, rr)) continue;
        const struct crule* r = &rr->sh->rules[rr->rule];
        if (r->pseudo == PE_OTHER || r->pseudo == PE_PLACEHOLDER) continue;
        if (csel_match(ss->d, rr->sh, r->sel, el)) push_match(ss, rr);
    }
}

// Gather rules matching el (all pseudo kinds); sorted in cascade order.
static void gather(struct wstyleset* ss, int el) {
    ss->nmatch = 0;
    const struct wnode* n = &ss->d->n[el];
    int st, cnt;
    if (ss->univ_count) collect_range(ss, ss->univ_start, ss->univ_count, el);
    if ((cnt = bucket(ss, (3u << 16) | n->tag, &st))) collect_range(ss, st, cnt, el);
    if (n->id && (cnt = bucket(ss, (1u << 16) | n->id, &st))) collect_range(ss, st, cnt, el);
    const uint16_t* cl = ss->d->classes + n->text;
    for (int i = 0; i < n->nclass; i++) {
        // skip duplicate class names on the element
        int dup = 0;
        for (int j = 0; j < i; j++) if (cl[j] == cl[i]) dup = 1;
        if (dup) continue;
        if ((cnt = bucket(ss, (2u << 16) | cl[i], &st))) collect_range(ss, st, cnt, el);
    }
    for (int a = n->attr; a >= 0; a = ss->d->a[a].next) {
        int an = ss->d->a[a].name;
        int dup = 0;
        for (int b = n->attr; b != a; b = ss->d->a[b].next) if (ss->d->a[b].name == an) dup = 1;
        if (dup) continue;
        if ((cnt = bucket(ss, (4u << 16) | an, &st))) collect_range(ss, st, cnt, el);
    }
    // insertion sort
    for (int i = 1; i < ss->nmatch; i++) {
        struct ruleref* k = ss->match[i];
        int j = i - 1;
        while (j >= 0 && match_cmp(ss->match[j], k) > 0) { ss->match[j + 1] = ss->match[j]; j--; }
        ss->match[j + 1] = k;
    }
}

// Custom properties one element can declare at once (YouTube's <html> declares ~1200 across its sheets; the old limit of 512
// silently dropped the rest, among them the colour tokens of dialogs: transparent dialogs).
#define CUSTOM_MAX 4096

// Apply declarations of matched rules for pseudo `pe` into slots, in
// cascade order: UA normal, hints, author normal, inline normal, author
// important, inline important, UA important.
static void cascade(struct wstyleset* ss, int pe, struct slot* slots,
                    const struct cdecl** customs, const struct wsheet** custom_sh, int* ncustom,
                    int hint_first, int hint_count, int inl_first, int inl_count) {
    uint32_t seq = 0;
    for (int i = 0; i < P_COUNT; i++) { slots[i].d = 0; slots[i].ord = 0; }
    *ncustom = 0;
    #define APPLY(dd, shp) do { \
        const struct cdecl* d_ = (dd); \
        if (d_->prop == P_CUSTOM) { if (*ncustom < CUSTOM_MAX) { customs[*ncustom] = d_; custom_sh[*ncustom] = (shp); (*ncustom)++; } } \
        else if (d_->prop < P_COUNT) { slots[d_->prop].d = d_; slots[d_->prop].sh = (shp); slots[d_->prop].ord = ++seq; } \
    } while (0)
    for (int pass = 0; pass < 2; pass++) {
        int imp = pass;
        // UA (normal pass only; UA !important comes last)
        if (!imp)
            for (int m = 0; m < ss->nmatch; m++) {
                struct ruleref* rr = ss->match[m];
                if (rr->origin != CSS_ORIGIN_UA) continue;
                const struct crule* r = &rr->sh->rules[rr->rule];
                if (r->pseudo != pe) continue;
                for (int k = 0; k < r->ndecl; k++) {
                    const struct cdecl* d = &rr->sh->decls[r->decl + k];
                    if (!d->important) APPLY(d, rr->sh);
                }
            }
        if (!imp && pe == PE_NONE)
            for (int k = 0; k < hint_count; k++) APPLY(&ss->hints.decls[hint_first + k], &ss->hints);
        for (int m = 0; m < ss->nmatch; m++) {
            struct ruleref* rr = ss->match[m];
            if (rr->origin != CSS_ORIGIN_AUTHOR) continue;
            const struct crule* r = &rr->sh->rules[rr->rule];
            if (r->pseudo != pe) continue;
            for (int k = 0; k < r->ndecl; k++) {
                const struct cdecl* d = &rr->sh->decls[r->decl + k];
                if (d->important == imp) APPLY(d, rr->sh);
            }
        }
        if (pe == PE_NONE) {
            for (int k = 0; k < inl_count; k++) {
                const struct cdecl* d = &ss->inl.decls[inl_first + k];
                if (d->important == imp) APPLY(d, &ss->inl);
            }
        }
        for (int m = 0; m < ss->nmatch; m++) {
            struct ruleref* rr = ss->match[m];
            if (rr->origin != CSS_ORIGIN_UA) continue;
            const struct crule* r = &rr->sh->rules[rr->rule];
            if (r->pseudo != pe) continue;
            for (int k = 0; k < r->ndecl; k++) {
                const struct cdecl* d = &rr->sh->decls[r->decl + k];
                if (d->important) APPLY(d, rr->sh);
            }
        }
    }
    #undef APPLY
}

// ---- presentational hints --------------------------------------------------------------

static void hint(struct wstyleset* ss, const char* prop, const char* val, int vl) {
    if (vl < 0) vl = (int)strlen(val);
    cparse_value(&ss->hints, prop, (int)strlen(prop), val, vl, 0);
}

// "100" -> "100px", "50%" -> "50%"
static int dim_attr(const char* v, int vl, char* out, int cap) {
    int i = 0;
    while (i < vl && w_isspace((unsigned char)v[i])) i++;
    int st = i;
    while (i < vl && (w_isdigit((unsigned char)v[i]) || v[i] == '.')) i++;
    if (i == st || i - st > 12) return 0;
    int n = i - st;
    memcpy(out, v + st, n);
    if (i < vl && v[i] == '%') out[n++] = '%';
    else { out[n++] = 'p'; out[n++] = 'x'; }
    out[n] = 0;
    (void)cap;
    return n;
}

static int table_ancestor(const struct wdom* d, int el) {
    for (int p = d->n[el].parent; p >= 0 && d->n[p].type == WN_ELEM; p = d->n[p].parent)
        if (wdom_is(d, p, T_table)) return p;
    return -1;
}

static void gen_hints(struct wstyleset* ss, int el, int* first, int* count) {
    struct wdom* d = ss->d;
    *first = ss->hints.ndecl;
    const struct wnode* n = &d->n[el];
    if (n->ns != NS_HTML) {
        // SVG presentation attributes
        int vl; const char* v;
        if ((v = wdom_attr(d, el, A_fill, &vl))) hint(ss, "fill", v, vl);
        if ((v = wdom_attr(d, el, A_stroke, &vl))) hint(ss, "stroke", v, vl);
        if ((v = wdom_attr(d, el, A_stroke_width, &vl))) hint(ss, "stroke-width", v, vl);
        if (n->tag == T_svg) {
            char b[32];
            if ((v = wdom_attr(d, el, A_width, &vl)) && dim_attr(v, vl, b, 32)) hint(ss, "width", b, -1);
            if ((v = wdom_attr(d, el, A_height, &vl)) && dim_attr(v, vl, b, 32)) hint(ss, "height", b, -1);
        }
        *count = ss->hints.ndecl - *first;
        return;
    }
    int t = n->tag;
    int vl;
    const char* v;
    char b[64];
    // scripting on: <noscript> holds raw text and is never rendered
    if (t == T_noscript && d->scripting) hint(ss, "display", "none", 4);
    if ((v = wdom_attr(d, el, A_bgcolor, &vl)) && (t == T_body || t == T_table || t == T_td ||
        t == T_th || t == T_tr || t == T_tbody || t == T_thead || t == T_tfoot)) {
        uint32_t col; int cur;
        if (cv_color(v, vl, &col, &cur)) hint(ss, "background-color", v, vl);
        else if (vl == 6 && w_ishex((unsigned char)v[0])) { // legacy "ffffff"
            b[0] = '#'; memcpy(b + 1, v, 6); b[7] = 0;
            hint(ss, "background-color", b, 7);
        }
    }
    if (t == T_body) {
        if ((v = wdom_attr(d, el, A_text, &vl))) hint(ss, "color", v, vl);
        if ((v = wdom_attr(d, el, A_background, &vl))) {
            char u[300]; int ul = 0;
            u[ul++] = 'u'; u[ul++] = 'r'; u[ul++] = 'l'; u[ul++] = '(';
            for (int i = 0; i < vl && ul < 296; i++) u[ul++] = v[i];
            u[ul++] = ')';
            hint(ss, "background-image", u, ul);
        }
    }
    if (t == T_img || t == T_table || t == T_td || t == T_th || t == T_iframe || t == T_video ||
        t == T_canvas || t == T_object || t == T_embed || t == T_col || t == T_hr || t == T_input ||
        t == T_tr || t == T_svg) {
        if (t != T_canvas && (v = wdom_attr(d, el, A_width, &vl)) && dim_attr(v, vl, b, 64) && !(t == T_tr))     // a canvas's size attributes are its intrinsic size, not a CSS size
            hint(ss, "width", b, -1);
        if (t != T_canvas && (v = wdom_attr(d, el, A_height, &vl)) && dim_attr(v, vl, b, 64) && t != T_col)
            hint(ss, "height", b, -1);
    }
    if ((v = wdom_attr(d, el, A_align, &vl))) {
        if (t == T_img || t == T_table || t == T_iframe || t == T_object || t == T_embed) {
            if (w_ieq(v, vl, "left")) hint(ss, "float", "left", 4);
            else if (w_ieq(v, vl, "right")) hint(ss, "float", "right", 5);
            else if (w_ieq(v, vl, "center") && t == T_table) {
                hint(ss, "margin-left", "auto", 4); hint(ss, "margin-right", "auto", 4);
            } else if (w_ieq(v, vl, "middle") || w_ieq(v, vl, "absmiddle")) hint(ss, "vertical-align", "middle", 6);
            else if (w_ieq(v, vl, "top")) hint(ss, "vertical-align", "top", 3);
            else if (w_ieq(v, vl, "bottom")) hint(ss, "vertical-align", "bottom", 6);
        } else if (t == T_hr) {
            if (w_ieq(v, vl, "left")) { hint(ss, "margin-left", "0", 1); hint(ss, "margin-right", "auto", 4); }
            else if (w_ieq(v, vl, "right")) { hint(ss, "margin-left", "auto", 4); hint(ss, "margin-right", "0", 1); }
        } else if (t == T_caption) {
            // align=bottom on caption
            if (w_ieq(v, vl, "bottom")) hint(ss, "caption-side", "bottom", 6);
        } else {
            if (w_ieq(v, vl, "center") || w_ieq(v, vl, "middle")) hint(ss, "text-align", "-webkit-center", 14);
            else if (w_ieq(v, vl, "left")) hint(ss, "text-align", "left", 4);
            else if (w_ieq(v, vl, "right")) hint(ss, "text-align", "right", 5);
            else if (w_ieq(v, vl, "justify")) hint(ss, "text-align", "justify", 7);
        }
    }
    if ((v = wdom_attr(d, el, A_valign, &vl)) && (t == T_td || t == T_th || t == T_tr ||
        t == T_tbody || t == T_thead || t == T_tfoot || t == T_col)) {
        if (w_ieq(v, vl, "top") || w_ieq(v, vl, "middle") || w_ieq(v, vl, "bottom") || w_ieq(v, vl, "baseline"))
            hint(ss, "vertical-align", v, vl);
    }
    if ((t == T_td || t == T_th) && wdom_has_attr(d, el, A_nowrap)) hint(ss, "white-space", "nowrap", 6);
    if (t == T_table) {
        if ((v = wdom_attr(d, el, A_cellspacing, &vl)) && dim_attr(v, vl, b, 64)) hint(ss, "border-spacing", b, -1);
        if ((v = wdom_attr(d, el, A_border, &vl))) {
            int bw = 0;
            for (int i = 0; i < vl && w_isdigit((unsigned char)v[i]); i++) bw = bw * 10 + (v[i] - '0');
            if (vl == 0) bw = 1;
            if (bw > 0) {
                int o = 0;
                o += (bw >= 10 ? 2 : 1);
                char bb[40];
                int k = 0;
                if (bw >= 10) bb[k++] = (char)('0' + bw / 10 % 10);
                bb[k++] = (char)('0' + bw % 10);
                memcpy(bb + k, "px outset gray", 14); k += 14;
                hint(ss, "border", bb, k);
            }
        }
    }
    if (t == T_td || t == T_th) {
        int tb = table_ancestor(d, el);
        if (tb >= 0) {
            if ((v = wdom_attr(d, tb, A_cellpadding, &vl)) && dim_attr(v, vl, b, 64)) hint(ss, "padding", b, -1);
            if ((v = wdom_attr(d, tb, A_border, &vl))) {
                int bw = 0;
                for (int i = 0; i < vl && w_isdigit((unsigned char)v[i]); i++) bw = bw * 10 + (v[i] - '0');
                if (vl == 0 || bw > 0) hint(ss, "border", "1px inset gray", 14);
            }
        }
    }
    if (t == T_img || t == T_object) {
        if ((v = wdom_attr(d, el, A_border, &vl)) && dim_attr(v, vl, b, 64)) {
            hint(ss, "border-width", b, -1);
            hint(ss, "border-style", "solid", 5);
        }
    }
    if (t == T_font) {
        if ((v = wdom_attr(d, el, A_color, &vl))) hint(ss, "color", v, vl);
        if ((v = wdom_attr(d, el, A_face, &vl))) hint(ss, "font-family", v, vl);
        if ((v = wdom_attr(d, el, A_size, &vl)) && vl > 0) {
            int rel = 0, k = 0, num = 0;
            if (v[0] == '+') { rel = 1; k = 1; } else if (v[0] == '-') { rel = -1; k = 1; }
            while (k < vl && w_isdigit((unsigned char)v[k])) num = num * 10 + (v[k++] - '0');
            int sz = rel == 0 ? num : 3 + rel * num;
            if (sz < 1) sz = 1;
            if (sz > 7) sz = 7;
            static const char* const FS[8] = { "", "x-small", "small", "medium", "large", "x-large", "xx-large", "xxx-large" };
            hint(ss, "font-size", FS[sz], -1);
        }
    }
    if (t == T_hr) {
        if ((v = wdom_attr(d, el, A_size, &vl)) && dim_attr(v, vl, b, 64)) hint(ss, "height", b, -1);
        if ((v = wdom_attr(d, el, A_color, &vl))) { hint(ss, "background-color", v, vl); hint(ss, "border-color", v, vl); }
        if (wdom_has_attr(d, el, A_noshade)) hint(ss, "border-style", "solid", 5);
    }
    if ((t == T_ol || t == T_ul || t == T_li) && (v = wdom_attr(d, el, A_type, &vl)) && vl > 0) {
        const char* ty = 0;
        if (vl == 1) {
            switch (v[0]) {
            case '1': ty = "decimal"; break;
            case 'a': ty = "lower-alpha"; break;
            case 'A': ty = "upper-alpha"; break;
            case 'i': ty = "lower-roman"; break;
            case 'I': ty = "upper-roman"; break;
            }
        } else if (w_ieq(v, vl, "disc") || w_ieq(v, vl, "circle") || w_ieq(v, vl, "square") ||
                   w_ieq(v, vl, "none")) ty = 0, hint(ss, "list-style-type", v, vl);
        if (ty) hint(ss, "list-style-type", ty, -1);
    }
    if ((t == T_div || t == T_p || t == T_h1 || t == T_h2 || t == T_h3 || t == T_h4 ||
         t == T_h5 || t == T_h6) && 0) { /* align handled above */ }
    if (t == T_iframe && (v = wdom_attr(d, el, (int)watom_find(&d->atoms, "frameborder", 11), &vl)) &&
        vl == 1 && v[0] == '0')
        hint(ss, "border-style", "none", 4);
    if (t == T_textarea || t == T_select || t == T_input) {
        // size/cols/rows are used by the layout directly
    }
    *count = ss->hints.ndecl - *first;
}

// ---- compute -------------------------------------------------------------------------

static int inherited_prop(int p) {
    switch (p) {
    case P_VISIBILITY: case P_COLOR: case P_FONT_FAMILY: case P_FONT_SIZE: case P_FONT_WEIGHT:
    case P_FONT_STYLE: case P_FONT_VARIANT: case P_LINE_HEIGHT: case P_TEXT_ALIGN: case P_TEXT_ALIGN_LAST: case P_TAB_SIZE:
    case P_TEXT_TRANSFORM: case P_TEXT_INDENT: case P_LETTER_SPACING: case P_WORD_SPACING:
    case P_WHITE_SPACE: case P_WORD_BREAK: case P_OVERFLOW_WRAP: case P_DIRECTION: case P_LINE_BREAK: case P_HYPHENS: case P_WST: case P_WM: case P_TOR: case P_TW: case P_TWM: case P_TWS:
    case P_EMPH_STYLE: case P_EMPH_POS: case P_EMPH: case P_RUBY_POS: case P_UBIDI:
    case P_LIST_STYLE_TYPE: case P_LIST_STYLE_POSITION: case P_BORDER_COLLAPSE:
    case P_BORDER_SPACING: case P_CAPTION_SIDE: case P_CURSOR: case P_POINTER_EVENTS:
    case P_FILL: case P_STROKE: case P_STROKE_WIDTH:
        return 1;
    }
    return 0;
}

// copy one property's computed value from src into dst
static void copy_prop(struct wstyle* dst, const struct wstyle* src, int p) {
    switch (p) {
    case P_DISPLAY: dst->display = src->display; dst->webkit_box = src->webkit_box; break;
    case P_POSITION: dst->position = src->position; break;
    case P_FLOAT: dst->float_ = src->float_; break;
    case P_CLEAR: dst->clear = src->clear; break;
    case P_BOX_SIZING: dst->box_sizing = src->box_sizing; break;
    case P_VISIBILITY: dst->visibility = src->visibility; break;
    case P_OVERFLOW_X: dst->overflow_x = src->overflow_x; break;
    case P_OVERFLOW_Y: dst->overflow_y = src->overflow_y; break;
    case P_Z_INDEX: dst->z_index = src->z_index; dst->z_auto = src->z_auto; break;
    case P_OPACITY: dst->opacity = src->opacity; break;
    case P_WIDTH: dst->width = src->width; break;
    case P_HEIGHT: dst->height = src->height; break;
    case P_MIN_WIDTH: dst->min_w = src->min_w; break;
    case P_MIN_HEIGHT: dst->min_h = src->min_h; break;
    case P_MAX_WIDTH: dst->max_w = src->max_w; break;
    case P_MAX_HEIGHT: dst->max_h = src->max_h; break;
    case P_MARGIN_TOP: case P_MARGIN_RIGHT: case P_MARGIN_BOTTOM: case P_MARGIN_LEFT:
        dst->margin[p - P_MARGIN_TOP] = src->margin[p - P_MARGIN_TOP]; break;
    case P_PADDING_TOP: case P_PADDING_RIGHT: case P_PADDING_BOTTOM: case P_PADDING_LEFT:
        dst->padding[p - P_PADDING_TOP] = src->padding[p - P_PADDING_TOP]; break;
    case P_TOP: case P_RIGHT: case P_BOTTOM: case P_LEFT:
        dst->inset[p - P_TOP] = src->inset[p - P_TOP]; break;
    case P_BTW: case P_BRW: case P_BBW: case P_BLW: dst->bw[p - P_BTW] = src->bw[p - P_BTW]; break;
    case P_BTS: case P_BRS: case P_BBS: case P_BLS: dst->bs[p - P_BTS] = src->bs[p - P_BTS]; break;
    case P_BTC: case P_BRC: case P_BBC: case P_BLC: dst->bc[p - P_BTC] = src->bc[p - P_BTC]; break;
    case P_RTL: case P_RTR: case P_RBR: case P_RBL: dst->radius[p - P_RTL] = src->radius[p - P_RTL]; break;
    case P_COLOR: dst->color = src->color; break;
    case P_BG_COLOR: dst->bg_color = src->bg_color; break;
    case P_BG_IMAGE: dst->bg_image = src->bg_image; dst->bg_image_len = src->bg_image_len; dst->bg_grad = src->bg_grad; break;
    case P_BG_REPEAT: dst->bg_repeat = src->bg_repeat; break;
    case P_BG_ORIGIN: dst->bg_origin = src->bg_origin; break;
    case P_BG_CLIP: dst->bg_clip = src->bg_clip; break;
    case P_BG_SIZE: dst->bg_size_kind = src->bg_size_kind; dst->bg_size[0] = src->bg_size[0]; dst->bg_size[1] = src->bg_size[1]; break;
    case P_BG_POS_X: dst->bg_pos[0] = src->bg_pos[0]; break;
    case P_BG_POS_Y: dst->bg_pos[1] = src->bg_pos[1]; break;
    case P_FONT_FAMILY: dst->font_family = src->font_family; dst->webfont = src->webfont; break;
    case P_FONT_SIZE: dst->font_size = src->font_size; dst->fs_default = src->fs_default; break;
    case P_FONT_WEIGHT: dst->font_weight = src->font_weight; break;
    case P_FONT_STYLE: dst->font_style = src->font_style; break;
    case P_FONT_VARIANT: dst->font_small_caps = src->font_small_caps; break;
    case P_LINE_HEIGHT: dst->line_height = src->line_height; dst->lh_factor = src->lh_factor; dst->lh_normal = src->lh_normal; break;
    case P_TEXT_ALIGN: dst->text_align = src->text_align; break;
    case P_TEXT_ALIGN_LAST: dst->text_align_last = src->text_align_last; break;
    case P_TAB_SIZE: dst->tab_size = src->tab_size; break;
    case P_MULTICOL: dst->multicol = src->multicol; break;
    case P_OCM: dst->ocm_box = src->ocm_box; dst->ocm_len = src->ocm_len; break;
    case P_DECO_LINE: dst->deco_line = src->deco_line; break;
    case P_DECO_COLOR: dst->deco_color = src->deco_color; break;
    case P_DECO_STYLE: dst->deco_style = src->deco_style; break;
    case P_TEXT_TRANSFORM: dst->text_transform = src->text_transform; break;
    case P_TEXT_INDENT: dst->text_indent = src->text_indent; break;
    case P_CLIP_TOP: case P_CLIP_RIGHT: case P_CLIP_BOTTOM: case P_CLIP_LEFT:
        dst->clip[p - P_CLIP_TOP] = src->clip[p - P_CLIP_TOP];
        dst->clip_auto[p - P_CLIP_TOP] = src->clip_auto[p - P_CLIP_TOP]; break;
    case P_TEXT_OVERFLOW: dst->text_overflow_ellipsis = src->text_overflow_ellipsis; dst->text_overflow_str = src->text_overflow_str; dst->text_overflow_len = src->text_overflow_len; break;
    case P_LETTER_SPACING: dst->letter_spacing = src->letter_spacing; break;
    case P_WORD_SPACING: dst->word_spacing = src->word_spacing; break;
    case P_WHITE_SPACE: dst->white_space = src->white_space; break;
    case P_WORD_BREAK: dst->word_break = src->word_break; break;
    case P_LINE_BREAK: dst->line_break = src->line_break; break;
    case P_HYPHENS: dst->hyphens = src->hyphens; break;
    case P_WST: dst->wst = src->wst; break;
    case P_BI_SRC: dst->bi_src = src->bi_src; dst->bi_src_len = src->bi_src_len; dst->bi_grad = src->bi_grad; break;
    case P_BI_SLICE: memcpy(dst->bi_slice, src->bi_slice, sizeof dst->bi_slice); dst->bi_fill = src->bi_fill; break;
    case P_BI_WIDTH: memcpy(dst->bi_width, src->bi_width, sizeof dst->bi_width); break;
    case P_BI_OUTSET: memcpy(dst->bi_outset, src->bi_outset, sizeof dst->bi_outset); break;
    case P_BI_REPEAT: dst->bi_rep[0] = src->bi_rep[0]; dst->bi_rep[1] = src->bi_rep[1]; break;
    case P_WM: dst->wmode = src->wmode; break;
    case P_TW: case P_TWM: case P_TWS: dst->tw_nowrap = src->tw_nowrap; dst->tw_balance = src->tw_balance; break;
    case P_BG_ATTACH: dst->bg_attach = src->bg_attach; break;
    case P_TOR: dst->tor = src->tor; break;
    case P_LINE_CLAMP: dst->line_clamp = src->line_clamp; dst->clamp_webkit = src->clamp_webkit; dst->clamp_ell = src->clamp_ell; dst->clamp_ell_str = src->clamp_ell_str; dst->clamp_ell_len = src->clamp_ell_len; break;
    case P_EMPH_STYLE: dst->emph_cp = src->emph_cp; break;
    case P_EMPH_POS: case P_EMPH: dst->emph_under = src->emph_under; dst->emph_left = src->emph_left; break;
    case P_RUBY_POS: dst->ruby_under = src->ruby_under; dst->ruby_left = src->ruby_left; break;
    case P_UBIDI: dst->ubidi = src->ubidi; break;
    case P_WEBKIT_ORIENT: dst->webkit_orient_v = src->webkit_orient_v; break;
    case P_OVERFLOW_WRAP: dst->overflow_wrap = src->overflow_wrap; break;
    case P_VERTICAL_ALIGN: dst->vertical_align = src->vertical_align; dst->va_len = src->va_len; break;
    case P_DIRECTION: dst->direction_rtl = src->direction_rtl; break;
    case P_LIST_STYLE_TYPE: dst->list_style_type = src->list_style_type; dst->list_marker = src->list_marker; dst->cstyle_idx = src->cstyle_idx; break;
    case P_LIST_STYLE_POSITION: dst->list_style_inside = src->list_style_inside; break;
    case P_FLEX_DIRECTION: dst->flex_direction = src->flex_direction; break;
    case P_FLEX_WRAP: dst->flex_wrap = src->flex_wrap; break;
    case P_JUSTIFY_CONTENT: dst->justify_content = src->justify_content; break;
    case P_ALIGN_ITEMS: dst->align_items = src->align_items; break;
    case P_ALIGN_SELF: dst->align_self = src->align_self; break;
    case P_ALIGN_CONTENT: dst->align_content = src->align_content; break;
    case P_JUSTIFY_ITEMS: dst->justify_items = src->justify_items; break;
    case P_JUSTIFY_SELF: dst->justify_self = src->justify_self; break;
    case P_FLEX_GROW: dst->flex_grow = src->flex_grow; break;
    case P_FLEX_SHRINK: dst->flex_shrink = src->flex_shrink; break;
    case P_FLEX_BASIS: dst->flex_basis = src->flex_basis; break;
    case P_ORDER: dst->order = src->order; break;
    case P_ROW_GAP: dst->row_gap = src->row_gap; break;
    case P_COLUMN_GAP: dst->column_gap = src->column_gap; break;
    case P_FIT_TOL: dst->fit_tol = src->fit_tol; dst->fit_tol_set = src->fit_tol_set; break;
    case P_GRID_LANES_PACK: dst->grid_auto_flow_dense = src->grid_auto_flow_dense; break;
    case P_GRID_TEMPLATE_COLUMNS: dst->grid_cols = src->grid_cols; dst->grid_cols_len = src->grid_cols_len; break;
    case P_GRID_TEMPLATE_ROWS: dst->grid_rows = src->grid_rows; dst->grid_rows_len = src->grid_rows_len; break;
    case P_GRID_TEMPLATE_AREAS: dst->grid_areas = src->grid_areas; dst->grid_areas_len = src->grid_areas_len; break;
    case P_GRID_AUTO_FLOW: dst->grid_auto_flow_col = src->grid_auto_flow_col; dst->grid_auto_flow_dense = src->grid_auto_flow_dense; break;
    case P_GRID_AUTO_COLUMNS: dst->grid_auto_cols = src->grid_auto_cols; dst->grid_auto_cols_len = src->grid_auto_cols_len; break;
    case P_GRID_AUTO_ROWS: dst->grid_auto_rows = src->grid_auto_rows; dst->grid_auto_rows_len = src->grid_auto_rows_len; break;
    case P_GRID_LANES_DIR: dst->lanes_dir = src->lanes_dir; dst->lanes_dir_len = src->lanes_dir_len; break;
    case P_GRID_COLUMN_START: dst->gc_start = src->gc_start; break;
    case P_GRID_COLUMN_END: dst->gc_end = src->gc_end; break;
    case P_GRID_ROW_START: dst->gr_start = src->gr_start; dst->grid_area_name = src->grid_area_name; dst->grid_area_name_len = src->grid_area_name_len; break;
    case P_GRID_ROW_END: dst->gr_end = src->gr_end; break;
    case P_BORDER_COLLAPSE: dst->border_collapse = src->border_collapse; break;
    case P_BORDER_SPACING: dst->border_spacing_h = src->border_spacing_h; dst->border_spacing_v = src->border_spacing_v; break;
    case P_TABLE_LAYOUT: dst->table_layout_fixed = src->table_layout_fixed; break;
    case P_CAPTION_SIDE: dst->caption_bottom = src->caption_bottom; break;
    case P_CONTENT: dst->content = src->content; dst->content_len = src->content_len; break;
    case P_CTR_RESET: dst->ctr_reset = src->ctr_reset; dst->ctr_reset_len = src->ctr_reset_len; break;
    case P_CTR_INC: dst->ctr_inc = src->ctr_inc; dst->ctr_inc_len = src->ctr_inc_len; break;
    case P_CTR_SET: dst->ctr_set = src->ctr_set; dst->ctr_set_len = src->ctr_set_len; break;
    case P_BOX_SHADOW:
        dst->has_shadow = src->has_shadow; dst->shadow_x = src->shadow_x; dst->shadow_y = src->shadow_y;
        dst->shadow_blur = src->shadow_blur; dst->shadow_spread = src->shadow_spread;
        dst->shadow_color = src->shadow_color; dst->shadow_inset = src->shadow_inset; break;
    case P_TRANSFORM: dst->translate_x = src->translate_x; dst->translate_y = src->translate_y; dst->scale_x = src->scale_x; dst->scale_y = src->scale_y;
        dst->tf_a = src->tf_a; dst->tf_b = src->tf_b; dst->tf_c = src->tf_c; dst->tf_d = src->tf_d; dst->tf_e = src->tf_e; dst->tf_f = src->tf_f;
        dst->tf3d = src->tf3d;
        dst->tf_gen = src->tf_gen; dst->tf_decl = src->tf_decl; break;
    case P_TFO: dst->tfo_x = src->tfo_x; dst->tfo_y = src->tfo_y; dst->tfo_z = src->tfo_z; dst->tfo_decl = src->tfo_decl; break;
    case P_PERSP: dst->tf_persp = src->tf_persp; break;
    case P_PERSP_ORIGIN: dst->persp_x = src->persp_x; dst->persp_y = src->persp_y; break;
    case P_TSTYLE: dst->tf_pstyle = src->tf_pstyle; break;
    case P_BACKFACE: dst->tf_backface = src->tf_backface; break;
    case P_ANIM: case P_ANIM_NAME: case P_ANIM_DUR: case P_ANIM_DELAY: case P_ANIM_ITER:
        dst->anim_name = src->anim_name; dst->anim_iter = src->anim_iter;
        dst->anim_dur = src->anim_dur; dst->anim_delay = src->anim_delay; break;
    case P_TBOX: dst->tbox = src->tbox; break;
    case P_SCALE: dst->scale_x = src->scale_x; dst->scale_y = src->scale_y; break;
    case P_ASPECT_RATIO: dst->aspect_ratio = src->aspect_ratio; break;
    case P_OBJECT_FIT: dst->object_fit = src->object_fit; break;
    case P_CONTAIN: dst->contain = src->contain; break;
    case P_CIS_W: dst->cis_w = src->cis_w; break;
    case P_CIS_H: dst->cis_h = src->cis_h; break;
    case P_OBJECT_POS: dst->object_pos[0] = src->object_pos[0]; dst->object_pos[1] = src->object_pos[1]; break;
    case P_POINTER_EVENTS: dst->pointer_events_none = src->pointer_events_none; break;
    case P_CURSOR: dst->cursor_pointer = src->cursor_pointer; break;
    case P_OUTLINE_WIDTH: dst->outline_width = src->outline_width; break;
    case P_OUTLINE_STYLE: dst->outline_style = src->outline_style; break;
    case P_OUTLINE_COLOR: dst->outline_color = src->outline_color; break;
    case P_FILL: dst->fill = src->fill; dst->fill_none = src->fill_none; break;
    case P_STROKE: dst->stroke = src->stroke; dst->stroke_none = src->stroke_none; break;
    case P_STROKE_WIDTH: dst->stroke_width = src->stroke_width; break;
    case P_MASK: dst->has_mask = src->has_mask; break;
    }
}

static const int32_t FS_KW[] = { 0, 9, 10, 13, 16, 18, 24, 32, 48 };

static void compute_font_size(struct cctx* c, const struct cdecl* d) {
    struct wstyle* s = c->s;
    int32_t pfs = c->parent->font_size;
    s->fs_default = 0;
    if (d->kind == VK_KW) {
        int k = d->a;
        if (k >= 1 && k <= 8) {
            s->font_size = PX(FS_KW[k]);
            if (k == 4) s->fs_default = 1;
        } else if (k == 9) s->font_size = w_muldiv(pfs, 1000, 1200);
        else if (k == 10) s->font_size = w_muldiv(pfs, 1200, 1000);
        return;
    }
    if (d->kind == VK_LEN) {
        if (d->unit == U_EM) s->font_size = w_muldiv(d->a, pfs, 1000);
        else if (d->unit == U_EX) s->font_size = w_muldiv(d->a, pfs / 2, 1000);
        else if (d->unit == U_CH) s->font_size = w_muldiv(d->a, pfs * 572 / 1000, 1000);
        else s->font_size = unit_lu(c, d->a, d->unit, pfs);
    } else if (d->kind == VK_PCT) {
        s->font_size = w_muldiv(pfs, d->a, 100000);
    } else if (d->kind == VK_CALC) {
        struct wlen w;
        if (calc_eval(c, c->sh->pool.p + d->raw, (int)d->rawlen, pfs, &w, 0))
            s->font_size = w.px + w_muldiv(pfs, w.pct, 10000);
    }
    if (s->font_size < 0) s->font_size = 0;
}

// Apply one longhand decl (after var substitution) to the style.
static void apply_decl(struct cctx* c, int p, const struct cdecl* d) {
    struct wstyle* s = c->s;
    int32_t fs = s->font_size;
    struct wlen w;
    int len;
    const char* raw;
    if (d->kind == VK_KW && d->a >= KW_INHERIT) {
        int k = d->a;
        if (k == KW_INHERIT || (k == KW_UNSET && inherited_prop(p)) || (k == KW_REVERT && inherited_prop(p)))
            copy_prop(s, c->parent, p);
        else copy_prop(s, &initial, p);
        return;
    }
    switch (p) {
    case P_DISPLAY: if (d->kind == VK_KW) { s->display = (uint8_t)(d->a & 0xFF); s->webkit_box = (uint8_t)((d->a >> 8) & 1); } break;
    case P_POSITION: if (d->kind == VK_KW) s->position = (uint8_t)d->a; break;
    case P_FLOAT: if (d->kind == VK_KW) s->float_ = d->a == FL_LSTART ? (s->direction_rtl ? FL_RIGHT : FL_LEFT) : d->a == FL_LEND ? (s->direction_rtl ? FL_LEFT : FL_RIGHT) : (uint8_t)d->a; break;
    case P_CLEAR: if (d->kind == VK_KW) s->clear = d->a == CLR_LSTART ? (s->direction_rtl ? CLR_RIGHT : CLR_LEFT) : d->a == CLR_LEND ? (s->direction_rtl ? CLR_LEFT : CLR_RIGHT) : (uint8_t)d->a; break;
    case P_MARGIN_TRIM: {
        raw = draw_of(c, d, &len);
        int bits = 0, pos = 0;
        while (pos < len) {
            while (pos < len && w_isspace((unsigned char)raw[pos])) pos++;
            int st = pos;
            while (pos < len && !w_isspace((unsigned char)raw[pos])) pos++;
            int tl = pos - st;
            if (!tl) break;
            if (w_ieq(raw + st, tl, "none")) bits = 0;
            else if (w_ieq(raw + st, tl, "block")) bits |= MT_BLOCK_START | MT_BLOCK_END;
            else if (w_ieq(raw + st, tl, "inline")) bits |= MT_INLINE_START | MT_INLINE_END;
            else if (w_ieq(raw + st, tl, "block-start")) bits |= MT_BLOCK_START;
            else if (w_ieq(raw + st, tl, "block-end")) bits |= MT_BLOCK_END;
            else if (w_ieq(raw + st, tl, "inline-start")) bits |= MT_INLINE_START;
            else if (w_ieq(raw + st, tl, "inline-end")) bits |= MT_INLINE_END;
        }
        s->margin_trim = (uint8_t)bits;
        break;
    }
    case P_BOX_SIZING: if (d->kind == VK_KW) s->box_sizing = (uint8_t)d->a; break;
    case P_VISIBILITY: if (d->kind == VK_KW) s->visibility = (uint8_t)d->a; break;
    case P_OVERFLOW_X: if (d->kind == VK_KW) s->overflow_x = (uint8_t)d->a; break;
    case P_OVERFLOW_Y: if (d->kind == VK_KW) s->overflow_y = (uint8_t)d->a; break;
    case P_Z_INDEX:
        if (d->kind == VK_AUTO) { s->z_auto = 1; s->z_index = 0; }
        else if (d->kind == VK_NUM) { s->z_auto = 0; s->z_index = d->a / 1000; }
        break;
    case P_OPACITY:
        if (d->kind == VK_NUM) s->opacity = (uint8_t)W_CLAMP((d->a * 255 + 500) / 1000, 0, 255);
        break;
    case P_WIDTH: if (dlen(c, d, fs, &w)) s->width = w; break;
    case P_HEIGHT: if (dlen(c, d, fs, &w)) s->height = w; break;
    case P_MIN_WIDTH: if (dlen(c, d, fs, &w)) s->min_w = w; break;
    case P_MIN_HEIGHT: if (dlen(c, d, fs, &w)) s->min_h = w; break;
    case P_MAX_WIDTH: if (dlen(c, d, fs, &w)) s->max_w = w; break;
    case P_MAX_HEIGHT: if (dlen(c, d, fs, &w)) s->max_h = w; break;
    case P_MARGIN_TOP: case P_MARGIN_RIGHT: case P_MARGIN_BOTTOM: case P_MARGIN_LEFT:
        if (dlen(c, d, fs, &w)) s->margin[p - P_MARGIN_TOP] = w;
        break;
    case P_PADDING_TOP: case P_PADDING_RIGHT: case P_PADDING_BOTTOM: case P_PADDING_LEFT:
        if (dlen(c, d, fs, &w) && w.t == WL_LEN) s->padding[p - P_PADDING_TOP] = w;
        break;
    case P_TOP: case P_RIGHT: case P_BOTTOM: case P_LEFT:
        if (dlen(c, d, fs, &w)) s->inset[p - P_TOP] = w;
        break;
    case P_BTW: case P_BRW: case P_BBW: case P_BLW:
        if (dlen(c, d, fs, &w) && w.t == WL_LEN) {
            int32_t v = w.px;
            // widths snap to device pixels (>= 1px when non-zero)
            if (v > 0 && v < LU) v = LU;
            else v = (v + LU / 2) & ~(LU - 1);
            s->bw[p - P_BTW] = v;
        }
        break;
    case P_BTS: case P_BRS: case P_BBS: case P_BLS:
        if (d->kind == VK_KW) s->bs[p - P_BTS] = (uint8_t)d->a;
        break;
    case P_BTC: case P_BRC: case P_BBC: case P_BLC:
        if (d->kind == VK_COLOR) s->bc[p - P_BTC] = d->b ? CUR_COLOR : (uint32_t)d->a;
        break;
    case P_RTL: case P_RTR: case P_RBR: case P_RBL:
        if (dlen(c, d, fs, &w) && w.t == WL_LEN) s->radius[p - P_RTL] = w;
        break;
    case P_COLOR:
        if (d->kind == VK_COLOR) s->color = d->b ? c->parent->color : (uint32_t)d->a;
        break;
    case P_BG_COLOR:
        if (d->kind == VK_COLOR) s->bg_color = d->b ? CUR_COLOR : (uint32_t)d->a;
        break;
    case P_BG_IMAGE: raw = draw_of(c, d, &len); bg_image(c, raw, len); break;
    case P_BG_REPEAT: if (d->kind == VK_KW) s->bg_repeat = (uint8_t)d->a; break;
    case P_BG_ORIGIN: if (d->kind == VK_KW) s->bg_origin = (uint8_t)d->a; break;
    case P_BG_CLIP: if (d->kind == VK_KW) s->bg_clip = (uint8_t)d->a; break;
    case P_BG_SIZE: raw = draw_of(c, d, &len); bg_size(c, raw, len); break;
    case P_BG_POS_X: {
        raw = draw_of(c, d, &len);
        // "background-position: x y" arrives here as one raw value
        struct wlen pp[2];
        if (position_parse(c, raw, len, pp)) { c->s->bg_pos[0] = pp[0]; c->s->bg_pos[1] = pp[1]; }
        else {
            if (len && (w_ieq(raw, len, "top") || w_ieq(raw, len, "bottom"))) {
                bg_pos_one(c, "center", 6, 0); bg_pos_one(c, raw, len, 1);
            } else {
                bg_pos_one(c, raw, len, 0);
                // a single value leaves the second component as center
                // (background-position: -0% = x:0%, y:center — CSS2/backgrounds 100/102/030...)
                if (w_ieq(raw, len, "left") || w_ieq(raw, len, "right") || w_ieq(raw, len, "center"))
                    bg_pos_one(c, "center", 6, 1);
                else { struct wlen* o = &c->s->bg_pos[1]; o->px = 0; o->pct = 5000; o->t = WL_LEN; }
            }
        }
        break;
    }
    case P_BG_POS_Y: raw = draw_of(c, d, &len); bg_pos_one(c, raw, len, 1); break;
    case P_FONT_FAMILY: {
        raw = draw_of(c, d, &len);
        int gf, wf;
        family_scan(raw, len, &gf, &wf);
        if (wf > 0) s->webfont = (uint16_t)wf;
        if (gf >= 0) s->font_family = (uint8_t)gf;
        break;
    }
    case P_FONT_SIZE: break; // computed earlier
    case P_FONT_WEIGHT:
        if (d->kind == VK_KW) {
            int v = d->a;
            int pw = c->parent->font_weight;
            if (v == -2) v = pw < 350 ? 400 : pw < 550 ? 700 : 900;
            else if (v == -3) v = pw < 550 ? 100 : pw < 750 ? 400 : 700;
            s->font_weight = (uint16_t)v;
        }
        break;
    case P_FONT_STYLE: if (d->kind == VK_KW) s->font_style = (uint8_t)d->a; break;
    case P_FONT_VARIANT: if (d->kind == VK_KW) s->font_small_caps = (uint8_t)d->a; break;
    case P_LINE_HEIGHT:
        if (d->kind == VK_KW && d->a == 0) { s->line_height = 0; s->lh_factor = 0; s->lh_normal = 1; }
        else if (d->kind == VK_NUM) { s->lh_factor = d->a; s->line_height = w_muldiv(fs, d->a, 1000); s->lh_normal = 0; }
        else if (dlen(c, d, fs, &w) && w.t == WL_LEN) {
            s->lh_factor = 0;
            s->line_height = w.px + w_muldiv(fs, w.pct, 10000);
            s->lh_normal = 0;
        }
        break;
    case P_TEXT_ALIGN:
        if (d->kind == VK_KW) {
            if (d->a == 100) {           // match-parent: the parent's alignment with start / end taken against the PARENT's direction
                int pa = c->parent->text_align;
                if (pa == TA_START) pa = c->parent->direction_rtl ? TA_RIGHT : TA_LEFT;
                else if (pa == TA_END) pa = c->parent->direction_rtl ? TA_LEFT : TA_RIGHT;
                s->text_align = (uint8_t)pa;
            } else s->text_align = (uint8_t)d->a;
        }
        break;
    case P_TEXT_ALIGN_LAST:
        if (d->kind == VK_KW) {
            if (d->a == 100) {
                int pa = c->parent->text_align_last ? c->parent->text_align_last - 1 : -1;
                if (pa == TA_START) pa = c->parent->direction_rtl ? TA_RIGHT : TA_LEFT;
                else if (pa == TA_END) pa = c->parent->direction_rtl ? TA_LEFT : TA_RIGHT;
                s->text_align_last = (uint8_t)(pa + 1);
            } else s->text_align_last = (uint8_t)d->a;
        }
        break;
    case P_DECO_LINE: if (d->kind == VK_KW) s->deco_line = (uint8_t)d->a; break;
    case P_DECO_COLOR: if (d->kind == VK_COLOR) s->deco_color = d->b ? CUR_COLOR : (uint32_t)d->a; break;
    case P_DECO_STYLE: if (d->kind == VK_KW) s->deco_style = (uint8_t)d->a; break;
    case P_TEXT_TRANSFORM: if (d->kind == VK_KW) s->text_transform = (uint8_t)d->a; break;
    case P_TEXT_INDENT: if (dlen(c, d, fs, &w)) s->text_indent = w; break;
    case P_CLIP_TOP: case P_CLIP_RIGHT: case P_CLIP_BOTTOM: case P_CLIP_LEFT: {
        int i = p - P_CLIP_TOP;
        if (d->kind == VK_AUTO) { s->clip_auto[i] = 1; if (i == 0 && d->a) s->clip[0] = -1; }
        else if (d->kind == VK_LEN) { s->clip[i] = unit_lu(c, d->a, d->unit, fs); s->clip_auto[i] = 0; }
        break;
    }
    case P_TEXT_OVERFLOW: {
        // clip | ellipsis | <string>, optionally two of them (left right): the end side is the last one
        raw = draw_of(c, d, &len);
        int pos = 0; const char* t; int tl;
        const char* last = 0; int lastl = 0;
        while (cv_next(raw, len, &pos, &t, &tl)) { last = t; lastl = tl; }
        s->text_overflow_ellipsis = 0; s->text_overflow_str = 0; s->text_overflow_len = 0;
        if (!last) break;
        if (w_ieq(last, lastl, "ellipsis")) s->text_overflow_ellipsis = 1;
        else if (lastl >= 2 && (last[0] == '"' || last[0] == '\'')) {
            char buf[128]; int o = 0;
            for (int i = 1; i < lastl - 1 && o < 116; i++) {
                if (last[i] == '\\' && i + 1 < lastl - 1) {
                    i++;
                    if (w_ishex((unsigned char)last[i])) {            // hex escapes give a code point (a line feed becomes a space here)
                        uint32_t cp = 0; int k = 0;
                        while (k < 6 && i < lastl - 1 && w_ishex((unsigned char)last[i])) { cp = cp * 16 + w_hexval((unsigned char)last[i]); i++; k++; }
                        if (i < lastl - 1 && last[i] == ' ') i++;
                        i--;
                        o += w_utf8_enc((cp == 0xA || cp == 0xB || cp == 0xC || cp == 0xD || cp == 0x9 || cp == 0x85 || cp == 0x2028 || cp == 0x2029) ? ' ' : cp, buf + o);
                    } else buf[o++] = last[i];
                    continue;
                }
                buf[o++] = last[i];
            }
            s->text_overflow_ellipsis = 2;
            s->text_overflow_str = str_intern(c->ss, buf, o);
            s->text_overflow_len = o;
        }
        break;
    }
    case P_LETTER_SPACING:
        if (d->kind == VK_LEN || d->kind == VK_CALC) { if (dlen(c, d, fs, &w)) s->letter_spacing = w.px; }
        else s->letter_spacing = 0;
        break;
    case P_WORD_SPACING:
        if (d->kind == VK_LEN || d->kind == VK_CALC) { if (dlen(c, d, fs, &w)) s->word_spacing = w.px; }
        else s->word_spacing = 0;
        break;
    case P_WHITE_SPACE: if (d->kind == VK_KW) s->white_space = (uint8_t)d->a; break;
    case P_WORD_BREAK:
        if (d->kind == VK_KW) {
            if (d->a == WB_BREAK_WORD) { s->word_break = WB_NORMAL; s->overflow_wrap = 1; }
            else s->word_break = (uint8_t)d->a;
        }
        break;
    case P_OVERFLOW_WRAP: if (d->kind == VK_KW) s->overflow_wrap = (uint8_t)d->a; break;
    case P_LINE_BREAK: if (d->kind == VK_KW) s->line_break = (uint8_t)d->a; break;
    case P_HYPHENS: if (d->kind == VK_KW) s->hyphens = (uint8_t)d->a; break;
    case P_WM: if (d->kind == VK_KW) s->wmode = (uint8_t)d->a; break;
    case P_BG_ATTACH: if (d->kind == VK_KW) s->bg_attach = (uint8_t)d->a; break;
    case P_TOR: if (d->kind == VK_KW) s->tor = (uint8_t)d->a; break;
    case P_WEBKIT_ORIENT: if (d->kind == VK_KW) s->webkit_orient_v = (uint8_t)d->a; break;
    case P_LINE_CLAMP: {
        raw = draw_of(c, d, &len);
        cv_trim(&raw, &len);
        int32_t m; int u;
        s->line_clamp = 0;
        s->clamp_webkit = 0;
        s->clamp_ell = 0; s->clamp_ell_str = 0; s->clamp_ell_len = 0;
        if (len > 2 && raw[0] == 'w' && raw[1] == ':') { s->clamp_webkit = 1; raw += 2; len -= 2; cv_trim(&raw, &len); }
        if (w_ieq(raw, len, "auto") && !s->clamp_webkit) s->line_clamp = -1;
        else if (cv_number(raw, len, &m, &u) && m >= 1000 && !s->clamp_webkit) {
            s->line_clamp = (int16_t)(m / 1000 > 30000 ? 30000 : m / 1000);
            const char* r2 = raw + u; int l2 = len - u;
            cv_trim(&r2, &l2);
            if (l2 >= 2 && (r2[0] == '"' || r2[0] == '\'')) {            // <integer> <string>: the block ellipsis
                char buf[128]; int o = 0;
                for (int i = 1; i < l2 - 1 && o < 116; i++) buf[o++] = r2[i];
                s->clamp_ell = 1; s->clamp_ell_str = str_intern(c->ss, buf, o); s->clamp_ell_len = o;
            } else if (w_ieq(r2, l2, "none")) s->clamp_ell = 1;            // no ellipsis at all
        }
        else if (cv_number(raw, len, &m, &u) && u == len && m >= 1000) s->line_clamp = (int16_t)(m / 1000 > 30000 ? 30000 : m / 1000);
        break;
    }
    case P_VERTICAL_ALIGN:
        if (d->kind == VK_KW) s->vertical_align = (uint8_t)d->a;
        else if (dlen(c, d, fs, &w) && w.t == WL_LEN) {
            s->vertical_align = VA_LEN;
            int32_t lh = s->line_height ? s->line_height : fs * 12 / 10;
            s->va_len = w.px + w_muldiv(lh, w.pct, 10000);
        }
        break;
    case P_DIRECTION: if (d->kind == VK_KW) s->direction_rtl = (uint8_t)d->a; break;
    case P_LIST_STYLE_TYPE:
        if (d->kind == VK_KW) { s->list_style_type = (uint8_t)d->a; s->list_marker = 0; s->cstyle_idx = (int16_t)(d->a >= LS_CSTYLE0 ? d->a - LS_CSTYLE0 : -1); }
        else if (d->kind == VK_RAW) {
            raw = draw_of(c, d, &len);
            if (len >= 2 && (raw[0] == '"' || raw[0] == '\'')) {
                s->list_style_type = LS_STRING;
                s->list_marker = str_intern(c->ss, raw + 1, len - 2);
            } else {
                cv_trim(&raw, &len);
                // <custom-ident>: a @counter-style name (case-sensitive)
                int ok = len > 0 && len <= 120;
                for (int k = 0; ok && k < len; k++) {
                    unsigned char ch = (unsigned char)raw[k];
                    if (k == 0) ok = ((ch | 32) >= 'a' && (ch | 32) <= 'z') || ch == '_' || ch >= 0x80;
                    else ok = ((ch | 32) >= 'a' && (ch | 32) <= 'z') || ch == '_' || ch == '-' || (ch >= '0' && ch <= '9') || ch >= 0x80;
                }
                if (ok) {
                    s->list_style_type = LS_CUSTOM;
                    s->list_marker = str_intern(c->ss, raw, len);
                    s->cstyle_idx = -1;
                }
            }
        }
        break;
    case P_LIST_STYLE_POSITION: if (d->kind == VK_KW) s->list_style_inside = (uint8_t)d->a; break;
    case P_FLEX_DIRECTION: if (d->kind == VK_KW) s->flex_direction = (uint8_t)d->a; break;
    case P_FLEX_WRAP: if (d->kind == VK_KW) s->flex_wrap = (uint8_t)d->a; break;
    case P_JUSTIFY_CONTENT: if (d->kind == VK_KW) s->justify_content = (uint8_t)d->a; break;
    case P_ALIGN_ITEMS: if (d->kind == VK_KW) s->align_items = (uint8_t)d->a; break;
    case P_ALIGN_SELF: if (d->kind == VK_KW) s->align_self = (uint8_t)d->a; break;
    case P_ALIGN_CONTENT: if (d->kind == VK_KW) s->align_content = (uint8_t)d->a; break;
    case P_JUSTIFY_ITEMS: if (d->kind == VK_KW) s->justify_items = (uint8_t)d->a; break;
    case P_JUSTIFY_SELF: if (d->kind == VK_KW) s->justify_self = (uint8_t)d->a; break;
    case P_FLEX_GROW: if (d->kind == VK_NUM && d->a >= 0) s->flex_grow = d->a; break;
    case P_FLEX_SHRINK: if (d->kind == VK_NUM && d->a >= 0) s->flex_shrink = d->a; break;
    case P_FLEX_BASIS: if (dlen(c, d, fs, &w)) s->flex_basis = w; break;
    case P_ORDER: if (d->kind == VK_NUM) s->order = d->a / 1000; break;
    case P_ROW_GAP:
        if (d->kind == VK_KW || d->kind == VK_AUTO) s->row_gap = wl_px(0);
        else if (dlen(c, d, fs, &w)) s->row_gap = w;
        break;
    case P_COLUMN_GAP:
        if (d->kind == VK_KW || d->kind == VK_AUTO) s->column_gap = wl_px(0);
        else if (dlen(c, d, fs, &w)) s->column_gap = w;
        break;
    case P_FIT_TOL:
        if (dlen(c, d, fs, &w) && w.t == WL_LEN && w.pct == 0) { s->fit_tol = w.px; s->fit_tol_set = 1; }
        break;
    case P_GRID_LANES_PACK:
        raw = draw_of(c, d, &len);
        cv_trim(&raw, &len);
        if (w_ieq(raw, len, "dense")) s->grid_auto_flow_dense = 1;
        break;
    case P_GRID_TEMPLATE_COLUMNS: case P_GRID_TEMPLATE_ROWS: case P_GRID_TEMPLATE_AREAS:
    case P_GRID_AUTO_COLUMNS: case P_GRID_AUTO_ROWS: case P_GRID_LANES_DIR: {
        raw = draw_of(c, d, &len);
        cv_trim(&raw, &len);
        int32_t ref = (len && !w_ieq(raw, len, "none") && !w_ieq(raw, len, "auto")) ? str_intern(c->ss, raw, len) : 0;
        int32_t rl = ref ? len : 0;
        if (p == P_GRID_TEMPLATE_COLUMNS) { s->grid_cols = ref; s->grid_cols_len = rl; }
        else if (p == P_GRID_TEMPLATE_ROWS) { s->grid_rows = ref; s->grid_rows_len = rl; }
        else if (p == P_GRID_TEMPLATE_AREAS) { s->grid_areas = ref; s->grid_areas_len = rl; }
        else if (p == P_GRID_AUTO_COLUMNS) { s->grid_auto_cols = ref; s->grid_auto_cols_len = rl; }
        else if (p == P_GRID_LANES_DIR) { s->lanes_dir = ref; s->lanes_dir_len = rl; }
        else { s->grid_auto_rows = ref; s->grid_auto_rows_len = rl; }
        break;
    }
    case P_GRID_AUTO_FLOW: {
        raw = draw_of(c, d, &len);
        s->grid_auto_flow_col = 0; s->grid_auto_flow_dense = 0;
        int q = 0; const char* t; int tl;
        while (cv_next(raw, len, &q, &t, &tl)) {
            if (w_ieq(t, tl, "column")) s->grid_auto_flow_col = 1;
            else if (w_ieq(t, tl, "dense")) s->grid_auto_flow_dense = 1;
        }
        break;
    }
    case P_GRID_COLUMN_START: raw = draw_of(c, d, &len); s->gc_start = grid_line(c, raw, len, 0, 0); break;
    case P_GRID_COLUMN_END: raw = draw_of(c, d, &len); s->gc_end = grid_line(c, raw, len, 0, 0); break;
    case P_GRID_ROW_START:
        raw = draw_of(c, d, &len);
        s->grid_area_name = 0; s->grid_area_name_len = 0;
        s->gr_start = grid_line(c, raw, len, &s->grid_area_name, &s->grid_area_name_len);
        break;
    case P_GRID_ROW_END: raw = draw_of(c, d, &len); s->gr_end = grid_line(c, raw, len, 0, 0); break;
    case P_BORDER_COLLAPSE: if (d->kind == VK_KW) s->border_collapse = (uint8_t)d->a; break;
    case P_BORDER_SPACING:
        if (d->kind == VK_LEN2) {
            s->border_spacing_h = unit_lu(c, d->a, d->unit, fs);
            s->border_spacing_v = unit_lu(c, d->b, d->unit2, fs);
        }
        break;
    case P_TABLE_LAYOUT: if (d->kind == VK_KW) s->table_layout_fixed = (uint8_t)d->a; break;
    case P_CAPTION_SIDE: if (d->kind == VK_KW) s->caption_bottom = (uint8_t)d->a; break;
    case P_CONTENT: raw = draw_of(c, d, &len); gen_content(c, raw, len); break;
    case P_CTR_RESET: raw = draw_of(c, d, &len); ctr_text(c, raw, len, &s->ctr_reset, &s->ctr_reset_len); break;
    case P_CTR_INC: raw = draw_of(c, d, &len); ctr_text(c, raw, len, &s->ctr_inc, &s->ctr_inc_len); break;
    case P_CTR_SET: raw = draw_of(c, d, &len); ctr_text(c, raw, len, &s->ctr_set, &s->ctr_set_len); break;
    case P_BOX_SHADOW: raw = draw_of(c, d, &len); box_shadow(c, raw, len); break;
    case P_TRANSFORM: raw = draw_of(c, d, &len); transform(c, raw, len); break;
    case P_ANIM: case P_ANIM_NAME: case P_ANIM_DUR: case P_ANIM_DELAY: case P_ANIM_ITER:
        raw = draw_of(c, d, &len);
        anim_apply(c, raw, len, d->prop == P_ANIM, d->prop);
        break;
    case P_SCALE: {
        raw = draw_of(c, d, &len);
        cv_trim(&raw, &len);
        // standalone scale property: 1-2 unitless numbers (or the function form)
        int32_t mx = 1000, my = -1, na = 0;
        if (len && raw[0] != 's' && raw[0] != 'S') {
            int q = 0; const char* t; int tl;
            while (na < 2 && cv_next(raw, len, &q, &t, &tl)) {
                int32_t m; int u;
                if (!cv_number(t, tl, &m, &u)) break;
                if (na == 0) mx = m; else my = m;
                na++;
            }
            if (na) { s->scale_x = w_muldiv(mx, 65536, 1000); s->scale_y = w_muldiv(my < 0 ? mx : my, 65536, 1000); }
            break;
        }
        transform(c, raw, len);     // "none" or a function list
        break;
    }
    case P_TFO: {
        // transform-origin: [left|center|right|<len-percentage>] [top|center|bottom|<len-percentage>]
        // keywords are axis-bound: left/right set x, top/bottom set y (with
        // one keyword the missing axis is center)
        raw = draw_of(c, d, &len);
        int q = 0; const char* t; int tl;
        struct wlen vx = wl_px(0), vy = wl_px(0), vz = wl_px(0);
        vx.pct = 5000; vy.pct = 5000;
        int gotx = 0, goty = 0;
        while ((!gotx || !goty || !vz.px) && cv_next(raw, len, &q, &t, &tl)) {
            struct wlen w = wl_px(0);
            int32_t m; int u;
            int axis = 0;   // 1 = x, 2 = y, 3 = z (a plain length: css-transforms-2 6.4)
            if (w_ieq(t, tl, "left")) { axis = 1; }
            else if (w_ieq(t, tl, "right")) { axis = 1; w.pct = 10000; }
            else if (w_ieq(t, tl, "top")) { axis = 2; }
            else if (w_ieq(t, tl, "bottom")) { axis = 2; w.pct = 10000; }
            else if (w_ieq(t, tl, "center")) { axis = gotx ? 2 : 1; w.pct = 5000; }
            else if (cv_number(t, tl, &m, &u)) {
                if (u < tl && t[u] == '%') { w.px = 0; w.pct = m / 10; }
                else { int un = u < tl ? cv_unit(t + u, tl - u) : U_PX; w = wl_px(unit_lu(c, m, un < 0 ? U_PX : un, s->font_size)); }
                axis = gotx ? 2 : 1;   // first bare length = x, second = y
                if (gotx && goty) axis = 3;
            } else break;
            if (axis == 1 && !gotx) { vx = w; gotx = 1; }
            else if (axis == 2 && !goty) { vy = w; goty = 1; }
            else if (axis == 3 && !vz.px && w.pct == 0) vz = w;
            else break;
        }
        if (gotx || goty) {
            if (!gotx) { vx.pct = 5000; vx.px = 0; }
            s->tfo_x = vx;
            s->tfo_y = vy;
            s->tfo_z = vz;
            s->tfo_decl = 1;
        }
        break;
    }
    case P_TBOX: {
        raw = draw_of(c, d, &len);
        // 0 view-box (svg default) 1 fill-box 2 stroke-box 3 content-box 4 border-box
        if (w_ieq(raw, len, "fill-box")) s->tbox = 1;
        else if (w_ieq(raw, len, "stroke-box")) s->tbox = 2;
        else if (w_ieq(raw, len, "content-box")) s->tbox = 3;
        else if (w_ieq(raw, len, "border-box")) s->tbox = 4;
        else s->tbox = 0;
        break;
    }
    case P_TSTYLE: if (d->kind == VK_KW) s->tf_pstyle = (uint8_t)(d->a ? 1 : 0); break;
    case P_BACKFACE: if (d->kind == VK_KW) s->tf_backface = (uint8_t)(d->a ? 1 : 0); break;
    case P_PERSP: {
        raw = draw_of(c, d, &len);
        cv_trim(&raw, &len);
        s->tf_persp = 0;
        if (len && !w_ieq(raw, len, "none")) {
            struct wlen w;
            if (w_ieq_prefix(raw, len, "calc(")) { if (calc_eval(c, raw, len, s->font_size, &w, 0)) s->tf_persp = w.px; }
            else { int32_t m; int u; if (cv_number(raw, len, &m, &u)) { int un = u < len ? cv_unit(raw + u, len - u) : U_PX; s->tf_persp = unit_lu(c, m, un < 0 ? U_PX : un, s->font_size); } }
            if (s->tf_persp < PX(1)) s->tf_persp = 0;      // < 1px (or 0) is no perspective
        }
        break;
    }
    case P_PERSP_ORIGIN: {
        // perspective-origin: [left|center|right|<lp>] [top|center|bottom|<lp>] (same shape as transform-origin)
        raw = draw_of(c, d, &len);
        int q = 0; const char* t; int tl;
        struct wlen vx = wl_px(0), vy = wl_px(0);
        vx.pct = 5000; vy.pct = 5000;
        int gotx = 0, goty = 0;
        while ((!gotx || !goty) && cv_next(raw, len, &q, &t, &tl)) {
            struct wlen w = wl_px(0);
            int32_t m; int u;
            int axis = 0;
            if (w_ieq(t, tl, "left")) axis = 1;
            else if (w_ieq(t, tl, "right")) { axis = 1; w.pct = 10000; }
            else if (w_ieq(t, tl, "top")) axis = 2;
            else if (w_ieq(t, tl, "bottom")) { axis = 2; w.pct = 10000; }
            else if (w_ieq(t, tl, "center")) { axis = gotx ? 2 : 1; w.pct = 5000; }
            else if (cv_number(t, tl, &m, &u)) {
                if (u < tl && t[u] == '%') { w.px = 0; w.pct = m / 10; }
                else { int un = u < tl ? cv_unit(t + u, tl - u) : U_PX; w = wl_px(unit_lu(c, m, un < 0 ? U_PX : un, s->font_size)); }
                axis = gotx ? 2 : 1;
            }
            if (axis == 1 && !gotx) { vx = w; gotx = 1; }
            else if (axis == 2 && !goty) { vy = w; goty = 1; }
        }
        s->persp_x = vx; s->persp_y = vy;
        break;
    }
    case P_ASPECT_RATIO: raw = draw_of(c, d, &len); aspect_ratio(c, raw, len); break;
    case P_OBJECT_FIT: if (d->kind == VK_KW) s->object_fit = (uint8_t)d->a; break;
    case P_OCM: {
        raw = draw_of(c, d, &len);
        int pos = 0; const char* t; int tl;
        s->ocm_box = 0; s->ocm_len = 0;
        while (cv_next(raw, len, &pos, &t, &tl)) {
            if (w_ieq(t, tl, "content-box")) s->ocm_box = 1;
            else if (w_ieq(t, tl, "border-box")) s->ocm_box = 2;
            else if (w_ieq(t, tl, "padding-box")) s->ocm_box = 0;
            else {
                int32_t m; int u;
                if (cv_number(t, tl, &m, &u) && m >= 0) { int un = u < tl ? cv_unit(t + u, tl - u) : U_PX; s->ocm_len = unit_lu(c, m, un < 0 ? U_PX : un, s->font_size); }
            }
        }
        break;
    }
    case P_MULTICOL: {
        raw = draw_of(c, d, &len);
        cv_trim(&raw, &len);
        s->multicol = len > 0 && !w_ieq(raw, len, "auto") && !w_ieq(raw, len, "auto auto");
        break;
    }
    case P_BI_SRC: {
        raw = draw_of(c, d, &len);
        struct wstyle* st = s;
        int32_t sv_i = st->bg_image, sv_l = st->bg_image_len; int16_t sv_g = st->bg_grad;
        bg_image(c, raw, len);                                  // the same value syntax as background-image (first layer)
        st->bi_src = st->bg_image; st->bi_src_len = st->bg_image_len; st->bi_grad = st->bg_grad;
        st->bg_image = sv_i; st->bg_image_len = sv_l; st->bg_grad = sv_g;
        break;
    }
    case P_BI_SLICE: {
        raw = draw_of(c, d, &len);
        int pos = 0; const char* t; int tl; struct wlen v[4]; int n = 0;
        s->bi_fill = 0;
        while (cv_next(raw, len, &pos, &t, &tl)) {
            if (w_ieq(t, tl, "fill")) { s->bi_fill = 1; continue; }
            int32_t m; int u;
            if (n >= 4 || !cv_number(t, tl, &m, &u) || m < 0) { n = -1; break; }
            if (u == tl) { v[n].px = w_muldiv(m, 64, 1000); v[n].pct = 0; v[n].t = WL_LEN; }
            else if (t[u] == '%' && u + 1 == tl) { v[n].px = 0; v[n].pct = m / 10; v[n].t = WL_LEN; }
            else { n = -1; break; }
            n++;
        }
        if (n >= 1) {
            static const int map[4][4] = { { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 0, 1, 0, 1 }, { 0, 1, 2, 1 } };
            for (int k = 0; k < 4; k++) s->bi_slice[k] = v[n == 4 ? k : map[n - 1][k]];
        }
        break;
    }
    case P_BI_WIDTH: case P_BI_OUTSET: {
        raw = draw_of(c, d, &len);
        int pos = 0; const char* t; int tl; struct wlen v[4]; int n = 0;
        while (cv_next(raw, len, &pos, &t, &tl)) {
            int32_t m; int u;
            if (n >= 4) { n = -1; break; }
            if (w_ieq(t, tl, "auto") && p == P_BI_WIDTH) { v[n].px = 0; v[n].pct = 0; v[n].t = WL_AUTO; }
            else if (!cv_number(t, tl, &m, &u) || m < 0) { n = -1; break; }
            else if (u == tl) { v[n].px = m; v[n].pct = 0; v[n].t = WL_NONE; }
            else if (t[u] == '%' && u + 1 == tl && p == P_BI_WIDTH) { v[n].px = 0; v[n].pct = m / 10; v[n].t = WL_LEN; }
            else {
                int un = cv_unit(t + u, tl - u);
                if (un < 0 || un >= U_DEG) { n = -1; break; }
                v[n].px = unit_lu(c, m, un, s->font_size); v[n].pct = 0; v[n].t = WL_LEN;
            }
            n++;
        }
        if (n >= 1) {
            static const int map[4][4] = { { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 0, 1, 0, 1 }, { 0, 1, 2, 1 } };
            struct wlen* dst = p == P_BI_WIDTH ? s->bi_width : s->bi_outset;
            for (int k = 0; k < 4; k++) dst[k] = v[n == 4 ? k : map[n - 1][k]];
        }
        break;
    }
    case P_BI_REPEAT: {
        raw = draw_of(c, d, &len);
        int pos = 0; const char* t; int tl; int n = 0; uint8_t r[2] = { 0, 0 };
        while (cv_next(raw, len, &pos, &t, &tl)) {
            int k = w_ieq(t, tl, "stretch") ? BIR_STRETCH : w_ieq(t, tl, "repeat") ? BIR_REPEAT : w_ieq(t, tl, "round") ? BIR_ROUND : w_ieq(t, tl, "space") ? BIR_SPACE : -1;
            if (k < 0 || n >= 2) { n = -1; break; }
            r[n++] = (uint8_t)k;
        }
        if (n >= 1) { s->bi_rep[0] = r[0]; s->bi_rep[1] = n == 2 ? r[1] : r[0]; }
        break;
    }
    case P_TW: case P_TWM: case P_TWS: {
        raw = draw_of(c, d, &len);
        int pos = 0; const char* t; int tl;
        int nowrap = p == P_TWS ? s->tw_nowrap : 0, bal = p == P_TWM ? s->tw_balance : 0;
        while (cv_next(raw, len, &pos, &t, &tl)) {
            if (w_ieq(t, tl, "nowrap")) nowrap = 1;
            else if (w_ieq(t, tl, "wrap")) nowrap = 0;
            else if (w_ieq(t, tl, "balance")) bal = 1;
            else if (w_ieq(t, tl, "stable") || w_ieq(t, tl, "pretty") || w_ieq(t, tl, "auto")) bal = 0;
        }
        if (p != P_TWS) s->tw_nowrap = (uint8_t)nowrap;
        if (p != P_TWM) s->tw_balance = (uint8_t)bal;
        break;
    }
    case P_WST: {
        raw = draw_of(c, d, &len);
        int pos = 0; const char* t; int tl;
        s->wst = 0;
        while (cv_next(raw, len, &pos, &t, &tl)) {
            if (w_ieq(t, tl, "space")) s->wst = 1;
            else if (w_ieq(t, tl, "ideographic-space")) s->wst = 2;
        }
        break;
    }
    case P_EMPH_STYLE: {
        raw = draw_of(c, d, &len);
        cv_trim(&raw, &len);
        s->emph_cp = 0;
        if (len >= 2 && (raw[0] == '"' || raw[0] == '\'') && raw[len - 1] == raw[0]) {
            // a string: the first typographic character unit is the mark
            const char* t = raw + 1; int tl2 = len - 2;
            cv_trim(&t, &tl2);
            uint32_t cp = 0;
            if (tl2 > 0 && w_utf8_dec(t, tl2, &cp) > 0) s->emph_cp = (uint16_t)cp;
            break;
        }
        int filled = -1, shape = -1;          // shape: 0 dot, 1 circle, 2 double-circle, 3 triangle, 4 sesame
        int none = 0;
        int pos = 0; const char* t; int tl;
        while (cv_next(raw, len, &pos, &t, &tl)) {
            if (w_ieq(t, tl, "none")) { s->emph_cp = 0; none = 1; break; }
            else if (w_ieq(t, tl, "filled")) filled = 1;
            else if (w_ieq(t, tl, "open")) filled = 0;
            else if (w_ieq(t, tl, "dot")) shape = 0;
            else if (w_ieq(t, tl, "circle")) shape = 1;
            else if (w_ieq(t, tl, "double-circle")) shape = 2;
            else if (w_ieq(t, tl, "triangle")) shape = 3;
            else if (w_ieq(t, tl, "sesame")) shape = 4;
        }
        if (none) break;
        if (shape < 0 && filled < 0) break;   // unrecognized: none
        if (shape < 0) shape = 1;             // filled/open alone: circle
        if (filled < 0) filled = 1;
        static const uint16_t MPS[2][5] = {
            { 0x25E6, 0x25CB, 0x25CE, 0x25B3, 0xFE46 },   // open
            { 0x2022, 0x25CF, 0x25C9, 0x25B2, 0xFE45 },   // filled
        };
        s->emph_cp = MPS[filled][shape];
        break;
    }
    case P_EMPH_POS: {
        raw = draw_of(c, d, &len);
        int pos = 0; const char* t; int tl;
        while (cv_next(raw, len, &pos, &t, &tl)) {
            // [over|under] and [right|left] are independent axes
            if (w_ieq(t, tl, "under")) s->emph_under = 1;
            else if (w_ieq(t, tl, "over")) s->emph_under = 0;
            else if (w_ieq(t, tl, "left")) s->emph_left = 1;
            else if (w_ieq(t, tl, "right")) s->emph_left = 0;
        }
        break;
    }
    case P_RUBY_POS: {
        raw = draw_of(c, d, &len);
        int pos = 0; const char* t; int tl;
        while (cv_next(raw, len, &pos, &t, &tl)) {
            if (w_ieq(t, tl, "under")) { s->ruby_under = 1; s->ruby_left = 0; }
            else if (w_ieq(t, tl, "over")) { s->ruby_under = 0; s->ruby_left = 0; }
            else if (w_ieq(t, tl, "left")) { s->ruby_left = 1; s->ruby_under = 0; }
            else if (w_ieq(t, tl, "right")) { s->ruby_left = 0; s->ruby_under = 0; }
        }
        break;
    }
    case P_UBIDI: {
        raw = draw_of(c, d, &len);
        int pos = 0; const char* t; int tl;
        while (cv_next(raw, len, &pos, &t, &tl)) {
            if (w_ieq(t, tl, "embed")) s->ubidi = 1;
            else if (w_ieq(t, tl, "isolate")) s->ubidi = 2;
            else if (w_ieq(t, tl, "bidi-override")) s->ubidi = 3;
            else if (w_ieq(t, tl, "isolate-override")) s->ubidi = 4;
            else if (w_ieq(t, tl, "plaintext")) s->ubidi = 5;
            else if (w_ieq(t, tl, "normal")) s->ubidi = 0;
        }
        break;
    }
    case P_EMPH: {
        // shorthand: text-emphasis: <style> || <position>
        raw = draw_of(c, d, &len);
        int pos = 0; const char* t; int tl;
        int filled = -1, shape = -1;
        s->emph_cp = 0;
        while (cv_next(raw, len, &pos, &t, &tl)) {
            if (w_ieq(t, tl, "under")) s->emph_under = 1;
            else if (w_ieq(t, tl, "over")) s->emph_under = 0;
            else if (w_ieq(t, tl, "left")) s->emph_left = 1;
            else if (w_ieq(t, tl, "right")) s->emph_left = 0;
            else if (w_ieq(t, tl, "filled")) filled = 1;
            else if (w_ieq(t, tl, "open")) filled = 0;
            else if (w_ieq(t, tl, "dot")) shape = 0;
            else if (w_ieq(t, tl, "circle")) shape = 1;
            else if (w_ieq(t, tl, "double-circle")) shape = 2;
            else if (w_ieq(t, tl, "triangle")) shape = 3;
            else if (w_ieq(t, tl, "sesame")) shape = 4;
            else if (*t == '"' || *t == '\'') {
                const char* q = t + 1; int ql = tl - 2;
                uint32_t cp = 0;
                if (ql > 0 && w_utf8_dec(q, ql, &cp) > 0) s->emph_cp = (uint16_t)cp;
            }
        }
        if (shape >= 0 || filled >= 0) {
            if (shape < 0) shape = 1;
            if (filled < 0) filled = 1;
            static const uint16_t MPS2[2][5] = {
                { 0x25E6, 0x25CB, 0x25CE, 0x25B3, 0xFE46 },
                { 0x2022, 0x25CF, 0x25C9, 0x25B2, 0xFE45 },
            };
            s->emph_cp = MPS2[filled][shape];
        }
        break;
    }
    case P_TAB_SIZE: {
        raw = draw_of(c, d, &len);
        cv_trim(&raw, &len);
        int32_t m; int u;
        s->tab_size = 0;
        if (len && cv_number(raw, len, &m, &u) && m >= 0) {
            if (u == len) s->tab_size = m == 0 ? -1 : m;                                     // a number of spaces
            else if (u < len && raw[u] != '%') { int un = cv_unit(raw + u, len - u); s->tab_size = -(unit_lu(c, m, un < 0 ? U_PX : un, s->font_size) + 1); }
        }
        break;
    }
    case P_CONTAIN: {
        raw = draw_of(c, d, &len);
        int pos = 0; const char* t; int tl; uint8_t m = 0;
        while (cv_next(raw, len, &pos, &t, &tl)) {
            if (w_ieq(t, tl, "strict")) m |= CT_SIZE | CT_LAYOUT | CT_PAINT | CT_STYLE;
            else if (w_ieq(t, tl, "content")) m |= CT_LAYOUT | CT_PAINT | CT_STYLE;
            else if (w_ieq(t, tl, "size")) m |= CT_SIZE;
            else if (w_ieq(t, tl, "inline-size")) m |= CT_INLINE_SIZE;
            else if (w_ieq(t, tl, "layout")) m |= CT_LAYOUT;
            else if (w_ieq(t, tl, "paint")) m |= CT_PAINT;
            else if (w_ieq(t, tl, "style")) m |= CT_STYLE;
        }
        s->contain = m;
        break;
    }
    case P_CIS_W: case P_CIS_H: {
        raw = draw_of(c, d, &len);
        cv_trim(&raw, &len);
        int32_t* dst = p == P_CIS_W ? &s->cis_w : &s->cis_h;
        *dst = 0;
        if (w_ieq_prefix(raw, len, "auto")) { raw += 4; len -= 4; cv_trim(&raw, &len); }     // the remembered size is unknown: the fallback applies
        int32_t m; int u;
        if (len && cv_number(raw, len, &m, &u) && !(u < len && raw[u] == '%')) {
            int un = u < len ? cv_unit(raw + u, len - u) : U_PX;
            *dst = unit_lu(c, m, un < 0 ? U_PX : un, s->font_size);
        }
        break;
    }
    case P_OBJECT_POS: {
        raw = draw_of(c, d, &len);
        struct wlen pp[2];
        if (position_parse(c, raw, len, pp)) { s->object_pos[0] = pp[0]; s->object_pos[1] = pp[1]; }
        break;
    }
    case P_POINTER_EVENTS: if (d->kind == VK_KW) s->pointer_events_none = (uint8_t)d->a; break;
    case P_CURSOR: raw = draw_of(c, d, &len); s->cursor_pointer = w_ieq_prefix(raw, len, "pointer") ? 1 : 0; break;
    case P_OUTLINE_WIDTH: if (dlen(c, d, fs, &w) && w.t == WL_LEN) s->outline_width = w.px; break;
    case P_OUTLINE_STYLE: if (d->kind == VK_KW) s->outline_style = (uint8_t)d->a; break;
    case P_OUTLINE_COLOR: if (d->kind == VK_COLOR) s->outline_color = d->b ? CUR_COLOR : (uint32_t)d->a; break;
    case P_FILL: { raw = draw_of(c, d, &len); int none; s->fill = paint_color(raw, len, &none); s->fill_none = (uint8_t)none; break; }
    case P_STROKE: { raw = draw_of(c, d, &len); int none; s->stroke = paint_color(raw, len, &none); s->stroke_none = (uint8_t)none; break; }
    case P_STROKE_WIDTH: if (dlen(c, d, fs, &w) && w.t == WL_LEN) s->stroke_width = w.px; break;
    case P_MASK: raw = draw_of(c, d, &len); cv_trim(&raw, &len); s->has_mask = len > 0 && !w_ieq(raw, len, "none"); break;
    }
}

static uint32_t style_hash(const struct wstyle* s) {
    const unsigned char* b = (const unsigned char*)s;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < sizeof *s; i++) { h ^= b[i]; h *= 16777619u; }
    return h;
}

static int32_t intern_style(struct wstyleset* ss, const struct wstyle* s) {
    if (ss->nstyles * 2 >= ss->shcap) {
        int nc = ss->shcap ? ss->shcap * 2 : 1024;
        int32_t* nh = (int32_t*)w_malloc(nc * sizeof(int32_t));
        if (!nh) return -1;
        for (int i = 0; i < nc; i++) nh[i] = -1;
        for (int i = 0; i < ss->nstyles; i++) {
            uint32_t h = style_hash(&ss->styles[i]) & (nc - 1);
            while (nh[h] >= 0) h = (h + 1) & (nc - 1);
            nh[h] = i;
        }
        w_free(ss->shash);
        ss->shash = nh;
        ss->shcap = nc;
    }
    uint32_t h = style_hash(s) & (ss->shcap - 1);
    while (ss->shash[h] >= 0) {
        int32_t i = ss->shash[h];
        if (!memcmp(&ss->styles[i], s, sizeof *s)) return i;
        h = (h + 1) & (ss->shcap - 1);
    }
    if (ss->nstyles >= ss->capstyles) {
        int nc = ss->capstyles ? ss->capstyles * 2 : 256;
        struct wstyle* n = (struct wstyle*)w_realloc(ss->styles, nc * sizeof(struct wstyle));
        if (!n) return -1;
        ss->styles = n;
        ss->capstyles = nc;
    }
    ss->styles[ss->nstyles] = *s;
    ss->shash[h] = ss->nstyles;
    return ss->nstyles++;
}

static int is_atomic_or_abs(const struct wstyle* s) {
    return s->display == D_INLINE_BLOCK || s->display == D_INLINE_FLEX ||
           s->display == D_INLINE_GRID || s->display == D_INLINE_TABLE || s->display == D_INLINE_LANES ||
           s->float_ != FL_NONE || s->position == POS_ABSOLUTE || s->position == POS_FIXED;
}

static uint8_t blockify(uint8_t d) {
    switch (d) {
    case D_INLINE: case D_INLINE_BLOCK: case D_TABLE_ROW_GROUP: case D_TABLE_HEADER_GROUP:
    case D_TABLE_FOOTER_GROUP: case D_TABLE_ROW: case D_TABLE_CELL: case D_TABLE_COLUMN:
    case D_TABLE_COLUMN_GROUP: case D_TABLE_CAPTION:
        return D_BLOCK;
    case D_INLINE_FLEX: return D_FLEX;
    case D_INLINE_GRID: return D_GRID;
    case D_INLINE_TABLE: return D_TABLE;
    case D_INLINE_LANES: return D_LANES;
    }
    return d;
}

// Compute the style of element el (pe = PE_NONE) or one of its
// pseudo-elements. parent: the parent's computed style. Returns style index.
// Move the declarations of logical properties (inline-size, margin-inline-start, ...) to the physical slots they stand for in
// writing mode wm / direction rtl. A logical property and the physical one it maps to are distinct properties in the cascade,
// so when both name the same side the one later in cascade order wins (css-writing-modes): `#q{margin-block-start:9px}
// #q{margin-top:1px}` leaves 1px, the reverse leaves 9px: the UA rule `p{margin-block-start:1em}` must not beat a page's
// `p{margin-top:4px}` just because it is logical.
static void remap_logical(struct slot* slots, int wm, int rtl) {
    // physical sides: 0 top 1 right 2 bottom 3 left
    int bs, be, is, ie;
    int vert = wm != WM_HTB;
    if (!vert) { bs = 0; be = 2; is = 3; ie = 1; }
    else if (wm == WM_VRL) { bs = 1; be = 3; is = 0; ie = 2; }
    else if (wm == WM_VLR) { bs = 3; be = 1; is = 0; ie = 2; }
    else { bs = 3; be = 1; is = 2; ie = 0; }                  // sideways-lr
    if (rtl) { int t = is; is = ie; ie = t; }
    static const uint16_t MARGIN[4] = { P_MARGIN_TOP, P_MARGIN_RIGHT, P_MARGIN_BOTTOM, P_MARGIN_LEFT };
    static const uint16_t PADDING[4] = { P_PADDING_TOP, P_PADDING_RIGHT, P_PADDING_BOTTOM, P_PADDING_LEFT };
    static const uint16_t INSET[4] = { P_TOP, P_RIGHT, P_BOTTOM, P_LEFT };
    struct { uint16_t from, to; } mv[] = {
        { P_L_ISIZE, vert ? P_HEIGHT : P_WIDTH }, { P_L_BSIZE, vert ? P_WIDTH : P_HEIGHT },
        { P_L_MINI, vert ? P_MIN_HEIGHT : P_MIN_WIDTH }, { P_L_MINB, vert ? P_MIN_WIDTH : P_MIN_HEIGHT },
        { P_L_MAXI, vert ? P_MAX_HEIGHT : P_MAX_WIDTH }, { P_L_MAXB, vert ? P_MAX_WIDTH : P_MAX_HEIGHT },
        { P_L_M_BS, MARGIN[bs] }, { P_L_M_BE, MARGIN[be] }, { P_L_M_IS, MARGIN[is] }, { P_L_M_IE, MARGIN[ie] },
        { P_L_P_BS, PADDING[bs] }, { P_L_P_BE, PADDING[be] }, { P_L_P_IS, PADDING[is] }, { P_L_P_IE, PADDING[ie] },
        { P_L_I_BS, INSET[bs] }, { P_L_I_BE, INSET[be] }, { P_L_I_IS, INSET[is] }, { P_L_I_IE, INSET[ie] },
    };
    for (unsigned i = 0; i < sizeof mv / sizeof mv[0]; i++) {
        if (!slots[mv[i].from].d) continue;
        if (slots[mv[i].to].d && slots[mv[i].to].ord > slots[mv[i].from].ord) { // later physical: it wins this side
            slots[mv[i].from].d = 0;
            slots[mv[i].from].ord = 0;
            continue;
        }
        slots[mv[i].to] = slots[mv[i].from];
        slots[mv[i].from].d = 0;
        slots[mv[i].from].ord = 0;
    }
    // (logical float/clear resolve in apply_decl against the element direction)
}

static int32_t compute_one(struct wstyleset* ss, int el, int pe, const struct wstyle* parent,
                           const struct wstyle* root, int hint_first, int hint_count,
                           int inl_first, int inl_count) {
    static struct slot slots[P_COUNT];
    static const struct cdecl* customs[CUSTOM_MAX];
    static const struct wsheet* custom_sh[CUSTOM_MAX];
    int ncustom;
    cascade(ss, pe, slots, customs, custom_sh, &ncustom, hint_first, hint_count, inl_first, inl_count);
    if (pe != PE_NONE) {
        // pseudo-element exists only with content (first-line/first-letter style
        // existing text instead of generating content)
        if (!slots[P_CONTENT].d && pe != PE_MARKER && pe != PE_FLINE && pe != PE_FLETTER) return -1;
    }
    struct wstyle s;
    memcpy(&s, &initial, sizeof s);
    // inherited properties from the parent
    for (int p = 1; p < P_COUNT; p++) if (inherited_prop(p)) copy_prop(&s, parent, p);
    s.deco_inh = 0;
    s.deco_inh_color = 0;
    s.lh_factor = parent->lh_factor;
    s.vars = parent->vars;
    // custom properties
    if (ncustom) {
        struct wcvars* vb = vars_block(ss, parent->vars, ncustom);
        if (vb) {
            // Every custom property of this element goes in first (as written); the ones that mention var() are substituted
            // afterwards against the complete block, so `--a: var(--b); --b: red` works whatever the order (the last
            // declaration of a name wins, as var_find searches backwards).
            static uint8_t pend[CUSTOM_MAX];
            for (int i = 0; i < ncustom; i++) {
                const struct cdecl* d = customs[i];
                const struct wsheet* sh = custom_sh[i];
                const char* nm = sh->pool.p + d->name;
                const char* vv = sh->pool.p + d->raw;
                int vl = (int)d->rawlen;
                pend[i] = 0;
                for (int k = 0; k + 4 <= vl; k++) if (w_ieq_prefix(vv + k, vl - k, "var(")) { pend[i] = 1; break; }
                int32_t r = str_intern(ss, vv, vl);
                int32_t nr = str_intern(ss, nm, (int)d->namelen);
                struct wcvar* cv = &vb->v[vb->n++];
                cv->hash = sh_hash(nm, (int)d->namelen);
                cv->name = (uint32_t)(nr - 1);
                cv->nlen = d->namelen;
                cv->val = (uint32_t)(r - 1);
                cv->vlen = (uint32_t)vl;
                cv->cyclic = 0;
            }
            for (int i = 0; i < ncustom; i++) {
                if (!pend[i]) continue;
                struct wcvar* cv = &vb->v[i];
                struct wbuf sb = { 0, 0, 0 };
                // the raw text of this entry, copied: the string pool may move while substituting
                int vl = (int)cv->vlen;
                char* raw = (char*)w_malloc((size_t)vl + 1);
                if (!raw) { cv->vlen = 0; continue; }
                memcpy(raw, ss->strpool.p + cv->val, (size_t)vl);
                cv->vlen = 0;                       // a reference to itself is a cycle: invalid
                if (var_subst(ss, vb, raw, vl, &sb, 0)) {
                    int32_t r = str_intern(ss, sb.p ? sb.p : "", sb.len);
                    cv->val = (uint32_t)(r - 1);
                    cv->vlen = (uint32_t)sb.len;
                    for (int k = 0; k + 4 <= vl && !cv->cyclic; k++) {
                        if (!w_ieq_prefix(raw + k, vl - k, "var(") || (k > 0 && is_name_char_c(raw[k - 1]))) continue;
                        int st = k + 4, de = 1, m = st;
                        while (m < vl && de) {
                            if (raw[m] == '(') de++;
                            else if (raw[m] == ')') { if (--de == 0) break; }
                            m++;
                        }
                        const char* rn = raw + st; int rnl = m - st;
                        {
                            int d4 = 0;
                            for (int q = st; q < m; q++) {
                                if (raw[q] == '(') d4++;
                                else if (raw[q] == ')') d4--;
                                else if (raw[q] == ',' && !d4) { rnl = q - st; break; }
                            }
                        }
                        cv_trim(&rn, &rnl);
                        char ub[256];
                        int ul = var_name_unescape(rn, rnl, ub, (int)sizeof ub);
                        if (ul < 0) ul = -ul;
                        if (ul > 0 && ul == (int)cv->nlen && w_ieq_n(ub, ss->strpool.p + cv->name, ul)) cv->cyclic = 1;
                    }
                } else {
                    cv->vlen = 0;
                    cv->cyclic = 1;              // a failed substitution leaves the property invalid
                }
                wbuf_free(&sb);
                w_free(raw);
            }
            s.vars = vb;
        }
    }
    struct cctx c;
    c.ss = ss;
    c.parent = parent;
    c.s = &s;
    c.el = el;
    c.root_fs = root ? root->font_size : PX(16);
    // var() substitution: each VAR slot re-parses its (shorthand) property
    // with substituted text and takes the longhand it stands for.
    ss->var_sh.ndecl = 0;
    ss->var_sh.pool.len = 0;
    static int vidx[P_COUNT];
    for (int p = 1; p < P_COUNT; p++) {
        const struct cdecl* d = slots[p].d;
        if (!d || d->kind != VK_VAR) continue;
        const struct wsheet* sh = slots[p].sh;
        struct wbuf out = { 0, 0, 0 };
        int ok = var_subst(ss, s.vars, sh->pool.p + d->raw, (int)d->rawlen, &out, 0);
        slots[p].d = 0;
        if (ok) {
            int before = ss->var_sh.ndecl;
            memcpy(ss->var_sh.base, sh->base, sizeof ss->var_sh.base);
            cparse_value(&ss->var_sh, sh->pool.p + d->name, (int)d->namelen,
                         out.p ? out.p : "", out.len, d->important);
            for (int k = ss->var_sh.ndecl - 1; k >= before; k--)
                if (ss->var_sh.decls[k].prop == p) { vidx[p] = k + 1; break; }
        }
        wbuf_free(&out);
    }
    // var_sh.decls may have been reallocated while expanding: resolve the
    // recorded indices to pointers only now
    for (int p = 1; p < P_COUNT; p++) {
        if (!vidx[p]) continue;
        slots[p].d = &ss->var_sh.decls[vidx[p] - 1];
        slots[p].sh = &ss->var_sh;
        vidx[p] = 0;
    }
    // font-size first (em units depend on it)
    if (slots[P_FONT_SIZE].d) {
        c.sh = slots[P_FONT_SIZE].sh;
        const struct cdecl* d = slots[P_FONT_SIZE].d;
        if (d->kind == VK_KW && d->a >= KW_INHERIT) {
            if (d->a == KW_INITIAL) { s.font_size = PX(16); s.fs_default = 1; }
        } else compute_font_size(&c, d);
    }
    // font-family next (monospace default size quirk depends on it)
    if (slots[P_FONT_FAMILY].d) {
        c.sh = slots[P_FONT_FAMILY].sh;
        apply_decl(&c, P_FONT_FAMILY, slots[P_FONT_FAMILY].d);
    }
    if (s.fs_default && s.font_family == FAM_MONO && slots[P_FONT_FAMILY].d) {
        int gm = 0;
        const struct cdecl* fd = slots[P_FONT_FAMILY].d;
        if (fd->kind == VK_RAW) {
            family_of(slots[P_FONT_FAMILY].sh->pool.p + fd->raw, (int)fd->rawlen, &gm);
            if (gm) s.font_size = PX(13);
        }
    }
    // line-height inherited as a number scales with the new font size
    if (!slots[P_LINE_HEIGHT].d) {
        if (parent->lh_factor) s.line_height = w_muldiv(s.font_size, parent->lh_factor, 1000);
    }
    // color before currentColor users
    if (slots[P_COLOR].d) {
        c.sh = slots[P_COLOR].sh;
        // 1 = a color value was declared (a ::first-line inherited color must
        // not win over it); 2 = declared inherit: it follows the first-line box
        s.color_set = (slots[P_COLOR].d->kind == VK_KW && slots[P_COLOR].d->a == KW_INHERIT) ? 2 : 1;
        apply_decl(&c, P_COLOR, slots[P_COLOR].d);
    }
    // writing-mode / text-orientation before every length-bearing property: the
    // ch unit (and the lh unit) depend on the upright vertical advance
    if (slots[P_WM].d) { c.sh = slots[P_WM].sh; apply_decl(&c, P_WM, slots[P_WM].d); }
    if (slots[P_TOR].d) { c.sh = slots[P_TOR].sh; apply_decl(&c, P_TOR, slots[P_TOR].d); }
    // line-height before the lengths: the lh unit is the element's own line height
    if (slots[P_LINE_HEIGHT].d) { c.sh = slots[P_LINE_HEIGHT].sh; apply_decl(&c, P_LINE_HEIGHT, slots[P_LINE_HEIGHT].d); }
    {
        // logical properties resolve against the element's own writing mode and direction
        int wm = s.wmode, rtl = s.direction_rtl;
        const struct cdecl* wd = slots[P_WM].d;
        if (wd && wd->kind == VK_KW && wd->a < KW_INHERIT) wm = wd->a;
        const struct cdecl* dd = slots[P_DIRECTION].d;
        if (dd && dd->kind == VK_KW && dd->a < KW_INHERIT) rtl = dd->a;
        remap_logical(slots, wm, rtl);
    }
    for (int p = 1; p < P_COUNT; p++) {
        if (p == P_FONT_SIZE || p == P_FONT_FAMILY || p == P_COLOR || p == P_LINE_HEIGHT || p == P_WM || p == P_TOR) continue;
        if (!slots[p].d) continue;
        c.sh = slots[p].sh;
        apply_decl(&c, p, slots[p].d);
    }
    // resolve currentColor sentinels
    for (int i = 0; i < 4; i++) if (s.bc[i] == CUR_COLOR) s.bc[i] = s.color;
    if (s.bg_color == CUR_COLOR) s.bg_color = s.color;
    if (s.deco_color == CUR_COLOR) s.deco_color = s.color;
    if (s.outline_color == CUR_COLOR) s.outline_color = s.color;
    if (s.shadow_color == CUR_COLOR) s.shadow_color = s.color;
    if (s.fill == CUR_COLOR) s.fill = s.color;
    if (s.stroke == CUR_COLOR) s.stroke = s.color;
    if (s.bg_grad >= 0) {
        struct wgrad g = ss->grads[s.bg_grad];
        int changed = 0;
        for (int i = 0; i < g.nstops; i++) if (g.color[i] == CUR_COLOR) { g.color[i] = s.color; changed = 1; }
        if (changed) s.bg_grad = (int16_t)grad_add(ss, &g);
    }
    // used border widths: none/hidden -> 0
    for (int i = 0; i < 4; i++) if (s.bs[i] == BS_NONE || s.bs[i] == BS_HIDDEN) s.bw[i] = 0;
    if (s.outline_style == BS_NONE) s.outline_width = 0;
    if (s.position == POS_ABSOLUTE || s.position == POS_FIXED)
        s.abs_inl = s.display == D_INLINE || s.display == D_INLINE_BLOCK || s.display == D_INLINE_FLEX || s.display == D_INLINE_GRID || s.display == D_INLINE_TABLE;
    // blockification
    if (pe == PE_NONE) {
        int pd = parent->display;
        int parent_fg = (pd == D_FLEX || pd == D_INLINE_FLEX || pd == D_GRID || pd == D_INLINE_GRID);
        if (el >= 0 && ss->d->n[el].parent == 0) s.display = blockify(s.display);
        else if (s.position == POS_ABSOLUTE || s.position == POS_FIXED) {
            s.display = blockify(s.display); s.float_ = FL_NONE;
        }
        else if (s.float_ != FL_NONE) s.display = blockify(s.display);
        if (parent_fg && el >= 0 && s.position != POS_ABSOLUTE && s.position != POS_FIXED) {
            s.display = blockify(s.display);
            s.float_ = FL_NONE;
        }
    } else if (pe == PE_MARKER) {
        s.display = D_INLINE;
    } else {
        if (s.position == POS_ABSOLUTE || s.position == POS_FIXED || s.float_ != FL_NONE)
            s.display = blockify(s.display);
        int pd = parent->display;
        if (pd == D_FLEX || pd == D_INLINE_FLEX || pd == D_GRID || pd == D_INLINE_GRID)
            s.display = blockify(s.display);
    }
    // text-decoration propagation
    if (!is_atomic_or_abs(&s)) {
        s.deco_inh = parent->deco_inh | parent->deco_line;
        s.deco_inh_color = parent->deco_line ? parent->deco_color : parent->deco_inh_color;
    }
    // <li value>
    if (pe == PE_NONE && el >= 0 && wdom_is(ss->d, el, T_li)) {
        int vl;
        const char* v = wdom_attr(ss->d, el, A_value, &vl);
        if (v) {
            int32_t m; int u;
            if (cv_number(v, vl, &m, &u)) { s.list_value_set = 1; s.list_value = m / 1000; }
        }
    }
    if (pe == PE_NONE && el >= 0 && wdom_is(ss->d, el, T_ol)) {
        int vl;
        const char* v = wdom_attr(ss->d, el, A_start, &vl);
        if (v) {
            int32_t m; int u;
            if (cv_number(v, vl, &m, &u)) { s.list_value_set = 1; s.list_value = m / 1000; }
        }
        if (wdom_has_attr(ss->d, el, A_reversed)) s.list_value_set |= 2;
    }
    return intern_style(ss, &s);
}

static void bloom_el(const struct wdom* d, int el, int delta) {
    const struct wnode* n = &d->n[el];
    bloom_add(bloom_hash((3u << 16) | n->tag), delta);
    if (n->id) bloom_add(bloom_hash((1u << 16) | n->id), delta);
    const uint16_t* cl = d->classes + n->text;
    for (int i = 0; i < n->nclass; i++) bloom_add(bloom_hash((2u << 16) | cl[i]), delta);
}

static int ensure_nodes(struct wstyleset* ss) {
    int need = ss->d->nn;
    if (need <= ss->node_cap) return 1;
    int nc = need + 256;
    int32_t* a = (int32_t*)w_realloc(ss->node_style, nc * sizeof(int32_t));
    if (!a) return 0;
    ss->node_style = a;
    int32_t* b = (int32_t*)w_realloc(ss->node_pseudo, nc * 5 * sizeof(int32_t));
    if (!b) return 0;
    ss->node_pseudo = b;
    ss->node_cap = nc;
    return 1;
}

void css_compute_all(struct wstyleset* ss, int vw, int vh) {
    if (!initial_ready) initial_init();
    ua_init();
    struct wdom* d = ss->d;
    if (!ensure_nodes(ss)) return;
    if (ss->index_dirty) build_index(ss);
    ss->vw = vw;
    ss->vh = vh;
    eval_mqs(ss);
    // reset computed data (styles are re-interned each pass)
    ss->nstyles = 0;
    ss->nm4 = 0;
    if (ss->m4h) memset(ss->m4h, 0, (size_t)ss->capm4h * sizeof(int32_t));
    for (int i = 0; i < ss->shcap; i++) ss->shash[i] = -1;
    for (int i = 0; i < ss->nvb; i++) w_free(ss->vblocks[i]);
    ss->nvb = 0;
    ss->ngrad = 0;
    // whole capacity: nodes created by scripts after this pass must read "no style"
    for (int i = 0; i < ss->node_cap; i++) {
        ss->node_style[i] = -1;
        for (int k = 0; k < 5; k++) ss->node_pseudo[i * 5 + k] = -1;
    }
    ss->inl.ndecl = 0;
    ss->inl.pool.len = 0;
    // explicit DFS with a parent-style stack
    struct frame { int el; int32_t style; };
    int cap = 1024;
    struct frame* stack = (struct frame*)w_malloc(cap * sizeof(struct frame));
    if (!stack) return;
    memset(bloom, 0, sizeof bloom);
    struct wstyle root_parent;
    memcpy(&root_parent, &initial, sizeof root_parent);
    root_parent.display = D_BLOCK;
    int32_t root_idx = -1;
    int sp = 0;
    // iterate children of the document
    int node = d->n[0].first;
    while (node >= 0) {
        W_PROGRESS();
        int descend = 0;
        if (d->n[node].type == WN_ELEM) {
            // parent style: nearest element frame
            while (sp > 0 && d->n[node].parent != stack[sp - 1].el) { sp--; bloom_el(d, stack[sp].el, -1); }
            const struct wstyle* ps = sp ? &ss->styles[stack[sp - 1].style] : &root_parent;
            const struct wstyle* rs = root_idx >= 0 ? &ss->styles[root_idx] : 0;
            gather(ss, node);
            ss->hints.ndecl = 0;
            ss->hints.pool.len = 0;
            int hf, hc;
            gen_hints(ss, node, &hf, &hc);
            int inf = 0, inc = 0;
            int sl;
            const char* sv = wdom_attr(d, node, A_style, &sl);
            if (sv && sl) csheet_parse_decls(&ss->inl, &d->atoms, sv, sl, &inf, &inc);
            // ps may be invalidated by intern_style realloc: copy it
            struct wstyle pcopy;
            memcpy(&pcopy, ps, sizeof pcopy);
            int32_t si = compute_one(ss, node, PE_NONE, &pcopy, rs, hf, hc, inf, inc);
            if (si < 0) { node = wdom_next(d, node, 0); continue; }
            ss->node_style[node] = si;
            if (ss->styles[si].anim_name) anim_record(ss, node, &ss->styles[si], (uint32_t)wjs_now());
            if (d->n[node].parent == 0) root_idx = si;
            struct wstyle me;
            memcpy(&me, &ss->styles[si], sizeof me);
            if (me.display != D_NONE) {
                const struct wstyle* rs2 = root_idx >= 0 ? &ss->styles[root_idx] : 0;
                struct wstyle rcopy;
                if (rs2) memcpy(&rcopy, rs2, sizeof rcopy);
                // pseudo-elements: only when some matched rule targets them
                int has_b = 0, has_a = 0, has_m = 0, has_fl = 0, has_fletter = 0;
                for (int m = 0; m < ss->nmatch; m++) {
                    int pe = ss->match[m]->sh->rules[ss->match[m]->rule].pseudo;
                    if (pe == PE_BEFORE) has_b = 1;
                    else if (pe == PE_AFTER) has_a = 1;
                    else if (pe == PE_MARKER) has_m = 1;
                    else if (pe == PE_FLINE) has_fl = 1;
                    else if (pe == PE_FLETTER) has_fletter = 1;
                }
                if (has_b) ss->node_pseudo[node * 5] = compute_one(ss, node, PE_BEFORE, &me, rs2 ? &rcopy : 0, 0, 0, 0, 0);
                if (has_a) ss->node_pseudo[node * 5 + 1] = compute_one(ss, node, PE_AFTER, &me, rs2 ? &rcopy : 0, 0, 0, 0, 0);
                if (has_m) ss->node_pseudo[node * 5 + 2] = compute_one(ss, node, PE_MARKER, &me, rs2 ? &rcopy : 0, 0, 0, 0, 0);
                if (has_fl) ss->node_pseudo[node * 5 + 3] = compute_one(ss, node, PE_FLINE, &me, rs2 ? &rcopy : 0, 0, 0, 0, 0);
                if (has_fletter) ss->node_pseudo[node * 5 + 4] = compute_one(ss, node, PE_FLETTER, &me, rs2 ? &rcopy : 0, 0, 0, 0, 0);
                descend = d->n[node].first >= 0;
                if (descend) {
                    if (sp >= cap) {
                        int nc = cap * 2;
                        struct frame* ns = (struct frame*)w_realloc(stack, nc * sizeof(struct frame));
                        if (!ns) break;
                        stack = ns;
                        cap = nc;
                    }
                    stack[sp].el = node;
                    stack[sp].style = si;
                    sp++;
                    bloom_el(d, node, 1);
                }
            }
        }
        if (descend) { node = d->n[node].first; continue; }
        // next sibling or climb
        while (node >= 0 && d->n[node].next < 0) {
            node = d->n[node].parent;
            if (node <= 0) { node = -1; break; }
        }
        if (node >= 0) node = d->n[node].next;
    }
    while (sp > 0) { sp--; bloom_el(d, stack[sp].el, -1); }
    w_free(stack);
    for (int i = 0; i < d->nn; i++) d->n[i].aux = ss->node_style[i];
}

int css_custom_value(const struct wstyleset* ss, const struct wstyle* s, const char* name, int nl, char* out, int cap) {
    const struct wcvar* v = s ? var_find(s->vars, name, nl) : 0;
    if (!v || v->vlen == 0) return -1;
    const char* p = ss->strpool.p + v->val;
    int n = (int)v->vlen;
    while (n > 0 && (unsigned char)*p <= ' ') { p++; n--; }
    while (n > 0 && (unsigned char)p[n - 1] <= ' ') n--;
    if (n >= cap) n = cap - 1;
    memcpy(out, p, (size_t)n);
    out[n] = 0;
    return n;
}

const struct wstyle* css_style_of(const struct wstyleset* ss, int node) {
    if (node < 0 || node >= ss->node_cap || node >= ss->d->nn) return 0;
    int32_t i = ss->node_style[node];
    return i >= 0 ? &ss->styles[i] : 0;
}

const struct wstyle* css_pseudo_of(const struct wstyleset* ss, int node, int which) {
    if (node < 0 || node >= ss->node_cap || which < 1 || which > 5) return 0;
    int32_t i = ss->node_pseudo[node * 5 + which - 1];
    return i >= 0 ? &ss->styles[i] : 0;
}

// Style for an anonymous box: initial values + the parent's inherited ones.
void css_anon_style(const struct wstyle* parent, int display, struct wstyle* out) {
    if (!initial_ready) initial_init();
    memcpy(out, &initial, sizeof *out);
    if (parent) {
        for (int p = 1; p < P_COUNT; p++) if (inherited_prop(p)) copy_prop(out, parent, p);
        out->lh_factor = parent->lh_factor;
        out->vars = parent->vars;
        out->deco_inh = parent->deco_inh | parent->deco_line;
        out->deco_inh_color = parent->deco_line ? parent->deco_color : parent->deco_inh_color;
    }
    out->display = (uint8_t)display;
}
