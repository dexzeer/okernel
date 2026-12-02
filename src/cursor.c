// Mouse: PS/2 driver + a framebuffer-composited ("software hardware") cursor.
//
// The cursor is NEVER drawn into the backbuffer. It lives only on the
// framebuffer: the sprite is alpha-blended over the backbuffer's scene pixels
// and written straight to video memory. Consequences:
//   * moving it is two tiny rect copies (restore the old rect from the
//     backbuffer, blend the new one) done right in the mouse IRQ — the cursor
//     tracks the hand even while the main loop is busy rendering a page;
//   * the desktop never recomposites anything because the mouse moved (the
//     old path erased the sprite by re-painting wallpaper + every window +
//     okai chrome + taskbar under it, every loop iteration);
//   * no hover/repair race can leave sprite residue in the scene: the scene
//     never contains the sprite.
// graphics_flush() copies dirty backbuffer rows to the framebuffer in short
// interrupt-free chunks and calls cursor_fb_repair() after each, so a flush
// can never overwrite the sprite or interleave with an IRQ-time move.
//
// The driver applies packets 1:1 (proper 9-bit sign + overflow handling, no
// smoothing: the old 4-packet moving average made the cursor trail the hand
// and swallowed slow moves — |d| < 4 averaged to 0).
#include "cursor.h"
#include "graphics.h"
#include "display.h"
#include "ui_draw.h"
#include "idt.h"
#include "io.h"
#include "serial.h"
#include <stdint.h>

extern uint32_t tick_count;

// ---- driver state -------------------------------------------------------------

static volatile int mouse_x, mouse_y;
static volatile int mouse_buttons;
static volatile int mouse_scroll;       // accumulated wheel delta, consumed per frame
static int mouse_cycle;
static uint8_t mouse_bytes[4];
static int mouse_has_wheel;
static uint32_t mse_pkt_count;
static uint8_t mse_prev_buttons;

// Button transitions latched by the IRQ: the main loop polls the buttons at
// ~100 Hz, so a press+release that landed entirely inside one poll gap (a fast
// click) left no polled edge and the click was lost — the pointer tip sat on
// the button, the click did nothing, and moving away and back "fixed" it
// (2026-12-02, real panel). The IRQ latches every transition with the pointer
// position at that exact moment; the main loop replays them through the normal
// press/release logic (desktop.c, before the polled call).
static volatile struct { uint8_t buttons; uint16_t x, y; } btn_ev[16];
static volatile uint8_t btn_ev_head, btn_ev_tail;

static void btn_ev_push(int b, int x, int y) {
    uint8_t h = btn_ev_head;
    if ((uint8_t)(h + 1) == btn_ev_tail) return;    // full: drop (the polled path still sees the final state)
    btn_ev[h].buttons = (uint8_t)b;
    btn_ev[h].x = (uint16_t)x;
    btn_ev[h].y = (uint16_t)y;
    btn_ev_head = h + 1;
}

// 1 = a transition was taken (the caller runs its press/release logic with it)
int mouse_button_event(int* buttons, int* x, int* y) {
    uint8_t t = btn_ev_tail;
    if (t == btn_ev_head) return 0;
    *buttons = btn_ev[t].buttons;
    *x = btn_ev[t].x;
    *y = btn_ev[t].y;
    btn_ev_tail = t + 1;
    return 1;
}

// ---- sprite -----------------------------------------------------------------

#define SPR_W 24
#define SPR_H 30
#define HOT_X 3              // the arrow tip inside the sprite
#define HOT_Y 2
static uint32_t spr_premul[SPR_W * SPR_H];   // premultiplied 0x00RRGGBB
static uint8_t spr_alpha[SPR_W * SPR_H];
static int spr_x0, spr_x1, spr_y0, spr_y1;   // tight bounds of alpha > 0

static volatile int cur_on;                  // sprite live on the framebuffer (or hardware cursor shown)
static int cur_hidden;                        // a client asked for no pointer
static const struct display_ops* hw;          // display backend with a hardware cursor, else NULL
static int hw_cursor;                         // that cursor is defined and shown
static int cur_x = -1000, cur_y = -1000;     // sprite top-left currently drawn

// Arrow outline (px, tip at the origin), macOS-like proportions.
static const int32_t ARROW[] = {
    0, 0,   0, 4224,   1024, 3264,   1728, 4864,   2368, 4576,   1728, 3008,   3008, 3008,
};
#define ARROW_N 7

static void arrow_path(int ox256, int oy256) {
    int32_t xy[2 * ARROW_N];
    for (int i = 0; i < ARROW_N; i++) {
        xy[2 * i] = ARROW[2 * i] + ox256;
        xy[2 * i + 1] = ARROW[2 * i + 1] + oy256;
    }
    ui_poly(xy, ARROW_N);
}

static void render_sprite(struct wsurf* s) {
    int ox = HOT_X * 256, oy = HOT_Y * 256;
    // soft drop shadow: a few offset translucent copies
    static const int sh[3][3] = { { 128, 320, 0x22 }, { 256, 576, 0x1C }, { 448, 832, 0x14 } };
    for (int k = 0; k < 3; k++) {
        ui_path_begin();
        arrow_path(ox + sh[k][0], oy + sh[k][1]);
        ui_path_fill(s, ((uint32_t)sh[k][2] << 24) | 0x000000);
    }
    // black body
    ui_path_begin();
    arrow_path(ox, oy);
    ui_path_fill(s, 0x00101014);
    // white outline (straddles the edge: ~1px out, ~1px in)
    struct ui_pen p;
    ui_pen_at(&p, 0, 0, 230);
    ui_path_begin();
    for (int i = 0; i < ARROW_N; i++) {
        int j = (i + 1) % ARROW_N;
        ui_seg(&p, ARROW[2 * i] + ox, ARROW[2 * i + 1] + oy,
               ARROW[2 * j] + ox, ARROW[2 * j + 1] + oy, 1);
    }
    ui_path_fill(s, 0x00FFFFFF);
}

// Render over black and over white; alpha = 255 - (white - black), and the
// over-black render IS the premultiplied color.
static void build_sprite(void) {
    static uint32_t onb[SPR_W * SPR_H], onw[SPR_W * SPR_H];
    struct wsurf s;
    s.w = SPR_W; s.h = SPR_H; s.stride = SPR_W;
    for (int i = 0; i < SPR_W * SPR_H; i++) { onb[i] = 0; onw[i] = 0xFFFFFF; }
    s.px = onb; ws_reset_clip(&s); render_sprite(&s);
    s.px = onw; ws_reset_clip(&s); render_sprite(&s);
    spr_x0 = SPR_W; spr_y0 = SPR_H; spr_x1 = 0; spr_y1 = 0;
    for (int y = 0; y < SPR_H; y++)
        for (int x = 0; x < SPR_W; x++) {
            int i = y * SPR_W + x;
            int gb = (onb[i] >> 8) & 0xFF, gw = (onw[i] >> 8) & 0xFF;
            int a = 255 - (gw - gb);
            if (a < 0) a = 0;
            if (a > 255) a = 255;
            if (a < 3) a = 0;
            spr_alpha[i] = (uint8_t)a;
            spr_premul[i] = a ? (onb[i] & 0xFFFFFF) : 0;
            if (a) {
                if (x < spr_x0) spr_x0 = x;
                if (x + 1 > spr_x1) spr_x1 = x + 1;
                if (y < spr_y0) spr_y0 = y;
                if (y + 1 > spr_y1) spr_y1 = y + 1;
            }
        }
}

// ---- framebuffer compositing (IF=0 callers only) -------------------------------

static inline uint32_t blend_premul(uint32_t src, unsigned a, uint32_t dst) {
    unsigned ia = 255 - a;
    uint32_t rb = (dst & 0xFF00FF) * ia + 0x800080;
    uint32_t g = (dst & 0x00FF00) * ia + 0x008000;
    rb = ((rb + ((rb >> 8) & 0xFF00FF)) >> 8) & 0xFF00FF;
    g = ((g + ((g >> 8) & 0x00FF00)) >> 8) & 0x00FF00;
    return src + (rb | g);
}

// Copy backbuffer -> framebuffer for a rect (clipped to the screen).
static void fb_restore(int x, int y, int w, int h) {
    uint8_t* fb = graphics_fb_base();
    const uint32_t* bb = graphics_get_buffer();
    if (!fb || !bb) return;
    int pitch = graphics_fb_pitch();
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > SCREEN_W ? SCREEN_W : x + w;
    int y1 = y + h > SCREEN_H ? SCREEN_H : y + h;
    for (int r = y0; r < y1; r++) {
        uint32_t* d = (uint32_t*)(fb + r * pitch);
        const uint32_t* s = bb + r * SCREEN_W;
        for (int c = x0; c < x1; c++) d[c] = s[c];
    }
}

// Blend the sprite at top-left (sx, sy) over the backbuffer scene into the
// framebuffer, rows [ry0, ry1) only.
static void fb_draw(int sx, int sy, int ry0, int ry1) {
    uint8_t* fb = graphics_fb_base();
    const uint32_t* bb = graphics_get_buffer();
    if (!fb || !bb) return;
    int pitch = graphics_fb_pitch();
    int y0 = sy + spr_y0, y1 = sy + spr_y1;
    if (y0 < ry0) y0 = ry0;
    if (y1 > ry1) y1 = ry1;
    if (y0 < 0) y0 = 0;
    if (y1 > SCREEN_H) y1 = SCREEN_H;
    int x0 = sx + spr_x0, x1 = sx + spr_x1;
    if (x0 < 0) x0 = 0;
    if (x1 > SCREEN_W) x1 = SCREEN_W;
    for (int r = y0; r < y1; r++) {
        uint32_t* d = (uint32_t*)(fb + r * pitch);
        const uint32_t* s = bb + r * SCREEN_W;
        const uint8_t* al = spr_alpha + (r - sy) * SPR_W - sx;
        const uint32_t* pm = spr_premul + (r - sy) * SPR_W - sx;
        for (int c = x0; c < x1; c++) {
            unsigned a = al[c];
            if (a) d[c] = blend_premul(pm[c], a, s[c]);
        }
    }
}

static void move_sprite(int hx, int hy) {
    if (hw_cursor) { hw->cursor_move(hx, hy); return; }       // the GPU draws and moves it
    int nx = hx - HOT_X, ny = hy - HOT_Y;
    if (nx == cur_x && ny == cur_y) return;
    fb_restore(cur_x + spr_x0, cur_y + spr_y0, spr_x1 - spr_x0, spr_y1 - spr_y0);
    cur_x = nx; cur_y = ny;
    fb_draw(cur_x, cur_y, 0, SCREEN_H);
}

int cursor_rect(int* x0, int* y0, int* x1, int* y1) {
    if (!cur_on || hw_cursor) return 0;
    *x0 = cur_x + spr_x0; *x1 = cur_x + spr_x1;
    *y0 = cur_y + spr_y0; *y1 = cur_y + spr_y1;
    return 1;
}

void cursor_fb_repair(int y0, int y1) {
    if (!cur_on || hw_cursor) return;
    if (cur_y + spr_y1 <= y0 || cur_y + spr_y0 >= y1) return;
    fb_draw(cur_x, cur_y, y0, y1);
}

static uint32_t irq_save(void) {
    uint32_t f;
    __asm__ volatile("pushfq; popq %q0; cli" : "=r"(f) :: "memory");
    return f;
}
static void irq_restore(uint32_t f) {
    if (f & 0x200) __asm__ volatile("sti" ::: "memory");
}

void cursor_set_display(const struct display_ops* d) {
    hw = (d && d->cursor_define && d->cursor_move && d->cursor_show) ? d : 0;
    if (!hw && hw_cursor) {
        // The backend went away (`gpu cursor off`): the IRQ path must fall back
        // to the software sprite NOW. Leaving hw_cursor set dereferenced the
        // NULL hw on the next mouse move (2026-12-02: kernel panic).
        uint32_t f = irq_save();
        int rx0, ry0, rx1, ry1;
        if (cur_on && cursor_rect(&rx0, &ry0, &rx1, &ry1))
            fb_restore(rx0, ry0, rx1 - rx0, ry1 - ry0);   // the blended pixels come out of the buffer
        hw_cursor = 0;
        cur_on = 0;
        irq_restore(f);
    }
}

// Straight-alpha ARGB copy of the sprite for a hardware cursor.
static int hw_cursor_init(void) {
    static uint32_t argb[SPR_W * SPR_H];
    for (int i = 0; i < SPR_W * SPR_H; i++) {
        uint32_t a = spr_alpha[i], p = spr_premul[i], c = 0;
        if (a) {
            for (int sh = 0; sh < 24; sh += 8) {
                uint32_t v = ((p >> sh) & 0xFF) * 255 / a;
                c |= (v > 255 ? 255 : v) << sh;
            }
        }
        argb[i] = (a << 24) | c;
    }
    if (hw->cursor_define(argb, SPR_W, SPR_H, HOT_X, HOT_Y) != 0) return 0;
    return 1;
}

void cursor_enable(void) {
    if (hw && !hw_cursor) {
        uint32_t f = irq_save();
        {   // the software sprite's blended pixels are still in the framebuffer:
            // wipe them from the backbuffer first, or they peek out beside the
            // hardware sprite as it moves (2026-12-02: "a weird pixel near the
            // pointer that shifted a bit")
            int rx0, ry0, rx1, ry1;
            if (cur_on && cursor_rect(&rx0, &ry0, &rx1, &ry1))
                fb_restore(rx0, ry0, rx1 - rx0, ry1 - ry0);
            cur_on = 0;
        }
        if (hw_cursor_init()) {
            hw_cursor = 1;
            cur_on = 1;
            hw->cursor_show(1);
            hw->cursor_move(mouse_x, mouse_y);
        } else {
            serial_puts("[cursor] hardware cursor setup failed: no pointer\n");
        }
        irq_restore(f);
        return;
    }
    uint32_t f = irq_save();
    if (!cur_on) {
        cur_on = 1;
        cur_x = mouse_x - HOT_X; cur_y = mouse_y - HOT_Y;
        fb_draw(cur_x, cur_y, 0, SCREEN_H);
    }
    irq_restore(f);
}

// QEMU's host display can forget the guest cursor when the window goes
// fullscreen or the mouse is grabbed (Ctrl+Alt+F / Ctrl+Alt+G): the device
// keeps scanning out the scene but no longer has a cursor image. Re-assert
// the hardware cursor once a second while it should be visible. The image is
// only 64x64, and that also retries a cursor define that failed before the GPU
// was ready.
void cursor_reassert(void) {
    if (!hw || cur_hidden) return;
    static uint32_t last;
    if ((int32_t)(tick_count - last) < 100) return;
    last = tick_count;
    uint32_t f = irq_save();
    // Re-transfer the image as well as re-showing it: a host display that
    // went fullscreen can drop both the cursor resource and its visibility,
    // and QEMU may cache the old "defined" state. 64x64 transfer once a
    // second is cheap next to a scene flush.
    if (hw_cursor_init()) {
        hw_cursor = 1;
        cur_on = 1;
        hw->cursor_show(1);
        hw->cursor_move(mouse_x, mouse_y);
    }
    irq_restore(f);
}

// ---- PS/2 driver ----------------------------------------------------------------

static void mouse_process_packet(void) {
    uint8_t b0 = mouse_bytes[0];
    mouse_buttons = b0 & 0x07;
    if (!(b0 & 0xC0)) {                       // overflow packets carry garbage deltas
        int dx = (int)mouse_bytes[1] - ((b0 & 0x10) ? 256 : 0);
        int dy = (int)mouse_bytes[2] - ((b0 & 0x20) ? 256 : 0);
        int x = mouse_x + dx, y = mouse_y - dy;
        if (x < 0) x = 0;
        if (x >= SCREEN_W) x = SCREEN_W - 1;
        if (y < 0) y = 0;
        if (y >= SCREEN_H) y = SCREEN_H - 1;
        mouse_x = x; mouse_y = y;
    }
    mse_pkt_count++;
    // Ground truth for headless mouse tests: button transitions with the
    // position and cumulative packet count.
    if (mouse_buttons != mse_prev_buttons) {
        serial_printf("[mse] btn=%d x=%d y=%d pkts=%u\n",
                      mouse_buttons, mouse_x, mouse_y, mse_pkt_count);
        mse_prev_buttons = (uint8_t)mouse_buttons;
        btn_ev_push(mouse_buttons, mouse_x, mouse_y);
    }
    if (cur_on) move_sprite(mouse_x, mouse_y);  // IRQ context: IF=0
}

void mouse_inject(int dx, int dy, int wheel, int buttons) {
    uint32_t f = irq_save();
    mouse_buttons = buttons & 7;
    int x = mouse_x + dx, y = mouse_y + dy;
    if (x < 0) x = 0;
    if (x >= SCREEN_W) x = SCREEN_W - 1;
    if (y < 0) y = 0;
    if (y >= SCREEN_H) y = SCREEN_H - 1;
    mouse_x = x; mouse_y = y;
    mouse_scroll += wheel;
    mse_pkt_count++;
    if (mouse_buttons != mse_prev_buttons) {
        serial_printf("[mse] btn=%d x=%d y=%d pkts=%u\n", mouse_buttons, mouse_x, mouse_y, mse_pkt_count);
        mse_prev_buttons = (uint8_t)mouse_buttons;
        btn_ev_push(mouse_buttons, mouse_x, mouse_y);
    }
    if (cur_on) move_sprite(mouse_x, mouse_y);
    irq_restore(f);
}

static void mouse_irq_handler(void) {
    uint8_t status = inb(0x64);
    if (!(status & 0x01)) return;
    if (!(status & 0x20)) return;             // keyboard byte: not ours to eat
    uint8_t data = inb(0x60);
    switch (mouse_cycle) {
        case 0:
            // PS/2 packet byte 0: bit 3 always 1, bits 6/7 = overflow (a
            // desynced stream — the controller shares IRQ1/IRQ12 — produces
            // garbage that used to read as a stuck button)
            if (!(data & 0x08) || (data & 0xC0)) return;
            mouse_bytes[0] = data; mouse_cycle++;
            break;
        case 1: mouse_bytes[1] = data; mouse_cycle++; break;
        case 2:
            mouse_bytes[2] = data;
            if (mouse_has_wheel) mouse_cycle++;          // expect 4th (wheel) byte
            else { mouse_cycle = 0; mouse_process_packet(); }
            break;
        case 3:
            mouse_bytes[3] = data; mouse_cycle = 0;
            // PS/2 Z byte: NEGATIVE = wheel up on the real input path (QEMU
            // GUI frontends; note HMP `mouse_move dz` has the opposite sign —
            // scripts inject dz=+1 for wheel-up). Consumers (okai scroll,
            // terminal scrollback) keep "positive = down/toward the tail".
            mouse_scroll += (int8_t)mouse_bytes[3];
            mouse_process_packet();
            break;
    }
}

// Puts the pointer somewhere else (X's WarpPointer: a game keeping it in the middle of its window).
void mouse_warp(int x, int y) {
    uint32_t f = irq_save();
    if (x < 0) x = 0;
    if (x >= SCREEN_W) x = SCREEN_W - 1;
    if (y < 0) y = 0;
    if (y >= SCREEN_H) y = SCREEN_H - 1;
    mouse_x = x; mouse_y = y;
    if (cur_on) move_sprite(mouse_x, mouse_y);
    irq_restore(f);
}

// Takes the sprite off the screen while a program asks for no pointer over its window.
void cursor_hide(int hide) {
    uint32_t f = irq_save();
    if (hide != cur_hidden) {
        cur_hidden = hide;
        if (hw_cursor) hw->cursor_show(!hide);
        else if (hide && cur_on) { fb_restore(cur_x + spr_x0, cur_y + spr_y0, spr_x1 - spr_x0, spr_y1 - spr_y0); cur_on = 0; }
        else if (!hide && !cur_on) { cur_on = 1; cur_x = mouse_x - HOT_X; cur_y = mouse_y - HOT_Y; fb_draw(cur_x, cur_y, 0, SCREEN_H); }
    }
    irq_restore(f);
}

void mouse_get_position(int* x, int* y) {
    uint32_t f = irq_save();
    *x = mouse_x; *y = mouse_y;
    irq_restore(f);
}

int mouse_get_x(void) { return mouse_x; }
int mouse_get_y(void) { return mouse_y; }
int mouse_get_left_button(void) { return mouse_buttons & 0x01; }
int mouse_get_buttons(void) { return mouse_buttons & 0x07; }

int mouse_get_scroll(void) {
    uint32_t f = irq_save();
    int s = mouse_scroll;
    mouse_scroll = 0;
    irq_restore(f);
    return s;
}

// Controller input buffer empty (bounded: a wedged controller must not hang boot).
static void ps2_wait_in(void) {
    for (int spin = 0; spin < 200000 && (inb(0x64) & 0x02); spin++) {}
}

// Wait for the controller output buffer, then read the byte (bounded).
static int ps2_read_wait(void) {
    for (int spin = 0; spin < 200000; spin++)
        if (inb(0x64) & 0x01) return inb(0x60);
    return -1;
}

static void ps2_flush(void) {
    for (int i = 0; i < 256 && (inb(0x64) & 0x01); i++) (void)inb(0x60);
}

static void ps2_ctl(uint8_t c) { ps2_wait_in(); outb(0x64, c); }

// Send a byte to the mouse and return its reply (ACK 0xFA, or -1).
static int ps2_mouse_cmd(uint8_t b) {
    ps2_ctl(0xD4);
    ps2_wait_in(); outb(0x60, b);
    return ps2_read_wait();
}

// Every reply is read IN ORDER with a wait (never "drain whatever is there,
// then read"): a byte that has not arrived yet is otherwise taken from the
// next command, and the config-byte read is the dangerous one — a stale byte
// (a key pressed during boot, a late mouse ACK) read as the config and
// written back cleared the translate bit (0x40). The keyboard then sent raw
// set-2 scancodes: 'a' (0x1C) typed Enter, 's' (0x1B) typed ']', every key
// release (F0 xx) typed the key again. Both ports are disabled while we talk
// to the controller so nothing can interleave, and the bits we rely on are
// forced rather than inherited.
void mouse_init_fb(void) {
    mouse_x = SCREEN_W / 2; mouse_y = SCREEN_H / 2;
    mouse_buttons = 0; mouse_cycle = 0;

    ps2_ctl(0xAD);                       // disable keyboard port
    ps2_ctl(0xA7);                       // disable mouse port
    ps2_flush();
    ps2_ctl(0x20);                       // read config
    int cfg = ps2_read_wait();
    uint8_t c = (cfg < 0) ? 0 : (uint8_t)cfg;
    c |= 0x01 | 0x02 | 0x40;             // kbd IRQ1, mouse IRQ12, set-1 translation
    c |= 0x10;                           // keyboard stays off until 0xAE below
    c &= (uint8_t)~0x20;                 // mouse clock on (0xA8 does it too)
    ps2_ctl(0x60);
    ps2_wait_in(); outb(0x60, c);
    ps2_ctl(0xA8);                       // enable mouse port

    // Reset: ACK, BAT result (0xAA), device ID (0x00).
    int r_ack = ps2_mouse_cmd(0xFF);
    int r_bat = ps2_read_wait();
    int r_id = ps2_read_wait();

    // Intellimouse wheel mode (4-byte packets): sample-rate magic 200/100/80,
    // then GET ID: ACK then the ID byte (HANDOFF bug #25).
    static const uint8_t rates[] = { 0xC8, 0x64, 0x50 }; // 200, 100, 80
    for (int i = 0; i < 3; i++) {
        (void)ps2_mouse_cmd(0xF3);
        (void)ps2_mouse_cmd(rates[i]);
    }
    (void)ps2_mouse_cmd(0xF2);           // get device ID (returns the ACK)
    int id = ps2_read_wait();
    if (id == 0x03 || id == 0x04) mouse_has_wheel = 1;
    serial_puts("[mse] wheel detect id=0x");
    serial_putchar("0123456789ABCDEF"[(id >> 4) & 0xF]);
    serial_putchar("0123456789ABCDEF"[id & 0xF]);
    serial_puts(mouse_has_wheel ? " 4-byte mode ON\n" : " 3-byte mode\n");

    // The magic left the rate at 80 Hz: back to 200 Hz reports.
    (void)ps2_mouse_cmd(0xF3);
    (void)ps2_mouse_cmd(0xC8);
    ps2_flush();
    ps2_ctl(0x20);                       // read back what the controller kept
    int cfg2 = ps2_read_wait();
    // Reporting goes on last: no movement packet can sneak in front of a reply.
    int r_en = ps2_mouse_cmd(0xF4);      // enable data reporting
    ps2_ctl(0xAE);                       // re-enable keyboard port
    serial_printf("[ps2] config was=0x%x now=0x%x reset=%x/%x/%x enable=%x\n",
                  cfg & 0xFFFF, cfg2 & 0xFFFF, r_ack & 0xFFFF, r_bat & 0xFFFF,
                  r_id & 0xFFFF, r_en & 0xFFFF);
    ps2_flush();

    build_sprite();
    irq_register_handler(12, mouse_irq_handler);
}
