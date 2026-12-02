// KAnarchy icon registry — see icons.h. Vector glyphs on the AA UI stack.
//
// Every glyph is authored on a 20x20 design grid and scaled to `size` with
// integer math:
//   P(v) -> pixels      (design px -> px)
//   W(v) -> WR units    (design px, may be fractional, -> pen-relative 1/256 px)
//   HW(v)-> pen half-width (design WR at size 20 -> WR)
// Stroked parts are pen-relative (ui_seg/ui_polyline); filled parts use ui_rrect
// (pixels) on the same wsurf. No floating point at runtime.
#include "icons.h"
#include "ui_draw.h"
#include "graphics.h"
#include <stdint.h>

#define ICON_FG      0x00C6C8D0   // default ink (matches the old taskbar icons)
#define ICON_IN      0xC0131518   // translucent dark detail: reads on pills/cards too
#define ICON_ACCENT  0x00D94A4A   // default accent (KAnarchy red)

// Apply the registry's draw alpha to a fixed multicolour detail. The old
// glyphs only had fg/ac (already faded by icon_draw_tinted); the new dock
// glyphs carry their own palette, so every colour goes through this.
static uint32_t icon_a(uint32_t c, int a) {
    if (a > 0 && a < 255) return ((uint32_t)a << 24) | (c & 0xFFFFFFu);
    return c;
}

static void glyph_term(struct wsurf* s, int x, int y, int sz, uint32_t fg, uint32_t ac, int a) {
    struct ui_pen p;
    #define P(v) ((v) * sz / 20)
    #define W(v) (((int32_t)((v) * 256)) * sz / 20)
    #define HW(v) ((int)((v) * sz / 20))
    #define C(c) icon_a((c), a)
    (void)ac;
    // The simple terminal: a rounded window, a dark inset, and only a prompt.
    // This is the glyph from the old taskbar, kept deliberately plain.
    ui_rrect(s, x + P(1), y + P(2), P(18), P(16), P(4), C(fg));
    ui_rrect(s, x + P(2), y + P(3), P(16), P(14), P(3), C(ICON_IN));
    ui_pen_at(&p, x, y, HW(155));
    ui_path_begin();
    int32_t chev[6] = { W(5), W(7), W(8.5), W(10), W(5), W(13) };
    ui_polyline(&p, chev, 3);
    ui_seg(&p, W(10.5), W(13), W(14.5), W(13), 1);
    ui_path_fill(s, C(fg));
    #undef P
    #undef W
    #undef HW
    #undef C
}

static void glyph_web(struct wsurf* s, int x, int y, int sz, uint32_t fg, uint32_t ac, int a) {
    #define P(v) ((v) * sz / 20)
    #define W(v) (((int32_t)((v) * 256)) * sz / 20)
    #define C(c) icon_a((c), a)
    (void)fg;
    int32_t ox = (int32_t)x * 256, oy = (int32_t)y * 256;
    // okai is a window, so the icon is a browser frame with a paper plane
    // leaving the page: the place you go, not a generic wireframe globe.
    ui_rrect(s, x + P(1), y + P(1), P(18), P(18), P(5), C(0x17477F));
    ui_rrect(s, x + P(2), y + P(2), P(16), P(4), P(2), ac);
    ui_rrect(s, x + P(2), y + P(6), P(16), P(12), P(2), C(0xF7FAFF));
    ui_rrect(s, x + P(3.5), y + P(3.2), P(1.3), P(1.3), P(1), C(0xF2B45E));
    ui_rrect(s, x + P(5.5), y + P(3.2), P(1.3), P(1.3), P(1), C(0x65D6A6));
    ui_rrect(s, x + P(7.5), y + P(3.2), P(1.3), P(1.3), P(1), C(0xFF7A6B));
    int32_t body[8] = { ox + W(4.2), oy + W(15.8), ox + W(16), oy + W(6.4),
                        ox + W(10.5), oy + W(16.8), ox + W(9.3), oy + W(12.4) };
    ui_path_begin();
    ui_poly(body, 4);
    ui_path_fill(s, C(0x123E79));
    int32_t under[6] = { ox + W(4.2), oy + W(15.8), ox + W(9.3), oy + W(12.4),
                         ox + W(10.5), oy + W(16.8) };
    ui_path_begin();
    ui_poly(under, 3);
    ui_path_fill(s, C(0x77C6FF));
    ui_rrect(s, x + P(12.6), y + P(16.4), P(2.4), P(1), P(0), C(0xF2B45E));
    #undef P
    #undef W
    #undef C
}

static void glyph_info(struct wsurf* s, int x, int y, int sz, uint32_t fg, uint32_t ac) {
    #define P(v) ((v) * sz / 20)
    ui_rrect(s, x + P(1), y + P(1), P(18), P(18), P(9), fg);
    ui_rrect(s, x + P(2), y + P(2), P(16), P(16), P(8), ICON_IN);
    ui_rrect(s, x + P(9), y + P(8), P(2), P(7), P(1), fg);
    ui_rrect(s, x + P(9), y + P(5), P(2), P(2), P(1), ac);
    #undef P
}

static void glyph_page(struct wsurf* s, int x, int y, int sz, uint32_t fg, uint32_t ac) {
    #define P(v) ((v) * sz / 20)
    #define W(v) (((int32_t)((v) * 256)) * sz / 20)
    ui_rrect(s, x + P(3), y + P(1), P(14), P(18), P(2), fg);
    // folded corner (ui_poly takes absolute WR coords, so add the icon origin)
    int32_t ox = (int32_t)x * 256, oy = (int32_t)y * 256;
    int32_t fold[6] = { ox + W(12), oy + W(1), ox + W(17), oy + W(1), ox + W(17), oy + W(6) };
    ui_path_begin();
    ui_poly(fold, 3);
    ui_path_fill(s, ac);
    for (int k = 0; k < 3; k++)
        ui_rrect(s, x + P(5), y + P(7) + P(3) * k, (k == 2 ? P(4) : P(8)), P(1), 0, ICON_IN);
    #undef P
    #undef W
}

static void glyph_editor(struct wsurf* s, int x, int y, int sz, uint32_t fg, uint32_t ac) {
    struct ui_pen p;
    #define P(v) ((v) * sz / 20)
    #define W(v) (((int32_t)((v) * 256)) * sz / 20)
    #define HW(v) ((int)((v) * sz / 20))
    ui_rrect(s, x + P(3), y + P(1), P(14), P(18), P(2), fg);
    ui_rrect(s, x + P(5), y + P(4), P(8), P(1), 0, ICON_IN);
    ui_rrect(s, x + P(5), y + P(7), P(8), P(1), 0, ICON_IN);
    ui_rrect(s, x + P(5), y + P(10), P(5), P(1), 0, ICON_IN);
    ui_pen_at(&p, x, y, HW(150));
    ui_path_begin();
    ui_seg(&p, W(9), W(17), W(17), W(9), 1);
    ui_path_fill(s, ac);
    #undef P
    #undef W
    #undef HW
}

static void glyph_folder(struct wsurf* s, int x, int y, int sz, uint32_t fg, uint32_t ac, int a) {
    #define P(v) ((v) * sz / 20)
    #define W(v) (((int32_t)((v) * 256)) * sz / 20)
    #define C(c) icon_a((c), a)
    (void)fg;
    int32_t ox = (int32_t)x * 256, oy = (int32_t)y * 256;
    // A sheet peeks out of the folder; the folder itself is solid amber with
    // a lit front panel instead of the old dark hollow rectangle.
    ui_rrect(s, x + P(8), y + P(1), P(9), P(12), P(1), C(0xF7F2E6));
    int32_t fold[6] = { ox + W(13), oy + W(1), ox + W(17), oy + W(1), ox + W(17), oy + W(5) };
    ui_path_begin();
    ui_poly(fold, 3);
    ui_path_fill(s, C(0xD8CEB8));
    ui_rrect(s, x + P(9.5), y + P(3.2), P(4.6), P(1), 0, C(0xC9A56A));
    ui_rrect(s, x + P(1), y + P(3), P(7), P(5), P(2), C(0xC9892E));
    ui_rrect(s, x + P(1), y + P(6), P(18), P(13), P(3), ac);
    ui_rrect(s, x + P(3), y + P(9), P(14), P(7), P(2), C(0xF8C97A));
    ui_rrect(s, x + P(5), y + P(10), P(10), P(1), 0, C(0x55FFFFFF));
    #undef P
    #undef W
    #undef C
}

static void glyph_bin(struct wsurf* s, int x, int y, int sz, uint32_t fg, uint32_t ac) {
    #define P(v) ((v) * sz / 20)
    ui_rrect(s, x + P(3), y + P(1), P(14), P(18), P(2), fg);
    ui_rrect(s, x + P(5), y + P(5), P(4), P(4), P(1), ac);
    ui_rrect(s, x + P(11), y + P(5), P(4), P(4), P(1), ICON_IN);
    ui_rrect(s, x + P(5), y + P(11), P(4), P(4), P(1), ICON_IN);
    ui_rrect(s, x + P(11), y + P(11), P(4), P(4), P(1), fg);
    #undef P
}

static void glyph_drive(struct wsurf* s, int x, int y, int sz, uint32_t fg, uint32_t ac) {
    #define P(v) ((v) * sz / 20)
    ui_rrect(s, x + P(1), y + P(4), P(18), P(12), P(3), fg);
    ui_rrect(s, x + P(3), y + P(6), P(14), P(8), P(2), ICON_IN);
    ui_rrect(s, x + P(12), y + P(9), P(4), P(2), P(1), ac);
    #undef P
}

static void glyph_game(struct wsurf* s, int x, int y, int sz, uint32_t fg, uint32_t ac) {
    struct ui_pen p;
    #define P(v) ((v) * sz / 20)
    #define W(v) (((int32_t)((v) * 256)) * sz / 20)
    #define HW(v) ((int)((v) * sz / 20))
    ui_rrect(s, x + P(1), y + P(4), P(18), P(12), P(5), fg);
    ui_pen_at(&p, x, y, HW(170));
    ui_path_begin();
    ui_seg(&p, W(8), W(7), W(13), W(10), 1);
    ui_seg(&p, W(13), W(10), W(8), W(13), 1);
    ui_seg(&p, W(8), W(13), W(8), W(7), 1);
    ui_path_fill(s, ac);
    #undef P
    #undef W
    #undef HW
}

void icon_draw_tinted(struct wsurf* s, int kind, int x, int y, int size, uint32_t color, uint32_t accent, int a) {
    if (!s || size <= 0) return;
    uint32_t fg = color ? color : ICON_FG;
    uint32_t ac = accent ? accent : ICON_ACCENT;
    if (a > 0 && a < 255) {
        fg = ((uint32_t)a << 24) | (fg & 0xFFFFFF);
        ac = ((uint32_t)a << 24) | (ac & 0xFFFFFF);
    }
    switch (kind) {
    case ICON_TERM:      glyph_term(s, x, y, size, fg, ac, a); break;
    case ICON_WEB:       glyph_web(s, x, y, size, fg, ac, a); break;
    case ICON_FILES:
    case ICON_FOLDER:    glyph_folder(s, x, y, size, fg, ac, a); break;
    case ICON_EDITOR:    glyph_editor(s, x, y, size, fg, ac); break;
    case ICON_INFO:      glyph_info(s, x, y, size, fg, ac); break;
    case ICON_GAME:      glyph_game(s, x, y, size, fg, ac); break;
    case ICON_FILE_TEXT: glyph_page(s, x, y, size, fg, ac); break;
    case ICON_FILE_BIN:  glyph_bin(s, x, y, size, fg, ac); break;
    case ICON_DRIVE:     glyph_drive(s, x, y, size, fg, ac); break;
    default:             glyph_page(s, x, y, size, fg, ac); break;
    }
}

void icon_draw(struct wsurf* s, int kind, int x, int y, int size, uint32_t color, int a) {
    icon_draw_tinted(s, kind, x, y, size, color, ICON_ACCENT, a);
}

void icon_draw_screen(int kind, int x, int y, int size, uint32_t color) {
    struct wsurf s;
    ui_screen_surf(&s);
    icon_draw(&s, kind, x, y, size, color, 0);
    graphics_mark_rect(x, y, size, size);
}
