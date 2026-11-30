// Document controller: DOM + CSS + images + layout + paint.
#include "wdoc.h"
#include "wdom.h"
#include "css.h"
#include "layout.h"
#include "lay_int.h"
#include "paint.h"
#include "image.h"
#include "wurl.h"
#include "wcommon.h"
#include "ablock.h"
#include "css_int.h"
#include "wdoc_int.h"
#include "wjs.h"
#include "font.h"

enum { RES_CSS = WDOC_RK_CSS, RES_IMG = WDOC_RK_IMG, RES_SCRIPT = WDOC_RK_SCRIPT, RES_REQ = WDOC_RK_REQ, RES_FONT = WDOC_RK_FONT };
enum { RS_PENDING, RS_INFLIGHT, RS_DONE, RS_FAILED };
#define SHEET_CACHE_MAX 96

#define MAX_IMAGES 160
#define MAX_IMG_DIM 2048

struct wres {
    char* url;              // absolute (heap)
    uint8_t kind, state;
    int32_t order;          // CSS cascade order key
    char media[96];
    char charset[32];       // RES_CSS: the <link charset> label (@charset/BOM win over it)
    int img;                // RES_IMG: image slot
    char* text;             // RES_CSS: sheet text kept for stylesheet rebuilds
    int tlen;
    char method[8];         // RES_REQ
    char* headers;          // RES_REQ: "Name: value\r\n..." request headers
    char* body;             // RES_REQ: request body (or NULL)
    int blen;
    uint8_t lazy, near_;    // RES_IMG: only <img loading=lazy> uses it; set once its box came within reach of the viewport
    uint8_t stream;         // RES_REQ: fetch() wants the body in pieces (see wdoc_fetch_head)
    uint8_t nocors;         // RES_REQ: a media element's own load (no crossorigin attribute): no CORS check, like a no-cors fetch
    uint8_t cancelled;      // RES_REQ: the page aborted it (XHR abort / AbortController): okai drops the transfer, nothing is delivered
};

struct wdimg {
    int w, h;
    int svg_scale;          // rendered at N x the intrinsic size (crisper)
    uint32_t* px;
    int ext;                // px belongs to someone else (a <video> frame): never freed
    int state;              // 0 pending, 1 ok, 2 failed
    // an SVG image keeps its document: CSS backgrounds paint it as vectors at any size (CSS Images 3 intrinsic size rules)
    struct wdom* sdom; struct wstyleset* sss; int sroot;
    int sw, sh;             // intrinsic width / height in px, -1 = none (absent or a percentage)
    int32_t sratio;         // intrinsic ratio w/h * 65536, 0 = none
    uint8_t use;            // collect_images: 1 = used by lazy <img>, 2 = by anything else
    int res;
    char url[512];
};

struct wdoc {
    char url[8192];
    char base[8192];
    int has_base_el;        // <base href> present (pushState keeps it)
    struct wdom* d;
    struct wstyleset* ss;
    struct wlayout* L;
    int vw, vh;
    int style_dirty, layout_dirty;
    int dl_dirty;           // a control's value changed: re-emit the display list only (no restyle, no relayout)
    uint32_t layout_epoch;  // counts finished layouts (script observers re-measure when it moves)
    struct wpaint_cache pc; // what the last full paint left in the surface (damage-based repaint)
    struct wres* res;
    int nres, capres;
    struct wdimg* img;
    int nimg, capimg;
    int32_t* sheet_order;   // order keys of the sheets in ss (same order)
    int nsheet, capsheet;
    int32_t* node_img;      // DOM node -> image slot (-1)
    int node_img_cap;
    struct wlay_images li;
    struct wpaint_env env;
    // scripting
    int scripting;          // run page scripts (set before wdoc_load)
    int frame_depth;        // 0 = top-level document, n = nested n deep inside <iframe>s (window.parent/top exist)
    char frame_name[64];    // the <iframe name=""> this document lives in (window.name), "" at top level
    struct wjs* js;
    int scroll_y;           // last painted scroll (window.scrollY)
    int focus;              // focused control (document.activeElement), -1
    int styles_dirty;       // <style>/<link> set changed: rebuild the sheets
    int images_dirty;       // image sources changed: rescan
    int last_forced_ms;     // layout forced by a script (throttle)
    int last_layout_ms;     // cost of the last layout pass
    uint32_t anim_last;     // last css-animation tick (wdoc_anim_step)
    int forced_budget;      // ms of script-forced layout still allowed (refills with time, see script_layout_ex)
    int forced_budget_t;    // when it was last refilled
    // parsed stylesheets by content: the set is rebuilt whenever a script touches a <style>/<link> element, and parsing
    // tens of thousands of rules again each time was most of that cost
    struct { uint32_t h1, h2; int len; struct wsheet* sh; } sc[SHEET_CACHE_MAX];
    int nsc, sc_next;
    // adblock hide rules (ablock.c): the built CSS of this document and a
    // mutation flag (the rules are re-collected when scripts change the DOM)
    char* ablock_css;
    int ablock_dirty;
    int ablock_ms;
    unsigned char updating;   // a wdoc_update pass is on the stack (reentrancy guard)
};

// ---- data: URLs --------------------------------------------------------------------

static int b64v(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

static int pct_hex(const char* s, int i, int len) {
    return i + 2 < len && w_ishex((unsigned char)s[i + 1]) && w_ishex((unsigned char)s[i + 2]);
}

char* wdoc_data_url(const char* url, int len, int* out_len, char* mime, int mime_cap) {
    if (len < 5 || !w_ieq_prefix(url, len, "data:")) return 0;
    int comma = -1;
    for (int i = 5; i < len; i++) if (url[i] == ',') { comma = i; break; }
    if (comma < 0) return 0;
    int b64 = 0;
    int mi = 0;
    for (int i = 5; i < comma; i++) {
        if (url[i] == ';') {
            if (w_ieq_prefix(url + i + 1, comma - i - 1, "base64")) b64 = 1;
            break;
        }
        if (mime && mi < mime_cap - 1) mime[mi++] = (char)w_lower((unsigned char)url[i]);
    }
    if (mime && mime_cap > 0) mime[mi] = 0;
    const char* p = url + comma + 1;
    int pl = len - comma - 1;
    char* out = (char*)w_malloc(pl + 1);
    if (!out) return 0;
    int o = 0;
    if (b64) {
        uint32_t acc = 0;
        int bits = 0;
        for (int i = 0; i < pl; i++) {
            int c = (unsigned char)p[i];
            if (c == '%' && pct_hex(p, i, pl)) { c = w_hexval((unsigned char)p[i + 1]) * 16 + w_hexval((unsigned char)p[i + 2]); i += 2; }
            int v = b64v(c);
            if (v < 0) continue;
            acc = (acc << 6) | (uint32_t)v;
            bits += 6;
            if (bits >= 8) { bits -= 8; out[o++] = (char)(acc >> bits); }
        }
    } else {
        for (int i = 0; i < pl; i++) {
            if (p[i] == '%' && pct_hex(p, i, pl)) {
                out[o++] = (char)(w_hexval((unsigned char)p[i + 1]) * 16 + w_hexval((unsigned char)p[i + 2]));
                i += 2;
            } else out[o++] = p[i];
        }
    }
    out[o] = 0;
    *out_len = o;
    return out;
}

// ---- resources ---------------------------------------------------------------------

static int cur_link_el = -1;      // collect_styles: the <link> whose sheet css_request is asked for (-1: an @import)
static int res_add(struct wdoc* d, const char* url, int kind, int32_t order, const char* media, int mlen) {
    for (int i = 0; i < d->nres; i++)
        if (d->res[i].kind == kind && kind == RES_IMG && d->res[i].url && !strcmp(d->res[i].url, url)) return i;
    if (d->nres >= d->capres) {
        int nc = d->capres ? d->capres * 2 : 32;
        struct wres* n = (struct wres*)w_realloc(d->res, nc * sizeof(struct wres));
        if (!n) return -1;
        d->res = n;
        d->capres = nc;
    }
    struct wres* r = &d->res[d->nres];
    memset(r, 0, sizeof *r);
    if (kind == RES_CSS && cur_link_el >= 0) {
        int cl;
        const char* cs = wdom_attr(d->d, cur_link_el, A_charset, &cl);
        if (cs && cl > 0 && cl < 31) { memcpy(r->charset, cs, cl); if (getenv("WCSSDBG")) fprintf(stderr, "[css-enc] %s\n", r->charset); }
    }
    int n = (int)strlen(url);
    r->url = (char*)w_malloc(n + 1);
    if (!r->url) return -1;
    memcpy(r->url, url, n + 1);
    r->kind = (uint8_t)kind;
    r->order = order;
    r->img = -1;
    if (media && mlen > 0) {
        int m = mlen < 95 ? mlen : 95;
        memcpy(r->media, media, m);
        r->media[m] = 0;
    }
    return d->nres++;
}

// ---- SVG documents as images ------------------------------------------------------

static int looks_svg(const char* b, int len) {
    int n = len < 1024 ? len : 1024;
    for (int i = 0; i + 4 <= n; i++)
        if (b[i] == '<' && (b[i + 1] == 's' || b[i + 1] == 'S') && w_ieq_prefix(b + i + 1, n - i - 1, "svg")) return 1;
    return 0;
}

static int32_t svg_len_attr(struct wdom* dom, int el, int atom) {
    int vl;
    const char* v = wdom_attr(dom, el, atom, &vl);
    if (!v) return -1;
    int32_t m; int u;
    if (!cv_number(v, vl, &m, &u) || m <= 0) return -1;
    if (u < vl && v[u] == '%') return -1;
    return m / 1000;
}

// Rasterize an SVG file into straight ARGB (alpha recovered by rendering on
// black and on white).
static int svg_to_image(const char* bytes, int len, int* W, int* H, uint32_t** out) {
    struct wdom* dom = whtml_parse(bytes, len, "utf-8");
    if (!dom) return 0;
    int root = -1;
    for (int i = dom->n[0].first; i >= 0; i = wdom_next(dom, i, 0))
        if (dom->n[i].type == WN_ELEM && dom->n[i].ns == NS_SVG && dom->n[i].tag == T_svg) { root = i; break; }
    if (root < 0) { wdom_free(dom); return 0; }
    int32_t w = svg_len_attr(dom, root, A_width), h = svg_len_attr(dom, root, A_height);
    int vl;
    const char* vb = wdom_attr(dom, root, A_viewbox, &vl);
    int32_t vw = 0, vh = 0;
    if (vb) {
        int32_t v[4]; int k = 0, pos = 0;
        while (k < 4 && pos < vl) {
            while (pos < vl && (vb[pos] == ' ' || vb[pos] == ',')) pos++;
            int32_t m; int u;
            if (!cv_number(vb + pos, vl - pos, &m, &u)) break;
            v[k++] = m;
            pos += u;
        }
        if (k == 4) { vw = v[2] / 1000; vh = v[3] / 1000; }
    }
    if (w <= 0 && h <= 0) { w = vw > 0 ? vw : 300; h = vh > 0 ? vh : 150; }
    else if (w <= 0) w = (vw > 0 && vh > 0) ? h * vw / vh : 300;
    else if (h <= 0) h = (vw > 0 && vh > 0) ? w * vh / vw : 150;
    // render small icons at 2x for crisper downscaling, cap large ones
    int scale = (w < 128 && h < 128) ? 2 : 1;
    int RW = w * scale, RH = h * scale;
    while (RW > 1024 || RH > 1024) { RW /= 2; RH /= 2; }
    if (RW < 1) RW = 1;
    if (RH < 1) RH = 1;
    struct wstyleset* ss = css_set_new(dom);
    if (!ss) { wdom_free(dom); return 0; }
    // <style> elements inside the SVG
    for (int i = dom->n[0].first; i >= 0; i = wdom_next(dom, i, 0)) {
        if (dom->n[i].type != WN_ELEM || dom->n[i].tag != T_style) continue;
        char buf[16384];
        int n = wdom_text_content(dom, i, buf, sizeof buf);
        css_set_add_sheet(ss, buf, n, "", -1);
    }
    css_compute_all(ss, RW, RH);
    uint32_t* black = (uint32_t*)w_malloc((size_t)RW * RH * 4);
    uint32_t* white = (uint32_t*)w_malloc((size_t)RW * RH * 4);
    if (!black || !white) { w_free(black); w_free(white); css_set_free(ss); wdom_free(dom); return 0; }
    struct wsurf sf;
    sf.w = RW; sf.h = RH; sf.stride = RW;
    sf.px = black;
    ws_reset_clip(&sf);
    for (int i = 0; i < RW * RH; i++) black[i] = 0;
    wsvg_paint(&sf, dom, ss, root, 0, 0, RW, RH, 0xFF000000, 255);
    sf.px = white;
    ws_reset_clip(&sf);
    for (int i = 0; i < RW * RH; i++) white[i] = 0xFFFFFF;
    wsvg_paint(&sf, dom, ss, root, 0, 0, RW, RH, 0xFF000000, 255);
    for (int i = 0; i < RW * RH; i++) {
        uint32_t b = black[i], wh = white[i];
        int a = 255 - (int)(((wh >> 8) & 255) - ((b >> 8) & 255));
        if (a < 0) a = 0;
        if (a > 255) a = 255;
        uint32_t px = 0;
        if (a) {
            int r = ((b >> 16) & 255) * 255 / a, g = ((b >> 8) & 255) * 255 / a, bl = (b & 255) * 255 / a;
            if (r > 255) r = 255;
            if (g > 255) g = 255;
            if (bl > 255) bl = 255;
            px = ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl;
        }
        black[i] = px;
    }
    w_free(white);
    css_set_free(ss);
    wdom_free(dom);
    *W = RW / scale > 0 ? RW : RW;
    *H = RH;
    *out = black;
    return scale;
}

static void svg_free(struct wdimg* im) {
    if (im->sss) css_set_free(im->sss);
    if (im->sdom) wdom_free(im->sdom);
    im->sss = 0; im->sdom = 0;
}

// Parse an SVG file again and keep it for vector painting; fills the intrinsic size and ratio
static void svg_keep(struct wdoc* d, int slot, const char* bytes, int len) {
    // The SVG's own style pass can pump the engine (W_PROGRESS), and the pump may
    // grow d->img/d->res: never keep a struct wdimg pointer across css_compute_all.
    d->img[slot].sw = -1;
    d->img[slot].sh = -1;
    d->img[slot].sratio = 0;
    struct wdom* dom = whtml_parse(bytes, len, "utf-8");
    if (!dom) return;
    int root = -1;
    for (int i = dom->n[0].first; i >= 0; i = wdom_next(dom, i, 0))
        if (dom->n[i].type == WN_ELEM && dom->n[i].ns == NS_SVG && dom->n[i].tag == T_svg) { root = i; break; }
    if (root < 0) { wdom_free(dom); return; }
    int vl;
    const char* av;
    int32_t w = -1, h = -1;
    int32_t m; int u;
    av = wdom_attr(dom, root, A_width, &vl);
    if (av && cv_number(av, vl, &m, &u) && m > 0 && !(u < vl && av[u] == '%')) w = m;
    av = wdom_attr(dom, root, A_height, &vl);
    if (av && cv_number(av, vl, &m, &u) && m > 0 && !(u < vl && av[u] == '%')) h = m;
    const char* vb = wdom_attr(dom, root, A_viewbox, &vl);
    int32_t vw = 0, vh = 0;
    if (vb) {
        int32_t v[4]; int k = 0, pos = 0;
        while (k < 4 && pos < vl) {
            while (pos < vl && (vb[pos] == ' ' || vb[pos] == ',')) pos++;
            if (!cv_number(vb + pos, vl - pos, &m, &u)) break;
            v[k++] = m;
            pos += u;
        }
        if (k == 4 && v[2] > 0 && v[3] > 0) { vw = v[2]; vh = v[3]; }
    }
    int32_t sw = w > 0 ? w / 1000 : -1;
    int32_t sh = h > 0 ? h / 1000 : -1;
    int64_t rt = 0;
    if (w > 0 && h > 0) rt = w_div64((int64_t)w * 65536, h);      // width and height give the ratio; else the viewBox
    else if (vw > 0) rt = w_div64((int64_t)vw * 65536, vh);
    int32_t sratio = rt > 0x7FFFFFFF ? 0x7FFFFFFF : (int32_t)rt;
    struct wstyleset* ss = css_set_new(dom);
    if (!ss) {
        struct wdimg* im = &d->img[slot];
        im->sw = sw; im->sh = sh; im->sratio = sratio;
        wdom_free(dom);
        return;
    }
    // Publish the intrinsic size before the style pass: a nested paint may use the image
    struct wdimg* im = &d->img[slot];
    im->sw = sw; im->sh = sh; im->sratio = sratio;
    for (int i = dom->n[0].first; i >= 0; i = wdom_next(dom, i, 0)) {
        if (dom->n[i].type != WN_ELEM || dom->n[i].tag != T_style) continue;
        char buf[16384];
        int n = wdom_text_content(dom, i, buf, sizeof buf);
        css_set_add_sheet(ss, buf, n, "", -1);
    }
    css_compute_all(ss, 300, 150);
    // css_compute_all may have pumped the engine, which can realloc d->img
    im = &d->img[slot];
    im->sdom = dom; im->sss = ss; im->sroot = root;
}

static void img_decode_into(struct wdoc* d, int slot, const char* bytes, int len) {
    int w = 0, h = 0;
    uint32_t* px = 0;
    if (len > 0 && looks_svg(bytes, len)) {
        int sc = svg_to_image(bytes, len, &w, &h, &px);
        if (sc) {
            struct wdimg* im = &d->img[slot];
            im->px = px;
            im->w = w;
            im->h = h;
            im->svg_scale = sc;
            im->state = 1;
            svg_keep(d, slot, bytes, len);
        } else d->img[slot].state = 2;
        return;
    }
    if (len > 0 && wimage_decode((const uint8_t*)bytes, len, MAX_IMG_DIM, &w, &h, &px)) {
        struct wdimg* im = &d->img[slot];
        im->w = w;
        im->h = h;
        im->px = px;
        im->state = 1;
    } else {
        d->img[slot].state = 2;
    }
}

// Find or register an image by absolute URL; returns slot.
static int img_slot(struct wdoc* d, const char* url) {
    for (int i = 0; i < d->nimg; i++) if (!strcmp(d->img[i].url, url)) return i;
    if (d->nimg >= MAX_IMAGES) return -1;
    if (d->nimg >= d->capimg) {
        int nc = d->capimg ? d->capimg * 2 : 32;
        struct wdimg* n = (struct wdimg*)w_realloc(d->img, nc * sizeof(struct wdimg));
        if (!n) return -1;
        d->img = n;
        d->capimg = nc;
    }
    struct wdimg* im = &d->img[d->nimg];
    memset(im, 0, sizeof *im);
    int n = (int)strlen(url);
    if (n > 511) n = 511;
    memcpy(im->url, url, n);
    im->url[n] = 0;
    im->res = -1;
    int slot = d->nimg++;
    if (w_ieq_prefix(url, n, "data:")) {
        int bl;
        char mime[64];
        char* bytes = wdoc_data_url(url, (int)strlen(url), &bl, mime, sizeof mime);
        if (bytes) {
            img_decode_into(d, slot, bytes, bl);
            w_free(bytes);
        } else im->state = 2;
    } else if (w_ieq_prefix(url, n, "http:") || w_ieq_prefix(url, n, "https:")) {
        int r = res_add(d, url, RES_IMG, 0, 0, 0);
        if (r >= 0) { d->res[r].img = slot; d->img[slot].res = r; }
    } else im->state = 2;
    return slot;
}

// choose the image URL for an <img> (src / srcset / lazy-load data-src)
static int pick_img_url(struct wdoc* d, int el, char* out, int cap) {
    struct wdom* dom = d->d;
    int sl;
    const char* src = wdom_attr(dom, el, A_src, &sl);
    int lazy_l;
    const char* lazy = wdom_attr_s(dom, el, "data-src", &lazy_l);
    if (!lazy) lazy = wdom_attr_s(dom, el, "data-lazy-src", &lazy_l);
    if (lazy && (!src || (sl > 5 && w_ieq_prefix(src, sl, "data:")))) { src = lazy; sl = lazy_l; }
    char tmp[1024];
    if (!src || !sl) {
        int ssl;
        const char* ss = wdom_attr(dom, el, A_srcset, &ssl);
        if (!ss) ss = wdom_attr_s(dom, el, "data-srcset", &ssl);
        if (!ss) return 0;
        int i = 0;
        while (i < ssl && w_isspace((unsigned char)ss[i])) i++;
        int st = i;
        while (i < ssl && !w_isspace((unsigned char)ss[i]) && ss[i] != ',') i++;
        int n = i - st < 1023 ? i - st : 1023;
        memcpy(tmp, ss + st, n);
        tmp[n] = 0;
        src = tmp;
        sl = n;
    }
    if (sl <= 0) return 0;
    if (w_ieq_prefix(src, sl, "data:")) {
        int n = sl < cap - 1 ? sl : cap - 1;
        memcpy(out, src, n);
        out[n] = 0;
        return n;
    }
    return wurl_resolve(d->base, src, sl, out, cap) > 0;
}

static int lay_img_node(void* ctx, int node, int* w, int* h) {
    struct wdoc* d = (struct wdoc*)ctx;
    *w = *h = 0;
    if (node < 0 || node >= d->d->nn || node >= d->node_img_cap || !d->node_img) return -1;
    int slot = d->node_img[node];
    if (slot < 0) return -1;
    if (d->img[slot].state == 1) {
        int sc = d->img[slot].svg_scale > 0 ? d->img[slot].svg_scale : 1;
        *w = d->img[slot].w / sc;
        *h = d->img[slot].h / sc;
    }
    return slot;
}

// intrinsic size (px, -1 = none) and ratio (w/h * 65536, 0 = none) of a CSS background image
static int lay_img_info(void* ctx, int id, int* w, int* h, int32_t* ratio) {
    struct wdoc* d = (struct wdoc*)ctx;
    *w = *h = -1; *ratio = 0;
    if (id < 0 || id >= d->nimg || d->img[id].state != 1) return 0;
    struct wdimg* im = &d->img[id];
    if (im->sdom) { *w = im->sw; *h = im->sh; *ratio = im->sratio; return 1; }
    int sc = im->svg_scale > 0 ? im->svg_scale : 1;
    *w = im->w / sc; *h = im->h / sc;
    if (*w > 0 && *h > 0) *ratio = (int32_t)w_div64((int64_t)*w * 65536, *h);
    return 1;
}

static int paint_img_svg(void* ctx, int id, struct wdom** dom, const struct wstyleset** ss, int* root) {
    struct wdoc* d = (struct wdoc*)ctx;
    if (id < 0 || id >= d->nimg || d->img[id].state != 1 || !d->img[id].sdom) return 0;
    *dom = d->img[id].sdom; *ss = d->img[id].sss; *root = d->img[id].sroot;
    return 1;
}

static int lay_img_url(void* ctx, const char* url, int* w, int* h) {
    struct wdoc* d = (struct wdoc*)ctx;
    *w = *h = 0;
    int slot = img_slot(d, url);
    if (slot < 0) return -1;
    if (d->img[slot].state == 1) {
        int sc = d->img[slot].svg_scale > 0 ? d->img[slot].svg_scale : 1;
        *w = d->img[slot].w / sc;
        *h = d->img[slot].h / sc;
    }
    return slot;
}

// Identity of what image `id` paints, for the damage-based repaint: 0 = it changes without the layout noticing (video frames, canvases).
static uint32_t paint_img_sig(void* ctx, int id) {
    struct wdoc* d = (struct wdoc*)ctx;
    if (id < 0 || id >= d->nimg || d->img[id].state != 1) return 1;
    if (d->img[id].ext) return 0;
    uint32_t h = (uint32_t)(uintptr_t)d->img[id].px * 2654435761u;
    h ^= (uint32_t)d->img[id].w * 40503u ^ (uint32_t)d->img[id].h << 16 ^ (uint32_t)d->img[id].svg_scale << 8;
    return h | 2;
}

static const struct wimg* paint_img(void* ctx, int id) {
    struct wdoc* d = (struct wdoc*)ctx;
    static struct wimg tmp;
    if (id < 0 || id >= d->nimg || d->img[id].state != 1) return 0;
    tmp.w = d->img[id].w;
    tmp.h = d->img[id].h;
    tmp.px = d->img[id].px;
    tmp.opaque = d->img[id].ext == 1;  // video frames carry alpha 0xFF (canvas bitmaps, ext == 2, do not)
    return &tmp;
}

// ---- lifecycle -----------------------------------------------------------------------

struct wdoc* wdoc_new(void) {
    struct wdoc* d = (struct wdoc*)w_calloc(1, sizeof(struct wdoc));
    if (!d) return 0;
    d->vw = 1024;
    d->vh = 768;
    d->focus = -1;
    d->li.ctx = d;
    d->li.for_node = lay_img_node;
    d->li.for_url = lay_img_url;
    d->li.info = lay_img_info;
    return d;
}

void wdoc_set_frame(struct wdoc* d, int depth) { if (d) d->frame_depth = depth; }
int wdoc_frame_depth(struct wdoc* d) { return d ? d->frame_depth : 0; }
void wdoc_set_frame_name(struct wdoc* d, const char* name) {
    if (!d) return;
    int i = 0;
    if (name) while (name[i] && i < (int)sizeof d->frame_name - 1) { d->frame_name[i] = name[i]; i++; }
    d->frame_name[i] = 0;
}
const char* wdoc_frame_name(struct wdoc* d) { return d ? d->frame_name : ""; }

static int doc_clear(struct wdoc* d) {
    if (d->js && !wjs_free(d->js)) return 0;   // deferred: the realm's slice is mid-run; the DOM it references must stay too
    d->js = 0;
    if (d->L) wlay_free(d->L);
    if (d->ss) css_set_free(d->ss);
    for (int i = 0; i < d->nsc; i++) css_sheet_unref(d->sc[i].sh);
    d->nsc = d->sc_next = 0;
    if (d->d) wdom_free(d->d);
    for (int i = 0; i < d->nimg; i++) { svg_free(&d->img[i]); if (!d->img[i].ext) w_free(d->img[i].px); }
    w_free(d->img);
    for (int i = 0; i < d->nres; i++) {
        w_free(d->res[i].url);
        w_free(d->res[i].text);
        w_free(d->res[i].headers);
        w_free(d->res[i].body);
    }
    w_free(d->res);
    w_free(d->sheet_order);
    w_free(d->node_img);
    w_free(d->ablock_css);
    d->L = 0; d->ss = 0; d->d = 0; d->img = 0; d->res = 0; d->sheet_order = 0; d->node_img = 0;
    d->ablock_css = 0;
    d->nimg = d->capimg = d->nres = d->capres = d->nsheet = d->capsheet = d->node_img_cap = 0;
    d->styles_dirty = d->images_dirty = 0;
    d->focus = -1;
    return 1;
}

// CSS request: reuse a fetched sheet (stylesheet rebuilds), retarget a
// pending one, or queue a new fetch.
static void add_sheet_ordered(struct wdoc* d, const char* text, int len, const char* base, int32_t order,
                              const char* media, int mlen, const char* enc);
static void font_request(struct wdoc* d, const char* url, const char* family);
static int rel_has(const char* rel, int rl, const char* word);

// Tell the script realm that every <link rel=stylesheet> pointing at `url` has loaded (ok) or failed.
static void link_events(struct wdoc* d, const char* url, int ok) {
    if (!d->js || !d->d) return;
    struct wdom* dom = d->d;
    char abs[2048];
    for (int el = dom->n[0].first; el >= 0; el = wdom_next(dom, el, 0)) {
        if (dom->n[el].type != WN_ELEM || dom->n[el].ns != NS_HTML || dom->n[el].tag != T_link) continue;
        int rl, hl;
        const char* rel = wdom_attr(dom, el, A_rel, &rl);
        const char* href = wdom_attr(dom, el, A_href, &hl);
        if (!rel || !href || !rel_has(rel, rl, "stylesheet")) continue;
        if (wurl_resolve(d->base, href, hl, abs, sizeof abs) <= 0 || strcmp(abs, url)) continue;
        wjs_link_event(d->js, el, ok);
    }
}

static void css_request(struct wdoc* d, const char* url, int32_t order, const char* media, int mlen) {
    for (int i = 0; i < d->nres; i++) {
        struct wres* r = &d->res[i];
        if (r->kind != RES_CSS || strcmp(r->url, url)) continue;
        if (r->state == RS_DONE) {
            if (r->text) add_sheet_ordered(d, r->text, r->tlen, r->url, order, media, mlen, r->charset[0] ? r->charset : 0);
            if (cur_link_el >= 0 && d->js) wjs_link_event(d->js, cur_link_el, 1);    // a link added after its sheet was fetched
        } else if (r->state == RS_FAILED) {
            if (cur_link_el >= 0 && d->js) wjs_link_event(d->js, cur_link_el, 0);
        } else if (r->state <= RS_INFLIGHT) {
            r->order = order;
            int m = mlen < 95 ? mlen : 95;
            if (media && m > 0) memcpy(r->media, media, m);
            r->media[m > 0 ? m : 0] = 0;
        }
        return;
    }
    res_add(d, url, RES_CSS, order, media, mlen);
}

void wdoc_free(struct wdoc* d) {
    if (d) wpaint_cache_free(&d->pc);
    if (!d) return;
    if (!doc_clear(d)) {
#if defined(KERNEL) && KERNEL
        { extern void serial_printf(const char* fmt, ...); extern unsigned long tick_count;
          serial_printf("[wdoc] teardown deferred (realm mid-run) tick=%lu\n", tick_count); }
#endif
        return;   // the whole document struct stays allocated; nothing points at it any more
    }
    w_free(d);
}

static void add_sheet_ordered(struct wdoc* d, const char* text, int len, const char* base, int32_t order,
                              const char* media, int mlen, const char* enc) {
    int pos = 0;
    while (pos < d->nsheet && d->sheet_order[pos] <= order) pos++;
    if (d->nsheet >= d->capsheet) {
        int nc = d->capsheet ? d->capsheet * 2 : 16;
        int32_t* n = (int32_t*)w_realloc(d->sheet_order, nc * sizeof(int32_t));
        if (!n) return;
        d->sheet_order = n;
        d->capsheet = nc;
    }
    // an identical sheet parsed before (same text, base and media) is shared instead of parsed again
    uint32_t h1 = 2166136261u, h2 = 0x9E3779B9u;
    for (int i = 0; i < len; i++) { h1 = (h1 ^ (unsigned char)text[i]) * 16777619u; h2 = (h2 + (unsigned char)text[i]) * 0x01000193u ^ (h2 >> 15); }
    for (const char* q = base ? base : ""; *q; q++) { h1 = (h1 ^ (unsigned char)*q) * 16777619u; h2 = (h2 + (unsigned char)*q + 1) * 0x01000193u ^ (h2 >> 15); }
    h1 = (h1 ^ 0xFF) * 16777619u;
    for (int i = 0; media && i < mlen; i++) { h1 = (h1 ^ (unsigned char)media[i]) * 16777619u; h2 = (h2 + (unsigned char)media[i] + 2) * 0x01000193u ^ (h2 >> 15); }
    int at = -1;
    for (int i = 0; i < d->nsc; i++)
        if (d->sc[i].h1 == h1 && d->sc[i].h2 == h2 && d->sc[i].len == len) { at = css_set_add_shared(d->ss, d->sc[i].sh, pos); break; }
    if (at < 0) {
        at = css_set_add_sheet_enc(d->ss, text, len, base, pos, media, mlen, enc);
        if (at >= 0) {
            int slot;
            if (d->nsc < SHEET_CACHE_MAX) slot = d->nsc++;
            else { slot = d->sc_next++ % SHEET_CACHE_MAX; css_sheet_unref(d->sc[slot].sh); }      // evict the oldest
            struct wsheet* sh = css_set_sheet_at(d->ss, at);
            css_sheet_ref(sh);
            d->sc[slot].h1 = h1; d->sc[slot].h2 = h2; d->sc[slot].len = len; d->sc[slot].sh = sh;
        }
    }
    if (at < 0) return;
    for (int i = d->nsheet; i > at; i--) d->sheet_order[i] = d->sheet_order[i - 1];
    d->sheet_order[at] = order;
    d->nsheet++;
    d->style_dirty = 1;
    // newly discovered @imports: fetch them, cascading just before this sheet
    char urls[16][256];
    int before[16];
    int n = css_set_pending_imports(d->ss, urls, before, 16);
    for (int k = 0; k < n; k++) {
        css_set_mark_import_done(d->ss, urls[k]);
        int32_t o = d->sheet_order[before[k] < d->nsheet ? before[k] : d->nsheet - 1] - 256 + k;
        css_request(d, urls[k], o, 0, 0);
    }
    // newly discovered @font-face src urls: fetch + register (family rides
    // in r->media, unused for this kind)
    char fams[16][64];
    n = css_set_pending_fontfaces(d->ss, urls, fams, 16);
    for (int k = 0; k < n; k++) {
        css_set_mark_fontface_done(d->ss, urls[k]);
        font_request(d, urls[k], fams[k]);
    }
}

// @font-face src: dedupe by url, or queue the fetch (family kept in media).
static void font_request(struct wdoc* d, const char* url, const char* family) {
    for (int i = 0; i < d->nres; i++) {
        struct wres* r = &d->res[i];
        if (r->kind == RES_FONT && !strcmp(r->url, url)) return;
        if (r->kind == RES_CSS && !strcmp(r->url, url)) return;   // a sheet doubles as a font? rare, but never fetch twice
    }
    res_add(d, url, RES_FONT, 0, family, (int)strlen(family));
}

static int rel_has(const char* rel, int rl, const char* word) {
    int wl = (int)strlen(word);
    for (int i = 0; i + wl <= rl; i++)
        if ((i == 0 || w_isspace((unsigned char)rel[i - 1])) && w_ieq_prefix(rel + i, rl - i, word) &&
            (i + wl == rl || w_isspace((unsigned char)rel[i + wl])))
            return 1;
    return 0;
}

// Stylesheets of the document in tree order: <style> text and
// <link rel=stylesheet> (fetched, or queued). Used at load and whenever
// scripts add/remove/edit style elements (the set is rebuilt from scratch).
static void collect_styles(struct wdoc* d) {
    struct wdom* dom = d->d;
    int32_t idx = 0;
    char abs[2048];
    for (int el = dom->n[0].first; el >= 0; el = wdom_next(dom, el, 0)) {
        if (dom->n[el].type != WN_ELEM || dom->n[el].ns != NS_HTML) continue;
        int tag = dom->n[el].tag;
        idx++;
        if (tag == T_style) {
            if (wdom_has_attr(dom, el, A_disabled)) continue;
            int tl = 0;
            for (int c = dom->n[el].first; c >= 0; c = dom->n[c].next) if (dom->n[c].type == WN_TEXT) tl += (int)dom->n[c].tlen;
            char* buf = (char*)w_malloc(tl + 1);
            if (!buf) continue;
            int got = wdom_text_content(dom, el, buf, tl + 1);
            int ml;
            const char* media = wdom_attr(dom, el, A_media, &ml);
            add_sheet_ordered(d, buf, got, d->base, idx * 1024, media, media ? ml : 0, 0);
            w_free(buf);
        } else if (tag == T_link) {
            int rl, hl;
            const char* rel = wdom_attr(dom, el, A_rel, &rl);
            const char* href = wdom_attr(dom, el, A_href, &hl);
            if (!rel || !href || !rel_has(rel, rl, "stylesheet") || rel_has(rel, rl, "alternate")) continue;
            if (wdom_has_attr(dom, el, A_disabled)) continue;
            if (wurl_resolve(d->base, href, hl, abs, sizeof abs) <= 0) continue;
            int ml;
            const char* media = wdom_attr(dom, el, A_media, &ml);
            if (media && (w_ieq(media, ml, "print") || w_ieq(media, ml, "speech"))) continue;
            cur_link_el = el;
            css_request(d, abs, idx * 1024, media, media ? ml : 0);
            cur_link_el = -1;
        }
    }
}

static int node_img_grow(struct wdoc* d) {
    int need = d->d->nn + 1;
    if (need <= d->node_img_cap && d->node_img) return 1;
    int nc = need + 512;
    int32_t* n = (int32_t*)w_realloc(d->node_img, nc * sizeof(int32_t));
    if (!n) return 0;
    for (int i = d->node_img ? d->node_img_cap : 0; i < nc; i++) n[i] = -1;
    d->node_img = n;
    d->node_img_cap = nc;
    return 1;
}

// <img>/<input type=image>/<video poster> -> image slots (re-run when
// scripts change sources: lazy loaders swap data-src into src)
static void collect_images(struct wdoc* d) {
    struct wdom* dom = d->d;
    if (!node_img_grow(d)) return;
    char abs[1024];
    for (int i = 0; i < d->nimg; i++) d->img[i].use = 0;
    for (int el = dom->n[0].first; el >= 0; el = wdom_next(dom, el, 0)) {
        if (dom->n[el].type != WN_ELEM || dom->n[el].ns != NS_HTML) continue;
        int tag = dom->n[el].tag;
        int slot = -2;
        if (tag == T_img || (tag == T_input && wdom_attr(dom, el, A_type, &(int){0}) &&
                             w_ieq(wdom_attr(dom, el, A_type, &(int){0}), 5, "image"))) {
            slot = pick_img_url(d, el, abs, sizeof abs) > 0 ? img_slot(d, abs) : -1;
            if (slot >= 0) {
                int ll;
                const char* lz = wdom_attr_s(dom, el, "loading", &ll);
                d->img[slot].use |= (tag == T_img && lz && ll == 4 && w_ieq(lz, 4, "lazy")) ? 1 : 2;
            }
        } else if (tag == T_object || tag == T_embed) {
            // <object data> / <embed src> holding an image is drawn like an <img>
            int ul, tl;
            const char* u = wdom_attr_s(dom, el, tag == T_object ? "data" : "src", &ul);
            const char* ty = wdom_attr_s(dom, el, "type", &tl);
            int img = u && ul > 0 && ((ty && tl >= 6 && w_ieq_prefix(ty, tl, "image/")) || w_ieq_prefix(u, ul, "data:image/") ||
                                      (ul > 4 && (w_ieq(u + ul - 4, 4, ".png") || w_ieq(u + ul - 4, 4, ".jpg") || w_ieq(u + ul - 4, 4, ".gif") ||
                                                  w_ieq(u + ul - 4, 4, ".svg") || w_ieq(u + ul - 4, 4, ".bmp") || (ul > 5 && w_ieq(u + ul - 5, 5, ".jpeg")))));
            slot = -1;
            if (img) {
                if (w_ieq_prefix(u, ul, "data:")) { int n = ul < (int)sizeof abs - 1 ? ul : (int)sizeof abs - 1; memcpy(abs, u, (size_t)n); abs[n] = 0; slot = img_slot(d, abs); }
                else if (wurl_resolve(d->base, u, ul, abs, sizeof abs) > 0) slot = img_slot(d, abs);
            }
            if (slot >= 0) d->img[slot].use |= 2;
        } else if (tag == T_video) {
            int pl;
            const char* poster = wdom_attr_s(dom, el, "poster", &pl);
            slot = (poster && wurl_resolve(d->base, poster, pl, abs, sizeof abs) > 0) ? img_slot(d, abs) : -1;
        }
        if (slot != -2 && !(d->node_img[el] >= 0 && d->img[d->node_img[el]].ext)) d->node_img[el] = slot;
    }
    for (int i = 0; i < d->nimg; i++) {
        int r = d->img[i].res;
        if (r >= 0 && r < d->nres) d->res[r].lazy = d->img[i].use == 1;
    }
}

// Does the document need a script realm? (<script> elements or inline
// on* handlers.) Pages without either never pay for a script realm.
static int doc_wants_scripts(struct wdoc* d) {
    struct wdom* dom = d->d;
    for (int el = dom->n[0].first; el >= 0; el = wdom_next(dom, el, 0)) {
        if (dom->n[el].type != WN_ELEM) continue;
        if (wdom_is(dom, el, T_script)) return 1;
        for (int a = dom->n[el].attr; a >= 0; a = dom->a[a].next) {
            int nl;
            const char* nm = watom_name(&dom->atoms, dom->a[a].name, &nl);
            if (nl > 2 && nm[0] == 'o' && nm[1] == 'n') return 1;
        }
    }
    return 0;
}

// The adblock hide rules (ablock.c) sort last in the cascade and carry
// !important, so plain author CSS cannot override them.
static void ablock_sheet_add(struct wdoc* d) {
    if (!d->ablock_css) return;
    add_sheet_ordered(d, d->ablock_css, (int)strlen(d->ablock_css), 0, 0x7F000000, 0, 0, 0);
}

// (Re)build the hide-rule CSS for the document: ablock_doc_css matches the
// lists against this host and against the element names the DOM uses.
static void ablock_sheet_text(struct wdoc* d) {
    if (!ablock_ready()) { d->ablock_dirty = 1; return; }
    char h[128];
    if (wurl_host(d->url, h, sizeof h) <= 0) h[0] = 0;
    char* css = ablock_doc_css(d->d, h);
    if (d->ablock_css) w_free(d->ablock_css);
    d->ablock_css = css;
    d->ablock_dirty = 0;
    d->ablock_ms = wjs_now();
}

// The page's adblock rules, re-collected when scripts change the DOM
// (wjs_inserted/wjs_attr_changed set the flag; wdoc_update rebuilds).
void wdoc_ablock_touch(struct wdoc* d) {
    if (d) d->ablock_dirty = 1;
}

static void rebuild_styles(struct wdoc* d) {
    if (d->ss) css_set_free(d->ss);
    d->ss = css_set_new(d->d);
    d->nsheet = 0;
    if (!d->ss) return;
    css_set_doc_base(d->ss, d->base);
    collect_styles(d);
    ablock_sheet_add(d);          // the set is rebuilt from scratch: ours goes back in
    d->style_dirty = 1;
    d->layout_dirty = 1;
}

int wdoc_load(struct wdoc* d, const char* url, const char* html, int len, const char* charset) {
    if (!doc_clear(d)) {
#if defined(KERNEL) && KERNEL
        { extern void serial_printf(const char* fmt, ...); extern unsigned long tick_count;
          serial_printf("[wdoc] load deferred (old realm mid-run) tick=%lu\n", tick_count); }
#endif
        return -1;   // the old realm owns this document until its task ends: this load is dropped
    }
    int n = (int)strlen(url);
    if (n > (int)sizeof d->url - 1) n = (int)sizeof d->url - 1;
    memcpy(d->url, url, n);
    d->url[n] = 0;
    memcpy(d->base, d->url, n + 1);
    d->d = whtml_parse_ex(html, len, charset, d->scripting);
    if (!d->d) return -1;
    struct wdom* dom = d->d;
    // <base href>
    int be = wdom_first_tag(dom, T_base);
    d->has_base_el = 0;
    if (be >= 0) {
        int hl;
        const char* h = wdom_attr(dom, be, A_href, &hl);
        if (h && wurl_resolve(d->url, h, hl, d->base, sizeof d->base) > 0) d->has_base_el = 1;
    }
    d->ss = css_set_new(dom);
    if (!d->ss) return -1;
    css_set_doc_base(d->ss, d->base);
    collect_styles(d);
    ablock_sheet_text(d);         // the hide rules are in before the first paint (no flash)
    ablock_sheet_add(d);
    collect_images(d);
    d->style_dirty = 1;
    d->layout_dirty = 1;
    if (d->scripting && doc_wants_scripts(d)) {
        d->js = wjs_new(d);
        if (d->js) {
            // the adblocker's scriptlets go in before anything of the page's
            char sh[128] = {0};
            wurl_host(d->url, sh, sizeof sh);
            char* sc = ablock_doc_scriptlets(sh);
            if (sc) {
                wjs_inject_scriptlets(d->js, sc, (int)strlen(sc));
                w_free(sc);
            }
            wjs_scan_scripts(d->js);
        }
    }
    return 0;
}

// A lazy image whose box has not come near the viewport yet: not fetched, and not counted as pending either (the page
// is done loading without it).
static int res_deferred(const struct wres* r) {
    return r->kind == RES_IMG && r->lazy && !r->near_ && r->state == RS_PENDING;
}

int wdoc_next_fetch(struct wdoc* d, char* url, int cap) {
    // stylesheets first (they gate the first meaningful paint), then
    // scripts and script requests (in request order), then images
    for (int pass = 0; pass < 3; pass++)
        for (int i = 0; i < d->nres; i++) {
            struct wres* r = &d->res[i];
            int p = r->kind == RES_CSS ? 0 : r->kind == RES_IMG ? 2 : 1;
            if (r->state != RS_PENDING || p != pass || res_deferred(r)) continue;
            r->state = RS_INFLIGHT;
            int n = (int)strlen(r->url);
            if (n > cap - 1) n = cap - 1;
            memcpy(url, r->url, n);
            url[n] = 0;
            return i;
        }
    return -1;
}

int wdoc_is_css(struct wdoc* d, int id) { return id >= 0 && id < d->nres && d->res[id].kind == RES_CSS; }
int wdoc_res_kind(struct wdoc* d, int id) { return id >= 0 && id < d->nres ? d->res[id].kind : -1; }

int wdoc_fetch_info(struct wdoc* d, int id, const char** method, const char** headers, const char** body, int* blen) {
    if (id < 0 || id >= d->nres) return -1;
    struct wres* r = &d->res[id];
    *method = r->kind == RES_REQ && r->method[0] ? r->method : "GET";
    *headers = r->headers;
    *body = r->body;
    *blen = r->blen;
    return r->kind;
}

int wdoc_pending(struct wdoc* d) {
    int n = 0;
    for (int i = 0; i < d->nres; i++) if (d->res[i].state <= RS_INFLIGHT && !res_deferred(&d->res[i])) n++;
    return n;
}

void wdoc_fetch_done(struct wdoc* d, int id, const char* bytes, int len, const char* ctype) {
    wdoc_fetch_done2(d, id, bytes, len, ctype, (len < 0 || !bytes) ? 0 : 200, 0, 0);
}

static void origin_part(const char* u, char* out, int cap) {
    int i = 0, slashes = 0;
    for (; u[i] && i < cap - 1; i++) {
        if (u[i] == '/' && ++slashes == 3) break;
        out[i] = (char)w_lower((unsigned char)u[i]);
    }
    out[i] = 0;
}

// CORS for script requests: a cross-origin response is readable only with
// Access-Control-Allow-Origin: * or the document's origin.
static int cors_ok(struct wdoc* d, const char* url, const char* headers) {
    char a[512], b[512];
    origin_part(d->url, a, sizeof a);
    origin_part(url, b, sizeof b);
    if (!strcmp(a, b)) return 1;
    if (!headers) return 0;
    const char* h = headers;
    while (*h) {
        const char* e = h;
        while (*e && *e != '\n') e++;
        int ll = (int)(e - h);
        if (w_ieq_prefix(h, ll, "access-control-allow-origin:")) {
            const char* v = h + 28;
            while (v < e && *v == ' ') v++;
            int vl = (int)(e - v);
            while (vl > 0 && (v[vl - 1] == '\r' || v[vl - 1] == ' ')) vl--;
            if (vl == 1 && v[0] == '*') return 1;
            if (vl == (int)strlen(a) && w_ieq_n(v, a, vl)) return 1;
            return 0;
        }
        h = *e ? e + 1 : e;
    }
    return 0;
}

int wdoc_fetch_head(struct wdoc* d, int id, int status, const char* headers, const char* final_url) {
    if (id < 0 || id >= d->nres || d->res[id].kind != RES_REQ || !d->js) return -1;
    struct wres* r = &d->res[id];
    if (r->cancelled) return -1;
    if (!r->nocors && !cors_ok(d, final_url && final_url[0] ? final_url : r->url, headers)) return -1;
    return wjs_fetch_head(d->js, id, status, headers, final_url ? final_url : r->url);
}

int wdoc_fetch_chunk(struct wdoc* d, int id, const char* bytes, int len) {
    if (id < 0 || id >= d->nres || d->res[id].kind != RES_REQ || !d->js || d->res[id].cancelled) return 0;
    return wjs_fetch_chunk(d->js, id, bytes, len);
}

void wdoc_fetch_done2(struct wdoc* d, int id, const char* bytes, int len, const char* ctype, int status,
                      const char* headers, const char* final_url) {
    if (id < 0 || id >= d->nres) return;
    struct wres* r = &d->res[id];
    int img = r->img;       // remember the slot: decoding may realloc d->res/d->img
    int streamed = len == WDOC_STREAM_END && r->kind == RES_REQ;       // the body was delivered piece by piece
    int failed = !streamed && (len < 0 || !bytes);
    (void)ctype;
    if (r->kind == RES_REQ && r->cancelled) {        // the page gave up on it: finished, nobody is told
        r->state = RS_FAILED;
        w_free(r->headers); r->headers = 0;
        w_free(r->body); r->body = 0;
        return;
    }
    if (r->kind == RES_SCRIPT || r->kind == RES_REQ) {
        r->state = failed ? RS_FAILED : RS_DONE;
        if (r->kind == RES_REQ && !failed && !streamed && !r->nocors && !cors_ok(d, final_url && final_url[0] ? final_url : r->url, headers)) {
            w_log("[js] CORS: blocked cross-origin response from %s\n", r->url);
            status = 0;
            failed = 1;
        }
        if (failed && status >= 200 && status < 300) status = 0;
        // the request body/headers are no longer needed
        w_free(r->headers); r->headers = 0;
        w_free(r->body); r->body = 0;
        if (d->js) wjs_resource_done(d->js, id, failed ? 0 : status, headers, bytes, failed ? -1 : len,
                                     final_url ? final_url : r->url);
        return;
    }
    if (failed) {
        r->state = RS_FAILED;
        if (r->kind == RES_CSS) link_events(d, r->url, 0);
        if (r->kind == RES_IMG && img >= 0) {
            d->img[img].state = 2;
            if (d->js) wjs_image_done(d->js, img, 0);
        }
        return;
    }
    r->state = RS_DONE;
    if (r->kind == RES_FONT) {
        if (len > 0 && wfont_register((const uint8_t*)bytes, len, r->media) >= 0) d->style_dirty = 1;
    } else if (r->kind == RES_CSS) {
        // add_sheet_ordered can pump the engine and move d->res: keep the sheet identity in locals
        char* url = r->url;
        int32_t order = r->order;
        char media[sizeof r->media];
        memcpy(media, r->media, sizeof media);
        r->text = (char*)w_malloc(len + 1);
        if (r->text) { memcpy(r->text, bytes, len); r->text[len] = 0; r->tlen = len; }
        char enc[sizeof r->charset];
        memcpy(enc, r->charset, sizeof enc);
        add_sheet_ordered(d, bytes, len, url, order, media[0] ? media : 0, (int)strlen(media), enc[0] ? enc : 0);
        d->layout_dirty = 1;
        link_events(d, url, 1);
    } else if (img >= 0) {
        img_decode_into(d, img, bytes, len);
        d->layout_dirty = 1;
        if (d->js) wjs_image_done(d->js, img, d->img[img].state == 1);
    }
}

void wdoc_set_viewport(struct wdoc* d, int w, int h) {
#if defined(KERNEL) && KERNEL
    {   // TEMP probe (hypothesis: a frame's paint sets the PARENT doc's viewport, collapsing it to 300px)
        static int vp_gate;
        if (!vp_gate || w != d->vw) { w_log("[vp] doc=%p vw=%d->%d vh=%d->%d\n", (void*)d, d->vw, w, d->vh, h); vp_gate = 1; }
    }
#endif
    if (w != d->vw) { d->style_dirty = 1; d->layout_dirty = 1; }
    if (h != d->vh) { d->style_dirty = 1; d->layout_dirty = 1; }
    d->vw = w;
    d->vh = h;
}

void wdoc_invalidate(struct wdoc* d) { d->style_dirty = 1; d->layout_dirty = 1; }

// A form control's value changed (typing in a text field, a checkbox toggle):
// only the drawn text/state differs, the box is sized by CSS + its size
// attribute, so re-emit the display list without restyling or relaying out.
void wdoc_value_changed(struct wdoc* d) { if (d) d->dl_dirty = 1; }

int wdoc_update(struct wdoc* d) {
    if (!d->d) return 0;
    // Reentrancy guard: an engine pump during a long pass (W_PROGRESS inside a style
    // or layout loop) can run a script whose getBoundingClientRect forces a nested
    // update on the SAME document. The nested pass would free the var blocks and the
    // layout the outer pass is still walking (var_find page fault on YouTube). Skip
    // the nested work and leave the dirty flags set so the outer pass is repeated.
    if (d->updating) {
        d->style_dirty = 1; d->layout_dirty = 1;
        if (d->updating == 2) {   // 2 = the painter owns the layout: exactly the case that used to be a use-after-free in wpaint
            static int shown;
            if (shown < 8) { shown++; w_log("[paint] layout forced under the painter: deferred (%d)\n", shown); }
        }
        return 0;
    }
    d->updating = 1;
    // css animation clock: advance it on every update (any caller); a running animation
    // re-emits the DL so the interpolated overlay reaches the painter
    if (d->ss && css_anim_active(d->ss, (uint32_t)wjs_now())) {
        d->layout_dirty = 1;
    }
    // pending adblock re-collection: rebuild the sheet set with fresh hide
    // rules (throttled; rebuild_styles re-attaches ours)
    if (d->ablock_dirty && ablock_ready() && wjs_now() - d->ablock_ms >= 200) {
        ablock_sheet_text(d);
        d->styles_dirty = 1;
    }
    int t0 = wjs_now(), rebuilt = d->styles_dirty;
    if (d->styles_dirty) { d->styles_dirty = 0; rebuild_styles(d); }
    if (d->images_dirty) { d->images_dirty = 0; collect_images(d); }
    if (!d->ss) { d->updating = 0; return 0; }
    // A control's value changed and nothing else: re-emit just the display list
    // from the layout that is already there (typing in a field never changes the
    // box geometry, so a restyle + relayout would be pure waste).
    if (d->dl_dirty && !d->style_dirty && !d->layout_dirty && d->L) {
        d->dl_dirty = 0;
        lay_emit(d->L);
        d->updating = 0;
        return 1;
    }
    if (!d->style_dirty && !d->layout_dirty && d->L) { d->updating = 0; return 0; }
    int t1 = wjs_now(), restyled = d->style_dirty;
    if (d->style_dirty) css_compute_all(d->ss, d->vw, d->vh);
    int t2 = wjs_now();
    // wlay_run pumps the engine (W_PROGRESS): a scripted doc_width/doc_height during it
    // must see "no layout yet", never the layout we are about to free (a [lay] DEAD read).
    struct wlayout* old = d->L;
    d->L = 0;
    if (old) wlay_free(old);
    d->L = wlay_run(d->d, d->ss, d->vw, d->vh, &d->li);
    d->layout_epoch++;
    int t3 = wjs_now();
    if (t3 - t0 >= 100)
        w_log("[wdoc] update %dms: sheets%s %dms, style%s %dms, layout %dms (%d nodes)\n", t3 - t0, rebuilt ? " REBUILT" : "", t1 - t0,
              restyled ? " recomputed" : "", t2 - t1, t3 - t2, d->d->nn);
    d->updating = 0;
    d->style_dirty = 0;
    d->layout_dirty = 0;
    d->dl_dirty = 0;                 // a full relayout re-emitted everything anyway
    return 1;
}

int wdoc_height(struct wdoc* d) { wdoc_update(d); return d->L ? wlay_doc_height(d->L) : 0; }
int wdoc_width(struct wdoc* d) { wdoc_update(d); return d->L ? wlay_doc_width(d->L) : 0; }
uint32_t wdoc_background(struct wdoc* d) { wdoc_update(d); return d->L ? wlay_canvas_bg(d->L) : 0xFFFFFFFF; }
const char* wdoc_title(struct wdoc* d) { return d->d ? d->d->title : ""; }
const char* wdoc_url(struct wdoc* d) { return d->url; }
struct wdom* wdoc_dom(struct wdoc* d) { return d->d; }

// Paint into the clip of s from the layout that is there, WITHOUT bringing it up to date: a video frame is drawn into the
// picture the last render made (its layout still matches what is on screen); the next render repaints everything.
void wdoc_paint_stale(struct wdoc* d, struct wsurf* s, int scroll_y) {
    if (!d->L) return;
    d->scroll_y = scroll_y;
    d->env.ss = d->ss;
    d->env.d = d->d;
    d->env.image = paint_img;
    d->env.svg = paint_img_svg;
    d->env.ctx = d;
    int prev_updating = d->updating;      // same rule as wdoc_paint: the items under the brush may not move
    d->updating = 2;
    wpaint(d->L, s, scroll_y, &d->env);
    d->updating = prev_updating;
}

long wdoc_last_painted_px;
void wdoc_paint_invalidate(struct wdoc* d) { if (d) d->pc.valid = 0; }     // the surface was cleared or changed behind the painter's back

// css animation clock: 1 = an animation is running (the caller renders). The DL is rebuilt
// at ~25 Hz so the interpolated overlay (opacity / translate / border-arc shift) reaches the
// painter; between ticks nothing changes and the main loop may halt as usual.
int wdoc_anim_step(struct wdoc* d) {
    if (!d || !d->ss) return 0;
    uint32_t now = (uint32_t)wjs_now();
    if (!css_anim_active(d->ss, now)) return 0;
    if (now - d->anim_last < 40) return 1;
    d->anim_last = now;
    d->layout_dirty = 1;
    return 1;
}
int wdoc_paint_check;       // 1 = after every damage-based repaint also paint everything and compare (reports [paint] MISMATCH)

void wdoc_paint(struct wdoc* d, struct wsurf* s, int scroll_y) {
    d->scroll_y = scroll_y;
    wdoc_update(d);
    if (!d->L) { ws_fill_rect(s, 0, 0, s->w, s->h, 0xFFFFFFFF); d->pc.valid = 0; return; }
    // The painter owns the layout until it returns. The paint loop calls W_PROGRESS to keep video
    // going, and the media service can run a page's media event handler, which can force a layout
    // (offsetHeight and friends): a nested wdoc_update would free the very items this paint walks
    // (the wild read hit wpaint). Defer it the way wdoc_update defers a nested pass; the dirty flags
    // stay set and the next render does the work.
    int prev_updating = d->updating;
    d->updating = 2;   // 2 = painting: a forced layout now is logged and deferred
    d->env.ss = d->ss;
    d->env.d = d->d;
    d->env.image = paint_img;
    d->env.svg = paint_img_svg;
    d->env.image_sig = paint_img_sig;
    d->env.ctx = d;
    if (s->cx0 != 0 || s->cy0 != 0 || s->cx1 != s->w || s->cy1 != s->h) {      // a band or a rectangle: the surface is no longer what the cache describes
        d->pc.valid = 0;
        wpaint(d->L, s, scroll_y, &d->env);
        wdoc_last_painted_px = (long)(s->cx1 - s->cx0) * (s->cy1 - s->cy0);
        d->updating = prev_updating;
        return;
    }
    wpaint_dbg = wdoc_paint_check;
    wdoc_last_painted_px = wpaint_inc(d->L, s, scroll_y, &d->env, &d->pc);
    if (wdoc_paint_check && wdoc_last_painted_px < (long)s->w * s->h) {
        uint32_t* ref = (uint32_t*)w_malloc((size_t)s->w * (size_t)s->h * 4);
        if (ref) {
            struct wsurf r = *s;
            r.px = ref; r.stride = s->w;
            ws_reset_clip(&r);
            wpaint(d->L, &r, scroll_y, &d->env);
            long bad = 0; int fx = -1, fy = -1;
            for (int y = 0; y < s->h; y++)
                for (int x = 0; x < s->w; x++)
                    if (((s->px[(size_t)y * s->stride + x] ^ ref[(size_t)y * s->w + x]) & 0xFFFFFF) && ++bad == 1) { fx = x; fy = y; }
            if (bad) {
                w_log("[paint] MISMATCH: %d px differ after a damage repaint of %d px (first at %d,%d)\n", (int)bad, (int)wdoc_last_painted_px, fx, fy);
                {   // is a full paint repeatable at all?
                    uint32_t* ref2 = (uint32_t*)w_malloc((size_t)s->w * (size_t)s->h * 4);
                    if (ref2) {
                        struct wsurf r2 = *s;
                        r2.px = ref2; r2.stride = s->w;
                        ws_reset_clip(&r2);
                        wpaint(d->L, &r2, scroll_y, &d->env);
                        int diff = 0;
                        for (size_t i = 0; i < (size_t)s->w * (size_t)s->h; i++) if ((ref[i] ^ ref2[i]) & 0xFFFFFF) diff++;
                        w_log("[paint]   two full paints differ in %d px; ours %x, full %x at the first mismatch\n", diff,
                              (unsigned)(s->px[(size_t)fy * s->stride + fx] & 0xFFFFFF), (unsigned)(ref[(size_t)fy * s->w + fx] & 0xFFFFFF));
                        w_free(ref2);
                    }
                }
                const struct ditem* it;
                int n = wlay_items(d->L, &it), shown = 0;
                for (int i = 0; i < n && shown < 8; i++) {      // what is painted there
                    int32_t oy = it[i].fixed ? 0 : PX(scroll_y);
                    int x0 = LU_ROUND(it[i].x), y0 = LU_ROUND(it[i].y - oy), x1 = LU_ROUND(it[i].x + it[i].w), y1 = LU_ROUND(it[i].y - oy + it[i].h);
                    if (fx >= x0 - 4 && fx <= x1 + 4 && fy >= y0 - 4 && fy <= y1 + 4) {
                        w_log("[paint]   item %d kind=%d at %d,%d %dx%d a=%d ref=%d fixed=%d\n", i, it[i].kind, x0, y0, x1 - x0, y1 - y0, (int)it[i].a, (int)it[i].ref, it[i].fixed);
                        shown++;
                    }
                }
            }
            w_free(ref);
        }
    }
    d->updating = prev_updating;
}

int wdoc_hit(struct wdoc* d, int x, int y, int scroll_y, struct wdoc_hit* out) {
    out->kind = WDOC_HIT_NONE;
    out->node = -1;
    out->href[0] = 0;
    wdoc_update(d);
    if (!d->L) return 0;
    const struct dhit* h;
    int n = wlay_hits(d->L, &h);
    int32_t X = PX(x), Y = PX(y), Yd = PX(y + scroll_y);
    for (int i = n - 1; i >= 0; i--) {
        int32_t yy = h[i].fixed ? Y : Yd;
        if (X < h[i].x || X >= h[i].x + h[i].w || yy < h[i].y || yy >= h[i].y + h[i].h) continue;
        out->node = h[i].node;
        out->kind = h[i].kind == HIT_LINK ? WDOC_HIT_LINK : h[i].kind == HIT_FIELD ? WDOC_HIT_FIELD : WDOC_HIT_BUTTON;
        if (out->kind == WDOC_HIT_LINK) {
            int hl;
            const char* href = wdom_attr(d->d, h[i].node, A_href, &hl);
            if (href) wurl_resolve(d->base, href, hl, out->href, sizeof out->href);
        }
        return out->kind;
    }
    return 0;
}

int wdoc_anchor_y(struct wdoc* d, const char* frag) {
    if (!d->d || !frag || !frag[0]) return -1;
    wdoc_update(d);
    int el = wdom_find_id(d->d, frag);
    if (el < 0) {
        for (int i = d->d->n[0].first; i >= 0; i = wdom_next(d->d, i, 0)) {
            if (!wdom_is(d->d, i, T_a)) continue;
            int nl;
            const char* nm = wdom_attr(d->d, i, A_name, &nl);
            if (nm && nl == (int)strlen(frag) && !memcmp(nm, frag, nl)) { el = i; break; }
        }
    }
    int32_t x, y, w, h;
    if (el < 0 || !d->L || !wlay_node_rect(d->L, el, &x, &y, &w, &h)) return -1;
    return LU_FLOOR(y);
}

void wdoc_stats(struct wdoc* d, char* out, int cap) {
    int boxes = 0, items = 0, lines = 0, rules = 0, styles = 0, sheets = 0;
    if (d->L) wlay_stats(d->L, &boxes, &items, &lines);
    if (d->ss) css_stats(d->ss, &rules, &styles, &sheets);
    int ok = 0;
    for (int i = 0; i < d->nimg; i++) if (d->img[i].state == 1) ok++;
    int n = 0;
    const char* parts[1] = { 0 };
    (void)parts;
    // tiny formatter (no snprintf in the kernel)
    char tmp[256];
    int vals[8] = { d->d ? d->d->nn : 0, sheets, rules, styles, boxes, items, lines, ok };
    const char* names[8] = { "nodes=", " sheets=", " rules=", " styles=", " boxes=", " items=", " lines=", " imgs=" };
    for (int k = 0; k < 8; k++) {
        for (const char* p = names[k]; *p && n < 250; p++) tmp[n++] = *p;
        char num[12]; int nl = 0; int v = vals[k];
        if (!v) num[nl++] = '0';
        while (v > 0 && nl < 11) { num[nl++] = (char)('0' + v % 10); v /= 10; }
        while (nl && n < 250) tmp[n++] = num[--nl];
    }
    tmp[n] = 0;
    int c = n < cap - 1 ? n : cap - 1;
    memcpy(out, tmp, c);
    out[c] = 0;
}

int wdoc_pending_css(struct wdoc* d) {
    int n = 0;
    for (int i = 0; i < d->nres; i++)
        if (d->res[i].kind == RES_CSS && d->res[i].state <= RS_INFLIGHT) n++;
    return n;
}

int wdoc_has_fixed(struct wdoc* d) {
    wdoc_update(d);
    if (!d->L) return 0;
    const struct ditem* it;
    int n = wlay_items(d->L, &it);
    for (int i = 0; i < n; i++) if (it[i].fixed) return 1;
    return 0;
}

// The scroll path repaints these on top of a shifted surface: fixed boxes can
// be nested text runs inside one container, so keep only the outermost ones.
#define WDOC_FIXED_MAX 512
int wdoc_fixed_rects(struct wdoc* d, struct wdoc_frect* out, int max) {
    if (!out || max <= 0) return 0;
    wdoc_update(d);
    if (!d->L) return 0;
    const struct ditem* it;
    int n = wlay_items(d->L, &it);
    struct wdoc_frect cand[WDOC_FIXED_MAX];
    int nc = 0;
    for (int i = 0; i < n; i++) {
        if (!it[i].fixed) continue;
        int x = LU_ROUND(it[i].x), y = LU_ROUND(it[i].y);
        int w = LU_ROUND(it[i].x + it[i].w) - x;
        int h = LU_ROUND(it[i].y + it[i].h) - y;
        if (w <= 0 || h <= 0) continue;
        if (nc >= WDOC_FIXED_MAX) return -1;
        cand[nc].x = x; cand[nc].y = y; cand[nc].w = w; cand[nc].h = h;
        nc++;
    }
    int no = 0;
    for (int i = 0; i < nc; i++) {
        long ai = (long)cand[i].w * cand[i].h;
        int inside = 0;
        for (int k = 0; k < nc; k++) {
            if (k == i) continue;
            long ak = (long)cand[k].w * cand[k].h;
            if (ak < ai || (ak == ai && k > i)) continue;   // keep one of equal boxes
            if (cand[i].x >= cand[k].x && cand[i].y >= cand[k].y &&
                cand[i].x + cand[i].w <= cand[k].x + cand[k].w &&
                cand[i].y + cand[i].h <= cand[k].y + cand[k].h) { inside = 1; break; }
        }
        if (!inside) {
            if (no >= max) return -1;
            out[no++] = cand[i];
        }
    }
    return no;
}

int wdoc_node_rect(struct wdoc* d, int node, int* x, int* y, int* w, int* h) {
    wdoc_update(d);
    int32_t X, Y, W, H;
    if (!d->L || node < 0 || !wlay_node_rect(d->L, node, &X, &Y, &W, &H)) return 0;
    *x = LU_FLOOR(X); *y = LU_FLOOR(Y); *w = LU_ROUND(W); *h = LU_ROUND(H);
    return 1;
}

int wdoc_hit_count(struct wdoc* d) {
    wdoc_update(d);
    if (!d->L) return 0;
    const struct dhit* h;
    return wlay_hits(d->L, &h);
}

int wdoc_hit_get(struct wdoc* d, int i, struct wdoc_region* out) {
    if (!d->L) return 0;
    const struct dhit* h;
    int n = wlay_hits(d->L, &h);
    if (i < 0 || i >= n) return 0;
    out->kind = h[i].kind == HIT_LINK ? WDOC_HIT_LINK : h[i].kind == HIT_FIELD ? WDOC_HIT_FIELD : WDOC_HIT_BUTTON;
    out->node = h[i].node;
    out->x = LU_FLOOR(h[i].x);
    out->y = LU_FLOOR(h[i].y);
    out->w = LU_ROUND(h[i].w);
    out->h = LU_ROUND(h[i].h);
    out->fixed = h[i].fixed;
    out->href[0] = 0;
    if (out->kind == WDOC_HIT_LINK) {
        int hl;
        const char* href = wdom_attr(d->d, h[i].node, A_href, &hl);
        if (href) wurl_resolve(d->base, href, hl, out->href, sizeof out->href);
    }
    return 1;
}

// ---- scripting support ---------------------------------------------------------------

void wdoc_set_scripting(struct wdoc* d, int on) { d->scripting = on; }
struct wjs* wdoc_js(struct wdoc* d) { return d->js; }
void wdoc_set_scroll(struct wdoc* d, int y) { d->scroll_y = y; }
void wdoc_set_focus(struct wdoc* d, int node) { d->focus = node; }
const char* wdoc_base(struct wdoc* d) { return d->base; }
struct wstyleset* wdoc_styleset(struct wdoc* d) { return d->ss; }
int wdoc_focus_node(struct wdoc* d) { return d->focus; }

void wdoc_set_url(struct wdoc* d, const char* url) {
    int n = (int)strlen(url);
    if (n > (int)sizeof d->url - 1) n = (int)sizeof d->url - 1;
    memcpy(d->url, url, n);
    d->url[n] = 0;
    if (!d->has_base_el) memcpy(d->base, d->url, n + 1);
}

void wdoc_dom_changed(struct wdoc* d, int what) {
    if (what & WDC_STYLE) d->styles_dirty = 1;
    if (what & WDC_IMG) d->images_dirty = 1;
    if (what & WDC_LAYOUT) { d->style_dirty = 1; d->layout_dirty = 1; }
}

static int fetchable(const char* url) {
    int n = (int)strlen(url);
    return w_ieq_prefix(url, n, "http:") || w_ieq_prefix(url, n, "https:") || w_ieq_prefix(url, n, "data:");
}

int wdoc_res_script(struct wdoc* d, const char* url) {
    if (!fetchable(url)) return -1;
    return res_add(d, url, RES_SCRIPT, 0, 0, 0);
}

int wdoc_res_stream(struct wdoc* d, int id) { return id >= 0 && id < d->nres && d->res[id].kind == RES_REQ && d->res[id].stream; }

int wdoc_res_request_stream(struct wdoc* d, int id) { if (id >= 0 && id < d->nres) d->res[id].stream = 1; return id; }
int wdoc_res_request_nocors(struct wdoc* d, int id) { if (id >= 0 && id < d->nres) d->res[id].nocors = 1; return id; }
int wdoc_res_cancel(struct wdoc* d, int id) {
    if (id < 0 || id >= d->nres || d->res[id].kind != RES_REQ || d->res[id].state >= RS_DONE) return -1;
    struct wres* r = &d->res[id];
    r->cancelled = 1;
    if (r->state == RS_PENDING) {                   // not sent yet: it never will be
        r->state = RS_FAILED;
        w_free(r->headers); r->headers = 0;
        w_free(r->body); r->body = 0;
    }
    return 0;
}
int wdoc_res_cancelled(struct wdoc* d, int id) { return id >= 0 && id < d->nres && d->res[id].kind == RES_REQ && d->res[id].cancelled; }

int wdoc_res_request(struct wdoc* d, const char* url, const char* method, const char* headers,
                     const char* body, int blen) {
    if (!fetchable(url)) return -1;
    int id = res_add(d, url, RES_REQ, 0, 0, 0);
    if (id < 0) return -1;
    struct wres* r = &d->res[id];
    int i = 0;
    for (; method[i] && i < 7; i++) r->method[i] = (char)(method[i] >= 'a' && method[i] <= 'z' ? method[i] - 32 : method[i]);
    r->method[i] = 0;
    if (headers && headers[0]) {
        int hl = (int)strlen(headers);
        r->headers = (char*)w_malloc(hl + 1);
        if (r->headers) memcpy(r->headers, headers, hl + 1);
    }
    if (body && blen > 0) {
        r->body = (char*)w_malloc(blen + 1);
        if (r->body) { memcpy(r->body, body, blen); r->body[blen] = 0; r->blen = blen; }
    }
    return id;
}

// Layout for a script's query: relayout when stale, but not more often than
// ~4x the cost of a layout pass (scripts that interleave writes and reads
// would otherwise spend all their time in layout).
// A layout for a script that asks (getBoundingClientRect, clientWidth...). `force` skips the rate limit: a script that measures
// an element the old layout never saw (created since) must get a real answer, not 0 - YouTube's grid reads clientWidth right
// after it stamps its elements and gives up on an empty answer.
static int script_layout_ex(struct wdoc* d, int force) {
    if (!d->styles_dirty && !d->images_dirty && !d->style_dirty && !d->layout_dirty && d->L) return d->L != 0;
    int now = wjs_now();
    // A script that measures after changing the DOM must see the new layout (IronFit centres a dialog from its height: a stale
    // answer put it off screen). Forced layouts are therefore fresh as long as they stay within a budget that refills at one
    // ms per ms (at most half the time, in bursts of up to 600 ms): a script that mutates and measures in a loop is answered
    // from the layout that exists once the budget is gone.
    if (!d->forced_budget_t) { d->forced_budget = 600; d->forced_budget_t = now; }
    d->forced_budget += now - d->forced_budget_t;
    d->forced_budget_t = now;
    if (d->forced_budget > 600) d->forced_budget = 600;
    if (!force && d->L && d->forced_budget < d->last_layout_ms) return 1;
    wdoc_update(d);
    d->last_forced_ms = wjs_now();
    d->last_layout_ms = d->last_forced_ms - now;
    d->forced_budget -= d->last_layout_ms;
    return d->L != 0;
}

static int script_layout(struct wdoc* d) { return script_layout_ex(d, 0); }

int wdoc_layout_rect(struct wdoc* d, int node, int* x, int* y, int* w, int* h) {
    if (!script_layout(d)) return 0;
    int32_t X, Y, W, H;
    if (!wlay_node_rect(d->L, node, &X, &Y, &W, &H)) {
        // a node made after the layout we were allowed to reuse has no box yet: measure for real
        if (wlay_knows_node(d->L, node) || !script_layout_ex(d, 1) || !wlay_node_rect(d->L, node, &X, &Y, &W, &H)) return 0;
    }
    *x = LU_FLOOR(X); *y = LU_FLOOR(Y); *w = LU_ROUND(W); *h = LU_ROUND(H);
    return 1;
}

// the same rect in LU (1/64 px) for getBoundingClientRect, which Chrome answers in exact
// LayoutUnit precision (no rounding): floats in JS are LU / 64.0
int wdoc_layout_rect_lu(struct wdoc* d, int node, int32_t* x, int32_t* y, int32_t* w, int32_t* h) {
    if (!script_layout(d)) return 0;
    if (!wlay_node_rect(d->L, node, x, y, w, h)) {
        if (wlay_knows_node(d->L, node) || !script_layout_ex(d, 1) || !wlay_node_rect(d->L, node, x, y, w, h)) return 0;
    }
    return 1;
}

int wdoc_scroll_get(struct wdoc* d, int node, int* x, int* y) {
    *x = *y = 0;
    if (!script_layout(d)) return 0;
    int32_t sw, sh, cw, ch;
    if (!wlay_scroll_info(d->L, node, &sw, &sh, &cw, &ch)) return 0;
    wdom_scroll_get(d->d, node, x, y);
    return 1;
}

int wdoc_scroll_set(struct wdoc* d, int node, int x, int y) {
    if (!script_layout_ex(d, 1)) return 0;
    int32_t sw, sh, cw, ch;
    if (!wlay_scroll_info(d->L, node, &sw, &sh, &cw, &ch)) return 0;
    int mx = LU_FLOOR(sw - cw), my = LU_FLOOR(sh - ch);
    if (mx < 0) mx = 0;
    if (my < 0) my = 0;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > mx) x = mx;
    if (y > my) y = my;
    int ox, oy;
    wdom_scroll_get(d->d, node, &ox, &oy);
    if (ox == x && oy == y) return 0;
    if (!wdom_scroll_set(d->d, node, x, y)) return 0;
    d->layout_dirty = 1;
    return 1;
}

int wdoc_scroll_extent(struct wdoc* d, int node, int* sw, int* sh) {
    if (!script_layout(d)) return 0;
    int32_t a, b, cw, ch;
    if (!wlay_scroll_info(d->L, node, &a, &b, &cw, &ch)) return 0;
    *sw = LU_ROUND(a); *sh = LU_ROUND(b);
    return 1;
}

int wdoc_custom_value(struct wdoc* d, int node, const char* name, int nl, char* out, int cap) {
    script_layout(d);
    if (!d->ss) return -1;
    return css_custom_value(d->ss, css_style_of(d->ss, node), name, nl, out, cap);
}

const struct wstyle* wdoc_style_of(struct wdoc* d, int node) {
    script_layout(d);
    return d->ss ? css_style_of(d->ss, node) : 0;
}

uint32_t wdoc_layout_epoch(struct wdoc* d) { return d->layout_epoch; }

void wdoc_viewport_get(struct wdoc* d, int* vw, int* vh, int* scroll, int* docw, int* doch) {
    *vw = d->vw;
    *vh = d->vh;
    *scroll = d->scroll_y;
    *docw = d->L ? wlay_doc_width(d->L) : d->vw;
    *doch = d->L ? wlay_doc_height(d->L) : d->vh;
}

// ---- <video> frames ---------------------------------------------------------------------
// A video element owns an "external" image slot: its pixels are the media engine's frame
// buffer (ARGB, opaque), republished with every new frame. Returns 1 when the size changed
// (the layout must be redone), 0 when only the pixels did.
static int ext_set(struct wdoc* d, int node, const uint32_t* px, int w, int h, int kind) {
    if (!d->d || node < 0 || node >= d->d->nn || w < 0 || h < 0) return 0;
    if (!node_img_grow(d)) return 0;
    int slot = d->node_img[node];
    if (slot < 0 || !d->img[slot].ext) {
        if (d->nimg >= MAX_IMAGES) return 0;
        if (d->nimg >= d->capimg) {
            int nc = d->capimg ? d->capimg * 2 : 32;
            struct wdimg* n = (struct wdimg*)w_realloc(d->img, nc * sizeof(struct wdimg));
            if (!n) return 0;
            d->img = n;
            d->capimg = nc;
        }
        slot = d->nimg++;
        memset(&d->img[slot], 0, sizeof d->img[slot]);
        d->img[slot].res = -1;
        d->img[slot].ext = kind;
        d->node_img[node] = slot;
        d->layout_dirty = 1;
    }
    struct wdimg* im = &d->img[slot];
    im->ext = kind;
    int changed = im->state != 1 || im->w != w || im->h != h;
    im->px = (uint32_t*)px;
    im->w = w;
    im->h = h;
    im->state = 1;
    if (changed) d->layout_dirty = 1;
    return changed;
}

int wdoc_video_set(struct wdoc* d, int node, const uint32_t* px, int w, int h) { return ext_set(d, node, px, w, h, 1); }
// A <canvas> bitmap (straight ARGB with alpha), same slot mechanism.
int wdoc_canvas_set(struct wdoc* d, int node, const uint32_t* px, int w, int h) { return ext_set(d, node, px, w, h, 2); }

// The decoded pixels of an <img> (straight ARGB) for drawImage; 0 until the image has loaded.
const uint32_t* wdoc_img_pixels(struct wdoc* d, int node, int* w, int* h) {
    int slot = wdoc_img_node_slot(d, node);
    if (slot < 0 || slot >= d->nimg || d->img[slot].state != 1 || !d->img[slot].px) return 0;
    *w = d->img[slot].w; *h = d->img[slot].h;
    return d->img[slot].px;
}

// Where the frame of a video element is painted: page px (before scrolling), the rectangle
// of its DI_IMAGE item. 0 when it is not in the display list (not laid out / display:none).
int wdoc_video_dest(struct wdoc* d, int node, int* x, int* y, int* w, int* h, int* fixed) {
    if (!d->d || node < 0 || node >= d->node_img_cap || !d->node_img) return 0;
    int slot = d->node_img[node];
    if (slot < 0 || !d->img[slot].ext) return 0;
    if (!d->L) return 0;           // the layout that exists: a stale position is fine (the next render fixes it), a forced relayout per video frame is not
    const struct ditem* it;
    int n = wlay_items(d->L, &it);
    int ndi = 0;
    for (int i = 0; i < n; i++) {
        if (it[i].kind != DI_IMAGE) continue;
        ndi++;
        if (it[i].a != slot) continue;
        *x = LU_ROUND(it[i].x);
        *y = LU_ROUND(it[i].y);
        *w = LU_ROUND(it[i].x + it[i].w) - *x;
        *h = LU_ROUND(it[i].y + it[i].h) - *y;
        *fixed = it[i].fixed;
        return 1;
    }
    w_log("[vdest] MISS node=%d imgslot=%d ext=%d items=%d DI_IMAGE=%d (need a=%d)\n",
          node, slot, d->img[slot].ext, n, ndi, slot);
    {
        int bx = (node >= 0 && node < d->L->node_box_n) ? d->L->node_box[node] : -1;
        if (bx >= 0 && bx < d->L->nb) {
            const struct lbox* bb = &d->L->b[bx];
            int sl2 = 0;
            const char* sa = wdom_attr(d->d, node, A_style, &sl2);
            char sb[200];
            int sn = 0;
            for (const char* q = sa; q && *q && sn < (int)sizeof sb - 1; q++) sb[sn++] = *q;
            sb[sn] = 0;
            w_log("[vdest]   box=%d img=%d w=%d h=%d kind=%d rk=%d vis=%d disp=%d pos=%d style=[%s]\n", bx, bb->img, (int)(bb->w >> 6), (int)(bb->h >> 6), bb->kind, bb->rk, bb->pst ? (int)bb->pst->visibility : -9, bb->st ? (int)bb->st->display : -1, bb->st ? (int)bb->st->position : -1, sb);
        } else {
            w_log("[vdest]   box=%d (node not in layout)\n", bx);
        }
    }
    return 0;
}

int wdoc_img_node_slot(struct wdoc* d, int node) {
    if (node < 0 || node >= d->node_img_cap || !d->node_img) return -1;
    return d->node_img[node];
}

int wdoc_img_info(struct wdoc* d, int node, int* w, int* h, int* state) {
    if (d->images_dirty) { d->images_dirty = 0; collect_images(d); }
    int slot = wdoc_img_node_slot(d, node);
    *w = *h = *state = 0;
    if (slot < 0 || slot >= d->nimg) return 0;
    int sc = d->img[slot].svg_scale > 0 ? d->img[slot].svg_scale : 1;
    *state = d->img[slot].state;
    if (*state == 1) { *w = d->img[slot].w / sc; *h = d->img[slot].h / sc; }
    return 1;
}

// The topmost element at a viewport point: of everything whose box contains it, the one painted last (the layout records the
// paint order, so z-index, positioned layers and floats count; DOM order only breaks ties). Boxes inside a fixed subtree are
// in viewport coordinates. pointer-events:none and visibility:hidden elements are transparent to the pointer.
static int hit_force_next;   // click routing: the next hit test must lay out fresh (the challenge DOM mutates
                             // constantly; a budget-throttled stale layout answers a click against boxes that
                             // no longer exist, and the click is lost). One-shot, cleared by the first hit test.
void wdoc_hit_set_force(int f) { hit_force_next = f; }

int wdoc_hit_element(struct wdoc* d, int x, int y) {
    int f = hit_force_next;
    hit_force_next = 0;
    if (!script_layout_ex(d, f)) {   // TEMP probe: why the frame click misses
        w_log("[hitelem] nolayout force=%d L=%d sd=%d ld=%d\n", f, d->L != 0, d->style_dirty, d->layout_dirty);
        return -1;
    }
    struct wdom* dom = d->d;
    int best = -1, best_rank = -1, ncand = 0;
    for (int el = dom->n[0].first; el >= 0; el = wdom_next(dom, el, 0)) {
        if (dom->n[el].type != WN_ELEM) continue;
        int32_t rx, ry, rw, rh;
        if (!wlay_node_rect(d->L, el, &rx, &ry, &rw, &rh)) continue;
        int fixed = 0;
        int rank = wlay_paint_rank(d->L, el, &fixed);
        int32_t X = PX(x), Y = PX(fixed ? y : y + d->scroll_y);
        if (X < rx || X >= rx + rw || Y < ry || Y >= ry + rh) continue;
        const struct wstyle* st = d->ss ? css_style_of(d->ss, el) : 0;
        w_log("[hit] cand el=%d tag=%d vis=%d pe=%d rank=%d rect=%d,%d %dx%d pt=%d,%d\n", el, dom->n[el].tag, st ? (int)st->visibility : -9, st ? (int)st->pointer_events_none : -9, rank, (int)(rx >> 6), (int)(ry >> 6), (int)(rw >> 6), (int)(rh >> 6), (int)(X >> 6), (int)(Y >> 6));
        if (st && (st->pointer_events_none || st->visibility != 0)) {
#if 1
            w_log("[hit] skip el=%d pe=%d vis=%d rect=%d,%d %dx%d tag=%d\n", el, st->pointer_events_none, (int)st->visibility, (int)(rx >> 6), (int)(ry >> 6), (int)(rw >> 6), (int)(rh >> 6), dom->n[el].tag);
#endif
            continue;
        }
        if (rank >= best_rank) { best = el; best_rank = rank; }
        ncand++;
    }
    if (best < 0) w_log("[hitelem] miss pt=%d,%d ncand=%d nn=%d scroll=%d\n", x, y, ncand, dom->nn, (int)d->scroll_y);   // TEMP probe
    return best;
}

int wdoc_pending_load(struct wdoc* d) {
    int n = 0;
    for (int i = 0; i < d->nres; i++)
        if ((d->res[i].kind == RES_CSS || d->res[i].kind == RES_IMG) && d->res[i].state <= RS_INFLIGHT && !res_deferred(&d->res[i])) n++;
    return n;
}

// Tell the document which stretch of it (document px) is worth loading lazy images for: every lazy image whose box
// overlaps [y0, y1] becomes fetchable (and stays so). Reads the layout that exists; never forces one. Returns how many
// images became fetchable.
int wdoc_set_view(struct wdoc* d, int y0, int y1) {
    if (!d->L || !d->nres) return 0;
    int any = 0;
    for (int i = 0; i < d->nres; i++) if (res_deferred(&d->res[i])) { any = 1; break; }
    if (!any) return 0;
    int woke = 0;
    // an image that has not loaded has no display item (nothing to draw yet), so look at the box of its element
    for (int node = 0; node < d->node_img_cap && node < d->d->nn; node++) {
        int slot = d->node_img ? d->node_img[node] : -1;
        if (slot < 0 || slot >= d->nimg) continue;
        int r = d->img[slot].res;
        if (r < 0 || r >= d->nres || !res_deferred(&d->res[r])) continue;
        int32_t X, Y, W, H;
        if (!wlay_node_rect(d->L, node, &X, &Y, &W, &H)) continue;
        int top = LU_FLOOR(Y), bot = LU_ROUND(Y + H);
        if (bot >= y0 && top <= y1) { d->res[r].near_ = 1; woke++; }
    }
    return woke;
}

// temporary debug: what a document's layout looks like from the click router's point of view
void wdoc_docstat(struct wdoc* d) {
    if (!d) { w_log("[docstat] no doc\n"); return; }
    int elems = 0, with_rect = 0, iframes = 0;
    int32_t rx, ry, rw, rh;
    if (d->d) {
        for (int el = d->d->n[0].first; el >= 0; el = wdom_next(d->d, el, 0)) {
            if (d->d->n[el].type != WN_ELEM) continue;
            elems++;
            if (d->L && wlay_node_rect(d->L, el, &rx, &ry, &rw, &rh)) {
                with_rect++;
                int t = d->d->n[el].tag;
                if (wdom_is(d->d, el, T_iframe)) {
                    iframes++;
                    w_log("[docstat] iframe el=%d rect=%d,%d %dx%d\n", el, (int)(rx >> 6), (int)(ry >> 6), (int)(rw >> 6), (int)(rh >> 6));
                } else if (rx >= 0 && rx < PX(320) && ry >= 0 && ry < PX(160)) {
                    const struct wstyle* st = d->ss ? css_style_of(d->ss, el) : 0;
                    int nl = 0;
                    const char* tn = wdom_tag_name(d->d, el, &nl);
                    char tn2[24];
                    int tn3 = 0;
                    for (const char* w = tn; w && *w && tn3 < 20; w++) tn2[tn3++] = *w;
                    tn2[tn3] = 0;
                    w_log("[docstat] inarea el=%d <%s> rect=%d,%d %dx%d vis=%d pe=%d disp=%d\n", el, tn2, (int)(rx >> 6), (int)(ry >> 6), (int)(rw >> 6), (int)(rh >> 6), st ? (int)st->visibility : -9, st ? (int)st->pointer_events_none : -9, st ? (int)st->display : -1);
                } else if (iframes < 24) {   // TEMP probe: out-of-area elements (the checkbox input may be display:none)
                    const struct wstyle* st = d->ss ? css_style_of(d->ss, el) : 0;
                    int nl = 0;
                    const char* tn = wdom_tag_name(d->d, el, &nl);
                    char tn2[24];
                    int tn3 = 0;
                    for (const char* w = tn; w && *w && tn3 < 20; w++) tn2[tn3++] = *w;
                    tn2[tn3] = 0;
                    if (d->d->n[el].tag == 62 || d->d->n[el].tag == 65 || d->d->n[el].tag == 70 || st)   // iframes, inputs, labels, styled
                        w_log("[docstat] outarea el=%d <%s> rect=%d,%d %dx%d vis=%d pe=%d disp=%d\n", el, tn2, (int)(rx >> 6), (int)(ry >> 6), (int)(rw >> 6), (int)(rh >> 6), st ? (int)st->visibility : -9, st ? (int)st->pointer_events_none : -9, st ? (int)st->display : -1);
                }
            }
        }
    }
    w_log("[docstat] elems=%d with_rect=%d iframes=%d boxes=%d style_dirty=%d layout_dirty=%d scroll=%d\n",
          elems, with_rect, iframes, d->L ? d->L->nb : -1, d->style_dirty, d->layout_dirty, (int)d->scroll_y);
}

#if !(defined(KERNEL) && KERNEL)
void wlay_dump(const struct wlayout* L);
void wdoc_dump_layout(struct wdoc* d) { if (d->L) wlay_dump(d->L); }
#endif
