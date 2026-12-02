#ifndef WINDOW_H
#define WINDOW_H

#include <stdint.h>
#include "graphics.h"

// VGA index -> 0x00RRGGBB (defined in window.c; okai draws headings as raw
// pixels and needs this so heading colors match the body text exactly)
extern const uint32_t vga_to_rgb[16];

// Default content background (VGA index 0) as exact RGB.
#define WIN_BG_RGB 0x00000000

#define MAX_WINDOWS 16
// Layout constants derived from glyph size — never hardcode pixels;
// these track FONT_SCALE automatically
#define WIN_TITLE_H (CHAR_H + 8)
#define WIN_BORDER 2
#define TASKBAR_H 84   // app dock; see taskbar.c
#define WIN_BTN_W 30
#define WIN_BTN_H 30   // square chrome buttons (hit-test uses these too)
#define MIN_WIN_W 120
#define MIN_WIN_H 80
#define RESIZE_GRIP 16   // clickable corner zone
#define WIN_GRIP_SIZE 12 // visible triangle legs
#define WIN_CTRL_W 46    // caption button width for no-titlebar windows (min/max/close,
                         // full tab-strip height; the client draws them)
#define WIN_CTRL_MIN   0
#define WIN_CTRL_MAX   1
#define WIN_CTRL_CLOSE 2


// Window content colors (VGA palette indices; the title bar / border / button
// chrome is drawn with RGB theme colors from theme.h)
#define WIN_BG 0

struct window {
    int x, y, w, h;
    int visible;
    int focused;
    int minimized;
    int z;              // stacking order; higher = drawn on top. Raised on focus /
                       // interaction so the window you click is always topmost
                       // (and its pixels correctly occlude lower windows).
    int has_close_button;
    int has_minimize_button;
    int no_titlebar;   // when set, the window has no title bar; the client draws
                       // its own chrome at the top (used by the browser window)
    int dirty;
    int last_cursor_visible;
    char title[64];
    uint16_t* content;
    // Exact-color planes parallel to `content` (one 0xRRGGBB value per cell).
    // RGB is the paint-time source of truth; the VGA attr byte in `content`
    // is kept in sync for legacy callers. History rows in the scrollback ring
    // are VGA-indexed (terminals only — okai never scrolls the window grid).
    uint32_t* cell_fg;
    uint32_t* cell_bg;
    // Per-cell attribute bits (CELL_BOLD/CELL_UL from graphics.h), parallel
    // to content/cell_fg/cell_bg. Zero for plain cells. NOT carried into the
    // scrollback ring (history is VGA-indexed): scrolled-back bold/underline
    // repaints plain — terminals only, okai re-blits live rows on scroll.
    uint8_t* cell_attr;
    int cursor_x, cursor_y;
    int content_w, content_h;
    int font_scale;
    uint8_t text_fg;
    uint8_t text_bg;
    uint32_t text_fg_rgb, text_bg_rgb;   // exact colors behind text_fg/text_bg
    uint8_t content_bg;  // page background color index (set by okai from <body>)
    uint32_t content_bg_rgb;             // page background as 0xRRGGBB
    int scroll_off;      // scrollback view offset (0 = live tail; see window.c)
    int hide_cursor;     // no blinking text cursor (browser windows)
    // Partial-dirty cell range (inclusive). When dirty==1 and pr_valid==1,
    // only this cell range (+ cursor cell) is repainted instead of the whole
    // window — a keystroke repaints 1-2 cells, not ~2000. pr_valid==0 means
    // full repaint (create/resize/clear/focus-affecting changes). New fields
    // go at the TAIL (PCB-offset rule applies to struct process, same habit).
    int pr_valid;
    int pr_c0, pr_r0, pr_c1, pr_r1;
    int is_term;     // terminal window (taskbar icon). Set explicitly per
                     // window (reset in window_create against slot reuse).
    // Client pixel surface (okai page): when set, the content area paints
    // these pixels instead of the cell grid. Placed at (pix_x, pix_y)
    // relative to the content origin; the rest of the content area gets
    // content_bg_rgb. Owned by the client (never freed here).
    const uint32_t* pix;
    int pix_x, pix_y, pix_w, pix_h, pix_stride;
    // Partial pixel repaint (surface coords, inclusive-exclusive); valid only
    // while dirty is set and no full repaint is pending.
    int pxd_valid, pxd_x0, pxd_y0, pxd_x1, pxd_y1;
    // Maximize/restore: the rect to return to when un-maximizing.
    int has_restore, restore_x, restore_y, restore_w, restore_h;
    int is_popup;    // menus and tooltips of the Linux/Windows subsystem: no title bar, no opening animation
    // Terminal scrollback smooth-wheel state (tail; never indexed by offset).
    int scroll_target;   // goal for scroll_off (rows)
    uint32_t scroll_tick; // tick of the last easing step
    int scroll_anim;
};

void window_init(void);
int window_create(const char* title, int x, int y, int w, int h);
void window_destroy(int id);
void window_set_focus(int id);
void window_raise(int id);   // bump a window to the top of the z-stack
int window_get_focused(void);
int window_draw(int id); // returns 1 if anything was painted (drives okai overlay throttle)
void window_draw_all(void);
void window_set_dirty(int id); // mark a window for re-render (used by animating chrome)
void window_paint_region(int id, int rx, int ry, int rw, int rh);
void window_put_char(int id, char c);
void window_puts(int id, const char* str);
// Write one content cell directly (no cursor movement) — used by the okai
// to blit a scrolled slice of its virtual document into the buffer.
void window_write_cell(int id, int row, int col, char c, uint8_t fg, uint8_t bg);
// Same, with exact 0xRRGGBB colors (true-color blit path).
void window_write_cell_rgb(int id, int row, int col, char c, uint32_t fg, uint32_t bg);
// Set a blitted cell's attribute bits (CELL_BOLD/CELL_UL) after
// window_write_cell_rgb (which zeroes them). Used by the okai blit.
void window_write_cell_attr(int id, int row, int col, uint8_t attr);
// CJK model cell for the okai blit (bit-packs the codepoint; see window.c).
// style carries CELL_BOLD/CELL_UL only (bits 1:0).
void window_write_cjk_cell(int id, int row, int col, uint32_t cp,
                           uint32_t fg, uint32_t bg, uint8_t style);
void window_clear(int id);
void window_set_font_scale(int id, int scale);
void window_set_close_button(int id, int has_close);
void window_set_minimize_button(int id, int has_min);
void window_set_terminal(int id, int flag); // mark as a terminal (taskbar icon)
void window_set_no_titlebar(int id, int flag);
void window_set_popup(int id);
void window_set_hidden(int id);  // created but not shown yet: minimized without an animation   // no title bar, not animated
void window_set_hide_cursor(int id, int flag);
// Attach (px != NULL) or detach a client pixel surface; marks the window dirty.
void window_set_pixels(int id, const uint32_t* px, int x, int y, int w, int h, int stride);
// Repaint only a sub-rect of the pixel surface (surface coordinates).
void window_dirty_pixels(int id, int x, int y, int w, int h);
int window_check_close_click(int id, int mx, int my);
void window_close_btn_rect(int id, int r[4]);    // title-bar close button (x, y, w, h)
int window_check_minimize_click(int id, int mx, int my);
int window_check_maximize_click(int id, int mx, int my);
// Caption button rect (WIN_CTRL_*) of a no-titlebar window, screen coords in
// r = {x, y, w, h}; 0 if the window has no such control.
int window_ctrl_rect(int id, int which, int r[4]);
// Maximized = covers the whole work area (screen minus taskbar).
int window_is_maximized(int id);
void window_toggle_maximize(int id);
void window_minimize(int id);
void window_restore(int id);
void window_resize(int id, int w, int h);
int window_check_resize_grip(int id, int mx, int my);
void window_set_text_color(int id, uint8_t fg, uint8_t bg);
void window_set_text_color_rgb(int id, uint32_t fg, uint32_t bg);
void window_scroll_view(int id, int notches);
void window_scroll_tick(void);   // main loop: ease terminal scrollback toward its wheel target // wheel scrollback (terminals; positive = down/tail)
void window_set_cursor(int id, int row, int col);
// Terminal emulation (lx_tty.c): row and column ranges are clamped to the grid, `fg`/`bg` colour the cells that appear.
char window_term_char(int id, int row, int col);                  // the character in a cell
void window_term_move(int id, int row, int col);                  // the cursor, repainting both cells
void window_term_fill(int id, int row, int c0, int c1, uint32_t fg, uint32_t bg);     // blank [c0, c1) of a row
void window_term_shift(int id, int row, int col, int n, uint32_t fg, uint32_t bg);    // n > 0 inserts cells at col, n < 0 deletes
// Rows top..bot move up by n (down if n < 0). archive: the rows that leave at the top go into the scrollback.
void window_term_scroll(int id, int top, int bot, int n, uint32_t fg, uint32_t bg, int archive);
void* window_term_save(int id);                                   // a copy of the grid (kmalloc), 0 when out of memory
void window_term_restore(int id, void* saved);                    // puts it back and frees it
void window_set_content_bg(int id, uint8_t bg);
void window_set_content_bg_rgb(int id, uint32_t bg);
int window_color_is_light(uint8_t idx);
int window_rgb_is_light(uint32_t c);
struct window* window_get(int id);
void window_get_cursor(int id, int* out_x, int* out_y);
void window_set_title(int id, const char* title);

#include "cursor.h"   // mouse_* (driver + framebuffer cursor)
int window_from_point(int x, int y);

#endif
