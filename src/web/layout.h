#ifndef WEB_LAYOUT_H
#define WEB_LAYOUT_H

#include <stdint.h>
#include "wcommon.h"     // w_div64 for tf_solve2
#include "wdom.h"
#include "css.h"

// Pixel layout engine. Input: DOM + computed styles + viewport size.
// Builds a box tree (block/inline/replaced/flex/grid/table), runs the
// formatting contexts, and emits a display list in paint order plus
// hit-test regions (links, form controls). All coordinates are LU
// (1/64 px) in document space; items flagged `fixed` are viewport-relative.

// ---- display list ----------------------------------------------------------
enum {
    DI_RECT,      // filled (rounded) rect: x y w h color, radii via ref
    DI_BORDER,    // box borders: x y w h, ref -> dborder
    DI_TEXT,      // text run: x (pen) y (baseline), ref -> dtext
    DI_IMAGE,     // image: x y w h, a = image id
    DI_GRAD,      // gradient fill: x y w h, a = gradient index, ref radii (optional)
    DI_SHADOW,    // box-shadow: x y w h (box), ref -> dshadow
    DI_CLIP,      // push clip: x y w h (ref radii optional)
    DI_UNCLIP,
    DI_LINE,      // decoration / hr line: x y w h color
    DI_WIDGET,    // form-control glyph: a = kind (checkbox/radio/select arrow...), b = state
    DI_MARKS,     // text-emphasis marks over a text run: ref -> dtext (a = baseline), emph_cp in the dtext
    DI_SVG,       // inline <svg>: a = DOM node, x y w h viewport
    DI_BGIMG,     // background image layer: x y w h (painting area), ref -> dbgimg
    DI_TF_PUSH,   // raster transform layer: x y w h = untransformed layer rect, ref -> dtf
    DI_TF_POP
};

struct ditem {
    uint8_t kind;
    uint8_t fixed;       // viewport-pinned (position: fixed subtree)
    uint8_t alpha;       // group opacity multiplier (255 = opaque)
    uint8_t _pad;
    int32_t x, y, w, h;
    uint32_t color;      // ARGB
    int32_t a, b;        // kind-specific
    int32_t ref;         // index into a side table, -1 none
};

struct dborder {
    int32_t w[4];        // top right bottom left (LU)
    uint32_t c[4];
    uint8_t s[4];        // BS_*
    int32_t r[4];        // radii tl tr br bl (LU)
    int32_t arc_shift;   // css animation: rotate the per-side color sweeps by this (millideg); 0 = none
};

struct dtext {
    uint32_t t0, tl;     // UTF-8 slice of wlayout.text
    uint8_t family, bold, italic, deco;  // deco: DECO_* bits
    uint16_t px;
    int16_t webfont;     // 0 = embedded faces; else 1 + @font-face registry index
    uint8_t deco_style;
    int32_t letter_sp, word_sp;  // LU
    uint32_t deco_color;
    int32_t width;       // LU advance of the run (for decorations)
    uint16_t emph_cp;    // text-emphasis mark codepoint (DI_MARKS), 0 = none
    uint8_t vmode, vup;  // DI_MARKS: vertical run (band rect), bottom-to-top
};

struct dshadow { int32_t blur, spread, ox, oy; int32_t r[4]; };
struct dbgimg {
    int32_t img;         // image id
    int32_t ix, iy, iw, ih; // first tile origin + tile size (LU)
    int32_t stepx, stepy;   // distance between tiles (tile size + space gap)
    uint8_t rx, ry;         // 1 = tiles repeat along this axis
};

// A raster transform layer (DI_TF_PUSH/DI_TF_POP): the subtree between the two
// items is painted at the layer rect, then blitted through this projective map.
// The map is a homography in document LU:
//   x' = (((a*x + c*y) >> 16) + e) * 65536 / w,  y' likewise,  w = ((g*x + h*y) >> 16) + i
// (g/h in 16.16 of 1/LU, i 16.16; a..d 16.16, e/f in LU). g = h = 0 with i = 65536 is the
// plain affine case. It already includes the element's scale, transform-origin and any
// axis-aligned ancestor paint scale.
struct dtf {
    int32_t a, b, c, d, e, f;   // x' = a*x + c*y + e, y' = b*x + d*y + f (the z = 0 plane)
    int32_t g, h, i;            // the perspective row (css-transforms-2 13): w = 1 - z/d
    int32_t lx, ly, lw, lh;     // LU: the layer rect in document space (lw/lh after ancestor scale)
    int32_t parent;             // enclosing layer (-1): a hit region inside maps the point through it
    uint8_t cull;               // backface-visibility: hidden and the plane faces away — paint nothing
};

// Solve (a11,a12; a21,a22) . (u,v) = (rx,ry) in int64. With a strong perspective
// (perspective(1px)) the coefficients reach 2^34, so a plain determinant overflows: the
// terms are shifted down together first, which leaves the quotient unchanged. Returns 0
// when the system is at (or past) the horizon.
static inline int tf_solve2(int64_t a11, int64_t a12, int64_t a21, int64_t a22,
                            int64_t rx, int64_t ry, int64_t* u, int64_t* v) {
    uint64_t m = 0, t;
    t = (uint64_t)(a11 < 0 ? -a11 : a11); if (t > m) m = t;
    t = (uint64_t)(a12 < 0 ? -a12 : a12); if (t > m) m = t;
    t = (uint64_t)(a21 < 0 ? -a21 : a21); if (t > m) m = t;
    t = (uint64_t)(a22 < 0 ? -a22 : a22); if (t > m) m = t;
    t = (uint64_t)(rx < 0 ? -rx : rx);     if (t > m) m = t;
    t = (uint64_t)(ry < 0 ? -ry : ry);     if (t > m) m = t;
    int k = 0;
    while (m >= ((uint64_t)1 << 30)) { m >>= 1; k++; }
    if (k) {
        a11 >>= k; a12 >>= k; a21 >>= k; a22 >>= k; rx >>= k; ry >>= k;
    }
    int64_t det = a11 * a22 - a12 * a21;
    int64_t sd = det < 0 ? -det : det;
    int64_t sd0 = (2 * k < 63) ? (sd >> (2 * k)) : 0;    // the determinant at the original scale
    if (sd0 < (1 << 12)) return 0;
    int64_t nx = rx * a22 - ry * a12, ny = a11 * ry - a21 * rx;
    if (det < 0) { nx = -nx; ny = -ny; }
    while (sd >= ((int64_t)1 << 30)) { sd >>= 1; nx >>= 1; ny >>= 1; }
    if (sd <= 0) return 0;
    *u = w_div64(nx, (int32_t)sd);
    *v = w_div64(ny, (int32_t)sd);
    return 1;
}

// ---- hit regions --------------------------------------------------------------
#define HIT_LINK  1
#define HIT_FIELD 2      // text input / textarea / select
#define HIT_BUTTON 3     // submit/button/checkbox/radio
struct dhit {
    int32_t x, y, w, h;  // LU
    int32_t node;        // the <a>/<area> or control element
    int32_t tfi;         // active raster transform layer (-1 none): map the point before testing
    uint8_t kind, fixed;
};

// Image access supplied by the document: return image id (>= 0) and the
// intrinsic size in px when known (w/h may be 0 while loading), or -1.
struct wlay_images {
    void* ctx;
    int (*for_node)(void* ctx, int node, int* w, int* h);        // <img>, <input type=image>, video poster
    int (*for_url)(void* ctx, const char* url, int* w, int* h);  // CSS url()
    int (*info)(void* ctx, int id, int* w, int* h, int32_t* ratio);   // intrinsic size px (-1 none) and ratio w/h*65536 (0 none) of image id
};

struct wlayout;

struct wlayout* wlay_run(struct wdom* d, struct wstyleset* ss, int vw, int vh,
                         const struct wlay_images* imgs);
void wlay_free(struct wlayout* L);
// Sanity sweep over every live layout; logs and counts the ones a stray write damaged. Called after
// each engine job (op names the job that ran last), so a corruption has a witness.
int  wlay_check_all(int op);

int  wlay_doc_height(const struct wlayout* L);   // px
int  wlay_doc_width(const struct wlayout* L);    // px
uint32_t wlay_canvas_bg(const struct wlayout* L); // page background (ARGB)

int  wlay_items(const struct wlayout* L, const struct ditem** items);
const struct dtf* wlay_tf(const struct wlayout* L, int ref);
// Map a document point into the untransformed space of hit region tfi (its raster transform
// layer chain). Returns 0 when the point does not survive the inverse (degenerate layer).
int  wlay_hit_inv(const struct wlayout* L, int tfi, int32_t* x, int32_t* y);
const struct dborder* wlay_border(const struct wlayout* L, int ref);
const struct dtext* wlay_text_ref(const struct wlayout* L, int ref);
const struct dshadow* wlay_shadow(const struct wlayout* L, int ref);
const struct dbgimg* wlay_bgimg(const struct wlayout* L, int ref);
const int32_t* wlay_radii(const struct wlayout* L, int ref);
const char* wlay_text(const struct wlayout* L);
int  wlay_hits(const struct wlayout* L, const struct dhit** hits);
// Box of a DOM element (absolute border box, LU); 0 if not rendered.
int  wlay_scroll_info(const struct wlayout* L, int node, int32_t* sw, int32_t* sh, int32_t* cw, int32_t* ch);
int  wlay_node_rect(const struct wlayout* L, int node, int32_t* x, int32_t* y, int32_t* w, int32_t* h);
int  wlay_paint_rank(const struct wlayout* L, int node, int* fixed);   // paint order of the node's box (0 = unpainted); *fixed: inside a fixed box
int  wlay_knows_node(const struct wlayout* L, int node);     // 1 if the node existed when this layout was made
// Stats for diagnostics.
void wlay_stats(const struct wlayout* L, int* boxes, int* items, int* lines);

#endif
