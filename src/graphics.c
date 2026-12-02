#include "graphics.h"
#include "lapic.h"
#include "simd.h"
#include "display.h"
#include "i915.h"
#include "cursor.h"
#include "memory.h"
#include "memlayout.h"
#include "paging.h"
#include "serial.h"
#include "io.h"
#include "string.h"
#include <stdint.h>

// VGA 16-color palette as 0x00RRGGBB
static const uint32_t vga_palette[256] = {
    0x00000000, 0x000000AA, 0x0000AA00, 0x0000AAAA,
    0x00AA0000, 0x00AA00AA, 0x00AA5500, 0x00AAAAAA,
    0x00555555, 0x005555FF, 0x0055FF55, 0x0055FFFF,
    0x00FF5555, 0x00FF55FF, 0x00FFFF55, 0x00FFFFFF,
    // Fill rest with greyscale for safety
    [16 ... 255] = 0x00808080,
};

// Active display backend (virtio-gpu / Intel GPU) or NULL = the GRUB framebuffer.
static const struct display_ops* disp = 0;

// Framebuffer and backbuffer
static uint8_t* framebuffer = 0;
static uint32_t fb_pitch = 0;
// The i915 scanout takeover (see graphics_scanout_alloc below)
static uint32_t* scanbuf = 0;                 // 0 = not allocated
static uint8_t* scanbuf_gop_fb = 0;           // the bootloader framebuffer, saved while the scanout is in use
static uint64_t scanbuf_phys = 0;             // V2P of the page-aligned allocation (NOT of the WC alias!)

const char* graphics_display_name(void) {
    if (disp) return disp->name;
    if (scanbuf && framebuffer == (uint8_t*)scanbuf) return "i915";   // the takeover: the GPU scans our buffer
    return "GRUB framebuffer";
}
static uint32_t* backbuffer = 0;

// Damage tracking. Per row, the dirty span [dx0, dx1) (clean when dx0 >= dx1:
// the idle encoding is dx0 = SCREEN_W, dx1 = 0, so min/max updates just work),
// plus the row range that may hold damage, so a flush with nothing to do is O(1)
// (it used to scan 1080 flags on every main-loop spin: 2/3 of all cycles while a
// page was loading) and a flush with damage copies only the touched columns.
static int16_t* dx0 = 0;
static int16_t* dx1 = 0;
static int dirty_ylo = 0, dirty_yhi = 0;            // rows [lo, hi) may be dirty (set up in graphics_init)

static inline void mark_span(int y, int xa, int xb) {
    if (xa < dx0[y]) dx0[y] = (int16_t)xa;
    if (xb > dx1[y]) dx1[y] = (int16_t)xb;
    if (y < dirty_ylo) dirty_ylo = y;
    if (y >= dirty_yhi) dirty_yhi = y + 1;
}
static void mark_all(void) {
    for (int y = 0; y < SCREEN_H; y++) { dx0[y] = 0; dx1[y] = SCREEN_W; }
    dirty_ylo = 0; dirty_yhi = SCREEN_H;
}

// Clip rectangle
int gfx_w = 1920, gfx_h = 1080;
static int clip_x0 = 0, clip_y0 = 0, clip_x1 = 1920, clip_y1 = 1080;   // reset to the real size in graphics_init

// Main font bitmap (ASCII 32-126) is in src/font_data.c (Terminus 16x32).

// Extended glyphs (byte slots 0x80-0xFF), 8x16 MSB-first rows.
// Glyph bitmap data from the CyrSlav-Terminus16 PSF console font.
// 0x80-0xBF = U+0410..U+044F (А-я); 0xC0+ = Ё ё — – « » • № … ° € © ® ™ ─ │.
// 0xD0-0xEE = Latin-1 lowercase U+00E0..U+00FF (minus ÷); 0xEF-0xFF = Latin-1
// capitals À Á Â Ã Ä Ç È É Ê Í Ñ Ó Ô Õ Ö Ú Ü (the rest transliterate to ASCII
// in html_map_cp — no room for all of Latin-1 in 48 slots).
static const uint8_t font8x16_ext[0x80][16] = {
    // 0x80: U+0410 А
    {0x00,0x00,0x3C,0x42,0x42,0x42,0x42,0x7E,0x42,0x42,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0x81: U+0411 Б
    {0x00,0x00,0x7C,0x40,0x40,0x7C,0x42,0x42,0x42,0x42,0x42,0x7C,0x00,0x00,0x00,0x00},
    // 0x82: U+0412 В
    {0x00,0x00,0x7C,0x42,0x42,0x42,0x7C,0x42,0x42,0x42,0x42,0x7C,0x00,0x00,0x00,0x00},
    // 0x83: U+0413 Г
    {0x00,0x00,0x7E,0x40,0x40,0x40,0x40,0x40,0x40,0x40,0x40,0x40,0x00,0x00,0x00,0x00},
    // 0x84: U+0414 Д
    {0x00,0x00,0x3C,0x44,0x44,0x44,0x44,0x44,0x44,0x44,0x44,0xFE,0x82,0x00,0x00,0x00},
    // 0x85: U+0415 Е
    {0x00,0x00,0x7E,0x40,0x40,0x40,0x78,0x40,0x40,0x40,0x40,0x7E,0x00,0x00,0x00,0x00},
    // 0x86: U+0416 Ж
    {0x00,0x00,0x92,0x92,0x92,0x54,0x38,0x54,0x92,0x92,0x92,0x92,0x00,0x00,0x00,0x00},
    // 0x87: U+0417 З
    {0x00,0x00,0x3C,0x42,0x42,0x02,0x1C,0x02,0x02,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0x88: U+0418 И
    {0x00,0x00,0x42,0x42,0x42,0x46,0x4A,0x52,0x62,0x42,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0x89: U+0419 Й
    {0x24,0x18,0x42,0x42,0x42,0x46,0x4A,0x52,0x62,0x42,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0x8A: U+041A К
    {0x00,0x00,0x42,0x44,0x48,0x50,0x60,0x60,0x50,0x48,0x44,0x42,0x00,0x00,0x00,0x00},
    // 0x8B: U+041B Л
    {0x00,0x00,0x0E,0x12,0x22,0x22,0x22,0x22,0x22,0x22,0x22,0x42,0x00,0x00,0x00,0x00},
    // 0x8C: U+041C М
    {0x00,0x00,0x82,0xC6,0xAA,0x92,0x92,0x82,0x82,0x82,0x82,0x82,0x00,0x00,0x00,0x00},
    // 0x8D: U+041D Н
    {0x00,0x00,0x42,0x42,0x42,0x42,0x7E,0x42,0x42,0x42,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0x8E: U+041E О
    {0x00,0x00,0x3C,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0x8F: U+041F П
    {0x00,0x00,0x7E,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0x90: U+0420 Р
    {0x00,0x00,0x7C,0x42,0x42,0x42,0x42,0x7C,0x40,0x40,0x40,0x40,0x00,0x00,0x00,0x00},
    // 0x91: U+0421 С
    {0x00,0x00,0x3C,0x42,0x42,0x40,0x40,0x40,0x40,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0x92: U+0422 Т
    {0x00,0x00,0xFE,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x00,0x00,0x00,0x00},
    // 0x93: U+0423 У
    {0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x3E,0x02,0x02,0x02,0x3C,0x00,0x00,0x00,0x00},
    // 0x94: U+0424 Ф
    {0x00,0x00,0x10,0x7C,0x92,0x92,0x92,0x92,0x92,0x92,0x7C,0x10,0x00,0x00,0x00,0x00},
    // 0x95: U+0425 Х
    {0x00,0x00,0x42,0x42,0x24,0x24,0x18,0x18,0x24,0x24,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0x96: U+0426 Ц
    {0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3F,0x01,0x01,0x00,0x00},
    // 0x97: U+0427 Ч
    {0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x3E,0x02,0x02,0x02,0x02,0x00,0x00,0x00,0x00},
    // 0x98: U+0428 Ш
    {0x00,0x00,0x92,0x92,0x92,0x92,0x92,0x92,0x92,0x92,0x92,0x7E,0x00,0x00,0x00,0x00},
    // 0x99: U+0429 Щ
    {0x00,0x00,0x92,0x92,0x92,0x92,0x92,0x92,0x92,0x92,0x92,0x7F,0x01,0x01,0x00,0x00},
    // 0x9A: U+042A Ъ
    {0x00,0x00,0xC0,0x40,0x40,0x7C,0x42,0x42,0x42,0x42,0x42,0x7C,0x00,0x00,0x00,0x00},
    // 0x9B: U+042B Ы
    {0x00,0x00,0x82,0x82,0x82,0xF2,0x8A,0x8A,0x8A,0x8A,0x8A,0xF2,0x00,0x00,0x00,0x00},
    // 0x9C: U+042C Ь
    {0x00,0x00,0x40,0x40,0x40,0x7C,0x42,0x42,0x42,0x42,0x42,0x7C,0x00,0x00,0x00,0x00},
    // 0x9D: U+042D Э
    {0x00,0x00,0x3C,0x42,0x02,0x02,0x1E,0x02,0x02,0x02,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0x9E: U+042E Ю
    {0x00,0x00,0x8C,0x92,0x92,0x92,0x92,0xF2,0x92,0x92,0x92,0x8C,0x00,0x00,0x00,0x00},
    // 0x9F: U+042F Я
    {0x00,0x00,0x3E,0x42,0x42,0x42,0x42,0x3E,0x0A,0x12,0x22,0x42,0x00,0x00,0x00,0x00},
    // 0xA0: U+0430 а
    {0x00,0x00,0x00,0x00,0x00,0x3C,0x02,0x3E,0x42,0x42,0x42,0x3E,0x00,0x00,0x00,0x00},
    // 0xA1: U+0431 б
    {0x00,0x00,0x3C,0x40,0x40,0x7C,0x42,0x42,0x42,0x42,0x42,0x7C,0x00,0x00,0x00,0x00},
    // 0xA2: U+0432 в
    {0x00,0x00,0x00,0x00,0x00,0x7C,0x42,0x42,0x7C,0x42,0x42,0x7C,0x00,0x00,0x00,0x00},
    // 0xA3: U+0433 г
    {0x00,0x00,0x00,0x00,0x00,0x7E,0x40,0x40,0x40,0x40,0x40,0x40,0x00,0x00,0x00,0x00},
    // 0xA4: U+0434 д
    {0x00,0x00,0x00,0x00,0x00,0x3C,0x44,0x44,0x44,0x44,0x44,0xFE,0x82,0x00,0x00,0x00},
    // 0xA5: U+0435 е
    {0x00,0x00,0x00,0x00,0x00,0x3C,0x42,0x42,0x7E,0x40,0x40,0x3C,0x00,0x00,0x00,0x00},
    // 0xA6: U+0436 ж
    {0x00,0x00,0x00,0x00,0x00,0x92,0x92,0x54,0x38,0x54,0x92,0x92,0x00,0x00,0x00,0x00},
    // 0xA7: U+0437 з
    {0x00,0x00,0x00,0x00,0x00,0x3C,0x42,0x02,0x1C,0x02,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xA8: U+0438 и
    {0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x3E,0x00,0x00,0x00,0x00},
    // 0xA9: U+0439 й
    {0x00,0x00,0x24,0x18,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x3E,0x00,0x00,0x00,0x00},
    // 0xAA: U+043A к
    {0x00,0x00,0x00,0x00,0x00,0x42,0x44,0x48,0x70,0x48,0x44,0x42,0x00,0x00,0x00,0x00},
    // 0xAB: U+043B л
    {0x00,0x00,0x00,0x00,0x00,0x1E,0x22,0x22,0x22,0x22,0x22,0x42,0x00,0x00,0x00,0x00},
    // 0xAC: U+043C м
    {0x00,0x00,0x00,0x00,0x00,0x82,0xC6,0xAA,0x92,0x82,0x82,0x82,0x00,0x00,0x00,0x00},
    // 0xAD: U+043D н
    {0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x7E,0x42,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0xAE: U+043E о
    {0x00,0x00,0x00,0x00,0x00,0x3C,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xAF: U+043F п
    {0x00,0x00,0x00,0x00,0x00,0x7E,0x42,0x42,0x42,0x42,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0xB0: U+0440 р
    {0x00,0x00,0x00,0x00,0x00,0x7C,0x42,0x42,0x42,0x42,0x42,0x7C,0x40,0x40,0x40,0x00},
    // 0xB1: U+0441 с
    {0x00,0x00,0x00,0x00,0x00,0x3C,0x42,0x40,0x40,0x40,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xB2: U+0442 т
    {0x00,0x00,0x00,0x00,0x00,0xFE,0x10,0x10,0x10,0x10,0x10,0x10,0x00,0x00,0x00,0x00},
    // 0xB3: U+0443 у
    {0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x3E,0x02,0x02,0x3C,0x00},
    // 0xB4: U+0444 ф
    {0x00,0x00,0x00,0x00,0x10,0x7C,0x92,0x92,0x92,0x92,0x92,0x7C,0x10,0x00,0x00,0x00},
    // 0xB5: U+0445 х
    {0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x24,0x18,0x24,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0xB6: U+0446 ц
    {0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x3F,0x01,0x01,0x00,0x00},
    // 0xB7: U+0447 ч
    {0x00,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x3E,0x02,0x02,0x02,0x00,0x00,0x00,0x00},
    // 0xB8: U+0448 ш
    {0x00,0x00,0x00,0x00,0x00,0x92,0x92,0x92,0x92,0x92,0x92,0x7E,0x00,0x00,0x00,0x00},
    // 0xB9: U+0449 щ
    {0x00,0x00,0x00,0x00,0x00,0x92,0x92,0x92,0x92,0x92,0x92,0x7F,0x01,0x01,0x00,0x00},
    // 0xBA: U+044A ъ
    {0x00,0x00,0x00,0x00,0x00,0x60,0x20,0x3C,0x22,0x22,0x22,0x3C,0x00,0x00,0x00,0x00},
    // 0xBB: U+044B ы
    {0x00,0x00,0x00,0x00,0x00,0x82,0x82,0xF2,0x8A,0x8A,0x8A,0xF2,0x00,0x00,0x00,0x00},
    // 0xBC: U+044C ь
    {0x00,0x00,0x00,0x00,0x00,0x40,0x40,0x78,0x44,0x44,0x44,0x78,0x00,0x00,0x00,0x00},
    // 0xBD: U+044D э
    {0x00,0x00,0x00,0x00,0x00,0x3C,0x42,0x02,0x1E,0x02,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xBE: U+044E ю
    {0x00,0x00,0x00,0x00,0x00,0x8C,0x92,0x92,0xF2,0x92,0x92,0x8C,0x00,0x00,0x00,0x00},
    // 0xBF: U+044F я
    {0x00,0x00,0x00,0x00,0x00,0x3E,0x42,0x42,0x3E,0x12,0x22,0x42,0x00,0x00,0x00,0x00},
    // 0xC0: Ё
    {0x24,0x24,0x00,0x7E,0x40,0x40,0x40,0x78,0x40,0x40,0x40,0x7E,0x00,0x00,0x00,0x00},
    // 0xC1: ё
    {0x00,0x00,0x24,0x24,0x00,0x3C,0x42,0x42,0x7E,0x40,0x40,0x3C,0x00,0x00,0x00,0x00},
    // 0xC2: em dash
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFE,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
    // 0xC3: en dash
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
    // 0xC4: «
    {0x00,0x00,0x00,0x00,0x00,0x12,0x24,0x48,0x90,0x48,0x24,0x12,0x00,0x00,0x00,0x00},
    // 0xC5: »
    {0x00,0x00,0x00,0x00,0x00,0x90,0x48,0x24,0x12,0x24,0x48,0x90,0x00,0x00,0x00,0x00},
    // 0xC6: bullet
    {0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x3C,0x3C,0x18,0x00,0x00,0x00,0x00,0x00,0x00},
    // 0xC7: №
    {0x00,0x00,0x96,0x96,0x96,0xD0,0xF0,0xF0,0xB0,0x96,0x90,0x96,0x00,0x00,0x00,0x00},
    // 0xC8: ellipsis
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x92,0x92,0x00,0x00,0x00,0x00},
    // 0xC9: degree
    {0x00,0x18,0x24,0x24,0x18,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
    // 0xCA: euro
    {0x00,0x00,0x00,0x1C,0x22,0x40,0xF8,0x40,0xF8,0x40,0x22,0x1C,0x00,0x00,0x00,0x00},
    // 0xCB: ©
    {0x00,0x00,0x00,0x7E,0x81,0x99,0xA5,0xA1,0xA5,0x99,0x81,0x7E,0x00,0x00,0x00,0x00},
    // 0xCC: ®
    {0x00,0x00,0x00,0x7E,0x81,0xB9,0xA5,0xB9,0xA9,0xA5,0x81,0x7E,0x00,0x00,0x00,0x00},
    // 0xCD: ™
    {0x00,0x00,0xFB,0x55,0x55,0x51,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
    // 0xCE: box light horizontal
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
    // 0xCF: box light vertical
    {0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x10},
    // 0xD0: U+00E0 à
    {0x10,0x08,0x00,0x00,0x00,0x3C,0x02,0x3E,0x42,0x42,0x42,0x3E,0x00,0x00,0x00,0x00},
    // 0xD1: U+00E1 á
    {0x08,0x10,0x00,0x00,0x00,0x3C,0x02,0x3E,0x42,0x42,0x42,0x3E,0x00,0x00,0x00,0x00},
    // 0xD2: U+00E2 â
    {0x18,0x24,0x00,0x00,0x00,0x3C,0x02,0x3E,0x42,0x42,0x42,0x3E,0x00,0x00,0x00,0x00},
    // 0xD3: U+00E3 ã
    {0x24,0x18,0x00,0x00,0x00,0x3C,0x02,0x3E,0x42,0x42,0x42,0x3E,0x00,0x00,0x00,0x00},
    // 0xD4: U+00E4 ä
    {0x24,0x00,0x00,0x00,0x00,0x3C,0x02,0x3E,0x42,0x42,0x42,0x3E,0x00,0x00,0x00,0x00},
    // 0xD5: U+00E5 å
    {0x18,0x00,0x00,0x00,0x00,0x3C,0x02,0x3E,0x42,0x42,0x42,0x3E,0x00,0x00,0x00,0x00},
    // 0xD6: U+00E6 æ
    {0x00,0x00,0x00,0x00,0x00,0x74,0x89,0x8F,0x88,0x89,0x89,0x76,0x00,0x00,0x00,0x00},
    // 0xD7: U+00E7 ç
    {0x00,0x00,0x00,0x00,0x00,0x3C,0x40,0x40,0x40,0x40,0x40,0x3C,0x04,0x38,0x00,0x00},
    // 0xD8: U+00E8 è
    {0x10,0x08,0x00,0x00,0x00,0x3C,0x42,0x7E,0x40,0x40,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xD9: U+00E9 é
    {0x08,0x10,0x00,0x00,0x00,0x3C,0x42,0x7E,0x40,0x40,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xDA: U+00EA ê
    {0x18,0x24,0x00,0x00,0x00,0x3C,0x42,0x7E,0x40,0x40,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xDB: U+00EB ë
    {0x24,0x00,0x00,0x00,0x00,0x3C,0x42,0x7E,0x40,0x40,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xDC: U+00EC ì
    {0x10,0x08,0x00,0x00,0x00,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x00,0x00,0x00,0x00},
    // 0xDD: U+00ED í
    {0x08,0x10,0x00,0x00,0x00,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x00,0x00,0x00,0x00},
    // 0xDE: U+00EE î
    {0x18,0x24,0x00,0x00,0x00,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x00,0x00,0x00,0x00},
    // 0xDF: U+00EF ï
    {0x24,0x00,0x00,0x00,0x00,0x10,0x10,0x10,0x10,0x10,0x10,0x10,0x00,0x00,0x00,0x00},
    // 0xE0: U+00F0 ð
    {0x00,0x00,0x04,0x3C,0x04,0x3C,0x44,0x44,0x44,0x44,0x44,0x3C,0x00,0x00,0x00,0x00},
    // 0xE1: U+00F1 ñ
    {0x24,0x18,0x00,0x00,0x00,0x7E,0x42,0x42,0x42,0x42,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0xE2: U+00F2 ò
    {0x10,0x08,0x00,0x00,0x00,0x3C,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xE3: U+00F3 ó
    {0x08,0x10,0x00,0x00,0x00,0x3C,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xE4: U+00F4 ô
    {0x18,0x24,0x00,0x00,0x00,0x3C,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xE5: U+00F5 õ
    {0x24,0x18,0x00,0x00,0x00,0x3C,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xE6: U+00F6 ö
    {0x24,0x00,0x00,0x00,0x00,0x3C,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xE7: U+00F8 ø
    {0x00,0x00,0x00,0x00,0x00,0x3E,0x46,0x4A,0x52,0x62,0x42,0x7C,0x00,0x00,0x00,0x00},
    // 0xE8: U+00F9 ù
    {0x10,0x08,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xE9: U+00FA ú
    {0x08,0x10,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xEA: U+00FB û
    {0x18,0x24,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xEB: U+00FC ü
    {0x24,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xEC: U+00FD ý
    {0x08,0x10,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x3C,0x02,0x7C,0x00,0x00},
    // 0xED: U+00FE þ
    {0x00,0x00,0x40,0x40,0x40,0x78,0x48,0x48,0x48,0x48,0x48,0x78,0x40,0x40,0x00,0x00},
    // 0xEE: U+00FF ÿ
    {0x24,0x00,0x00,0x00,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x3C,0x02,0x7C,0x00,0x00},
    // 0xEF: U+00C0 À
    {0x10,0x08,0x3C,0x42,0x42,0x42,0x42,0x7E,0x42,0x42,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0xF0: U+00C1 Á
    {0x08,0x10,0x3C,0x42,0x42,0x42,0x42,0x7E,0x42,0x42,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0xF1: U+00C2 Â
    {0x18,0x24,0x3C,0x42,0x42,0x42,0x42,0x7E,0x42,0x42,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0xF2: U+00C3 Ã
    {0x24,0x18,0x3C,0x42,0x42,0x42,0x42,0x7E,0x42,0x42,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0xF3: U+00C4 Ä
    {0x24,0x00,0x3C,0x42,0x42,0x42,0x42,0x7E,0x42,0x42,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0xF4: U+00C7 Ç
    {0x00,0x00,0x3C,0x40,0x40,0x40,0x40,0x40,0x40,0x40,0x40,0x3C,0x04,0x38,0x00,0x00},
    // 0xF5: U+00C8 È
    {0x10,0x08,0x7E,0x40,0x40,0x40,0x7C,0x40,0x40,0x40,0x40,0x7E,0x00,0x00,0x00,0x00},
    // 0xF6: U+00C9 É
    {0x08,0x10,0x7E,0x40,0x40,0x40,0x7C,0x40,0x40,0x40,0x40,0x7E,0x00,0x00,0x00,0x00},
    // 0xF7: U+00CA Ê
    {0x18,0x24,0x7E,0x40,0x40,0x40,0x7C,0x40,0x40,0x40,0x40,0x7E,0x00,0x00,0x00,0x00},
    // 0xF8: U+00CD Í
    {0x08,0x10,0x3C,0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x3C,0x00,0x00,0x00,0x00},
    // 0xF9: U+00D1 Ñ
    {0x24,0x18,0x42,0x62,0x52,0x4A,0x46,0x42,0x42,0x42,0x42,0x42,0x00,0x00,0x00,0x00},
    // 0xFA: U+00D3 Ó
    {0x08,0x10,0x3C,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xFB: U+00D4 Ô
    {0x18,0x24,0x3C,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xFC: U+00D5 Õ
    {0x24,0x18,0x3C,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xFD: U+00D6 Ö
    {0x24,0x00,0x3C,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xFE: U+00DA Ú
    {0x08,0x10,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
    // 0xFF: U+00DC Ü
    {0x24,0x00,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x3C,0x00,0x00,0x00,0x00},
};

// Block elements for the KAnarchy logo (byte slots 0x01/0x02). The ext table
// above is full (0x80-0xFF all claimed), and 0x00 terminates C strings, so
// the only spare bytes are the C0 controls — which render blank today and
// never occur as printable text (keyboard input filters them, URLs sanitize
// them, html_map_cp collapses them). 0x01 = U+2588 FULL BLOCK (solid),
// 0x02 = U+2592 MEDIUM SHADE (checkerboard dither). Same 8x16 MSB-first
// layout as font8x16_ext.
static const uint8_t font8x16_block[2][16] = {
    // 0x01: U+2588 FULL BLOCK
    {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF},
    // 0x02: U+2592 MEDIUM SHADE
    {0xAA,0x55,0xAA,0x55,0xAA,0x55,0xAA,0x55,0xAA,0x55,0xAA,0x55,0xAA,0x55,0xAA,0x55},
};


// Multiboot info structure
struct mboot_info {
    uint32_t flags;
    uint32_t mem_lower;
    uint32_t mem_upper;
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count;
    uint32_t mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length;
    uint32_t mmap_addr;
    uint32_t drives_length;
    uint32_t drives_addr;
    uint32_t config_table;
    uint32_t boot_loader_name;
    uint32_t apm_table;
    uint32_t vbe_control_info;
    uint32_t vbe_mode_info;
    uint16_t vbe_mode;
    uint16_t vbe_interface_seg;
    uint16_t vbe_interface_off;
    uint16_t vbe_interface_len;
    uint64_t framebuffer_addr;
    uint32_t framebuffer_pitch;
    uint32_t framebuffer_width;
    uint32_t framebuffer_height;
    uint8_t  framebuffer_bpp;
    uint8_t  framebuffer_type;
} __attribute__((packed));

void graphics_init(uint32_t mboot_phys) {
    // mboot_phys is PHYS (GRUB structs live low). Plain phys derefs through
    // the 0-4M LOW identity window (see kernel_main). Offsets from struct
    // mboot_info above: flags@0, pitch@96, addr@88.
    uint32_t flags = *(volatile uint32_t*)(uintptr_t)(mboot_phys + 0);
    int gop_scanout = 0;                // the i915 backend owns the scanout: no bootloader framebuffer at all

    // VIDEO DIAG (2026-09-07): log the full multiboot framebuffer block so
    // the next agent can see what GRUB actually set (addr/pitch/w/h/bpp).
    {
        uint64_t dfb = *(volatile uint64_t*)(uintptr_t)(mboot_phys + 88);
        uint32_t dpitch = *(volatile uint32_t*)(uintptr_t)(mboot_phys + 96);
        uint32_t dw = *(volatile uint32_t*)(uintptr_t)(mboot_phys + 100);
        uint32_t dh = *(volatile uint32_t*)(uintptr_t)(mboot_phys + 104);
        uint8_t dbpp = *(volatile uint8_t*)(uintptr_t)(mboot_phys + 108);
        serial_printf("[gfx] mboot fb=%x pitch=%d w=%d h=%d bpp=%d flags=%x\n",
                      (uint32_t)dfb, dpitch, dw, dh, dbpp, flags);
    }

    // The mode the bootloader set. Everything sizes itself from gfx_w/gfx_h; only
    // 32 bits per pixel is supported (what GRUB gives us with gfxpayload ...x32).
    if (flags & (1 << 12)) {
        uint32_t mw = *(volatile uint32_t*)(uintptr_t)(mboot_phys + 100);
        uint32_t mh = *(volatile uint32_t*)(uintptr_t)(mboot_phys + 104);
        uint32_t mp = *(volatile uint32_t*)(uintptr_t)(mboot_phys + 96);
        uint8_t mbpp = *(volatile uint8_t*)(uintptr_t)(mboot_phys + 108);
        uint8_t mtype = *(volatile uint8_t*)(uintptr_t)(mboot_phys + 109);
#ifdef GFX_TEST_W
        // test build: pretend the panel is GFX_TEST_W x GFX_TEST_H (e.g. 1366 wide, not a multiple of 8) with a tight pitch, drawn
        // into the top of whatever bigger framebuffer QEMU gave us
        mw = GFX_TEST_W; mh = GFX_TEST_H; mp = GFX_TEST_W * 4; mbpp = 32; mtype = 1;
        *(volatile uint32_t*)(uintptr_t)(mboot_phys + 96) = mp;
#endif
        uint32_t gop_w = 0, gop_h = 0;
        if (mtype == 1 && mbpp == 32 && mw >= 640 && mh >= 480 && mw <= SCREEN_W_MAX && mh <= SCREEN_H_MAX &&
            mp >= mw * 4) {
            gfx_w = (int)mw; gfx_h = (int)mh;
        } else if (i915_gop_ready(&gop_w, &gop_h) && gop_w >= 640 && gop_h >= 480 &&
                   gop_w <= SCREEN_W_MAX && gop_h <= SCREEN_H_MAX) {
            // The bootloader gave us no usable framebuffer, but the firmware's
            // GOP pipeline is still alive: adopt the panel's mode and let the
            // i915 backend scan out of our own pages (see i915.c).
            gfx_w = (int)gop_w; gfx_h = (int)gop_h;
            gop_scanout = 1;
            serial_printf("[gfx] bootloader framebuffer unusable (%dx%d bpp=%d type=%d) - adopting the i915 GOP scanout %ux%u\n",
                          mw, mh, mbpp, mtype, gop_w, gop_h);
        } else {
            // Not a 32-bit linear framebuffer (a text mode, or 16/24 bits): drawing 1920x1080 pixels into it would scribble over
            // memory. Say so where the screen can show it (VGA text) and stop.
            serial_printf("[gfx] unsupported framebuffer mode %dx%d bpp=%d type=%d pitch=%d - stopping\n",
                          mw, mh, mbpp, mtype, mp);
            static const char msg[] = "KAnarchy: this video mode is not supported (needs 32 bits per pixel). Reboot and pick another menu entry.";
            if (mtype == 2) {
                volatile uint16_t* t = (volatile uint16_t*)0xB8000;
                for (int i = 0; msg[i]; i++) t[i] = (uint16_t)(0x4F00 | (uint8_t)msg[i]);
            }
            for (;;) __asm__ volatile("cli; hlt");
        }
    }
    clip_x0 = 0; clip_y0 = 0; clip_x1 = SCREEN_W; clip_y1 = SCREEN_H;
    dirty_ylo = SCREEN_H; dirty_yhi = 0;

    if (gop_scanout) {
        framebuffer = 0;                        // the i915 backend owns the scanout: no bootloader buffer at all
        fb_pitch = 0;
        serial_printf("[gfx] no bootloader framebuffer: the i915 backend must claim the scanout\n");
    } else if (flags & (1 << 12)) {
        framebuffer = paging_fb_ptr();          // mapped by paging_init, write-combining
        fb_pitch = *(volatile uint32_t*)(uintptr_t)(mboot_phys + 96);
        serial_printf("[gfx] framebuffer at %lx pitch=%d\n", paging_fb_phys(), fb_pitch);
    } else {
        framebuffer = (uint8_t*)paging_map_low(0xA0000);
        fb_pitch = SCREEN_W * 4;
    }
    serial_printf("[gfx] screen %dx%d pitch %d\n", SCREEN_W, SCREEN_H, (int)fb_pitch);

    // Page-rounded plus 64 pages of black tail, AND page-ALIGNED: the i915 takeover maps the
    // backbuffer into the GTT one PTE per 4K page (phys & 0xFFFFF000), so a misaligned base shifts
    // every page by (phys & 0xFFF) bytes — kmalloc's 16-byte alignment made some boots black
    // (0x20200010) and others work by luck. Over-allocate one page and round the pointer up.
    // The backbuffer is never freed, so the offset raw pointer is harmless.
    {
        uint8_t* raw = kmalloc(((SCREEN_W * SCREEN_H * sizeof(uint32_t) + 4095) / 4096 + 64 + 1) * 4096);
        backbuffer = (uint32_t*)(((uintptr_t)raw + 4095) & ~(uintptr_t)4095);
    }
    dx0 = (int16_t*)kmalloc(SCREEN_H * sizeof(int16_t));
    dx1 = (int16_t*)kmalloc(SCREEN_H * sizeof(int16_t));
    if (!backbuffer || !dx0 || !dx1) {
        serial_puts("[gfx] backbuffer alloc failed\n");
        return;
    }

    for (int i = 0; i < SCREEN_W * SCREEN_H; i++) backbuffer[i] = 0;
    mark_all();

    // A GPU display backend replaces the framebuffer copy when one is present
    // (virtio-gpu in a VM, the Intel integrated GPU on real hardware).
    int vh = SCREEN_H;
    disp = vgpu_probe(backbuffer, SCREEN_W, &vh);
    if (disp && vh != SCREEN_H) {
        // The virtio-gpu scanout was sized to the host window's drawing area
        // (same width/stride as the backbuffer). Shrink the desktop to match so
        // the window is 1:1 instead of a scaled or pillarboxed view.
        gfx_h = vh;
        clip_y0 = 0; clip_y1 = SCREEN_H;
        dirty_ylo = SCREEN_H; dirty_yhi = 0;
        serial_printf("[gfx] desktop follows host window: %dx%d\n", SCREEN_W, SCREEN_H);
    }
    // 2026-12-02: the register-level takeover is OFF. Every boot that flipped the plane to our own
    // GTT pages ended black on the laptop (all register readbacks correct); the GOP path — flush
    // straight into the aperture — is the only path that ever displayed, so we stay on it and kill
    // the white bottom line at its true source instead (the stolen-FB tail paint below).
    // if (!disp) disp = i915_probe(backbuffer, SCREEN_W, SCREEN_H);
    // for (int i = 0; !disp && i < 5; i++) {
    //     if (framebuffer) *(volatile uint32_t*)framebuffer = 0;
    //     i915_wake_poke();
    //     pit_delay_us(50000);
    //     disp = i915_probe(backbuffer, SCREEN_W, SCREEN_H);
    //     if (disp) serial_printf("[gfx] i915 display block came alive after %d00 ms: taking over\n", i + 1);
    // }
    if (!disp && framebuffer) {
        // The panel over-fetches past the last FB row (768) into the stolen framebuffer's tail
        // (pitch 5504 × 768 rows ends at +4.2 MB; the stolen region is 8 MB) — those bytes are
        // garbage there and show as the white bottom line. Paint them black through the aperture
        // window: plain RAM behind the scanout, no GTT or plane register involved.
        uint32_t pw = fb_pitch / 4;
        uint32_t* fbp = (uint32_t*)(uintptr_t)framebuffer;
        for (int y = SCREEN_H; y < SCREEN_H + 32; y++) {
            uint32_t* row = fbp + (uint32_t)y * pw;
            for (uint32_t x = 0; x < pw; x++) row[x] = 0;
        }
        serial_printf("[gfx] painted %d stolen-FB tail rows black (pitch %d)\n", 32, (int)fb_pitch);
    }
    serial_printf("[gfx] display backend: %s\n", disp ? disp->name : "GRUB framebuffer");
    cursor_set_display(disp);
    // The i915 scanout takeover at boot (2026-12-02, proven on the real panel:
    // the desktop scans out of the kernel's own write-combined buffer, the
    // stride register untouched, the hardware cursor driven from the mouse
    // IRQ). The bootloader's framebuffer stays as the `flip gop` fallback, and
    // `noi915` (laptop GRUB entry 2i) turns the whole thing off.
    if (!disp && framebuffer) {
        int noi915 = 0;
        if (flags & (1u << 2)) {
            const volatile char* cl = (const volatile char*)(uintptr_t)*(volatile uint32_t*)(uintptr_t)(mboot_phys + 16);
            for (int i = 0; i < 240 && cl[i]; i++)
                if ((i == 0 || cl[i - 1] == ' ') && cl[i] == 'n' && cl[i + 1] == 'o' && cl[i + 2] == 'i' &&
                    cl[i + 3] == '9' && cl[i + 4] == '1' && cl[i + 5] == '5' && (!cl[i + 6] || cl[i + 6] == ' '))
                    noi915 = 1;
        }
        if (!noi915 && i915_boot_takeover() == 0) {
            serial_puts("[gfx] i915 scanout takeover: the panel scans our own buffer (noi915 = the old path)\n");
            cursor_set_display(i915_cursor_backend());
        }
    }
}

void graphics_set_clip(int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    clip_x0 = x;
    clip_y0 = y;
    clip_x1 = x + w > SCREEN_W ? SCREEN_W : x + w;
    clip_y1 = y + h > SCREEN_H ? SCREEN_H : y + h;
    if (clip_x1 < clip_x0) clip_x1 = clip_x0;
    if (clip_y1 < clip_y0) clip_y1 = clip_y0;
}

void graphics_get_clip(int* x0, int* y0, int* x1, int* y1) {
    *x0 = clip_x0; *y0 = clip_y0; *x1 = clip_x1; *y1 = clip_y1;
}

void graphics_clip_reset(void) {
    clip_x0 = 0; clip_y0 = 0; clip_x1 = SCREEN_W; clip_y1 = SCREEN_H;
}

void putpixel(int x, int y, uint32_t color) {
    if (x >= clip_x0 && x < clip_x1 && y >= clip_y0 && y < clip_y1) {
        backbuffer[y * SCREEN_W + x] = color;
        mark_span(y, x, x + 1);
    }
}

// n pixels of one color: rep stosl (the per-pixel loops were a hot spot).
static inline void fill32(uint32_t* d, uint32_t v, int n) {
    uint64_t c = n > 0 ? (uint64_t)n : 0;   // RCX: all 64 bits count
    __asm__ volatile("rep stosl" : "+D"(d), "+c"(c) : "a"(v) : "memory");
}

void rect_fill(int x, int y, int w, int h, uint32_t color) {
    int x0 = x < clip_x0 ? clip_x0 : x;
    int y0 = y < clip_y0 ? clip_y0 : y;
    int x1 = x + w < clip_x1 ? x + w : clip_x1;
    int y1 = y + h < clip_y1 ? y + h : clip_y1;
    if (x0 >= x1 || y0 >= y1) return;
    for (int j = y0; j < y1; j++) {
        mark_span(j, x0, x1);
        fill32(backbuffer + j * SCREEN_W + x0, color, x1 - x0);
    }
}

void rect_outline(int x, int y, int w, int h, uint32_t color, int t) {
    for (int i = 0; i < t; i++) {
        hline(x + i, y + i, w - 2 * i, color);
        hline(x + i, y + h - 1 - i, w - 2 * i, color);
        vline(x + i, y + i, h - 2 * i, color);
        vline(x + w - 1 - i, y + i, h - 2 * i, color);
    }
}

// Linear gradient fill between c0 and c1. vertical=1 interpolates top->bottom,
// vertical=0 left->right. Used for browser chrome (tab strip, toolbar).
void gradient_fill(int x, int y, int w, int h, uint32_t c0, uint32_t c1, int vertical) {
    if (w <= 0 || h <= 0) return;
    uint8_t r0 = (c0 >> 16) & 0xFF, g0 = (c0 >> 8) & 0xFF, b0 = c0 & 0xFF;
    uint8_t r1 = (c1 >> 16) & 0xFF, g1 = (c1 >> 8) & 0xFF, b1 = c1 & 0xFF;
    int span = vertical ? h : w;
    for (int i = 0; i < span; i++) {
        int t = span > 1 ? (i * 255) / (span - 1) : 0;
        uint8_t r = r0 + (int)(r1 - r0) * t / 255;
        uint8_t g = g0 + (int)(g1 - g0) * t / 255;
        uint8_t b = b0 + (int)(b1 - b0) * t / 255;
        uint32_t col = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
        if (vertical) hline(x, y + i, w, col);
        else          vline(x + i, y, h, col);
    }
}

void hline(int x, int y, int len, uint32_t color) {
    if (y < clip_y0 || y >= clip_y1) return;
    if (x < clip_x0) { len -= clip_x0 - x; x = clip_x0; }
    if (x + len > clip_x1) len = clip_x1 - x;
    if (len <= 0) return;
    fill32(backbuffer + y * SCREEN_W + x, color, len);
    mark_span(y, x, x + len);
}

void vline(int x, int y, int len, uint32_t color) {
    for (int i = 0; i < len; i++) putpixel(x, y + i, color);
}

void line(int x0, int y0, int x1, int y1, uint32_t color) {
    int dx = x1 - x0, dy = y1 - y0;
    int sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1;
    dx = dx > 0 ? dx : -dx;
    dy = dy > 0 ? dy : -dy;
    int err = dx - dy;
    while (1) {
        putpixel(x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx) { err += dx; y0 += sy; }
    }
}

// Per-glyph dimensions, set by glyph_rows() so the main font (possibly wide,
// >8px) and the extended 8x16 font can coexist. Single-threaded kernel, so
// globals are safe — glyph_rows() is always called before sampling a glyph.
static int g_gw = FONT_W, g_gh = FONT_H, g_gbpr = FONT_BPR;

// Glyph rows for a character: ASCII from font8x16, byte slots >= 0x80
// (Cyrillic + symbols, produced by the HTML decoder) from font8x16_ext,
// block elements (0x01/0x02, KAnarchy logo + U+2588/2592) from font8x16_block.
static const uint8_t* glyph_rows(char c) {
    unsigned char u = (unsigned char)c;
    if (u == 0x01 || u == 0x02) {
        g_gw = FONT_EXT_W; g_gh = FONT_EXT_H; g_gbpr = FONT_EXT_BPR;
        return font8x16_block[u - 1];
    }
    if (u < 32 || u == 127) return 0;
    if (u < 128) {
        g_gw = FONT_W; g_gh = FONT_H; g_gbpr = FONT_BPR;
        return font8x16[u - 32];
    }
    g_gw = FONT_EXT_W; g_gh = FONT_EXT_H; g_gbpr = FONT_EXT_BPR;
    return font8x16_ext[u - 0x80];
}

// Read one font bitmap pixel (1 if the glyph bit is set, 0 outside bounds).
// MSB-first within each row byte; rows are g_gbpr bytes wide.
static inline int font_bit(const uint8_t* glyph, int x, int y) {
    if (x < 0 || x >= g_gw || y < 0 || y >= g_gh) return 0;
    return (glyph[y * g_gbpr + (x >> 3)] >> (7 - (x & 7))) & 1;
}

// Blend fg over bg by coverage (0..cov_max), byte-order agnostic.
static uint32_t blend(uint32_t fg, uint32_t bg, int cov, int cov_max) {
    uint32_t out = 0;
    for (int i = 0; i < 4; i++) {
        int f = (fg >> (i * 8)) & 0xFF;
        int b = (bg >> (i * 8)) & 0xFF;
        int v = (f * cov + b * (cov_max - cov)) / cov_max;
        out |= ((uint32_t)(v & 0xFF)) << (i * 8);
    }
    return out;
}

// Glyph sampling: bilinear coverage of the bitmap at output pixel (ox,oy) of
// a tw x th target box. Edges come out as smooth gray instead of hard blocks —
// this is what makes an upscaled font readable instead of pixelated. Uses the
// per-glyph dimensions set by glyph_rows().
static uint32_t glyph_coverage(const uint8_t* glyph, int ox, int oy, int tw, int th) {
    int sxf = (ox * g_gw * 256 + g_gw * 128) / tw;   // 8.8 fixed, centered
    int syf = (oy * g_gh * 256 + g_gh * 128) / th;
    int x0 = sxf >> 8, fx = sxf & 255;
    int y0 = syf >> 8, fy = syf & 255;
    int x1 = (x0 + 1 < g_gw) ? x0 + 1 : x0;
    int y1 = (y0 + 1 < g_gh) ? y0 + 1 : y0;
    int v00 = font_bit(glyph, x0, y0), v10 = font_bit(glyph, x1, y0);
    int v01 = font_bit(glyph, x0, y1), v11 = font_bit(glyph, x1, y1);
    return v00 * (256 - fx) * (256 - fy) + v10 * fx * (256 - fy)
         + v01 * (256 - fx) * fy + v11 * fx * fy;       // 0..65536
}

void draw_char(int x, int y, char c, uint32_t fg, uint32_t bg) {
    draw_char_sized(x, y, c, fg, bg, CHAR_W, CHAR_H);
}

void draw_string(int x, int y, const char* str, uint32_t fg, uint32_t bg) {
    while (*str) { draw_char(x, y, *str, fg, bg); x += CHAR_W; str++; }
}

void draw_string_fg(int x, int y, const char* str, uint32_t fg) {
    while (*str) {
        const uint8_t* glyph = glyph_rows(*str);
        if (glyph) {
            for (int row = 0; row < g_gh; row++) {
                for (int col = 0; col < g_gw; col++)
                    if ((glyph[row * g_gbpr + (col >> 3)] >> (7 - (col & 7))) & 1)
                        for (int sy = 0; sy < FONT_SCALE; sy++)
                            for (int sx = 0; sx < FONT_SCALE; sx++)
                                putpixel(x + col * FONT_SCALE + sx,
                                         y + row * FONT_SCALE + sy, fg);
            }
        }
        x += CHAR_W; str++;
    }
}

// 1x text: glyphs at their NATIVE size (no FONT_SCALE doubling). For tight
// chrome — tab labels, URL bar — where the body font cannot fit and would be
// half-overpainted by the band below it.
void draw_char_1x(int x, int y, char c, uint32_t fg, uint32_t bg) {
    const uint8_t* glyph = glyph_rows(c);
    if (!glyph) return;
    for (int row = 0; row < g_gh; row++)
        for (int col = 0; col < g_gw; col++)
            putpixel(x + col, y + row,
                     ((glyph[row * g_gbpr + (col >> 3)] >> (7 - (col & 7))) & 1) ? fg : bg);
}

void draw_string_1x(int x, int y, const char* str, uint32_t fg, uint32_t bg) {
    while (*str) { draw_char_1x(x, y, *str, fg, bg); x += g_gw; str++; }
}

// Filled rect with rounded corners: the corner pixels are simply not drawn,
// so whatever is behind (gradients) shows through.
void round_rect_fill(int x, int y, int w, int h, uint32_t c, int r) {
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    for (int row = 0; row < h; row++) {
        int inset = 0;
        if (row < r) inset = r - row;
        else if (row >= h - r) inset = r - (h - 1 - row);
        if (w - 2 * inset > 0) hline(x + inset, y + row, w - 2 * inset, c);
    }
}

void draw_char_scaled(int x, int y, char c, uint32_t fg, uint32_t bg, int scale) {
    const uint8_t* glyph = glyph_rows(c);
    if (!glyph) return;
    int s = scale * FONT_SCALE; // match draw_char: the base font renders at 2x
    for (int row = 0; row < g_gh; row++) {
        for (int col = 0; col < g_gw; col++) {
            uint32_t pixel = ((glyph[row * g_gbpr + (col >> 3)] >> (7 - (col & 7))) & 1) ? fg : bg;
            for (int sy = 0; sy < s; sy++)
                for (int sx = 0; sx < s; sx++)
                    putpixel(x + col * s + sx, y + row * s + sy, pixel);
        }
    }
}

void draw_string_scaled(int x, int y, const char* str, uint32_t fg, uint32_t bg, int scale) {
    while (*str) { draw_char_scaled(x, y, *str, fg, bg, scale); x += CHAR_W * scale; str++; }
}

// Render the font into an exact tw x th screen box, anti-aliased via
// bilinear glyph sampling (smooth gray edges, not hard blocks). Content text
// uses this at CONTENT_GW x CONTENT_GH (12x24); OS/browser chrome via
// draw_char at CHAR_W x CHAR_H (16x32, native 1:1 for the Terminus glyphs).
//
// Speed matters here: a full window repaint is ~2000 cells x tw*th pixels,
// and the old code spent two integer divisions + a 4-channel blend divide
// per pixel. Two fast paths:
//  1. 1:1 (tw/th match the glyph): direct bitmap copy, no sampling math.
//  2. Scaled: the source mapping depends only on (tw,th,gw,gh), so each
//     column/row mapping is computed ONCE per char (not per pixel), and
//     solid pixels (coverage 0 / full — the vast majority) skip blend().
// Coverage for output pixel (col,row) from precomputed tables:
//   x0=mt_x0[col], fx=mt_fx[col], y0=mt_y0[row], fy=mt_fy[row].
#define GLYPH_TAB_MAX 96
static void glyph_map_tables(int tw, int th, int gw, int gh,
                             int* mt_x0, int* mt_fx, int* mt_y0, int* mt_fy) {
    for (int col = 0; col < tw; col++) {
        int sxf = (col * gw * 256 + gw * 128) / tw;   // 8.8 fixed, centered
        mt_x0[col] = sxf >> 8;
        mt_fx[col] = sxf & 255;
    }
    for (int row = 0; row < th; row++) {
        int syf = (row * gh * 256 + gh * 128) / th;
        mt_y0[row] = syf >> 8;
        mt_fy[row] = syf & 255;
    }
}

// Bilinear coverage from table entries (0..65536). Same math as
// glyph_coverage(), but the divisions were hoisted into glyph_map_tables().
static inline int glyph_cov_tab(const uint8_t* glyph,
                                int x0, int fx, int y0, int fy, int gw, int gh) {
    int x1 = (x0 + 1 < gw) ? x0 + 1 : x0;
    int y1 = (y0 + 1 < gh) ? y0 + 1 : y0;
    int v00 = font_bit(glyph, x0, y0), v10 = font_bit(glyph, x1, y0);
    int v01 = font_bit(glyph, x0, y1), v11 = font_bit(glyph, x1, y1);
    return v00 * (256 - fx) * (256 - fy) + v10 * fx * (256 - fy)
         + v01 * (256 - fx) * fy + v11 * fx * fy;
}

void draw_char_sized(int x, int y, char c, uint32_t fg, uint32_t bg, int tw, int th) {
    const uint8_t* glyph = glyph_rows(c);
    if (!glyph) {
        // No glyph (control char / uninitialized cell): still paint the cell
        // background. Skipping it left stale backbuffer pixels (a noisy
        // dither) anywhere a cell was not explicitly drawn.
        rect_fill(x, y, tw, th, bg);
        return;
    }
    int gw = g_gw, gh = g_gh, gbpr = g_gbpr;
    // Clip once: inner loops write the backbuffer directly and mark whole
    // rows dirty, instead of paying putpixel's bounds check per pixel.
    int ix0 = x < clip_x0 ? clip_x0 : x;
    int iy0 = y < clip_y0 ? clip_y0 : y;
    int ix1 = x + tw < clip_x1 ? x + tw : clip_x1;
    int iy1 = y + th < clip_y1 ? y + th : clip_y1;
    if (ix0 >= ix1 || iy0 >= iy1) return;
    for (int yy = iy0; yy < iy1; yy++) mark_span(yy, ix0, ix1);
    if (tw == gw && th == gh) {
        // 1:1 native blit (all 16x32 chrome text): raw bitmap copy.
        for (int row = iy0 - y; row < iy1 - y; row++) {
            uint32_t* dst = backbuffer + (y + row) * SCREEN_W + ix0;
            const uint8_t* grow = glyph + row * gbpr;
            for (int col = ix0 - x; col < ix1 - x; col++) {
                int bit = (grow[col >> 3] >> (7 - (col & 7))) & 1;
                dst[col - (ix0 - x)] = bit ? fg : bg;
            }
        }
        return;
    }
    if (tw > GLYPH_TAB_MAX || th > GLYPH_TAB_MAX) {
        // Paranoia fallback (callers max out at 36x72): unclipped old path.
        for (int row = 0; row < th; row++) {
            for (int col = 0; col < tw; col++) {
                int cov = glyph_coverage(glyph, col, row, tw, th);
                putpixel(x + col, y + row, blend(fg, bg, cov, 65536));
            }
        }
        return;
    }
    int mt_x0[GLYPH_TAB_MAX], mt_fx[GLYPH_TAB_MAX];
    int mt_y0[GLYPH_TAB_MAX], mt_fy[GLYPH_TAB_MAX];
    glyph_map_tables(tw, th, gw, gh, mt_x0, mt_fx, mt_y0, mt_fy);
    for (int row = iy0 - y; row < iy1 - y; row++) {
        uint32_t* dst = backbuffer + (y + row) * SCREEN_W + ix0;
        int y0 = mt_y0[row], fy = mt_fy[row];
        int y1 = (y0 + 1 < gh) ? y0 + 1 : y0;
        for (int col = ix0 - x; col < ix1 - x; col++) {
            int x0 = mt_x0[col], fx = mt_fx[col];
            int x1 = (x0 + 1 < gw) ? x0 + 1 : x0;
            int v00 = font_bit(glyph, x0, y0);
            int v10 = font_bit(glyph, x1, y0);
            int v01 = font_bit(glyph, x0, y1);
            int v11 = font_bit(glyph, x1, y1);
            uint32_t px;
            int q = v00 + v10 + v01 + v11;
            if (q == 4) {
                px = fg; // fully covered quad — no blend needed
            } else if (q == 0) {
                px = bg; // fully empty quad
            } else {
                int cov = v00 * (256 - fx) * (256 - fy)
                        + v10 * fx * (256 - fy)
                        + v01 * (256 - fx) * fy
                        + v11 * fx * fy;
                px = (cov <= 0) ? bg : (cov >= 65536 ? fg : blend(fg, bg, cov, 65536));
            }
            dst[col - (ix0 - x)] = px;
        }
    }
}

// CJK ideograph blit: 16x16 MSB-first bitmap (2 bytes/row, see cjk_font.h)
// scaled into a tw×th box with bilinear coverage (same math as
// glyph_coverage, explicit dims — the slot table has no CJK). putpixel
// clips + marks dirty rows, so no explicit clip handling is needed.
void draw_cjk_box(int x, int y, const uint8_t* bits, uint32_t fg, uint32_t bg,
                  int tw, int th) {
    if (!bits || tw <= 0 || th <= 0) return;
    for (int row = 0; row < th; row++) {
        int syf = (row * 16 * 256 + 16 * 128) / th;
        int y0 = syf >> 8, fy = syf & 255;
        int y1 = (y0 + 1 < 16) ? y0 + 1 : y0;
        for (int col = 0; col < tw; col++) {
            int sxf = (col * 16 * 256 + 16 * 128) / tw;
            int x0 = sxf >> 8, fx = sxf & 255;
            int x1 = (x0 + 1 < 16) ? x0 + 1 : x0;
            int v00 = (bits[y0 * 2 + (x0 >> 3)] >> (7 - (x0 & 7))) & 1;
            int v10 = (bits[y0 * 2 + (x1 >> 3)] >> (7 - (x1 & 7))) & 1;
            int v01 = (bits[y1 * 2 + (x0 >> 3)] >> (7 - (x0 & 7))) & 1;
            int v11 = (bits[y1 * 2 + (x1 >> 3)] >> (7 - (x1 & 7))) & 1;
            int cov = v00 * (256 - fx) * (256 - fy) + v10 * fx * (256 - fy)
                    + v01 * (256 - fx) * fy + v11 * fx * fy;
            putpixel(x + col, y + row, blend(fg, bg, cov, 65536));
        }
    }
}

void draw_char_cell(int x, int y, char c, uint32_t fg, uint32_t bg,
                    int tw, int th, uint8_t attr) {    if (!(attr & (CELL_BOLD | CELL_UL))) {
        draw_char_sized(x, y, c, fg, bg, tw, th);
        return;
    }
    const uint8_t* glyph = glyph_rows(c);
    if (!glyph) { rect_fill(x, y, tw, th, bg); return; }
    int gw = g_gw, gh = g_gh;
    int bold = (attr & CELL_BOLD) != 0;
    if (tw > GLYPH_TAB_MAX || th > GLYPH_TAB_MAX) {
        for (int row = 0; row < th; row++) {
            for (int col = 0; col < tw; col++) {
                int cov = glyph_coverage(glyph, col, row, tw, th);
                if (bold && col > 0) {
                    int cov2 = glyph_coverage(glyph, col - 1, row, tw, th);
                    if (cov2 > cov) cov = cov2;
                }
                putpixel(x + col, y + row, blend(fg, bg, cov, 65536));
            }
        }
    } else {
        int mt_x0[GLYPH_TAB_MAX], mt_fx[GLYPH_TAB_MAX];
        int mt_y0[GLYPH_TAB_MAX], mt_fy[GLYPH_TAB_MAX];
        glyph_map_tables(tw, th, gw, gh, mt_x0, mt_fx, mt_y0, mt_fy);
        int ix0 = x < clip_x0 ? clip_x0 : x;
        int iy0 = y < clip_y0 ? clip_y0 : y;
        int ix1 = x + tw < clip_x1 ? x + tw : clip_x1;
        int iy1 = y + th < clip_y1 ? y + th : clip_y1;
        if (ix0 < ix1 && iy0 < iy1) {
            for (int yy = iy0; yy < iy1; yy++) mark_span(yy, ix0, ix1);
            for (int row = iy0 - y; row < iy1 - y; row++) {
                uint32_t* dst = backbuffer + (y + row) * SCREEN_W + ix0;
                for (int col = ix0 - x; col < ix1 - x; col++) {
                    int cov = glyph_cov_tab(glyph, mt_x0[col], mt_fx[col],
                                            mt_y0[row], mt_fy[row], gw, gh);
                    if (bold && col > 0) {
                        int pc = col - 1;
                        int cov2 = glyph_cov_tab(glyph, mt_x0[pc], mt_fx[pc],
                                                 mt_y0[row], mt_fy[row], gw, gh);
                        if (cov2 > cov) cov = cov2;
                    }
                    dst[col - (ix0 - x)] = (cov <= 0) ? bg :
                        (cov >= 65536 ? fg : blend(fg, bg, cov, 65536));
                }
            }
        }
    }
    if (attr & CELL_UL) {
        for (int col = 0; col < tw; col++)
            putpixel(x + col, y + th - 2, fg);
    }
}

uint32_t* graphics_get_buffer(void) { return backbuffer; }

void graphics_mark_dirty(int y) {
    if (y >= 0 && y < SCREEN_H) mark_span(y, 0, SCREEN_W);
}

void graphics_mark_rect(int x, int y, int w, int h) {
    int xa = x < 0 ? 0 : x, ya = y < 0 ? 0 : y;
    int xb = x + w > SCREEN_W ? SCREEN_W : x + w, yb = y + h > SCREEN_H ? SCREEN_H : y + h;
    if (xa >= xb) return;
    for (int r = ya; r < yb; r++) mark_span(r, xa, xb);
}

void graphics_write_pixel(int x, int y, uint32_t color) {
    if (x >= clip_x0 && x < clip_x1 && y >= clip_y0 && y < clip_y1)
        backbuffer[y * SCREEN_W + x] = color;
}

void graphics_blit_pixels(int x, int y, const uint32_t* src, int w, int h, int stride) {
    if (!backbuffer || !src) return;
    int x0 = x < clip_x0 ? clip_x0 : x;
    int y0 = y < clip_y0 ? clip_y0 : y;
    int x1 = x + w < clip_x1 ? x + w : clip_x1;
    int y1 = y + h < clip_y1 ? y + h : clip_y1;
    if (x0 >= x1 || y0 >= y1) return;
    for (int j = y0; j < y1; j++) {
        mark_span(j, x0, x1);
        simd_copy(backbuffer + j * SCREEN_W + x0, src + (j - y) * stride + (x0 - x),
                  (uint32_t)(x1 - x0) * 4);
    }
}

void graphics_blit_rect(int sx, int sy, int w, int h, int dx, int dy) {
    if (!backbuffer) return;
    // source rect clipped to screen
    int x0 = sx > 0 ? sx : 0;
    int y0 = sy > 0 ? sy : 0;
    int x1 = sx + w < SCREEN_W ? sx + w : SCREEN_W;
    int y1 = sy + h < SCREEN_H ? sy + h : SCREEN_H;
    if (x0 >= x1 || y0 >= y1) return;

    // copy in the direction that avoids overwriting unread source rows/
    // columns (overlap-safe memmove semantics)
    int ystep = dy > 0 ? -1 : 1;
    int ystart = dy > 0 ? y1 - 1 : y0;
    for (int y = ystart; y >= y0 && y < y1; y += ystep) {
        int ny = y + dy;
        if (ny < 0 || ny >= SCREEN_H) continue;
        // clip the span so the destination stays on screen; memmove
        // handles the same-row overlap (dx != 0, dy == 0)
        int xs = x0 > -dx ? x0 : -dx;
        int xe = x1 < SCREEN_W - dx ? x1 : SCREEN_W - dx;
        if (xs < xe) {
            memmove(backbuffer + ny * SCREEN_W + xs + dx, backbuffer + y * SCREEN_W + xs,
                    (unsigned)(xe - xs) * 4);
            mark_span(ny, xs + dx, xe + dx);
        }
    }
}

// Wallpaper cache (dynamically allocated)
static uint32_t* cached_wallpaper = 0;
static int wallpaper_cached = 0;

void graphics_cache_wallpaper(const unsigned char* pixels, const unsigned char* palette, int src_w, int src_h) {
    if (!cached_wallpaper)
        cached_wallpaper = (uint32_t*)kmalloc(SCREEN_W * SCREEN_H * sizeof(uint32_t));
    if (!cached_wallpaper) {
        serial_puts("[gfx] wallpaper cache alloc failed\n");
        return;
    }

    // Map index -> palette RGB (0x00RRGGBB). The wallpaper has its own
    // 256-color palette — mapping through the 16-color VGA palette turns
    // every index >= 16 into flat grey.
    for (int y = 0; y < SCREEN_H; y++) {
        int src_y = (y * src_h) / SCREEN_H;
        for (int x = 0; x < SCREEN_W; x++) {
            int src_x = (x * src_w) / SCREEN_W;
            uint8_t idx = pixels[src_y * src_w + src_x];
            uint32_t r = palette[idx * 3];
            uint32_t g = palette[idx * 3 + 1];
            uint32_t b = palette[idx * 3 + 2];
            cached_wallpaper[y * SCREEN_W + x] = (r << 16) | (g << 8) | b;
        }
    }
    wallpaper_cached = 1;
}

void graphics_set_wallpaper(uint32_t* px) {
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++) px[i] &= 0xFFFFFF;
    if (cached_wallpaper) kfree(cached_wallpaper);
    cached_wallpaper = px;
    wallpaper_cached = 1;
}

// Resample an image to cover the screen (scale to fill, centre-crop), bilinear in
// 8.8 fixed point. Returns a new SCREEN_W x SCREEN_H buffer (kmalloc) or 0.
uint32_t* graphics_scale_to_screen(const uint32_t* src, int sw, int sh) {
    if (sw <= 0 || sh <= 0) return 0;
    uint32_t* dst = (uint32_t*)kmalloc((uint32_t)SCREEN_W * SCREEN_H * 4);
    if (!dst) return 0;
    // scale factor src px per dst px, 16.16: the larger of the two so the image covers
    uint32_t fx = ((uint32_t)sw << 16) / (uint32_t)SCREEN_W;
    uint32_t fy = ((uint32_t)sh << 16) / (uint32_t)SCREEN_H;
    uint32_t f = fx < fy ? fx : fy;                     // smaller step = more magnification = covers
    int cropx = (int)(((uint32_t)sw << 16) - f * (uint32_t)SCREEN_W) / 2;   // centred, 16.16
    int cropy = (int)(((uint32_t)sh << 16) - f * (uint32_t)SCREEN_H) / 2;
    for (int y = 0; y < SCREEN_H; y++) {
        int sy64 = cropy + (int)f * y;
        int sy = (int)(sy64 >> 16); unsigned wy = (unsigned)((sy64 >> 8) & 0xFF);
        if (sy >= sh - 1) { sy = sh - 2 < 0 ? 0 : sh - 2; wy = sh > 1 ? 255 : 0; }
        const uint32_t* r0 = src + sy * sw;
        const uint32_t* r1 = sh > 1 ? r0 + sw : r0;
        for (int x = 0; x < SCREEN_W; x++) {
            int sx64 = cropx + (int)f * x;
            int sx = (int)(sx64 >> 16); unsigned wx = (unsigned)((sx64 >> 8) & 0xFF);
            if (sx >= sw - 1) { sx = sw - 2 < 0 ? 0 : sw - 2; wx = sw > 1 ? 255 : 0; }
            int sx1 = sw > 1 ? sx + 1 : sx;
            uint32_t a = r0[sx], b = r0[sx1], c = r1[sx], d = r1[sx1], out = 0;
            for (int sh8 = 0; sh8 < 24; sh8 += 8) {
                unsigned va = (a >> sh8) & 0xFF, vb = (b >> sh8) & 0xFF, vc = (c >> sh8) & 0xFF, vd = (d >> sh8) & 0xFF;
                unsigned top = va * (256 - wx) + vb * wx, bot = vc * (256 - wx) + vd * wx;
                out |= (((top * (256 - wy) + bot * wy) >> 16) & 0xFF) << sh8;
            }
            dst[y * SCREEN_W + x] = out;
        }
    }
    return dst;
}

const uint32_t* graphics_wallpaper(void) { return wallpaper_cached ? cached_wallpaper : 0; }

void graphics_blit_wallpaper(void) {
    if (!wallpaper_cached || !cached_wallpaper) return;
    simd_copy(backbuffer, cached_wallpaper, SCREEN_W * SCREEN_H * 4);
    mark_all();
}

void graphics_blit_wallpaper_rect(int x, int y, int w, int h) {
    if (!wallpaper_cached || !cached_wallpaper) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > SCREEN_W) w = SCREEN_W - x;
    if (y + h > SCREEN_H) h = SCREEN_H - y;
    if (w <= 0 || h <= 0) return;
    for (int yy = y; yy < y + h; yy++) {
        simd_copy(backbuffer + yy * SCREEN_W + x, cached_wallpaper + yy * SCREEN_W + x,
                  (unsigned)w * 4);
        mark_span(yy, x, x + w);
    }
}

void graphics_fill(uint32_t color) {
    for (int y = 0; y < SCREEN_H; y++) {
        uint32_t* dst = backbuffer + y * SCREEN_W;
        for (int x = 0; x < SCREEN_W; x++) dst[x] = color;
    }
    mark_all();
}

uint8_t* graphics_fb_base(void) { return framebuffer; }
uint64_t graphics_fb_phys(void) { return paging_fb_phys(); }
int graphics_fb_pitch(void) { return (int)fb_pitch; }

// ---- the kernel's own 5504-strided scanout (the i915 `flip take` backend) ----
// The panel's ACTIVE stride is hard-latched at the GOP's 5504 (2026-12-02: plane
// enable, regs written while disabled, and a full PIPE toggle all failed to move
// it — the desktop sheared 40 bytes per row every time). So the scanout memory we
// own is allocated at the panel's stride and fed by the normal flush path: same
// fb_present copy, same cursor blend, same pitch — just our memory instead of the
// bootloader's. `flip gop` points back at the bootloader's framebuffer.

int graphics_scanout_alloc(void) {
    if (scanbuf) return 0;
    scanbuf_gop_fb = framebuffer;             // restore target for scanout_use(0)
    // same shape as the backbuffer: page-aligned, content + 64 pages of black tail
    uint64_t bytes = (uint64_t)SCREEN_W * SCREEN_H * sizeof(uint32_t) + 64 * 4096;
    uint8_t* raw = kmalloc((((size_t)SCREEN_W * SCREEN_H * sizeof(uint32_t) + 4095) / 4096 + 64 + 1) * 4096);
    if (!raw) return -1;
    uint32_t* aligned = (uint32_t*)(((uintptr_t)raw + 4095) & ~(uintptr_t)4095);
    scanbuf_phys = V2P((uintptr_t)aligned);   // captured from the DIRECT-MAP pointer: V2P of the WC
                                              // alias below returns 0 (v2p_addr has no meaning there),
                                              // which pointed the plane's PTEs at physical 0 = the kernel
                                              // image as pixels (2026-12-02: "dense static" after `flip take`)
    // WRITE-COMBINING remap (2026-12-02 laptop: through the cached direct map the
    // display engine read STALE DRAM lines — typed text dribbled onto the panel
    // at ~5 fps and the cursor smeared. Display fetches don't snoop the CPU
    // cache; the aperture path is WC for exactly this reason.)
    uint32_t* wcp = (uint32_t*)paging_map_wc(scanbuf_phys, bytes);
    scanbuf = wcp ? wcp : aligned;            // uncached fallback if the map failed
    memset(scanbuf, 0, bytes);                // pads + tail black, content refilled by the flush
    serial_printf("[gfx] scanout buffer phys %llx (%s)\n",
                  (unsigned long long)scanbuf_phys, wcp ? "write-combining" : "UNCACHED fallback");
    return 0;
}

uint32_t* graphics_scanout_base(void) { return scanbuf; }
uint64_t graphics_scanout_phys(void) { return scanbuf_phys; }

void graphics_scanout_use(int on) {
    if (!scanbuf) return;
    if (on && framebuffer != (uint8_t*)scanbuf) {
        framebuffer = (uint8_t*)scanbuf;
        mark_all();                           // repaint the whole scene into it once
        serial_puts("[gfx] flush now feeds the i915 scanout buffer\n");
    } else if (!on && framebuffer == (uint8_t*)scanbuf) {
        framebuffer = scanbuf_gop_fb;
        mark_all();
        serial_puts("[gfx] flush back on the bootloader framebuffer\n");
    }
}

// Called from the desktop main loop while no GPU backend is active: the Cherry Trail's display block
// reads flat zero at boot and wakes only after the kernel's own device bring-ups (the touchpad's LPSS
// PSAT, the xHCI PCI init — both PUNIT-domain). Poll until the probe takes over, then flip the
// display ops and hand the cursor over.
static const int tick_dummy = 0;
int graphics_display_poll(void) {
    // 2026-12-02: DEAD. The poll hijacked the display mid-session on the laptop ("came alive:
    // taking over" in the logs) — every visible GOP session went black a few seconds in because
    // the poll flipped the plane to our own pages, which this silicon never displays. The register
    // takeover is shelved until the flip is understood; the GOP path is the backend.
    (void)tick_dummy;
    return 0;
}

// ---- presenting damage ---------------------------------------------------------

const struct display_ops* graphics_display(void) { return disp; }

// Software path: copy a rectangle of the backbuffer to the framebuffer in chunks
// of at most FLUSH_CHUNK rows with interrupts off; after each chunk the software
// cursor (which lives only on the framebuffer, cursor.c) is re-blended over the
// rows just copied. The mouse IRQ moves it between chunks, never inside one.
#define FLUSH_CHUNK 48
static void fb_present(const struct display_rect* rects, int n) {
    if (!framebuffer) return;
    for (int i = 0; i < n; i++) {
        int xa = rects[i].x, xb = rects[i].x + rects[i].w;
        for (int y = rects[i].y; y < rects[i].y + rects[i].h; ) {
            int y1 = y + FLUSH_CHUNK;
            if (y1 > rects[i].y + rects[i].h) y1 = rects[i].y + rects[i].h;
            uint32_t fl;
            __asm__ volatile("pushfq; popq %q0; cli" : "=r"(fl) :: "memory");
            if (xa == 0 && xb == SCREEN_W && fb_pitch == SCREEN_W * 4) {
                simd_copy_stream(framebuffer + y * fb_pitch, backbuffer + y * SCREEN_W,
                                 (unsigned)(y1 - y) * SCREEN_W * 4);
            } else {
                for (int r = y; r < y1; r++)
                    simd_copy_stream(framebuffer + r * fb_pitch + xa * 4, backbuffer + r * SCREEN_W + xa,
                                     (unsigned)(xb - xa) * 4);
            }
            cursor_fb_repair(y, y1);
            if (fl & 0x200) __asm__ volatile("sti" ::: "memory");
            y = y1;
        }
    }
}

// Turn the per-row dirty spans into rectangles: each run of consecutive dirty
// rows becomes one rectangle spanning the union of its rows' spans. Clears the
// damage. More than MAXRECT runs collapse into one bounding box.
#define MAXRECT 64
static int collect_damage(struct display_rect* out) {
    int n = 0, yend = dirty_yhi;
    for (int y = dirty_ylo; y < yend; y++) {
        if (dx0[y] >= dx1[y]) continue;
        int xa = dx0[y], xb = dx1[y], y1 = y + 1;
        while (y1 < yend && dx0[y1] < dx1[y1]) {
            if (dx0[y1] < xa) xa = dx0[y1];
            if (dx1[y1] > xb) xb = dx1[y1];
            y1++;
        }
        for (int r = y; r < y1; r++) { dx0[r] = SCREEN_W; dx1[r] = 0; }
        if (n == MAXRECT) {                              // out of slots: grow the last one
            struct display_rect* l = &out[n - 1];
            int lx1 = l->x + l->w > xb ? l->x + l->w : xb, ly1 = y1;
            if (xa < l->x) l->x = xa;
            l->w = lx1 - l->x; l->h = ly1 - l->y;
        } else {
            out[n].x = xa; out[n].y = y; out[n].w = xb - xa; out[n].h = y1 - y;
            n++;
        }
        y = y1 - 1;
    }
    dirty_ylo = SCREEN_H;
    dirty_yhi = 0;
    return n;
}

void graphics_flush(void) {
    if (!backbuffer) return;
    if (dirty_yhi <= dirty_ylo) return;                 // nothing to do: O(1)
    if (!disp && !framebuffer) return;
    struct display_rect rects[MAXRECT];
    int n = collect_damage(rects);
    if (disp) disp->present(rects, n);
    else fb_present(rects, n);
}

int graphics_verify(int* fx, int* fy) {
    if (fx) *fx = -1;
    if (fy) *fy = -1;
    if (disp) { graphics_flush(); return 0; }           // no readable framebuffer: see graphics_block_hashes
    if (!framebuffer || !backbuffer) return 0;
    graphics_flush();
    int bad = 0;
    for (int y = 0; y < SCREEN_H; y++) {
        uint32_t fl;
        __asm__ volatile("pushfq; popq %q0; cli" : "=r"(fl) :: "memory");
        int cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
        int has = cursor_rect(&cx0, &cy0, &cx1, &cy1) && y >= cy0 && y < cy1;
        const uint32_t* f = (const uint32_t*)(framebuffer + y * fb_pitch);
        const uint32_t* b = backbuffer + y * SCREEN_W;
        for (int x = 0; x < SCREEN_W; x++) {
            if (has && x >= cx0 && x < cx1) continue;
            if ((f[x] & 0xFFFFFF) != (b[x] & 0xFFFFFF)) {
                if (!bad && fx) { *fx = x; if (fy) *fy = y; }
                bad++;
            }
        }
        if (fl & 0x200) __asm__ volatile("sti" ::: "memory");
    }
    return bad;
}

void graphics_row_hashes(int y, uint32_t* out) {
    for (int c = 0; c < SCREEN_W / 64; c++) {
        uint32_t hsh = 2166136261u;
        const uint32_t* row = backbuffer + y * SCREEN_W + c * 64;
        for (int x = 0; x < 64; x++) { hsh ^= row[x] & 0xFFFFFF; hsh *= 16777619u; }
        out[c] = hsh;
    }
}

void graphics_block_hashes(uint32_t* out) {
    for (int b = 0; b < (SCREEN_H + 15) / 16; b++) {
        uint32_t hsh = 2166136261u;
        for (int y = b * 16; y < b * 16 + 16 && y < SCREEN_H; y++) {
            const uint32_t* row = backbuffer + y * SCREEN_W;
            for (int x = 0; x < SCREEN_W; x++) { hsh ^= row[x] & 0xFFFFFF; hsh *= 16777619u; }
        }
        out[b] = hsh;
    }
}

void graphics_draw_bitmap(int x, int y, const uint8_t* bitmap, int bmp_w, int bmp_h, uint32_t fg, uint32_t bg, int scale) {
    for (int row = 0; row < bmp_h; row++)
        for (int col = 0; col < bmp_w; col++) {
            int byte_idx = col / 8, bit_idx = 7 - (col % 8);
            uint32_t pixel = (bitmap[row * ((bmp_w + 7) / 8) + byte_idx] & (1 << bit_idx)) ? fg : bg;
            for (int sy = 0; sy < scale; sy++)
                for (int sx = 0; sx < scale; sx++)
                    putpixel(x + col * scale + sx, y + row * scale + sy, pixel);
        }
}
