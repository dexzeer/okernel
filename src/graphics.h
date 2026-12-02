#ifndef GRAPHICS_H
#define GRAPHICS_H

#include <stdint.h>

// Screen size: the mode the bootloader set (multiboot framebuffer info), read once
// in graphics_init. Everything sizes itself from these; 1920x1080 is only the
// value used before graphics_init and the mode the wallpaper is authored for.
extern int gfx_w, gfx_h;
const char* graphics_display_name(void);     // active display backend ("GRUB framebuffer", "virtio-gpu", ...)
int graphics_display_poll(void);             // late i915 adoption from the main loop (Cherry Trail wake)
#define SCREEN_W gfx_w
#define SCREEN_H gfx_h
#define SCREEN_W_MAX 4096     // largest mode accepted (static tables use these)
#define SCREEN_H_MAX 2304

// Main font: Terminus 16x32 (tools/bdf2font.py from terminus-font ter-u32n.bdf),
// rendered 1:1 (FONT_SCALE 1) so glyphs are crisp, not upscaled/pixelated.
// Width exceeds 8 here (2 bytes per row); FONT_BPR = bytes per glyph row.
// Swap sizes by regenerating src/font_data.c and updating FONT_W/FONT_H here.
#define FONT_W 16
#define FONT_H 32
#define FONT_SCALE 1
#define FONT_BPR ((FONT_W + 7) / 8)
#define CHAR_W (FONT_W * FONT_SCALE)
#define CHAR_H (FONT_H * FONT_SCALE)

// Font bitmap data lives in src/font_data.c (generated). Keep the second
// dimension in sync with FONT_H * FONT_BPR when you change the font size.
extern const uint8_t font8x16[95][FONT_H * FONT_BPR];

// Extended font (Cyrillic + symbols, slots >= 0x80 from the HTML decoder)
// keeps its own size so it can stay 8x16 while the main font is upgraded.
#define FONT_EXT_W 8
#define FONT_EXT_H 16
#define FONT_EXT_BPR ((FONT_EXT_W + 7) / 8)

// Content text (terminal + webpage body) renders at 3/4 of the base glyph
// size: 12x24 px instead of 16x32 — ~25% smaller so more text fits. OS and
// browser chrome keep the full 16x32 via draw_char / draw_string_fg.
#define CONTENT_GW (FONT_W * FONT_SCALE * 3 / 4)
#define CONTENT_GH (FONT_H * FONT_SCALE * 3 / 4)

// Initialize graphics with multiboot info for framebuffer
void graphics_init(uint32_t mboot_addr);

// Set a pixel at (x, y) to color
void putpixel(int x, int y, uint32_t color);

// Draw a filled rectangle
void rect_fill(int x, int y, int w, int h, uint32_t color);

// Draw a rectangle outline
void rect_outline(int x, int y, int w, int h, uint32_t color, int thickness);

// Linear gradient fill between c0 and c1 (vertical: top->bottom, else left->right)
void gradient_fill(int x, int y, int w, int h, uint32_t c0, uint32_t c1, int vertical);

// Draw a horizontal line
void hline(int x, int y, int len, uint32_t color);

// Draw a vertical line
void vline(int x, int y, int len, uint32_t color);

// Draw a line (Bresenham)
void line(int x0, int y0, int x1, int y1, uint32_t color);

// Draw a character (8x16 font, scaled 2x = 16x16 pixels)
void draw_char(int x, int y, char c, uint32_t fg, uint32_t bg);

// Draw a character into an exact tw x th box (nearest-neighbor); used by
// content text at CONTENT_GW x CONTENT_GH (12x24).
void draw_char_sized(int x, int y, char c, uint32_t fg, uint32_t bg, int tw, int th);

// Cell attribute bits (bold/underline) for draw_char_cell below. The painter
// interprets them; window content cells and the okai doc-bit planes store them.
#define CELL_BOLD 1
#define CELL_UL   2
// draw_char_sized + per-cell attrs: bold emboldens by OR-ing coverage
// sampled one source pixel left (stays inside this cell); underline draws
// an fg rule near the cell bottom. attr==0 is exactly draw_char_sized.
void draw_char_cell(int x, int y, char c, uint32_t fg, uint32_t bg,
                    int tw, int th, uint8_t attr);

// CJK ideograph blit: 16x16 MSB-first bitmap (cjk_font.h) into a tw×th box.
// Used for LAYOUT_FLAG_CJK runs (the slot table has no CJK).
void draw_cjk_box(int x, int y, const uint8_t* bits, uint32_t fg, uint32_t bg,
                  int tw, int th);

// Draw a character with extra scaling
void draw_char_scaled(int x, int y, char c, uint32_t fg, uint32_t bg, int scale);

// Draw a string
void draw_string(int x, int y, const char* str, uint32_t fg, uint32_t bg);

// Draw a string painting only the glyph pixels (no background fill) —
// for text over gradients, where a flat glyph-cell bg would show as a patch
void draw_string_fg(int x, int y, const char* str, uint32_t fg);

// 1x-size text (8x16 px, no FONT_SCALE doubling) for tight chrome areas
void draw_char_1x(int x, int y, char c, uint32_t fg, uint32_t bg);
void draw_string_1x(int x, int y, const char* str, uint32_t fg, uint32_t bg);

// Filled rect with rounded corners (corner pixels not drawn — background
// shows through)
void round_rect_fill(int x, int y, int w, int h, uint32_t c, int r);

// Draw a string with extra scaling
void draw_string_scaled(int x, int y, const char* str, uint32_t fg, uint32_t bg, int scale);

// Get screen buffer pointer
uint32_t* graphics_get_buffer(void);

// Mark a row as dirty for optimized flushing
void graphics_mark_dirty(int y);
// Debug self check: flush, then count pixels where the framebuffer differs from
// the backbuffer outside the cursor sprite (0 = the damage tracking lost nothing).
// *fx/*fy get the first mismatch (or -1).
int graphics_verify(int* fx, int* fy);
// The display backend in use (NULL = the GRUB framebuffer).
struct display_ops;
const struct display_ops* graphics_display(void);
// FNV-1a hash of each 16-row band of the backbuffer (68 values), for comparing
// against what the host shows (screendump) when the screen is not readable.
void graphics_block_hashes(uint32_t* out);
// Hash of each 64-pixel column chunk of one row (30 values), to locate a difference.
void graphics_row_hashes(int y, uint32_t* out);
// Mark a rectangle (screen px) as changed. Every drawing primitive marks its own
// damage; code that writes graphics_get_buffer() directly must call one of these.
void graphics_mark_rect(int x, int y, int w, int h);

// Clip rectangle
void graphics_set_clip(int x, int y, int w, int h);
void graphics_clip_reset(void);
void graphics_get_clip(int* x0, int* y0, int* x1, int* y1); // [x0,x1) x [y0,y1)

// Direct backbuffer write
void graphics_write_pixel(int x, int y, uint32_t color);

// Copy a w x h block of opaque XRGB pixels (row stride in pixels) to (x, y),
// honoring the clip rect.
void graphics_blit_pixels(int x, int y, const uint32_t* src, int w, int h, int stride);

// Move a rectangle within the backbuffer by (dx, dy) — used by window
// dragging so unchanged window pixels are copied instead of re-rendered
void graphics_blit_rect(int sx, int sy, int w, int h, int dx, int dy);

// Wallpaper
void graphics_cache_wallpaper(const unsigned char* pixels, const unsigned char* palette, int src_w, int src_h);
// Adopt a SCREEN_W x SCREEN_H heap buffer of 0x??RRGGBB pixels as the wallpaper.
void graphics_set_wallpaper(uint32_t* px);
void graphics_blit_wallpaper(void);
uint32_t* graphics_scale_to_screen(const uint32_t* src, int sw, int sh);   // cover-fit resample, new buffer
const uint32_t* graphics_wallpaper(void); // SCREEN_W x SCREEN_H or NULL
void graphics_blit_wallpaper_rect(int x, int y, int w, int h);

// Fill entire screen
void graphics_fill(uint32_t color);

// Flush backbuffer to VGA framebuffer
void graphics_flush(void);
// Raw framebuffer access for the cursor compositor (cursor.c).
uint8_t* graphics_fb_base(void);
int graphics_fb_pitch(void);

// The 5504-strided scanout buffer for the i915 plane (2026-12-02: the panel's
// ACTIVE stride is hard-latched at 5504 by the GOP — plane enable, regs while
// disabled and a full pipe toggle all failed to move it — so the desktop's own
// scanout memory is allocated at the panel's stride and fed by the normal
// flush path instead). Page-aligned like the backbuffer, with the pad bytes
// and the 64-page over-fetch tail blacked once. `graphics_scanout_use` points
// the flush/cursor path at it (1) or back at the bootloader's framebuffer (0).
int graphics_scanout_alloc(void);
uint32_t* graphics_scanout_base(void);
uint64_t graphics_scanout_phys(void);
void graphics_scanout_use(int on);

// Draw a scaled bitmap (for icons)
void graphics_draw_bitmap(int x, int y, const uint8_t* bitmap, int bmp_w, int bmp_h, uint32_t fg, uint32_t bg, int scale);

#endif
