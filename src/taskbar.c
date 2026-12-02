// Desktop dock: three fixed launchers — terminal, browser, files — plus the
// clock. This is an app dock, not a per-window taskbar: clicking an app
// launches it, or restores/focuses its existing window. Minimized windows fly
// into their app's slot (winfx asks taskbar_button_rect).
//
// The dock is a true overlay: windows may run under it, and it is painted
// after every window in the main loop. Nothing here reserves a work area or
// blits an opaque banner across the bottom of the screen; the scene behind
// the dock widgets is recomposited first, then the floating plate and clock
// are drawn on top. Hovering grows the icon 42 -> 52 px on an integer,
// tick_count-driven curve; the slot itself stays a fixed 96 px so the
// launchers never slide around or sprout labels. No floating point anywhere.
#include "taskbar.h"
#include "window.h"
#include "graphics.h"
#include "theme.h"
#include "serial.h"
#include "ui_draw.h"
#include "icons.h"
#include "editor.h"
#include "okai.h"
#include "fileman.h"
#include "rtc.h"
#include "prof.h"
#include <stdint.h>

extern uint32_t tick_count;

#define TB_APPS        3
#define TB_BASE_W      96
#define TB_SLOT_H      68
#define TB_GAP         12
#define TB_DOCK_PAD    10
#define TB_ICON_BASE   42
#define TB_ICON_HOVER  52

#define TB_TEXT     0x00E8EAF0
#define TB_TEXT_2   0x008C929E
#define TB_ICON     0x00D6D9E2

#define TB_TERM_ACCENT  0xB8BFCCu
#define TB_WEB_ACCENT   0x6FB3FFu
#define TB_FILES_ACCENT 0xF2B45Eu

struct tb_app {
    const char* name;
    int kind;
    uint32_t accent;
};

static const struct tb_app APPS[TB_APPS] = {
    { "terminal", ICON_TERM,  TB_TERM_ACCENT  },
    { "browser",  ICON_WEB,   TB_WEB_ACCENT   },
    { "files",    ICON_FILES, TB_FILES_ACCENT },
};

struct tb_lay {
    int y, by, bh;
    int x[TB_APPS], w[TB_APPS];
    int dock_x, dock_y, dock_w, dock_h;
};

static int hov[TB_APPS];          // 0..256 eased hover amount, per app

static void tb_layout(struct tb_lay* L) {
    L->y = SCREEN_H - TASKBAR_H;
    // Floating band: the plate spans the whole strip and the slots sit four
    // pixels in from its top. With TASKBAR_H 84 that is a 76 px plate, a
    // 68 px click row and 8 px of air at the screen edge.
    L->by = L->y + 4;
    L->bh = TB_SLOT_H;
    int base_span = TB_APPS * TB_BASE_W + (TB_APPS - 1) * TB_GAP;
    int base_x0 = (SCREEN_W - base_span) / 2;
    for (int k = 0; k < TB_APPS; k++) {
        L->w[k] = TB_BASE_W;
        L->x[k] = base_x0 + k * (TB_BASE_W + TB_GAP);
    }
    L->dock_x = L->x[0] - TB_DOCK_PAD;
    L->dock_y = L->by - 4;
    L->dock_w = L->x[TB_APPS - 1] + L->w[TB_APPS - 1] - L->x[0] + 2 * TB_DOCK_PAD;
    L->dock_h = TB_SLOT_H + 8;
}

int taskbar_app_rect(int app, int r[4]) {
    if (app < 0 || app >= TB_APPS) return 0;
    struct tb_lay L;
    tb_layout(&L);
    r[0] = L.x[app]; r[1] = L.by; r[2] = L.w[app]; r[3] = L.bh;
    return 1;
}

int taskbar_hit(int mx, int my) {
    struct tb_lay L;
    tb_layout(&L);
    if (my < L.by || my >= L.by + L.bh) return TB_HIT_NONE;
    for (int k = 0; k < TB_APPS; k++)
        if (mx >= L.x[k] && mx < L.x[k] + L.w[k]) return k;
    return TB_HIT_NONE;
}

static int app_open(int app) {
    if (app == 0) {
        for (int i = 0; i < MAX_WINDOWS; i++) {
            struct window* w = window_get(i);
            if (w && w->visible && w->is_term) return 1;
        }
        return 0;
    }
    if (app == 1) return okai_window_count() > 0;
    if (app == 2) return fileman_win() >= 0;
    return 0;
}

static int app_focused(int app) {
    int f = window_get_focused();
    if (f < 0) return 0;
    if (app == 0) { struct window* w = window_get(f); return w && w->is_term; }
    if (app == 1) return okai_find_by_win(f) >= 0;
    if (app == 2) return f == fileman_win();
    return 0;
}

// Map a window to the dock app that owns it (also used by minimize/restore).
int taskbar_app_for_window(int id) {
    struct window* w = window_get(id);
    if (!w) return -1;
    if (okai_find_by_win(id) >= 0) return 1;
    if (id == fileman_win() || editor_find_by_win(id) >= 0) return 2;
    if (w->is_term) return 0;
    return -1;
}

int taskbar_button_rect(int id, int r[4]) {
    int app = taskbar_app_for_window(id);
    return app >= 0 ? taskbar_app_rect(app, r) : 0;
}

// Window -> icon kind, shared by the dock, title bars and window buttons.
static int kind_for_window(int id) {
    int app = taskbar_app_for_window(id);
    if (app >= 0) return APPS[app].kind;
    return ICON_FILE_TEXT;
}

void taskbar_draw_window_icon(struct wsurf* s, int id, int x, int y) {
    int app = taskbar_app_for_window(id);
    uint32_t ac = app >= 0 ? APPS[app].accent : 0;
    icon_draw_tinted(s, kind_for_window(id), x, y, 20, TB_ICON, ac, 0);
}

static int tb_dirty = 1;       // scene touched under the dock since last overlay
static int tb_valid;           // dock_sig is meaningful after the first update
static uint32_t dock_sig;
static int tb_painting;        // reentrancy guard for the scene recomposite
static unsigned tb_fps;
static int clk_h = -1, clk_m, clk_y, clk_mo, clk_d;
static uint32_t clk_tick;
static uint32_t geo_sig;

static void clock_poll(void) {
    if (clk_h >= 0 && tick_count - clk_tick < 200) return;
    clk_tick = tick_count;
    x509_time t;
    if (rtc_read(&t) == 0) {
        clk_h = t.hour; clk_m = t.minute;
        clk_y = t.year; clk_mo = t.month; clk_d = t.day;
    } else if (clk_h < 0) {
        clk_h = 0; clk_m = 0; clk_y = 0;
    }
}

static uint32_t mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

static uint32_t tb_sig(void) {
    uint32_t h = 2166136261u;
    for (int k = 0; k < TB_APPS; k++) {
        h = mix(h, (uint32_t)hov[k]);
        h = mix(h, (uint32_t)(app_open(k) * 2 + app_focused(k)));
    }
    h = mix(h, (uint32_t)prof_on);
    if (prof_on) h = mix(h, tb_fps);
    h = mix(h, (uint32_t)(clk_h * 60 + clk_m));
    h = mix(h, (uint32_t)clk_y * 10000u + (uint32_t)clk_mo * 100u + (uint32_t)clk_d);
    return h;
}

static void put2(char* b, int v) { b[0] = (char)('0' + v / 10 % 10); b[1] = (char)('0' + v % 10); }

static void render(const struct tb_lay* L) {
    // Draw straight onto the backbuffer. The caller has already recomposited
    // the scene under the bottom band and clipped this surface to it, so the
    // pixels around the plate still show whatever window is behind the dock.
    struct wsurf s;
    ui_screen_surf(&s);

    // Floating dock plate around the three apps: a soft drop shadow, a 1 px
    // glass rim and a translucent near-black body, so the wallpaper reads
    // through it instead of ending at a grey line.
    int dy = L->dock_y;
    ui_rrect(&s, L->dock_x - 4, dy, L->dock_w + 8, L->dock_h + 6, 24, 0x22000000u);
    ui_rrect(&s, L->dock_x, dy, L->dock_w, L->dock_h, 20, 0x30FFFFFFu);
    ui_rrect(&s, L->dock_x + 1, dy + 1, L->dock_w - 2, L->dock_h - 2, 19, 0xE80C0F14u);
    ui_rrect(&s, L->dock_x + 14, dy + 1, L->dock_w - 28, 1, 0, 0x18FFFFFFu);

    for (int k = 0; k < TB_APPS; k++) {
        const struct tb_app* A = &APPS[k];
        int bx = L->x[k], by = L->by, bw = L->w[k], bh = L->bh;
        int p = hov[k];
        int focus = app_focused(k);
        int open = app_open(k);

        if (focus || open || p) {
            // The slot is tinted by the app's own colour instead of a generic
            // white wash, so the dock keeps three distinct personalities.
            unsigned a = focus ? 30 : (open ? 20 : 0);
            a += (unsigned)p * 16 / 256;
            if (a > 48) a = 48;
            ui_rrect(&s, bx, by, bw, bh, 16, (a << 24) | (A->accent & 0xFFFFFFu));
        }
        if (p) {
            unsigned halo = 6u + (unsigned)p * 22u / 256u;
            ui_rrect(&s, bx, by, bw, bh, 16, (halo << 24) | A->accent);
        }

        // Open marker: a small capsule sitting on the dock plate.
        if (open) {
            int cw = 18 + p * 12 / 256;
            int cx = bx + (bw - cw) / 2;
            unsigned al = focus ? 235 : 150;
            ui_rrect(&s, cx, by + bh - 7, cw, 4, 2, (al << 24) | A->accent);
        }

        int isz = TB_ICON_BASE + (TB_ICON_HOVER - TB_ICON_BASE) * p / 256;
        int ix = bx + (bw - isz) / 2;
        int iy = by + (bh - isz) / 2;
        icon_draw_tinted(&s, A->kind, ix, iy, isz, TB_ICON, A->accent, 255);
    }

    // Clock: a small floating glass chip, because the desktop edge behind it
    // is wallpaper now (white text alone would disappear on a bright image).
    char tm[6], dt[11];
    put2(tm, clk_h); tm[2] = ':'; put2(tm + 3, clk_m); tm[5] = 0;
    int tw = ui_text_w(17, 1, tm, -1);
    int dw = 0;
    if (clk_y) {
        put2(dt, clk_y / 100); put2(dt + 2, clk_y); dt[4] = '-';
        put2(dt + 5, clk_mo); dt[7] = '-'; put2(dt + 8, clk_d); dt[10] = 0;
        dw = ui_text_w(11, 0, dt, -1);
    }
    int cw = tw > dw ? tw : dw;
    int pw = cw + 22, ph = 50;
    int px = SCREEN_W - 18 - pw, py = SCREEN_H - 8 - ph;
    ui_rrect(&s, px - 4, py + 1, pw + 8, ph + 2, 17, 0x1E000000u);
    ui_rrect(&s, px, py, pw, ph, 16, 0x2AFFFFFFu);
    ui_rrect(&s, px + 1, py + 1, pw - 2, ph - 2, 15, 0xE60C0F14u);
    if (clk_y) {
        ui_text_draw(&s, px + (pw - tw) / 2, py + 17, 17, 1, TB_TEXT, tm, -1, tw + 4, 0xFF15181Du);
        ui_text_draw(&s, px + (pw - dw) / 2, py + 36, 11, 0, TB_TEXT_2, dt, -1, dw + 4, 0xFF15181Du);
    } else {
        ui_text_draw(&s, px + (pw - cw) / 2, py + ph / 2, 17, 1, TB_TEXT, tm, -1, cw + 4, 0xFF15181Du);
    }

    if (prof_on) {
        char fb[12]; int fi = 0;
        char num[8]; int ni = 0; unsigned v = tb_fps;
        do { num[ni++] = (char)('0' + v % 10); v /= 10; } while (v && ni < 7);
        while (ni) fb[fi++] = num[--ni];
        fb[fi++] = ' '; fb[fi++] = 'f'; fb[fi++] = 'p'; fb[fi++] = 's'; fb[fi] = 0;
        int fw = ui_text_w(10, 1, fb, -1) + 18;
        int fx = px - 10 - fw, fy = SCREEN_H - TASKBAR_H + (TASKBAR_H - 20) / 2;
        ui_rrect(&s, fx, fy, fw, 20, 10, 0x1A000000u);
        ui_text_draw(&s, fx + 9, fy + 10, 10, 1, TB_TEXT_2, fb, -1, fw, 0x00000000u);
    }
}

static int rep_window(int app) {
    if (app == 0) {
        int f = window_get_focused();
        struct window* fw = f >= 0 ? window_get(f) : 0;
        if (fw && fw->visible && fw->is_term) return f;
        for (int i = 0; i < MAX_WINDOWS; i++) {
            struct window* w = window_get(i);
            if (w && w->visible && w->is_term) return i;
        }
        return -1;
    }
    if (app == 1 && okai_window_count() > 0) return okai_get(0)->win_id;
    if (app == 2) return fileman_win();
    return -1;
}

static void log_geometry(const struct tb_lay* L) {
    uint32_t g = 2166136261u;
    for (int k = 0; k < TB_APPS; k++) {
        g = mix(g, (uint32_t)L->x[k]);
        g = mix(g, (uint32_t)L->w[k]);
        g = mix(g, (uint32_t)hov[k]);
        g = mix(g, (uint32_t)rep_window(k));
    }
    if (g == geo_sig) return;
    geo_sig = g;
    serial_printf("[taskbar] layout n=%d\n", TB_APPS);
    for (int k = 0; k < TB_APPS; k++) {
        serial_printf("[taskbar] app=%d name=%s %d,%d,%d,%d\n",
                      k, APPS[k].name, L->x[k], L->by, L->w[k], L->bh);
        serial_printf("[taskbar] icon=%d size=%d\n", k,
                      TB_ICON_BASE + (TB_ICON_HOVER - TB_ICON_BASE) * hov[k] / 256);
    }
    for (int k = 0; k < TB_APPS; k++) {
        int w = rep_window(k);
        if (w >= 0)
            serial_printf("[taskbar] btn win=%d %d,%d,%d,%d\n",
                          w, L->x[k], L->by, L->w[k], L->bh);
    }
}

// The dock is the last thing drawn each frame. Any repair that touches the
// bottom band marks the overlay dirty; the next update recomposites the scene
// there and redraws the floating widgets, so windows can pass underneath.
void taskbar_damage(int x, int y, int w, int h) {
    int top = SCREEN_H - TASKBAR_H;
    if (w <= 0 || h <= 0) return;
    if (x >= SCREEN_W || x + w <= 0 || y >= SCREEN_H || y + h <= top) return;
    tb_dirty = 1;
}

// Ease the hovered slot open/closed. The step is gated to the 10 ms tick so
// the breathing speed does not depend on how fast the desktop loop spins
// (it can run several hundred times a second): 86 px over 13 steps ≈ 130 ms.
static uint32_t hover_tick;
static int animate_hover(void) {
    if ((int)(tick_count - hover_tick) < 1) return 0;
    hover_tick = tick_count;
    int mx, my;
    mouse_get_position(&mx, &my);
    int hover = taskbar_hit(mx, my);
    int moved = 0;
    for (int k = 0; k < TB_APPS; k++) {
        int target = (hover == k) ? 256 : 0;
        if (hov[k] < target) { hov[k] += 20; if (hov[k] > target) hov[k] = target; moved = 1; }
        else if (hov[k] > target) { hov[k] -= 20; if (hov[k] < target) hov[k] = target; moved = 1; }
    }
    return moved;
}

int taskbar_busy(void) {
    struct tb_lay L;
    tb_layout(&L);
    int mx, my;
    mouse_get_position(&mx, &my);
    int hover = taskbar_hit(mx, my);
    for (int k = 0; k < TB_APPS; k++) {
        int target = (hover == k) ? 256 : 0;
        if (hov[k] != target) return 1;
    }
    return 0;
}

void taskbar_paint(void) {
    if (tb_painting) return;
    tb_painting = 1;
    int top = SCREEN_H - TASKBAR_H;
    clock_poll();

    // Restore the model scene (wallpaper + icons + windows + shadows) across
    // the band, then draw the dock over it. This is what makes the dock a
    // real overlay instead of an opaque strip: away from the plate and clock
    // the pixels still belong to whatever window is underneath.
    extern void desktop_paint_rect_pub(int x, int y, int w, int h);
    desktop_paint_rect_pub(0, top, SCREEN_W, TASKBAR_H);

    int oc0, oc1, oc2, oc3;
    graphics_get_clip(&oc0, &oc1, &oc2, &oc3);
    graphics_set_clip(0, top, SCREEN_W, TASKBAR_H);
    struct tb_lay L;
    tb_layout(&L);
    render(&L);
    ui_screen_done(top, TASKBAR_H);
    graphics_set_clip(oc0, oc1, oc2 - oc0, oc3 - oc1);
    tb_dirty = 0;
    tb_painting = 0;
}

int taskbar_update(unsigned fps) {
    tb_fps = fps;
    clock_poll();
    animate_hover();
    struct tb_lay L;
    tb_layout(&L);
    uint32_t sig = tb_sig();
    int changed = !tb_valid || sig != dock_sig;
    if (changed) {
        dock_sig = sig;
        tb_valid = 1;
        log_geometry(&L);
    }
    if (changed || tb_dirty) taskbar_paint();
    return changed;
}

void taskbar_invalidate(void) { tb_dirty = 1; }
