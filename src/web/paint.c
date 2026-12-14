// Display list -> pixels.
#include "paint.h"
#include "raster.h"
#include "font.h"
#include "wcommon.h"
#include "colortab.h"

static struct wraster PR;
static int pr_ready;

struct fillctx { struct wsurf* s; uint32_t color; };

static void span_fill(void* ctx, int y, int x, int len, const uint8_t* cov) {
    struct fillctx* f = (struct fillctx*)ctx;
    struct wsurf* s = f->s;
    if (y < s->cy0 || y >= s->cy1) return;
    unsigned ca = f->color >> 24;
    uint32_t* row = s->px + y * s->stride;
    for (int i = 0; i < len; i++) {
        int xx = x + i;
        if (xx < s->cx0 || xx >= s->cx1) continue;
        unsigned a = cov[i];
        if (!a) continue;
        a = (a * ca + 127) / 255;
        row[xx] = ws_blend(row[xx], f->color, a);
    }
}

static void pr_init(void) { if (!pr_ready) { wr_init(&PR); pr_ready = 1; } }

// AA rounded rect (px coordinates in 1/256 subpixel)
static void fill_rrect_sub(struct wsurf* s, int32_t x, int32_t y, int32_t w, int32_t h, const int32_t rad[4],
                           uint32_t color) {
    if ((color >> 24) == 0 || w <= 0 || h <= 0) return;
    pr_init();
    wr_reset(&PR);
    wr_rrect(&PR, x, y, w, h, rad);
    struct fillctx f = { s, color };
    wr_fill(&PR, s->cx0, s->cy0, s->cx1, s->cy1, 0, span_fill, &f);
}

// LU -> subpixel (1/256)
#define SUB(v) ((v) * 4)

static uint32_t apply_alpha(uint32_t c, uint8_t a) {
    if (a >= 255) return c;
    uint32_t ca = c >> 24;
    return (((ca * a + 127) / 255) << 24) | (c & 0xFFFFFF);
}

static uint32_t shade(uint32_t c, int pct) {
    // pct < 100 darker, > 100 lighter
    uint32_t r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
    if (pct < 100) { r = r * pct / 100; g = g * pct / 100; b = b * pct / 100; }
    else {
        r = r + (255 - r) * (pct - 100) / 100;
        g = g + (255 - g) * (pct - 100) / 100;
        b = b + (255 - b) * (pct - 100) / 100;
    }
    return (c & 0xFF000000) | (r << 16) | (g << 8) | b;
}

static void side_rect(struct wsurf* s, int x, int y, int w, int h, uint32_t c, int style, int horiz, int bw) {
    if (w <= 0 || h <= 0) return;
    if (style == BS_DASHED || style == BS_DOTTED) {
        int seg = style == BS_DOTTED ? (bw > 0 ? bw : 1) : (bw > 0 ? bw * 3 : 3);
        int len = horiz ? w : h;
        for (int o = 0; o < len; o += seg * 2) {
            int l = seg < len - o ? seg : len - o;
            if (horiz) ws_fill_rect(s, x + o, y, l, h, c);
            else ws_fill_rect(s, x, y + o, w, l, c);
        }
        return;
    }
    if (style == BS_DOUBLE && bw >= 3) {
        int t = bw / 3;
        if (horiz) { ws_fill_rect(s, x, y, w, t, c); ws_fill_rect(s, x, y + h - t, w, t, c); }
        else { ws_fill_rect(s, x, y, t, h, c); ws_fill_rect(s, x + w - t, y, t, h, c); }
        return;
    }
    ws_fill_rect(s, x, y, w, h, c);
}

static void paint_border(struct wsurf* s, int x, int y, int w, int h, const struct dborder* b, uint8_t alpha,
                         int32_t sub_x, int32_t sub_y, int32_t sub_w, int32_t sub_h) {
    int bt = LU_ROUND(b->w[0]), br = LU_ROUND(b->w[1]), bb = LU_ROUND(b->w[2]), bl = LU_ROUND(b->w[3]);
    if (b->w[0] > 0 && bt == 0) bt = 1;
    if (b->w[1] > 0 && br == 0) br = 1;
    if (b->w[2] > 0 && bb == 0) bb = 1;
    if (b->w[3] > 0 && bl == 0) bl = 1;
    uint32_t c[4];
    for (int i = 0; i < 4; i++) {
        c[i] = apply_alpha(b->c[i], alpha);
        int st = b->s[i];
        if (st == BS_INSET) c[i] = (i == 0 || i == 3) ? shade(c[i], 60) : shade(c[i], 140);
        else if (st == BS_OUTSET) c[i] = (i == 0 || i == 3) ? shade(c[i], 140) : shade(c[i], 60);
        else if (st == BS_GROOVE) c[i] = (i == 0 || i == 3) ? shade(c[i], 70) : shade(c[i], 130);
        else if (st == BS_RIDGE) c[i] = (i == 0 || i == 3) ? shade(c[i], 130) : shade(c[i], 70);
    }
    int has_r = b->r[0] | b->r[1] | b->r[2] | b->r[3];
    if (has_r) {
        // circle/ellipse border (border-radius: 50%): per-side arc sweeps with the animated
        // shift (a css rotate animation on a ring). The old path drew the WHOLE ring in the
        // top color — per-side colors were collapsed.
        int circle = b->r[0] == b->r[1] && b->r[1] == b->r[2] && b->r[2] == b->r[3];
        if (circle && (b->arc_shift || c[0] != c[1] || c[1] != c[2] || c[2] != c[3])) {
            pr_init();
            wr_reset(&PR);
            int32_t ro = SUB(b->r[0]);
            int32_t bwv = SUB((b->w[0] ? b->w[0] : b->w[1] ? b->w[1] : b->w[2] ? b->w[2] : b->w[3]));
            int32_t ri = ro - bwv;
            if (ri < 0) ri = 0;
            int32_t cx = sub_x + SUB(sub_w) / 2, cy = sub_y + SUB(sub_h) / 2;
            // sub-precision: the outer radius in 1/64 px — the radii are already LU
            int32_t rof = SUB(b->r[0]) * LU / LU, rif = ri;
            (void)rof;
            // side sweep boundaries: top [-135,-45) right [-45,45) bottom [45,135) left [135,225)
            // (degrees, 0 = +x, clockwise on screen); the shift rotates them all
            int32_t shift = b->arc_shift;
            int32_t base[5] = { -135000, -45000, 45000, 135000, 225000 };
            uint32_t col[4] = { c[0], c[1], c[2], c[3] };
            int32_t bwr = LU_ROUND((int64_t)bwv * LU / 1);   // ring band width in px
            (void)bwr;
            for (int i = 0; i < 4; i++) {
                if (!col[i] || (col[i] >> 24) == 0) continue;
                int32_t a0 = base[i] + shift, a1 = base[i + 1] + shift;
                // annulus sector: outer arc a0..a1, radial line, inner arc back, close
                wr_reset(&PR);
                int32_t steps = (a1 - a0) / 4000;
                if (steps < 6) steps = 6;
                if (steps > 64) steps = 64;
                int first = 1;
                for (int k = 0; k <= steps; k++) {
                    int32_t ang = a0 + (int32_t)((int64_t)(a1 - a0) * k / steps);
                    int32_t d = ((ang / 1000 % 360) + 360) % 360;
                    int32_t sx = cx + (int32_t)((int64_t)sin_deg[(d + 90) % 360] * ro / 65536);
                    int32_t sy = cy + (int32_t)((int64_t)sin_deg[d] * ro / 65536);
                    if (first) { wr_move(&PR, sx, sy); first = 0; } else wr_line(&PR, sx, sy);
                }
                for (int k = steps; k >= 0; k--) {
                    int32_t ang = a0 + (int32_t)((int64_t)(a1 - a0) * k / steps);
                    int32_t d = ((ang / 1000 % 360) + 360) % 360;
                    int32_t sx = cx + (int32_t)((int64_t)sin_deg[(d + 90) % 360] * ri / 65536);
                    int32_t sy = cy + (int32_t)((int64_t)sin_deg[d] * ri / 65536);
                    wr_line(&PR, sx, sy);
                }
                wr_close(&PR);
                struct fillctx f = { s, col[i] };
                wr_fill(&PR, s->cx0, s->cy0, s->cx1, s->cy1, 0, span_fill, &f);
            }
            return;
        }
        // ring = outer rrect minus inner rrect (even-odd), in the top color
        pr_init();
        wr_reset(&PR);
        int32_t ro[4] = { SUB(b->r[0]), SUB(b->r[1]), SUB(b->r[2]), SUB(b->r[3]) };
        wr_rrect(&PR, sub_x, sub_y, sub_w, sub_h, ro);
        int32_t ix = sub_x + SUB(b->w[3]), iy = sub_y + SUB(b->w[0]);
        int32_t iw = sub_w - SUB(b->w[1] + b->w[3]), ih = sub_h - SUB(b->w[0] + b->w[2]);
        if (iw > 0 && ih > 0) {
            int32_t ri[4];
            for (int i = 0; i < 4; i++) {
                int32_t bwv = SUB((i == 0 || i == 1) ? b->w[0] : b->w[2]);
                ri[i] = ro[i] - bwv;
                if (ri[i] < 0) ri[i] = 0;
            }
            wr_rrect(&PR, ix, iy, iw, ih, ri);
        }
        uint32_t col = c[0];
        if (!b->w[0]) col = c[3] ? c[3] : c[2];
        struct fillctx f = { s, col };
        wr_fill(&PR, s->cx0, s->cy0, s->cx1, s->cy1, 1, span_fill, &f);
        return;
    }
    if (bt) side_rect(s, x, y, w, bt, c[0], b->s[0], 1, bt);
    if (bb) side_rect(s, x, y + h - bb, w, bb, c[2], b->s[2], 1, bb);
    if (bl) side_rect(s, x, y + bt, bl, h - bt - bb, c[3], b->s[3], 0, bl);
    if (br) side_rect(s, x + w - br, y + bt, br, h - bt - bb, c[1], b->s[1], 0, br);
}

// ---- images ---------------------------------------------------------------------------

void wpaint_image(struct wsurf* s, const struct wimg* im, int dx, int dy, int dw, int dh, uint8_t alpha) {
    if (!im || !im->px || im->w <= 0 || im->h <= 0 || dw <= 0 || dh <= 0) return;
    int x0 = W_MAX(dx, s->cx0), y0 = W_MAX(dy, s->cy0);
    int x1 = W_MIN(dx + dw, s->cx1), y1 = W_MIN(dy + dh, s->cy1);
    if (x0 >= x1 || y0 >= y1) return;
    int sw = im->w, sh = im->h;
    if (im->opaque && alpha == 255 && sw == dw && sh == dh) {        // video frame at its own size: copy rows
        for (int y = y0; y < y1; y++)
            memcpy(s->px + y * s->stride + x0, im->px + (y - dy) * sw + (x0 - dx), (size_t)(x1 - x0) * 4);
        return;
    }
    for (int y = y0; y < y1; y++) {
        uint32_t* row = s->px + y * s->stride;
        // source rows covered by this destination row (16.16)
        int32_t sy0 = w_div64((int64_t)(y - dy) * sh * 65536, dh);
        int32_t sy1 = w_div64((int64_t)(y - dy + 1) * sh * 65536, dh);
        int ry0 = (int)(sy0 >> 16), ry1 = (int)((sy1 + 65535) >> 16);
        if (ry1 <= ry0) ry1 = ry0 + 1;
        if (ry1 > sh) ry1 = sh;
        if (ry0 >= sh) ry0 = sh - 1;
        int down_y = ry1 - ry0 > 1;
        for (int x = x0; x < x1; x++) {
            int32_t sx0 = w_div64((int64_t)(x - dx) * sw * 65536, dw);
            int32_t sx1 = w_div64((int64_t)(x - dx + 1) * sw * 65536, dw);
            int rx0 = (int)(sx0 >> 16), rx1 = (int)((sx1 + 65535) >> 16);
            if (rx1 <= rx0) rx1 = rx0 + 1;
            if (rx1 > sw) rx1 = sw;
            if (rx0 >= sw) rx0 = sw - 1;
            uint32_t pxv;
            if (down_y || rx1 - rx0 > 1) {
                // box filter over the covered source pixels (premultiplied sum)
                uint32_t sa = 0, sr = 0, sg = 0, sb = 0, n = 0;
                int stepx = (rx1 - rx0 > 8) ? (rx1 - rx0) / 8 : 1;
                int stepy = (ry1 - ry0 > 8) ? (ry1 - ry0) / 8 : 1;
                for (int yy = ry0; yy < ry1; yy += stepy) {
                    const uint32_t* sr_ = im->px + yy * sw;
                    for (int xx = rx0; xx < rx1; xx += stepx) {
                        uint32_t p = sr_[xx];
                        uint32_t a = p >> 24;
                        sa += a;
                        sr += ((p >> 16) & 255) * a;
                        sg += ((p >> 8) & 255) * a;
                        sb += (p & 255) * a;
                        n++;
                    }
                }
                if (!n || !sa) continue;
                pxv = ((sa / n) << 24) | ((sr / sa) << 16) | ((sg / sa) << 8) | (sb / sa);
            } else {
                pxv = im->px[ry0 * sw + rx0];
            }
            unsigned a = pxv >> 24;
            if (alpha < 255) a = (a * alpha + 127) / 255;
            if (a) row[x] = ws_blend(row[x], pxv, a);
        }
    }
}

// ---- gradients --------------------------------------------------------------------------

static uint32_t grad_color(const struct wgrad* g, const int32_t* pos, int32_t t) {
    // t in 0..65536
    int n = g->nstops;
    if (n == 1) return g->color[0];
    if (t <= pos[0]) return g->color[0];
    for (int i = 1; i < n; i++) {
        if (t <= pos[i]) {
            int32_t span = pos[i] - pos[i - 1];
            int32_t f = span > 0 ? w_muldiv(t - pos[i - 1], 256, span) : 256;
            uint32_t a = g->color[i - 1], b = g->color[i];
            uint32_t out = 0;
            for (int sh = 0; sh < 32; sh += 8) {
                int32_t ca = (a >> sh) & 255, cb = (b >> sh) & 255;
                out |= (uint32_t)((ca * (256 - f) + cb * f) >> 8) << sh;
            }
            return out;
        }
    }
    return g->color[n - 1];
}

static void paint_gradient(struct wsurf* s, const struct wgrad* g, int x, int y, int w, int h, uint8_t alpha) {
    if (!g || g->nstops < 1 || w <= 0 || h <= 0) return;
    int32_t pos[CSS_MAX_STOPS];
    // resolve stop positions to 0..65536 along the gradient line
    int corner = g->angle <= -1000000 ? (-g->angle - 1000000) : -1;
    int32_t deg, sn, cs;
    int32_t ww = w > 16000 ? 16000 : w, hh = h > 16000 ? 16000 : h;
    int32_t glen;
    if (corner >= 0) {
        // CSS Images 3: a corner keyword points the gradient at that box corner;
        // the line length = the box diagonal (|w*sin| + |h*cos| of the resolved angle)
        int64_t D2 = (int64_t)ww * ww + (int64_t)hh * hh;
        int32_t D = 1;
        {
            uint64_t v = (uint64_t)D2, r = 0, bit = 1ull << 62;
            while (bit > v) bit >>= 2;
            while (bit) { if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; } else r >>= 1; bit >>= 2; }
            D = (int32_t)r;
        }
        if (D < 1) D = 1;
        deg = -1;   // never vertical/horizontal
        // css-images-3 corner case (verified against Chrome): the direction is
        // (±h, ±w)/D — the line is perpendicular to the center-to-corner
        // diagonal; length = w*sin + h*cos = 2*w*h/D
        sn = (int32_t)((corner & 2 ? -(int64_t)hh : (int64_t)hh) * 65536 / D);
        cs = (int32_t)((corner & 1 ? -(int64_t)ww : (int64_t)ww) * 65536 / D);
        glen = (int32_t)W_MIN((int64_t)2 * ww * hh / D, 1 << 29) * 16384;
    } else {
        deg = (g->angle / 1000) % 360;
        if (deg < 0) deg += 360;
        sn = sin_deg[deg]; cs = sin_deg[(deg + 90) % 360];
        glen = (int32_t)(((int64_t)ww * (sn < 0 ? -sn : sn) + (int64_t)hh * (cs < 0 ? -cs : cs)) >> 2) ;
    }
    // (>> 2 keeps headroom: glen is px * 16384)
    int32_t rad_half = (ww > hh ? ww : hh) * 7 / 10 * 2; // radial radius in half-pixels
    if (rad_half <= 0) rad_half = 1;
    if (glen <= 0) glen = 16384;
    for (int i = 0; i < g->nstops; i++) {
        int32_t p = g->pos[i];
        if (p == -1) pos[i] = -1;
        else if (p >= 0) pos[i] = w_muldiv(p, 65536, 10000);
        else {
            int32_t lu = -(p + 2);
            // lu/64 px along a line of glen/16384 px -> * 65536
            pos[i] = w_div64((int64_t)lu * 16384 * 1024, glen);
        }
    }
    if (pos[0] < 0) pos[0] = 0;
    if (pos[g->nstops - 1] < 0) pos[g->nstops - 1] = 65536;
    for (int i = 1; i < g->nstops; i++) {
        if (pos[i] >= 0) { if (pos[i] < pos[i - 1]) pos[i] = pos[i - 1]; continue; }
        int j = i;
        while (j < g->nstops && pos[j] < 0) j++;
        int32_t a = pos[i - 1], b = pos[j];
        for (int k = i; k < j; k++) pos[k] = a + (b - a) * (k - i + 1) / (j - i + 1);
        i = j - 1;
    }
    int x0 = W_MAX(x, s->cx0), y0 = W_MAX(y, s->cy0);
    int x1 = W_MIN(x + w, s->cx1), y1 = W_MIN(y + h, s->cy1);
    if (x0 >= x1 || y0 >= y1) return;
    int64_t cxp = (int64_t)x * 2 + w, cyp = (int64_t)y * 2 + h; // center * 2
    int vertical = !g->radial && (deg == 0 || deg == 180);
    int horizontal = !g->radial && (deg == 90 || deg == 270);
    for (int yy = y0; yy < y1; yy++) {
        uint32_t* row = s->px + yy * s->stride;
        uint32_t rowc = 0;
        if (vertical) {
            int32_t t = w_div64(((int64_t)(yy * 2 + 1) - cyp) * 32768 * (deg == 180 ? 1 : -1), h > 0 ? h : 1) + 32768;
            rowc = grad_color(g, pos, W_CLAMP(t, 0, 65536));
            uint32_t c = apply_alpha(rowc, alpha);
            unsigned a = c >> 24;
            for (int xx = x0; xx < x1; xx++) row[xx] = ws_blend(row[xx], c, a);
            continue;
        }
        for (int xx = x0; xx < x1; xx++) {
            int32_t t;
            int64_t dx = (int64_t)(xx * 2 + 1) - cxp, dy = (int64_t)(yy * 2 + 1) - cyp;
            if (g->radial) {
                // distance from center / radius
                int64_t d2 = dx * dx + dy * dy;
                uint32_t r = 0, bit = 1u << 30;
                uint64_t v = (uint64_t)d2;
                if (v > 0xFFFFFFFFull) v = 0xFFFFFFFFull;
                uint32_t vv = (uint32_t)v;
                while (bit > vv) bit >>= 2;
                while (bit) { if (vv >= r + bit) { vv -= r + bit; r = (r >> 1) + bit; } else r >>= 1; bit >>= 2; }
                t = w_div64((int64_t)r * 65536, rad_half);
            } else if (horizontal) {
                t = w_div64(dx * 32768 * (deg == 90 ? 1 : -1), w > 0 ? w : 1) + 32768;
            } else {
                int64_t proj = dx * sn - dy * cs; // half-pixels * 65536 (sin scale)
                // t = proj / len_px: proj is in px*65536 units, glen is px*16384 -> proj*16384/glen
                t = w_div64(proj * 16384, glen) + 32768;
            }
            uint32_t c = apply_alpha(grad_color(g, pos, W_CLAMP(t, 0, 65536)), alpha);
            row[xx] = ws_blend(row[xx], c, c >> 24);
        }
    }
}

// ---- shadows ------------------------------------------------------------------------

static void paint_shadow(struct wsurf* s, int32_t x, int32_t y, int32_t w, int32_t h, const struct dshadow* d,
                         uint32_t color) {
    int32_t blur = LU_ROUND(d->blur), spread = d->spread;
    int32_t bx = x + d->ox - spread, by = y + d->oy - spread;
    int32_t bw = w + spread * 2, bh = h + spread * 2;
    int layers = blur > 0 ? (blur < 6 ? blur : 6) : 1;
    uint32_t a0 = color >> 24;
    for (int i = 0; i < layers; i++) {
        // expansion from +blur/2 (faint) down to -blur/2 (dense)
        int32_t e = blur > 0 ? PX(blur) / 2 - PX(blur) * i / layers : 0;
        uint32_t a = blur > 0 ? a0 / layers + 1 : a0;
        if (a > 255) a = 255;
        int32_t r[4];
        for (int k = 0; k < 4; k++) { r[k] = SUB(d->r[k] + (e > 0 ? e : 0)); }
        fill_rrect_sub(s, SUB(bx - e), SUB(by - e), SUB(bw + 2 * e), SUB(bh + 2 * e), r, (a << 24) | (color & 0xFFFFFF));
    }
}

// ---- widgets -------------------------------------------------------------------------

static void paint_widget(struct wsurf* s, int x, int y, int w, int h, int kind, int state, uint32_t color) {
    if (kind == 1 && state) { // checkbox checked
        ws_fill_rect(s, x, y, w, h, color);
        pr_init();
        wr_reset(&PR);
        int32_t X = WR_FIX(x), Y = WR_FIX(y), W = WR_FIX(w), H = WR_FIX(h);
        wr_move(&PR, X + W * 20 / 100, Y + H * 50 / 100);
        wr_line(&PR, X + W * 42 / 100, Y + H * 72 / 100);
        wr_line(&PR, X + W * 80 / 100, Y + H * 28 / 100);
        wr_line(&PR, X + W * 88 / 100, Y + H * 36 / 100);
        wr_line(&PR, X + W * 42 / 100, Y + H * 88 / 100);
        wr_line(&PR, X + W * 12 / 100, Y + H * 58 / 100);
        wr_close(&PR);
        struct fillctx f = { s, 0xFFFFFFFF };
        wr_fill(&PR, s->cx0, s->cy0, s->cx1, s->cy1, 0, span_fill, &f);
    } else if (kind == 2 && state) { // radio dot
        pr_init();
        wr_reset(&PR);
        wr_ellipse(&PR, WR_FIX(x) + WR_FIX(w) / 2, WR_FIX(y) + WR_FIX(h) / 2, WR_FIX(w) / 4, WR_FIX(h) / 4);
        struct fillctx f = { s, color };
        wr_fill(&PR, s->cx0, s->cy0, s->cx1, s->cy1, 0, span_fill, &f);
    } else if (kind == 3) { // select arrow
        pr_init();
        wr_reset(&PR);
        int32_t cx = WR_FIX(x) + WR_FIX(w) / 2, cy = WR_FIX(y) + WR_FIX(h) / 2;
        wr_move(&PR, cx - WR_FIX(4), cy - WR_FIX(2));
        wr_line(&PR, cx + WR_FIX(4), cy - WR_FIX(2));
        wr_line(&PR, cx, cy + WR_FIX(3));
        wr_close(&PR);
        struct fillctx f = { s, color };
        wr_fill(&PR, s->cx0, s->cy0, s->cx1, s->cy1, 0, span_fill, &f);
    } else if (kind == 4) { // meter / progress
        int32_t r[4] = { WR_FIX(h) / 2, WR_FIX(h) / 2, WR_FIX(h) / 2, WR_FIX(h) / 2 };
        fill_rrect_sub(s, WR_FIX(x), WR_FIX(y), WR_FIX(w), WR_FIX(h), r, 0xFFE6E6E6);
        int fw = w * state / 1000;
        if (fw > 0) fill_rrect_sub(s, WR_FIX(x), WR_FIX(y), WR_FIX(fw), WR_FIX(h), r, color);
    }
}

// ---- raster transform layers ---------------------------------------------------------
// DI_TF_PUSH paints a transformed subtree into a layer buffer and DI_TF_POP blits it
// through the inverse matrix. The buffer starts as the *warped destination*: every layer
// pixel holds the backdrop sampled where that pixel will land, so the subtree composites
// over the correct background and the final blit is a straight copy (antialiased edges
// and transparent areas stay right without an alpha channel in the surface).
#define TF_MAX_DEPTH 8
#define TF_MAX_PX    (16u * 1024u * 1024u)     // refuse layers larger than 16 Mpx

struct tflayer {
    uint32_t* buf;
    int bw, bh;
    int32_t ox, oy;              // document px of buf[0]
    int32_t m[6];                // document px -> document px, 16.16
    int32_t g, h, i;             // the perspective row: w = ((g*x + h*y) >> 16) + i (16.16)
    int32_t offx_lu, offy_lu;    // caller's surface origin (document LU)
    int32_t sc;                  // scroll subtracted from the layer's y (0 for fixed)
    uint32_t* spx; int sw, sh, ss;
    int clip[4];
    uint8_t cull;
};

// 64-bit quotient with a denominator too large for w_div64: shift both sides down
static int64_t tf_div(int64_t num, int64_t den) {
    while (den >= ((int64_t)1 << 30)) { den >>= 1; num >>= 1; }
    if (den <= 0) return 0;
    return w_div64(num, (int32_t)den);
}

static int tf_push_layer(struct wsurf* s, const struct ditem* d, const struct dtf* t, int32_t scroll_px,
                         int32_t* offx_lu, int32_t* offy_lu, struct tflayer* ly) {
    int bw = LU_ROUND(d->w), bh = LU_ROUND(d->h);
    if (t->cull) bw = bh = 1;                          // backface hidden: paint into a dead 1x1 layer
    if (bw <= 0 || bh <= 0 || (uint32_t)bw * (uint32_t)bh > TF_MAX_PX) return 0;
    uint32_t* buf = (uint32_t*)w_malloc((size_t)bw * (size_t)bh * 4);
    if (!buf) return 0;
    int32_t ox = d->x, oy = d->y;                       // document LU of buf[0]
    int64_t a = t->a, b = t->b, c = t->c, dd = t->d, e = t->e, f = t->f;
    int64_t g = t->g, h = t->h, iw = t->i;
    int proj = g || h || iw != 65536;
    int64_t pox = *offx_lu, poy = (int64_t)*offy_lu + PX(scroll_px);
    for (int j = 0; j < bh; j++) {
        int64_t uy = (int64_t)oy + PX(j) + 32;          // LU, pixel centre
        uint32_t* row = buf + (size_t)j * bw;
        for (int k = 0; k < bw; k++) {
            int64_t ux = (int64_t)ox + PX(k) + 32;
            int64_t dx, dy;
            if (proj) {
                int64_t w16 = (((g * ux + h * uy) >> 16) + iw);
                if (w16 < 16) { row[k] = 0; continue; }     // at or behind the eye
                dx = tf_div(((((a * ux + c * uy) >> 16) + e - pox)) * 65536, w16) >> 6;
                dy = tf_div(((((b * ux + dd * uy) >> 16) + f - poy)) * 65536, w16) >> 6;
            } else {
                dx = (((a * ux + c * uy) >> 16) + e - pox) >> 6;
                dy = (((b * ux + dd * uy) >> 16) + f - poy) >> 6;
            }
            row[k] = (dx >= 0 && dy >= 0 && dx < s->w && dy < s->h)
                ? s->px[(size_t)dy * s->stride + dx] : 0;
        }
    }
    ly->buf = buf; ly->bw = bw; ly->bh = bh;
    ly->ox = ox; ly->oy = oy; ly->sc = scroll_px;       // ox/oy in LU
    ly->m[0] = t->a; ly->m[1] = t->b; ly->m[2] = t->c; ly->m[3] = t->d;
    ly->m[4] = t->e; ly->m[5] = t->f;
    ly->g = t->g; ly->h = t->h; ly->i = t->i; ly->cull = t->cull;
    ly->offx_lu = *offx_lu; ly->offy_lu = *offy_lu;
    ly->spx = s->px; ly->sw = s->w; ly->sh = s->h; ly->ss = s->stride;
    ly->clip[0] = s->cx0; ly->clip[1] = s->cy0; ly->clip[2] = s->cx1; ly->clip[3] = s->cy1;
    *offx_lu = ox;
    *offy_lu = oy;
    // the caller's clip, expressed in layer coordinates (it was applied in the parent's)
    int32_t sx0 = (ox - ly->offx_lu) >> 6;
    int32_t sy0 = (oy - (ly->offy_lu + PX(scroll_px))) >> 6;
    int cx0 = ly->clip[0] - sx0, cy0 = ly->clip[1] - sy0;
    int cx1 = ly->clip[2] - sx0, cy1 = ly->clip[3] - sy0;
    if (cx0 < 0) cx0 = 0;
    if (cy0 < 0) cy0 = 0;
    if (cx1 > bw) cx1 = bw;
    if (cy1 > bh) cy1 = bh;
    if (t->cull) cx0 = cy0 = cx1 = cy1 = 0;             // nothing may paint into it
    s->px = buf; s->w = bw; s->h = bh; s->stride = bw;
    s->cx0 = cx0; s->cy0 = cy0; s->cx1 = cx1; s->cy1 = cy1;
    return 1;
}

static void tf_pop_layer(struct wsurf* s, struct tflayer* ly,
                         int32_t* offx_lu, int32_t* offy_lu) {
    if (!ly->buf) return;
    uint32_t* buf = ly->buf;
    int bw = ly->bw, bh = ly->bh;
    int32_t ox = ly->ox, oy = ly->oy;                   // document LU
    s->px = ly->spx; s->w = ly->sw; s->h = ly->sh; s->stride = ly->ss;
    s->cx0 = ly->clip[0]; s->cy0 = ly->clip[1]; s->cx1 = ly->clip[2]; s->cy1 = ly->clip[3];
    *offx_lu = ly->offx_lu; *offy_lu = ly->offy_lu;
    ly->buf = 0;
    if (ly->cull) { w_free(buf); return; }               // backface hidden: the layer painted nothing

    int64_t pox = *offx_lu, poy = (int64_t)*offy_lu + PX(ly->sc);
    int64_t a = ly->m[0], b = ly->m[1], c = ly->m[2], d = ly->m[3];
    int64_t g = ly->g, h = ly->h, iw = ly->i;
    int proj = g || h || iw != 65536;
    // destination bounds: the four corners of the layer rect through the forward map
    int32_t cx[4] = { ox, ox + PX(bw), ox, ox + PX(bw) }, cy[4] = { oy, oy, oy + PX(bh), oy + PX(bh) };
    int32_t x0 = 0x7FFFFFFF, y0 = 0x7FFFFFFF, x1 = -0x7FFFFFFF, y1 = -0x7FFFFFFF;
    int nok = 0;
    for (int k = 0; k < 4; k++) {
        int64_t dx, dy;
        if (proj) {
            int64_t w16 = (((g * cx[k] + h * cy[k]) >> 16) + iw);
            if (w16 < 16) continue;                     // a corner behind the eye: fall back to the clip
            dx = tf_div(((((a * cx[k] + c * cy[k]) >> 16) + ly->m[4] - pox)) * 65536, w16) >> 6;
            dy = tf_div(((((b * cx[k] + d * cy[k]) >> 16) + ly->m[5] - poy)) * 65536, w16) >> 6;
        } else {
            dx = (((a * cx[k] + c * cy[k]) >> 16) + ly->m[4] - pox) >> 6;
            dy = (((b * cx[k] + d * cy[k]) >> 16) + ly->m[5] - poy) >> 6;
        }
        if (dx < x0) x0 = (int32_t)dx;
        if (dy < y0) y0 = (int32_t)dy;
        if (dx > x1) x1 = (int32_t)dx;
        if (dy > y1) y1 = (int32_t)dy;
        nok++;
    }
    if (nok < 4) { x0 = s->cx0; y0 = s->cy0; x1 = s->cx1; y1 = s->cy1; }
    if (x0 < s->cx0) x0 = s->cx0;
    if (y0 < s->cy0) y0 = s->cy0;
    if (x1 > s->cx1) x1 = s->cx1;
    if (y1 > s->cy1) y1 = s->cy1;
    uint32_t* dst = s->px;
    int ds = s->stride;
    if (proj) {
        // per destination pixel: solve (a - X*g) u + (c - X*h) v = X*i - e*2^16 for (u,v)
        for (int Y = y0; Y < y1; Y++) {
            int64_t dcy = poy + PX(Y) + 32;
            uint32_t* row = dst + (size_t)Y * ds;
            for (int X = x0; X < x1; X++) {
                int64_t dcx = pox + PX(X) + 32;
                int64_t a11 = a - ((dcx * g) >> 16), a12 = c - ((dcx * h) >> 16);
                int64_t a21 = b - ((dcy * g) >> 16), a22 = d - ((dcy * h) >> 16);
                int64_t rx = dcx * iw - ((int64_t)ly->m[4] * 65536);
                int64_t ry = dcy * iw - ((int64_t)ly->m[5] * 65536);
                int64_t u, v;
                if (!tf_solve2(a11, a12, a21, a22, rx, ry, &u, &v)) continue;
                int64_t sx = (u - ox) >> 6, sy = (v - oy) >> 6;
                if (sx < 0 || sy < 0 || sx >= bw || sy >= bh) continue;
                row[X] = buf[(size_t)sy * bw + sx];
            }
        }
        w_free(buf);
        return;
    }
    int64_t det64 = (((int64_t)a * d - (int64_t)b * c) >> 16);
    int32_t det = (int32_t)(det64 > (1 << 26) ? (1 << 26) : det64 < -(1 << 26) ? -(1 << 26) : det64);
    if (det > -16 && det < 16) {                 // a zero-area transform (rotateX(90deg)) shows nothing
        w_free(buf);
        return;
    }
    // w_div64 wants a positive divisor; a reflection has det < 0, so negate both sides
    int32_t sd = det < 0 ? -det : det;
    int32_t s0 = det < 0 ? -ly->m[0] : ly->m[0], s1 = det < 0 ? -ly->m[1] : ly->m[1];
    int32_t s2 = det < 0 ? -ly->m[2] : ly->m[2], s3 = det < 0 ? -ly->m[3] : ly->m[3];
    int32_t ia = w_div64((int64_t)s3 * 65536, sd);
    int32_t ib = w_div64(-(int64_t)s1 * 65536, sd);
    int32_t ic = w_div64(-(int64_t)s2 * 65536, sd);
    int32_t id = w_div64((int64_t)s0 * 65536, sd);
    int32_t ie = -(int32_t)(((int64_t)ia * ly->m[4] + (int64_t)ic * ly->m[5]) >> 16);
    int32_t iff = -(int32_t)(((int64_t)ib * ly->m[4] + (int64_t)id * ly->m[5]) >> 16);
    for (int Y = y0; Y < y1; Y++) {
        int64_t dcy = poy + PX(Y) + 32;              // destination centre, LU
        uint32_t* row = dst + (size_t)Y * ds;
        for (int X = x0; X < x1; X++) {
            int64_t dcx = pox + PX(X) + 32;
            int64_t ux = (((int64_t)ia * dcx + (int64_t)ic * dcy) >> 16) + ie;
            int64_t uy = (((int64_t)ib * dcx + (int64_t)id * dcy) >> 16) + iff;
            int64_t sx = (ux - ox) >> 6, sy = (uy - oy) >> 6;
            if (sx < 0 || sy < 0 || sx >= bw || sy >= bh) continue;
            row[X] = buf[(size_t)sy * bw + sx];
        }
    }
    w_free(buf);
}

// ---- main ---------------------------------------------------------------------------------

void wpaint(const struct wlayout* L, struct wsurf* s, int scroll_y, const struct wpaint_env* env) {
    uint32_t bg = wlay_canvas_bg(L);
    int old[4];
    ws_push_clip(s, 0, 0, s->w, s->h, old);
    ws_fill_rect(s, s->cx0, s->cy0, s->cx1 - s->cx0, s->cy1 - s->cy0, bg | 0xFF000000);
    const struct ditem* it;
    int n = wlay_items(L, &it);
    const char* text = wlay_text(L);
    int clips[64][4];
    int nclip = 0;
    int32_t scroll_lu = PX(scroll_y);
    int32_t offx_lu = 0, offy_lu = 0;          // current surface origin (document LU)
    struct tflayer tfstk[TF_MAX_DEPTH];
    int ntf = 0;
    for (int i = 0; i < n; i++) {
        const struct ditem* d = &it[i];
        W_PROGRESS();
        int32_t oy = d->fixed ? 0 : scroll_lu;
        if (d->kind == DI_UNCLIP) {
            if (nclip > 0) { nclip--; ws_pop_clip(s, clips[nclip]); }
            continue;
        }
        if (d->kind == DI_TF_POP) {
            if (ntf > 0) tf_pop_layer(s, &tfstk[--ntf], &offx_lu, &offy_lu);
            continue;
        }
        int32_t ix = d->x - offx_lu, iy = d->y - oy - offy_lu;
        int x = LU_ROUND(ix), y = LU_ROUND(iy);
        int w = LU_ROUND(ix + d->w) - x, h = LU_ROUND(iy + d->h) - y;
        if (d->kind == DI_TF_PUSH) {
            const struct dtf* t = wlay_tf(L, d->ref);
            if (t && ntf < TF_MAX_DEPTH && tf_push_layer(s, d, t, d->fixed ? 0 : scroll_y, &offx_lu, &offy_lu, &tfstk[ntf])) ntf++;
            continue;
        }
        if (d->kind == DI_CLIP) {
            if (nclip < 64) {
                ws_push_clip(s, x, y, x + w, y + h, clips[nclip]);
                nclip++;
            }
            continue;
        }
        // vertical culling (shadows / text may overhang a little)
        if (y > s->cy1 + 64 || y + h < s->cy0 - 64) continue;
        if (s->cx0 >= s->cx1 || s->cy0 >= s->cy1) continue;
        switch (d->kind) {
        case DI_RECT: {
            uint32_t c = apply_alpha(d->color, d->alpha);
            if (d->ref >= 0) {
                const int32_t* r = wlay_radii(L, d->ref);
                int32_t rs[4] = { SUB(r[0]), SUB(r[1]), SUB(r[2]), SUB(r[3]) };
                fill_rrect_sub(s, SUB(ix), SUB(iy), SUB(d->w), SUB(d->h), rs, c);
            } else ws_fill_rect(s, x, y, w, h, c);
            break;
        }
        case DI_LINE:
            ws_fill_rect(s, x, y, w > 0 ? w : 1, h > 0 ? h : 1, apply_alpha(d->color, d->alpha));
            break;
        case DI_BORDER:
            paint_border(s, x, y, w, h, wlay_border(L, d->ref), d->alpha, SUB(ix), SUB(iy), SUB(d->w), SUB(d->h));
            break;
        case DI_TEXT: {
            const struct dtext* t = wlay_text_ref(L, d->ref);
            struct wfont f;
            f.family = t->family; f.bold = t->bold; f.italic = t->italic; f.px = t->px;
            f.webfont = t->webfont;
            int32_t base = d->a - oy - offy_lu;
            uint32_t c = apply_alpha(d->color, d->alpha);
            if (y > s->cy1 || y + h < s->cy0) break;
            wfont_draw(s, &f, ix, base, c, text + t->t0, (int)t->tl, t->letter_sp, t->word_sp);
            if (t->deco) {
                struct wfmetrics m;
                wfont_metrics(&f, &m);
                int th = t->px / 14;
                if (th < 1) th = 1;
                uint32_t dc = apply_alpha(t->deco_color ? t->deco_color : d->color, d->alpha);
                int bx = LU_ROUND(ix), bw = LU_ROUND(ix + t->width) - bx;
                int by = LU_ROUND(base);
                if (t->deco & DECO_UNDERLINE) {
                    int uy = by + (t->px + 7) / 9;
                    if (uy <= by) uy = by + 1;
                    if (t->deco_style == 2 || t->deco_style == 3) side_rect(s, bx, uy, bw, th, dc, t->deco_style == 2 ? BS_DOTTED : BS_DASHED, 1, th);
                    else ws_fill_rect(s, bx, uy, bw, th, dc);
                }
                if (t->deco & DECO_LINE_THROUGH) ws_fill_rect(s, bx, by - LU_ROUND(m.xheight) / 2 - th / 2, bw, th, dc);
                if (t->deco & DECO_OVERLINE) ws_fill_rect(s, bx, by - LU_ROUND(m.ascent), bw, th, dc);
            }
            break;
        }
        case DI_MARKS: {
            const struct dtext* t = wlay_text_ref(L, d->ref);
            if (!t || !t->emph_cp) break;
            if (y > s->cy1 || y + h < s->cy0) break;
            struct wfont f;
            f.family = t->family; f.bold = t->bold; f.italic = t->italic; f.px = t->px;
            f.webfont = t->webfont;
            struct wfont m50 = f;
            m50.px = (uint16_t)(t->px / 2);
            struct wfmetrics m5;
            wfont_metrics(&m50, &m5);
            char mb[4];
            int ml = w_utf8_enc(t->emph_cp, mb);
            int32_t mark_adv = wfont_advance(&m50, t->emph_cp);
            uint32_t c = apply_alpha(d->color, d->alpha);
            const char* txt = text + t->t0;
            if (t->vmode) {
                // vertical: the item rect is the annotation band (LU); one mark
                // per base glyph cell along the band, centered across it
                int32_t bx = ix, by = iy, bw = d->w, bh = d->h;
                int32_t em5 = m5.ascent + m5.descent;
                int32_t at = t->vup ? by + bh : by;
                for (uint32_t i = 0; i < t->tl;) {
                    uint32_t cp;
                    uint32_t n = (uint32_t)w_utf8_dec(txt + i, (int)(t->tl - i), &cp);
                    if (!n) break;
                    int32_t adv = wfont_advance(&f, cp) + t->letter_sp;
                    if (t->vup) at -= adv;
                    if (cp != ' ' && cp != 0x3000 && cp != '\n' && cp != '\t' && adv > 0) {
                        int32_t top = at + (adv - em5) / 2;
                        int32_t mx = bx + (bw - mark_adv) / 2;
                        wfont_draw(s, &m50, mx, top + m5.ascent, c, mb, ml, 0, 0);
                    }
                    if (!t->vup) at += adv;
                    i += n;
                }
                break;
            }
            int32_t base = d->a - oy - offy_lu;
            int32_t at = ix;
            for (uint32_t i = 0; i < t->tl;) {
                uint32_t cp;
                uint32_t n = (uint32_t)w_utf8_dec(txt + i, (int)(t->tl - i), &cp);
                if (!n) break;
                int32_t adv = wfont_advance(&f, cp) + t->letter_sp;
                if (cp != ' ' && cp != 0x3000 && cp != '\n' && cp != '\t')
                    wfont_draw(s, &m50, at + (adv - mark_adv) / 2, base, c, mb, ml, 0, 0);
                at += adv;
                i += n;
            }
            break;
        }
        case DI_IMAGE: {
            // an SVG image renders through its document so the viewBox's
            // preserveAspectRatio governs (a viewBox-only svg letterboxes in
            // a box of another aspect ratio; a raster would stretch)
            struct wdom* sdom = 0; const struct wstyleset* sss = 0; int sroot = -1;
            if (env && env->svg && env->svg(env->ctx, d->a, &sdom, &sss, &sroot) && sdom) {
                wsvg_paint(s, sdom, sss, sroot, x, y, w, h, 0xFF000000, d->alpha);
                break;
            }
            const struct wimg* im = env && env->image ? env->image(env->ctx, d->a) : 0;
            if (im) wpaint_image(s, im, x, y, w, h, d->alpha);
            break;
        }
        case DI_BGIMG: {
            const struct dbgimg* bgi = wlay_bgimg(L, d->ref);
            if (!bgi) break;
            struct wdom* sdom = 0; const struct wstyleset* sss = 0; int sroot = -1;
            int is_svg = env && env->svg && env->svg(env->ctx, bgi->img, &sdom, &sss, &sroot);
            const struct wimg* im = !is_svg && env && env->image ? env->image(env->ctx, bgi->img) : 0;
            if (!im && !is_svg) break;
            int o2[4];
            ws_push_clip(s, x, y, x + w, y + h, o2);
            int32_t tw = bgi->iw, th = bgi->ih, bix = bgi->ix - offx_lu, biy = bgi->iy - oy - offy_lu;
            int32_t stx = bgi->stepx > 0 ? bgi->stepx : tw, sty = bgi->stepy > 0 ? bgi->stepy : th;
            if (stx < 1) stx = 1;
            if (sty < 1) sty = 1;
            int32_t cx0 = s->cx0 << 6, cy0 = s->cy0 << 6, cx1 = s->cx1 << 6, cy1 = s->cy1 << 6;
            // the first tile that can reach the clip
            int32_t sx = bix, sy = biy;
            if (bgi->rx && sx + tw > cx0) sx -= ((sx + tw - cx0 - 1) / stx) * stx;
            else if (bgi->rx && sx + tw <= cx0) sx += ((cx0 - sx - tw) / stx) * stx;
            if (bgi->ry && sy + th > cy0) sy -= ((sy + th - cy0 - 1) / sty) * sty;
            else if (bgi->ry && sy + th <= cy0) sy += ((cy0 - sy - th) / sty) * sty;
            int count = 0;
            for (int32_t yy = sy; yy < (bgi->ry ? cy1 : sy + 1); yy += sty) {
                for (int32_t xx = sx; xx < (bgi->rx ? cx1 : sx + 1); xx += stx) {
                    if (++count > 4000) break;
                    int X = LU_ROUND(xx), Y = LU_ROUND(yy);
                    int W = LU_ROUND(xx + tw) - X, H = LU_ROUND(yy + th) - Y;
                    if (W < 1) W = 1;
                    if (H < 1) H = 1;
                    if (is_svg) wsvg_paint(s, sdom, sss, sroot, X, Y, W, H, 0xFF000000, d->alpha);
                    else wpaint_image(s, im, X, Y, W, H, d->alpha);
                }
                if (count > 4000) break;
            }
            ws_pop_clip(s, o2);
            break;
        }
        case DI_GRAD: {
            const struct wgrad* g = env && env->ss ? css_grad(env->ss, d->a) : 0;
            if (!g) break;
            if (d->ref >= 0) {
                // rounded: clip to the rect, approximate corners by the rect itself
                paint_gradient(s, g, x, y, w, h, d->alpha);
            } else paint_gradient(s, g, x, y, w, h, d->alpha);
            break;
        }
        case DI_SHADOW: {
            // an outer shadow is only visible outside the element's border box
            int o2[4];
            int bands[4][4] = {
                { s->cx0, s->cy0, s->cx1, y },          // above
                { s->cx0, y + h, s->cx1, s->cy1 },      // below
                { s->cx0, y, x, y + h },                // left
                { x + w, y, s->cx1, y + h },            // right
            };
            for (int k = 0; k < 4; k++) {
                ws_push_clip(s, bands[k][0], bands[k][1], bands[k][2], bands[k][3], o2);
                if (s->cx0 < s->cx1 && s->cy0 < s->cy1)
                    paint_shadow(s, ix, iy, d->w, d->h, wlay_shadow(L, d->ref), apply_alpha(d->color, d->alpha));
                ws_pop_clip(s, o2);
            }
            break;
        }
        case DI_WIDGET:
            paint_widget(s, x, y, w, h, d->a, d->b, apply_alpha(d->color, d->alpha));
            break;
        case DI_SVG:
            if (env && env->d) wsvg_paint(s, env->d, env->ss, d->a, x, y, w, h, d->color, d->alpha);
            break;
        }
    }
    while (ntf > 0) tf_pop_layer(s, &tfstk[--ntf], &offx_lu, &offy_lu);
    while (nclip > 0) { nclip--; ws_pop_clip(s, clips[nclip]); }
    ws_pop_clip(s, old);
}

// ---- damage-based repaint ----------------------------------------------------------------------------------------------------------
// A page that changes a little (a spinner, a progress bar, a counter) used to be repainted completely: 155 repaints of a 1916x936 view
// took 6.4 s of a 18 s YouTube load (41 ms each). The painter keeps a signature per display item from its last paint; when the
// surface and the scroll position are the same, only the rectangles of items that appeared, vanished or changed are repainted (every item
// that touches such a rectangle is drawn again, clipped to it, so the result is identical to a full paint). Anything not understood
// (reordered items, a changed background, too much damage) falls back to the full paint.
int wpaint_inc_enabled = 1;
int wpaint_dbg;

static uint32_t hm(uint32_t h, uint32_t v) { h ^= v; h *= 16777619u; h ^= h >> 15; return h; }

static uint32_t item_sig(const struct wlayout* L, const struct ditem* d, const char* text, const struct wpaint_env* env, int* always, int* margin) {
    uint32_t h = 2166136261u;
    h = hm(h, d->kind | (uint32_t)d->fixed << 8 | (uint32_t)d->alpha << 16);
    h = hm(h, (uint32_t)d->x); h = hm(h, (uint32_t)d->y); h = hm(h, (uint32_t)d->w); h = hm(h, (uint32_t)d->h);
    h = hm(h, d->color); h = hm(h, (uint32_t)d->a); h = hm(h, (uint32_t)d->b); h = hm(h, (uint32_t)d->ref);
    *always = 0;
    *margin = 2;
    switch (d->kind) {
    case DI_RECT:
        if (d->ref >= 0) { const int32_t* r = wlay_radii(L, d->ref); for (int i = 0; i < 4; i++) h = hm(h, (uint32_t)r[i]); }
        break;
    case DI_BORDER: {
        const struct dborder* b = wlay_border(L, d->ref);
        if (b) { for (int i = 0; i < 4; i++) { h = hm(h, (uint32_t)b->w[i]); h = hm(h, b->c[i]); h = hm(h, b->s[i]); h = hm(h, (uint32_t)b->r[i]); } }
        break;
    }
    case DI_TEXT: {
        const struct dtext* t = wlay_text_ref(L, d->ref);
        if (t) {
            h = hm(h, t->family | (uint32_t)t->bold << 8 | (uint32_t)t->italic << 16 | (uint32_t)t->deco << 24);
            h = hm(h, t->px | (uint32_t)t->deco_style << 16);
            h = hm(h, (uint32_t)t->letter_sp); h = hm(h, (uint32_t)t->word_sp); h = hm(h, t->deco_color); h = hm(h, (uint32_t)t->width);
            for (uint32_t i = 0; i < t->tl; i++) h = hm(h, (uint8_t)text[t->t0 + i]);
        }
        *margin = 4 + (t ? t->px / 4 : 0);                 // italic overhang, descenders, decorations
        break;
    }
    case DI_MARKS: {
        const struct dtext* t = wlay_text_ref(L, d->ref);
        if (t) {
            h = hm(h, t->family | (uint32_t)t->bold << 8 | (uint32_t)t->italic << 16);
            h = hm(h, t->px | (uint32_t)t->emph_cp << 16);
            h = hm(h, (uint32_t)t->letter_sp); h = hm(h, (uint32_t)t->width);
            for (uint32_t i = 0; i < t->tl; i++) h = hm(h, (uint8_t)text[t->t0 + i]);
        }
        *margin = 4 + (t ? t->px / 4 : 0);
        break;
    }
    case DI_IMAGE:
    case DI_BGIMG: {
        int id = d->a;
        if (d->kind == DI_BGIMG) {
            const struct dbgimg* g = wlay_bgimg(L, d->ref);
            if (g) { id = g->img; h = hm(h, (uint32_t)g->ix); h = hm(h, (uint32_t)g->iy); h = hm(h, (uint32_t)g->iw); h = hm(h, (uint32_t)g->ih); h = hm(h, (uint32_t)g->stepx); h = hm(h, (uint32_t)g->stepy); h = hm(h, (uint32_t)g->rx | (uint32_t)g->ry << 1); }
        }
        uint32_t s = env && env->image_sig ? env->image_sig(env->ctx, id) : 0;
        if (!s) *always = 1; else h = hm(h, s);
        break;
    }
    case DI_GRAD: {
        const struct wgrad* g = env && env->ss ? css_grad(env->ss, d->a) : 0;
        if (g) {
            h = hm(h, (uint32_t)g->angle); h = hm(h, g->nstops | (uint32_t)g->repeating << 8 | (uint32_t)g->radial << 16);
            for (int i = 0; i < g->nstops && i < CSS_MAX_STOPS; i++) { h = hm(h, g->color[i]); h = hm(h, (uint32_t)g->pos[i]); }
        }
        break;
    }
    case DI_SHADOW: {
        const struct dshadow* sh = wlay_shadow(L, d->ref);
        if (sh) {
            h = hm(h, (uint32_t)sh->blur); h = hm(h, (uint32_t)sh->spread); h = hm(h, (uint32_t)sh->ox); h = hm(h, (uint32_t)sh->oy);
            for (int i = 0; i < 4; i++) h = hm(h, (uint32_t)sh->r[i]);
            int e = LU_ROUND(sh->blur) * 2 + LU_ROUND(sh->spread > 0 ? sh->spread : 0) + LU_ROUND(sh->ox < 0 ? -sh->ox : sh->ox) + LU_ROUND(sh->oy < 0 ? -sh->oy : sh->oy);
            *margin = e + 4;
        }
        break;
    }
    case DI_SVG:
        *always = 1;                                          // its picture depends on DOM state the list does not carry
        break;
    case DI_TF_PUSH: {
        const struct dtf* t = wlay_tf(L, d->ref);
        if (t) {
            h = hm(h, (uint32_t)t->a); h = hm(h, (uint32_t)t->b); h = hm(h, (uint32_t)t->c);
            h = hm(h, (uint32_t)t->d); h = hm(h, (uint32_t)t->e); h = hm(h, (uint32_t)t->f);
            h = hm(h, (uint32_t)t->g); h = hm(h, (uint32_t)t->h); h = hm(h, (uint32_t)t->i);
            h = hm(h, t->cull);
        }
        *always = 1;                                          // an animated transform repaints its area
        break;
    }
    case DI_CLIP:
        if (d->ref >= 0) { const int32_t* r = wlay_radii(L, d->ref); for (int i = 0; i < 4; i++) h = hm(h, (uint32_t)r[i]); }
        break;
    default:
        break;
    }
    return h;
}

struct drect { int x0, y0, x1, y1; };

// Which cache painted last into a surface: tabs share one page surface, so another document's picture may be there.
static struct { const uint32_t* px; const void* owner; } surf_owner[16];
static int owner_ok(const uint32_t* px, const void* pc) {
    for (int i = 0; i < 16; i++) if (surf_owner[i].px == px) return surf_owner[i].owner == pc;
    return 0;
}
static void owner_set(const uint32_t* px, const void* pc) {
    static int next;
    for (int i = 0; i < 16; i++) if (surf_owner[i].px == px) { surf_owner[i].owner = pc; return; }
    surf_owner[next & 15].px = px; surf_owner[next & 15].owner = pc; next++;
}

static void item_rect(const struct wlayout* L, const struct ditem* d, int32_t scroll_lu, int margin, int sw, int sh, struct drect* r) {
    if (d->kind == DI_TF_PUSH) {
        // a transform layer paints the transformed image of its source rect, not the rect
        const struct dtf* t = wlay_tf(L, d->ref);
        if (t) {
            int32_t oy = d->fixed ? 0 : scroll_lu;
            int32_t xs[4] = { t->lx, t->lx + t->lw, t->lx, t->lx + t->lw };
            int32_t ys[4] = { t->ly, t->ly, t->ly + t->lh, t->ly + t->lh };
            int32_t bx0 = 0x7FFFFFFF, by0 = 0x7FFFFFFF, bx1 = -0x7FFFFFFF, by1 = -0x7FFFFFFF;
            int proj = t->g || t->h || t->i != 65536, nok = 0;
            for (int k = 0; k < 4; k++) {
                int32_t dx, dy;
                if (proj) {
                    int64_t w16 = (((int64_t)t->g * xs[k] + (int64_t)t->h * ys[k]) >> 16) + t->i;
                    if (w16 < 16) continue;
                    dx = (int32_t)tf_div(((((int64_t)t->a * xs[k] + (int64_t)t->c * ys[k]) >> 16) + t->e) * 65536, w16);
                    dy = (int32_t)tf_div(((((int64_t)t->b * xs[k] + (int64_t)t->d * ys[k]) >> 16) + t->f) * 65536, w16);
                } else {
                    // int64 then clamp: a pathological matrix/offset overflows int32 here
                    int64_t px = (((int64_t)t->a * xs[k] + (int64_t)t->c * ys[k]) >> 16) + t->e;
                    int64_t py = (((int64_t)t->b * xs[k] + (int64_t)t->d * ys[k]) >> 16) + t->f;
                    dx = (int32_t)(px > (1 << 28) ? (1 << 28) : px < -(1 << 28) ? -(1 << 28) : px);
                    dy = (int32_t)(py > (1 << 28) ? (1 << 28) : py < -(1 << 28) ? -(1 << 28) : py);
                }
                if (dx < bx0) bx0 = dx; if (dy < by0) by0 = dy;
                if (dx > bx1) bx1 = dx; if (dy > by1) by1 = dy;
                nok++;
            }
            if (nok < 4) { r->x0 = r->y0 = 0; r->x1 = sw; r->y1 = sh; return; }
            int m = margin > 8 ? margin : 8;
            r->x0 = LU_ROUND(bx0) - m; r->y0 = LU_ROUND(by0 - oy) - m;
            r->x1 = LU_ROUND(bx1) + m; r->y1 = LU_ROUND(by1 - oy) + m;
            if (r->x0 < 0) r->x0 = 0;
            if (r->y0 < 0) r->y0 = 0;
            if (r->x1 > sw) r->x1 = sw;
            if (r->y1 > sh) r->y1 = sh;
            return;
        }
    }
    int32_t oy = d->fixed ? 0 : scroll_lu;
    int x = LU_ROUND(d->x), y = LU_ROUND(d->y - oy);
    int w = LU_ROUND(d->x + d->w) - x, h = LU_ROUND(d->y - oy + d->h) - y;
    r->x0 = x - margin; r->y0 = y - margin; r->x1 = x + (w > 0 ? w : 1) + margin; r->y1 = y + (h > 0 ? h : 1) + margin;
    if (d->kind == DI_TEXT || d->kind == DI_MARKS) { r->y0 -= margin; r->y1 += margin; }   // the item's own box is the line box; glyphs may leave it a little
    if (r->x0 < 0) r->x0 = 0;
    if (r->y0 < 0) r->y0 = 0;
    if (r->x1 > sw) r->x1 = sw;
    if (r->y1 > sh) r->y1 = sh;
}

static void pc_store(struct wpaint_cache* pc, int n, const uint32_t* sig, const uint8_t* alw, const struct drect* rc, const struct wsurf* s, int scroll, uint32_t bg) {
    if (n > pc->cap) {
        int nc = n + n / 2 + 64;
        uint32_t* a = (uint32_t*)w_realloc(pc->sig, (size_t)nc * 4);
        if (a) pc->sig = a;
        uint8_t* b = (uint8_t*)w_realloc(pc->always, (size_t)nc);
        if (b) pc->always = b;
        struct drect* c = (struct drect*)w_realloc(pc->rect, (size_t)nc * sizeof(struct drect));
        if (c) pc->rect = (void*)c;
        if (!a || !b || !c) { pc->valid = 0; return; }
        pc->cap = nc;
    }
    memcpy(pc->sig, sig, (size_t)n * 4);
    memcpy(pc->always, alw, (size_t)n);
    memcpy(pc->rect, rc, (size_t)n * sizeof(struct drect));
    pc->n = n; pc->scroll = scroll; pc->w = s->w; pc->h = s->h; pc->px = s->px; pc->bg = bg; pc->valid = 1;
}

void wpaint_cache_free(struct wpaint_cache* pc) {
    w_free(pc->sig); w_free(pc->always); w_free(pc->rect);
    memset(pc, 0, sizeof *pc);
}

struct sref { uint32_t sig; int idx; };
// insertion/shell sort (no libc qsort in the kernel)
static void sref_sort(struct sref* a, int n) {
    for (int gap = n / 2; gap > 0; gap /= 2)
        for (int i = gap; i < n; i++) {
            struct sref t = a[i];
            int j = i;
            while (j >= gap && (a[j - gap].sig > t.sig || (a[j - gap].sig == t.sig && a[j - gap].idx > t.idx))) { a[j] = a[j - gap]; j -= gap; }
            a[j] = t;
        }
}

#define MAX_DMG 48
static void dmg_add(struct drect* dm, int* nd, const struct drect* r) {
    if (r->x0 >= r->x1 || r->y0 >= r->y1) return;
    for (int i = 0; i < *nd; i++) {                               // merge with a rectangle it touches (8 px slack)
        struct drect* q = &dm[i];
        if (r->x0 <= q->x1 + 8 && r->x1 >= q->x0 - 8 && r->y0 <= q->y1 + 8 && r->y1 >= q->y0 - 8) {
            if (r->x0 < q->x0) q->x0 = r->x0;
            if (r->y0 < q->y0) q->y0 = r->y0;
            if (r->x1 > q->x1) q->x1 = r->x1;
            if (r->y1 > q->y1) q->y1 = r->y1;
            return;
        }
    }
    if (*nd < MAX_DMG) { dm[(*nd)++] = *r; return; }
    dm[0].x0 = dm[0].x0 < r->x0 ? dm[0].x0 : r->x0;               // out of slots: grow the first one over everything
    dm[0].y0 = dm[0].y0 < r->y0 ? dm[0].y0 : r->y0;
    dm[0].x1 = dm[0].x1 > r->x1 ? dm[0].x1 : r->x1;
    dm[0].y1 = dm[0].y1 > r->y1 ? dm[0].y1 : r->y1;
}

// Returns the number of surface pixels repainted (the whole surface for a full paint).
long wpaint_inc(const struct wlayout* L, struct wsurf* s, int scroll_y, const struct wpaint_env* env, struct wpaint_cache* pc) {
    const long total = (long)s->w * s->h;
    const struct ditem* it;
    int n = wlay_items(L, &it);
    const char* text = wlay_text(L);
    uint32_t bg = wlay_canvas_bg(L);
    int32_t scroll_lu = PX(scroll_y);
    int whole_clip = s->cx0 == 0 && s->cy0 == 0 && s->cx1 == s->w && s->cy1 == s->h;
    uint32_t* sig = (uint32_t*)w_malloc((size_t)(n + 1) * 4);
    uint8_t* alw = (uint8_t*)w_malloc((size_t)n + 1);
    struct drect* rc = (struct drect*)w_malloc((size_t)(n + 1) * sizeof(struct drect));
    if (!sig || !alw || !rc) { w_free(sig); w_free(alw); w_free(rc); pc->valid = 0; wpaint(L, s, scroll_y, env); return total; }
    for (int i = 0; i < n; i++) {
        int always, margin;
        sig[i] = item_sig(L, &it[i], text, env, &always, &margin);
        alw[i] = (uint8_t)always;
        item_rect(L, &it[i], scroll_lu, margin, s->w, s->h, &rc[i]);
    }
    long painted = total;
    int incremental = 0;
    if (wpaint_dbg) w_log("[paint] call: n=%d cache valid=%d n=%d scroll %d/%d size %dx%d/%dx%d same_px=%d clip_whole=%d\n", n, pc->valid, pc->n, pc->scroll, scroll_y, pc->w, pc->h, s->w, s->h, pc->px == s->px, whole_clip);
    if (wpaint_inc_enabled && pc->valid && owner_ok(s->px, pc) && whole_clip && pc->scroll == scroll_y && pc->w == s->w && pc->h == s->h && pc->px == s->px && pc->bg == bg && n > 0) {
        // match the items of the last paint with the new ones (equal signature, k-th with k-th), stable order required
        struct sref* o = (struct sref*)w_malloc((size_t)(pc->n + 1) * sizeof(struct sref));
        struct sref* nw = (struct sref*)w_malloc((size_t)(n + 1) * sizeof(struct sref));
        uint8_t* om = (uint8_t*)w_calloc((size_t)pc->n + 1, 1);
        uint8_t* nm = (uint8_t*)w_calloc((size_t)n + 1, 1);
        int* map = (int*)w_malloc((size_t)(pc->n + 1) * sizeof(int));          // old index -> new index
        const struct drect* orc = (const struct drect*)pc->rect;
        if (o && nw && om && nm && map) {
            int no = 0, nn = 0;
            for (int i = 0; i < pc->n; i++) if (!pc->always[i]) { o[no].sig = pc->sig[i]; o[no].idx = i; no++; }
            for (int i = 0; i < n; i++) if (!alw[i]) { nw[nn].sig = sig[i]; nw[nn].idx = i; nn++; }
            sref_sort(o, no);
            sref_sort(nw, nn);
            int a = 0, b = 0, ordered = 1;
            for (int i = 0; i < pc->n; i++) map[i] = -1;
            while (a < no && b < nn) {
                if (o[a].sig < nw[b].sig) a++;
                else if (o[a].sig > nw[b].sig) b++;
                else { om[o[a].idx] = 1; nm[nw[b].idx] = 1; map[o[a].idx] = nw[b].idx; a++; b++; }
            }
            int last = -1;
            for (int i = 0; i < pc->n; i++) if (map[i] >= 0) { if (map[i] < last) { ordered = 0; break; } last = map[i]; }
            if (wpaint_dbg) { int uo = 0, un = 0; for (int i = 0; i < pc->n; i++) if (!om[i]) uo++; for (int i = 0; i < n; i++) if (!nm[i]) un++; w_log("[paint] diff: unmatched old %d new %d, ordered %d\n", uo, un, ordered); }
            if (ordered) {
                struct drect dm[MAX_DMG];
                int nd = 0;
                for (int i = 0; i < pc->n; i++) if (!om[i]) dmg_add(dm, &nd, &orc[i]);
                for (int i = 0; i < n; i++) if (!nm[i]) dmg_add(dm, &nd, &rc[i]);
                long area = 0;
                for (int i = 0; i < nd; i++) area += (long)(dm[i].x1 - dm[i].x0) * (dm[i].y1 - dm[i].y0);
                if (area * 10 < total * 6) {                                    // less than 60% of the surface: repaint just those
                    if (wpaint_dbg) for (int i = 0; i < nd; i++) w_log("[paint] damage rect %d: %d,%d - %d,%d\n", i, dm[i].x0, dm[i].y0, dm[i].x1, dm[i].y1);
                    for (int i = 0; i < nd; i++) {
                        s->cx0 = dm[i].x0; s->cy0 = dm[i].y0; s->cx1 = dm[i].x1; s->cy1 = dm[i].y1;
                        wpaint(L, s, scroll_y, env);
                    }
                    ws_reset_clip(s);
                    painted = area;
                    incremental = 1;
                }
            }
        }
        w_free(o); w_free(nw); w_free(om); w_free(nm); w_free(map);
    }
    if (!incremental) wpaint(L, s, scroll_y, env);
    if (whole_clip) { pc_store(pc, n, sig, alw, rc, s, scroll_y, bg); owner_set(s->px, pc); }
    else pc->valid = 0;
    w_free(sig); w_free(alw); w_free(rc);
    return painted;
}
