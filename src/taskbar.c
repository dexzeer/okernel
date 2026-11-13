// Desktop taskbar: a solid dark-ink bar along the bottom edge.
//
// Left: one button per window (monochrome app icon + Noto Sans title). The
// focused button is a raised pill with one red accent capsule on its left
// edge; unfocused buttons are plain, minimized ones dim their label. Right:
// the clock (CMOS RTC, UTC), plus the FPS chip only while `prof on` keeps the
// profiler running (dev telemetry is not part of the default desktop).
// No launcher: KAnarchy does everything through the terminal
// (Ctrl+Alt+T / `terminal` open more).
//
// The bar is a SURFACE, not a frosted crop: the wallpaper under it is tinted
// almost solid (TB_BG at 238/255) and the separation comes from a 1px top
// hairline plus a short gradient, so the bar never reads as fog over a bright
// wallpaper. Red appears exactly once (the focus capsule).
//
// Like the okai chrome, it is rendered into a cached 1920 x TASKBAR_H pixel
// strip and re-rendered only when its state signature changes (window list,
// focus, titles, hover, fps while the profiler is on, clock minute). Only
// taskbar_update() (main loop, unclipped) re-renders; taskbar_paint()
// (clipped damage repair, e.g. the cursor erase) only blits the cached strip
// — re-rendering there would put a new hover state on screen inside the
// repair rect only, and the full blit would never follow (the signature
// already matches): stale half-lit buttons. tb_layout() is the single source
// of geometry for drawing and for taskbar_hit(); it is logged as
// `[taskbar] btn` lines for headless tests.
#include "taskbar.h"
#include "window.h"
#include "graphics.h"
#include "theme.h"
#include "memory.h"
#include "serial.h"
#include "ui_draw.h"
#include "okai.h"
#include "rtc.h"
#include "prof.h"
#include <stdint.h>

extern uint32_t tick_count;

#define TB_BTN_H   34
#define TB_BTN_MAX 200
#define TB_BTN_MIN 52
#define TB_GAP     6
#define TB_MARGIN  12
#define TB_TRAY_W  150   // clock (and the prof chip) reserve on the right

#define TB_BG      UI_INK   // the bar's ink; the wallpaper only tints it
#define TB_TEXT    0x00E6E7EC
#define TB_TEXT_2  0x0082848E
#define TB_ICON    0x00C6C8D0
#define TB_ICON_IN 0xC0131518  // icon interior (translucent: works over a pill)
#define TB_RED     UI_ACCENT

struct tb_lay {
    int y, by;
    int n, id[MAX_WINDOWS], bx[MAX_WINDOWS], bw;
};

static void tb_layout(struct tb_lay* L) {
    L->y = SCREEN_H - TASKBAR_H;
    L->by = L->y + (TASKBAR_H - TB_BTN_H) / 2;
    L->n = 0;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        struct window* w = window_get(i);
        if (w && w->visible && !w->is_popup) L->id[L->n++] = i;
    }
    int x0 = TB_MARGIN, right = SCREEN_W - TB_TRAY_W;
    int bw = L->n ? (right - x0) / L->n - TB_GAP : TB_BTN_MAX;
    if (bw > TB_BTN_MAX) bw = TB_BTN_MAX;
    if (bw < TB_BTN_MIN) bw = TB_BTN_MIN;
    L->bw = bw;
    for (int k = 0; k < L->n; k++) L->bx[k] = x0 + k * (bw + TB_GAP);
}

int taskbar_button_rect(int id, int r[4]) {
    struct tb_lay L;
    tb_layout(&L);
    for (int k = 0; k < L.n; k++)
        if (L.id[k] == id) { r[0] = L.bx[k]; r[1] = L.by; r[2] = L.bw; r[3] = TB_BTN_H; return 1; }
    return 0;
}

int taskbar_hit(int mx, int my) {
    struct tb_lay L;
    tb_layout(&L);
    if (my < L.y || my >= SCREEN_H) return TB_HIT_NONE;
    for (int k = 0; k < L.n; k++)
        if (mx >= L.bx[k] && mx < L.bx[k] + L.bw) return L.id[k];
    return TB_HIT_NONE;
}

// ---- icons (20px box, monochrome: TB_ICON strokes, no second accent) -------

enum { APP_TERM, APP_WEB, APP_INFO, APP_DOC };

static int app_of(int id) {
    struct window* w = window_get(id);
    if (okai_find_by_win(id) >= 0) return APP_WEB;
    if (w && w->is_term) return APP_TERM;
    if (w && w->title[0] == 's' && w->title[1] == 'y') return APP_INFO; // "system info"
    return APP_DOC;
}

static void icon_app(struct wsurf* s, int app, int x, int y) {
    struct ui_pen p;
    if (app == APP_TERM) {
        // A terminal window: frame + prompt chevron and caret.
        ui_rrect(s, x + 1, y + 2, 18, 16, 4, TB_ICON);
        ui_rrect(s, x + 2, y + 3, 16, 14, 3, TB_ICON_IN);
        ui_pen_at(&p, x, y, 155);
        ui_path_begin();
        int32_t chev[6] = { UI_U(5), UI_U(7), UI_U(8.5), UI_U(10), UI_U(5), UI_U(13) };
        ui_polyline(&p, chev, 3);
        ui_seg(&p, UI_U(10.5), UI_U(13), UI_U(14.5), UI_U(13), 1);
        ui_path_fill(s, TB_ICON);
    } else if (app == APP_WEB) {
        // A globe: ring + meridian + parallels.
        ui_rrect(s, x + 1, y + 1, 18, 18, 9, TB_ICON);
        ui_rrect(s, x + 2, y + 2, 16, 16, 8, TB_ICON_IN);
        ui_pen_at(&p, x, y, 115);
        ui_path_begin();
        ui_arc(&p, UI_U(10), UI_U(10), UI_U(3.6), UI_U(7.4), 0, 64);
        ui_seg(&p, UI_U(2.6), UI_U(10), UI_U(17.4), UI_U(10), 0);
        ui_seg(&p, UI_U(4.2), UI_U(6.6), UI_U(15.8), UI_U(6.6), 0);
        ui_seg(&p, UI_U(4.2), UI_U(13.4), UI_U(15.8), UI_U(13.4), 0);
        ui_path_fill(s, TB_ICON);
    } else if (app == APP_INFO) {
        // Encircled "i".
        ui_rrect(s, x + 1, y + 1, 18, 18, 9, TB_ICON);
        ui_rrect(s, x + 2, y + 2, 16, 16, 8, TB_ICON_IN);
        ui_rrect(s, x + 9, y + 8, 2, 7, 1, TB_ICON);
        ui_rrect(s, x + 9, y + 5, 2, 2, 1, TB_ICON);
    } else {
        // Page with text lines.
        ui_rrect(s, x + 3, y + 1, 14, 18, 2, TB_ICON);
        for (int k = 0; k < 4; k++)
            ui_rrect(s, x + 5, y + 5 + k * 3, k == 3 ? 4 : 8, 1, 0, TB_ICON_IN);
    }
}

// The icon of a window's app (also used in the window's own title bar).
void taskbar_draw_window_icon(struct wsurf* s, int id, int x, int y) { icon_app(s, app_of(id), x, y); }

// ---- state + rendering ------------------------------------------------------

static uint32_t* strip;          // SCREEN_W x TASKBAR_H
static uint32_t strip_sig;
static int strip_valid;
static unsigned tb_fps;
static int clk_h = -1, clk_m, clk_y, clk_mo, clk_d;
static uint32_t clk_tick;
static uint32_t geo_sig;

static void clock_poll(void) {
    if (clk_h >= 0 && tick_count - clk_tick < 200) return; // 2s
    clk_tick = tick_count;
    x509_time t;
    if (rtc_read(&t) == 0) {
        clk_h = t.hour; clk_m = t.minute;
        clk_y = t.year; clk_mo = t.month; clk_d = t.day;
    } else if (clk_h < 0) {
        clk_h = 0; clk_m = 0; clk_y = 0;
    }
}

static int hover_of(const struct tb_lay* L, int mx, int my) {
    if (my < L->by || my >= L->by + TB_BTN_H) return -1;
    for (int k = 0; k < L->n; k++)
        if (mx >= L->bx[k] && mx < L->bx[k] + L->bw) return L->id[k];
    return -1;
}

static uint32_t mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

static uint32_t tb_sig(const struct tb_lay* L, int hover) {
    uint32_t h = 2166136261u;
    for (int k = 0; k < L->n; k++) {
        struct window* w = window_get(L->id[k]);
        h = mix(h, (uint32_t)L->id[k]);
        h = mix(h, (uint32_t)(w->focused * 2 + w->minimized));
        h = mix(h, (uint32_t)app_of(L->id[k]));
        for (const char* t = w->title; *t; t++) h = mix(h, (uint8_t)*t);
    }
    h = mix(h, (uint32_t)hover);
    h = mix(h, (uint32_t)prof_on);     // the chip appears/disappears with it
    if (prof_on) h = mix(h, tb_fps);   // the chip is invisible otherwise
    h = mix(h, (uint32_t)(clk_h * 60 + clk_m));
    return h;
}

static void put2(char* b, int v) { b[0] = (char)('0' + v / 10 % 10); b[1] = (char)('0' + v % 10); }

static void render(const struct tb_lay* L, int hover) {
    struct wsurf s;
    s.px = strip; s.w = SCREEN_W; s.h = TASKBAR_H; s.stride = SCREEN_W;
    ws_reset_clip(&s);

    // The bar as a surface: the wallpaper tinted almost solid, then a 1px top
    // hairline and a short gradient underneath it so the edge reads as a
    // raised seam rather than a cut.
    const uint32_t* wp = graphics_wallpaper();
    for (int yy = 0; yy < TASKBAR_H; yy++) {
        uint32_t* row = strip + yy * SCREEN_W;
        if (wp) {
            const uint32_t* src = wp + (L->y + yy) * SCREEN_W;
            for (int x = 0; x < SCREEN_W; x++) row[x] = ws_blend(src[x], TB_BG, 238);
        } else {
            for (int x = 0; x < SCREEN_W; x++) row[x] = TB_BG;
        }
    }
    for (int x = 0; x < SCREEN_W; x++) strip[x] = ws_blend(strip[x], 0xFFFFFF, 40);
    for (int yy = 1; yy < 11; yy++) {
        unsigned a = (unsigned)(12 - yy) * 2;   // 22 down to 2
        uint32_t* row = strip + yy * SCREEN_W;
        for (int x = 0; x < SCREEN_W; x++) row[x] = ws_blend(row[x], 0xFFFFFF, a);
    }

    int by = L->by - L->y;

    // window buttons
    for (int k = 0; k < L->n; k++) {
        int id = L->id[k];
        struct window* w = window_get(id);
        int bx = L->bx[k], bw = L->bw;
        int focused = w->focused && !w->minimized;
        if (focused) ui_rrect(&s, bx, by, bw, TB_BTN_H, 7, 0x26FFFFFFu);
        else if (hover == id) ui_rrect(&s, bx, by, bw, TB_BTN_H, 7, 0x14FFFFFFu);
        // the single red accent: a capsule on the focused button's left edge
        if (focused) ui_rrect(&s, bx + 6, by + (TB_BTN_H - 16) / 2, 3, 16, 1, TB_RED);
        int ix = bw >= 90 ? bx + 16 : bx + (bw - 20) / 2;
        icon_app(&s, app_of(id), ix, by + (TB_BTN_H - 20) / 2);
        if (bw >= 90) {
            int tx = ix + 28, maxw = bx + bw - 12 - tx;
            // the pill is translucent, so sample the actual pixel behind the
            // label's fade-out end rather than assuming TB_BG
            uint32_t bg = strip[(by + TB_BTN_H / 2) * SCREEN_W + bx + bw - 6];
            ui_text_draw(&s, tx, by + TB_BTN_H / 2, 14, focused,
                         w->minimized ? TB_TEXT_2 : TB_TEXT, w->title, -1, maxw, bg);
        }
    }

    // clock (right-aligned, two lines: time over date)
    int rx = SCREEN_W - 16;
    char tm[6], dt[11];
    put2(tm, clk_h); tm[2] = ':'; put2(tm + 3, clk_m); tm[5] = 0;
    int cw;
    if (clk_y) {
        put2(dt, clk_y / 100); put2(dt + 2, clk_y); dt[4] = '-';
        put2(dt + 5, clk_mo); dt[7] = '-'; put2(dt + 8, clk_d); dt[10] = 0;
        int tw = ui_text_w(15, 1, tm, -1), dw = ui_text_w(11, 0, dt, -1);
        cw = tw > dw ? tw : dw;
        ui_text_draw(&s, rx - tw, 15, 15, 1, TB_TEXT, tm, -1, tw + 2, TB_BG);
        ui_text_draw(&s, rx - dw, 30, 11, 0, TB_TEXT_2, dt, -1, dw + 2, TB_BG);
    } else {
        cw = ui_text_w(15, 1, tm, -1);
        ui_text_draw(&s, rx - cw, TASKBAR_H / 2, 15, 1, TB_TEXT, tm, -1, cw + 2, TB_BG);
    }

    // FPS chip: dev telemetry, only while the profiler is running
    if (prof_on) {
        char fb[12]; int fi = 0;
        char num[8]; int ni = 0; unsigned v = tb_fps;
        do { num[ni++] = (char)('0' + v % 10); v /= 10; } while (v && ni < 7);
        while (ni) fb[fi++] = num[--ni];
        fb[fi++] = ' '; fb[fi++] = 'f'; fb[fi++] = 'p'; fb[fi++] = 's'; fb[fi] = 0;
        int fw = ui_text_w(11, 1, fb, -1) + 18;
        int fx = rx - cw - 20 - fw, fy = (TASKBAR_H - 22) / 2;
        ui_rrect(&s, fx, fy, fw, 22, 11, 0x1AFFFFFFu);
        ui_text_draw(&s, fx + 9, fy + 11, 11, 1, TB_TEXT_2, fb, -1, fw, TB_BG);
    }
}

static void log_geometry(const struct tb_lay* L) {
    uint32_t g = 2166136261u;
    for (int k = 0; k < L->n; k++) { g = mix(g, (uint32_t)L->id[k]); g = mix(g, (uint32_t)L->bx[k]); }
    g = mix(g, (uint32_t)L->bw);
    if (g == geo_sig) return;
    geo_sig = g;
    serial_printf("[taskbar] layout n=%d\n", L->n);
    for (int k = 0; k < L->n; k++)
        serial_printf("[taskbar] btn win=%d %d,%d,%d,%d\n", L->id[k], L->bx[k], L->by, L->bw, TB_BTN_H);
}

static int ensure(void) {
    if (!strip) strip = (uint32_t*)kmalloc(SCREEN_W * TASKBAR_H * sizeof(uint32_t));
    return strip != 0;
}

// Re-render if stale; returns 1 when the strip changed.
static int refresh(void) {
    if (!ensure()) return 0;
    struct tb_lay L;
    tb_layout(&L);
    clock_poll();
    int mx, my;
    mouse_get_position(&mx, &my);
    int hover = hover_of(&L, mx, my);
    uint32_t sig = tb_sig(&L, hover);
    if (strip_valid && sig == strip_sig) return 0;
    render(&L, hover);
    log_geometry(&L);
    strip_sig = sig; strip_valid = 1;
    return 1;
}

void taskbar_paint(void) {
    if (!strip_valid) refresh();
    if (strip) graphics_blit_pixels(0, SCREEN_H - TASKBAR_H, strip, SCREEN_W, TASKBAR_H, SCREEN_W);
}

int taskbar_update(unsigned fps) {
    tb_fps = fps;
    if (!refresh()) return 0;
    graphics_blit_pixels(0, SCREEN_H - TASKBAR_H, strip, SCREEN_W, TASKBAR_H, SCREEN_W);
    return 1;
}

void taskbar_invalidate(void) { strip_valid = 0; }
