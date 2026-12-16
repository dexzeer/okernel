// KAnarchy file manager — a view-only browser for the /k VFS.
//
// It is a pixel-surface window: folders open on click, files open in the
// editor, breadcrumbs and back/up navigate. Creation stays in the console
// (mkdir / mkfile); this window has no destructive controls.
#include "fileman.h"
#include "window.h"
#include "graphics.h"
#include "filesystem.h"
#include "editor.h"
#include "cursor.h"
#include "ui_draw.h"
#include "icons.h"
#include "theme.h"
#include "memory.h"
#include "serial.h"
#include "string.h"
#include "lx.h"

extern uint32_t tick_count;

static int fm_is_exe(const char* name) {
    int n = 0;
    while (name[n]) n++;
    if (n < 5 || name[n - 4] != '.') return 0;
    char a = name[n - 3], b = name[n - 2], c = name[n - 1];
    if (a >= 'A' && a <= 'Z') a += 32;
    if (b >= 'A' && b <= 'Z') b += 32;
    if (c >= 'A' && c <= 'Z') c += 32;
    return a == 'e' && b == 'x' && c == 'e';
}

#define FM_WIN_W 980
#define FM_WIN_H 680
#define FM_ROW_H 56
#define FM_ROW_GAP 4
#define FM_ROW_STEP (FM_ROW_H + FM_ROW_GAP)
#define FM_SCROLL_TICKS 18   // ~180 ms, time-based so it does not whip past
#define FM_NAV_TICKS 14      // folder-switch slide
#define FM_HEAD_H 62
#define FM_PAD 14
#define FM_ICON 30
#define FM_MAX_ENT FS_MAX_FILES
#define FM_BACK_MAX 20

#define FM_BG       0x14161A
#define FM_HEAD     0x1A1D23
#define FM_CARD     0x1C2027
#define FM_CARD_HI  0x252B35
#define FM_PILL     0x101216
#define FM_LINE     0x2B303A
#define FM_TEXT     0xE9EBF0
#define FM_SUB      0x9299A5
#define FM_MUTED    0x5F6672
#define FM_ACCENT   0xD94A4A
#define FM_FOLDER   0xF2B45E
#define FM_FILE     0x77B6FF
#define FM_BIN      0x6FDCAC
#define FM_GREEN    0x69D6A3

struct fm_ent {
    int id;
    int type;
    int size;
    char name[FS_MAX_NAME];
    char path[FS_PATH_MAX];
};

struct fm_crumb {
    int id;
    int x0, x1;
    int last;
    char label[FS_MAX_NAME + 2];
};

static struct {
    int win;
    uint32_t* px;
    int sw, sh;
    int dir;
    int n;
    int sel;
    int hover;
    int scroll;
    int scroll_off;          // pixel displacement above the first visible row
    int scroll_target;       // smooth-wheel goal (rows)
    int scroll_start_px;     // glide origin in list pixels
    int scroll_target_px;
    uint32_t scroll_t0;      // tick the glide began
    int scroll_anim;
    int nav_anim;            // folder-switch slide
    uint32_t nav_t0;
    int nav_dir;             // +1 into a folder, -1 back/up
    struct fm_ent ent[FM_MAX_ENT];
    struct fm_crumb crumb[FS_MAX_FILES];
    int crumb_n;
    int back[FM_BACK_MAX];
    int back_n;
    uint32_t world;
    uint32_t sig;
    uint32_t last_scan;
    int force;
    int inited;
} G = { .win = -1, .dir = 0, .sel = -1, .hover = -1 };

int fileman_win(void) { return G.win; }

static void fm_reset(void) {
    G.win = -1;
    G.px = 0;
    G.sw = G.sh = 0;
    G.dir = 0;
    G.n = 0;
    G.sel = -1;
    G.hover = -1;
    G.scroll = 0;
    G.scroll_off = 0;
    G.scroll_target = 0;
    G.scroll_start_px = 0;
    G.scroll_target_px = 0;
    G.scroll_anim = 0;
    G.nav_anim = 0;
    G.nav_dir = 1;
    G.crumb_n = 0;
    G.back_n = 0;
    G.world = 0;
    G.sig = 0;
    G.last_scan = 0;
    G.force = 1;
    G.inited = 0;
}

static void fm_put(char* dst, int cap, const char* src, int* io) {
    int i = *io;
    while (src && *src && i + 1 < cap) dst[i++] = *src++;
    dst[i] = 0;
    *io = i;
}

static uint32_t fm_hash(uint32_t h, uint32_t v) {
    h ^= v;
    h *= 16777619u;
    return h;
}

static uint32_t fm_world_hash(void) {
    uint32_t h = 2166136261u;
    int cap = fs_capacity();
    for (int id = 0; id < cap; id++) {
        struct fs_node* nd = fs_node_at(id);
        if (!nd || !nd->used) continue;
        h = fm_hash(h, (uint32_t)id);
        h = fm_hash(h, (uint32_t)nd->parent);
        h = fm_hash(h, (uint32_t)nd->type);
        h = fm_hash(h, (uint32_t)nd->size);
        for (int i = 0; nd->name[i]; i++) h = fm_hash(h, (uint8_t)nd->name[i]);
    }
    return h;
}

static int fm_cmp(const struct fm_ent* a, const struct fm_ent* b) {
    if (a->type != b->type) return a->type == FS_DIR ? -1 : 1;
    return strcmp(a->name, b->name);
}

static void fm_rebuild(void) {
    if (!fs_node_at(G.dir) || fs_node_at(G.dir)->type != FS_DIR) G.dir = 0;
    G.n = 0;
    int cap = fs_capacity();
    for (int id = 0; id < cap && G.n < FM_MAX_ENT; id++) {
        struct fs_node* nd = fs_node_at(id);
        if (!nd || !nd->used || id == 0 || nd->parent != G.dir) continue;
        struct fm_ent* e = &G.ent[G.n];
        e->id = id;
        e->type = nd->type;
        e->size = nd->size;
        int i = 0;
        while (nd->name[i] && i + 1 < FS_MAX_NAME) { e->name[i] = nd->name[i]; i++; }
        e->name[i] = 0;
        if (fs_path_of(id, e->path, sizeof e->path) <= 0) e->path[0] = 0;
        G.n++;
    }
    for (int i = 1; i < G.n; i++) {
        struct fm_ent key = G.ent[i];
        int j = i - 1;
        while (j >= 0 && fm_cmp(&G.ent[j], &key) > 0) { G.ent[j + 1] = G.ent[j]; j--; }
        G.ent[j + 1] = key;
    }
    if (G.sel >= G.n) G.sel = G.n - 1;
}

// Ease-out cubic on 0..256: quick start, soft landing.
static int fm_ease(uint32_t elapsed, int ticks) {
    if ((int)elapsed >= ticks) return 256;
    int p = (int)(elapsed * 256u / (uint32_t)ticks);
    int q = 256 - p;
    return 256 - (q * q * q >> 16);
}

static int fm_rows_visible(int h) {
    int usable = h - FM_HEAD_H - FM_PAD;
    if (usable < FM_ROW_H) return 0;
    return usable / (FM_ROW_H + FM_ROW_GAP);
}

static int fm_row_y(int i) {
    return FM_HEAD_H + (i - G.scroll) * FM_ROW_STEP - G.scroll_off;
}

static int fm_row_at(int lx, int ly) {
    if (G.nav_anim) return -1;
    if (ly < FM_HEAD_H || ly >= G.sh - FM_PAD) return -1;
    int sy = ly - FM_HEAD_H + G.scroll_off;
    if (sy < 0) return -1;
    int idx = sy / FM_ROW_STEP + G.scroll;
    if (idx < 0 || idx >= G.n) return -1;
    int y = fm_row_y(idx);
    if (ly < y || ly >= y + FM_ROW_H) return -1;
    if (lx < FM_PAD || lx >= G.sw - FM_PAD) return -1;
    return idx;
}

static void fm_build_crumbs(void) {
    G.crumb_n = 0;
    int ids[FS_MAX_FILES];
    int n = 0;
    int id = G.dir;
    while (id >= 0 && n < FS_MAX_FILES) {
        ids[n++] = id;
        struct fs_node* nd = fs_node_at(id);
        id = (nd && nd->parent >= 0) ? nd->parent : -1;
    }
    int x = 116;
    int right = G.sw - 132;
    if (right < x) right = x;
    for (int k = n - 1; k >= 0; k--) {
        int cid = ids[k];
        struct fs_node* nd = fs_node_at(cid);
        struct fm_crumb* c = &G.crumb[G.crumb_n];
        c->id = cid;
        c->last = (k == 0);
        int o = 0;
        if (cid == 0) {
            fm_put(c->label, sizeof c->label, "/k:", &o);
        } else {
            // "/k:" already ends in the separator; only deeper crumbs need one.
            if (nd && nd->parent != 0) c->label[o++] = ':';
            if (nd) {
                int i = 0;
                while (nd->name[i] && o + 1 < (int)sizeof c->label) c->label[o++] = nd->name[i++];
            }
            c->label[o] = 0;
        }
        int w = ui_text_w(c->last ? 13 : 12, c->last, c->label, (int)strlen(c->label));
        c->x0 = x;
        c->x1 = x + w;
        x += w;
        G.crumb_n++;
        if (x > right) break;
    }
}

// cx,cy is the centre of the 34 px control, not its top-left. The chevron is
// 10 x 14 px and its 1.7 px stroke is centred on that point, so back/up and
// the per-row folder chevron all sit in the middle of their own box.
static void fm_arrow(struct wsurf* s, int cx, int cy, int dir, uint32_t c) {
    struct ui_pen p;
    ui_pen_at(&p, cx, cy, 218);
    ui_path_begin();
    if (dir < 0) {
        ui_seg(&p, UI_U(5), UI_U(-7), UI_U(-5), 0, 1);
        ui_seg(&p, UI_U(-5), 0, UI_U(5), UI_U(7), 1);
    } else if (dir > 0) {
        ui_seg(&p, UI_U(-5), UI_U(-7), UI_U(5), 0, 1);
        ui_seg(&p, UI_U(5), 0, UI_U(-5), UI_U(7), 1);
    } else {
        ui_seg(&p, UI_U(-7), UI_U(5), 0, UI_U(-5), 1);
        ui_seg(&p, 0, UI_U(-5), UI_U(7), UI_U(5), 1);
    }
    ui_path_fill(s, c);
}

static void fm_draw_button(struct wsurf* s, int x, int y, int enabled, int dir) {
    uint32_t bg = enabled ? 0x262B34 : 0x1A1D23;
    uint32_t fg = enabled ? FM_TEXT : 0x5A606B;
    ui_rrect(s, x, y, 34, 34, 10, bg);
    fm_arrow(s, x + 17, y + 17, dir, fg);
}

static void fm_text(struct wsurf* s, int x, int cy, int px, int bold, uint32_t c,
                    const char* str, int maxw, uint32_t bg) {
    if (maxw <= 0) return;
    ui_text_draw(s, x, cy, px, bold, c, str, (int)strlen(str), maxw, bg);
}

static void fm_size_text(char* out, int cap, int v) {
    int o = 0;
    if (v < 1024) {
        char b[12]; int i = 0;
        if (v == 0) b[i++] = '0';
        else { char r[12]; int n = 0; while (v > 0) { r[n++] = (char)('0' + v % 10); v /= 10; } while (n > 0) b[i++] = r[--n]; }
        b[i] = 0;
        fm_put(out, cap, b, &o);
        fm_put(out, cap, " B", &o);
    } else {
        int k = v / 1024;
        char b[12]; int i = 0;
        if (k == 0) b[i++] = '0';
        else { char r[12]; int n = 0; while (k > 0) { r[n++] = (char)('0' + k % 10); k /= 10; } while (n > 0) b[i++] = r[--n]; }
        b[i] = 0;
        fm_put(out, cap, b, &o);
        fm_put(out, cap, " KB", &o);
    }
}

static void fm_draw(void) {
    if (!G.px || G.sw < 200 || G.sh < 120) return;
    struct wsurf s = { G.px, G.sw, G.sh, G.sw, 0, 0, G.sw, G.sh };
    int nav_dx = 0;
    if (G.nav_anim) {
        uint32_t el = tick_count - G.nav_t0;
        if ((int)el < FM_NAV_TICKS) {
            int slide = (256 - fm_ease(el, FM_NAV_TICKS)) * 40 / 256;
            nav_dx = G.nav_dir >= 0 ? slide : -slide;
        }
    }
    ws_fill_rect(&s, 0, 0, G.sw, G.sh, 0xFF000000u | FM_BG);
    ws_fill_rect(&s, 0, 0, G.sw, FM_HEAD_H, 0xFF000000u | FM_HEAD);
    ws_fill_rect(&s, 0, FM_HEAD_H - 1, G.sw, 1, 0xFF000000u | FM_LINE);

    fm_draw_button(&s, 16, 14, G.back_n > 0, -1);
    fm_draw_button(&s, 56, 14, G.dir != 0, 0);
    int pill_x = 104, pill_y = 14, pill_h = 34;
    int pill_w = G.sw - pill_x - 122;
    if (pill_w < 120) pill_w = 120;
    ui_rrect(&s, pill_x, pill_y, pill_w, pill_h, 10, FM_PILL);
    ui_rrect(&s, pill_x, pill_y, pill_w, 1, 0, FM_LINE);
    fm_build_crumbs();
    int old[4];
    ws_push_clip(&s, pill_x + 2, pill_y, pill_x + pill_w - 2, pill_y + pill_h, old);
    for (int i = 0; i < G.crumb_n; i++) {
        struct fm_crumb* c = &G.crumb[i];
        uint32_t col = c->last ? FM_TEXT : 0xB8BEC9;
        if (c->id == 0) col = FM_FOLDER;
        fm_text(&s, c->x0, pill_y + pill_h / 2, c->last ? 13 : 12, c->last, col,
                c->label, c->x1 - c->x0 + 2, FM_PILL);
    }
    ws_pop_clip(&s, old);

    char cnt[24]; int co = 0;
    fm_put(cnt, sizeof cnt, "", &co);
    int v = G.n;
    char b[12]; int bi = 0;
    if (v == 0) b[bi++] = '0';
    else { char r[12]; int rn = 0; while (v > 0) { r[rn++] = (char)('0' + v % 10); v /= 10; } while (rn > 0) b[bi++] = r[--rn]; }
    b[bi] = 0;
    fm_put(cnt, sizeof cnt, b, &co);
    fm_put(cnt, sizeof cnt, G.n == 1 ? " item" : " items", &co);
    fm_text(&s, G.sw - 18 - ui_text_w(11, 0, cnt, (int)strlen(cnt)), 31, 11, 0, FM_MUTED,
            cnt, 110, FM_HEAD);

    if (G.n == 0) {
        int cx = G.sw / 2;
        icon_draw_tinted(&s, ICON_FOLDER, cx - 32, FM_HEAD_H + 78, 64, 0xB8BEC9, FM_FOLDER, 180);
        fm_text(&s, cx - ui_text_w(16, 1, "empty folder", 12) / 2, FM_HEAD_H + 150, 16, 1,
                FM_SUB, "empty folder", 240, FM_BG);
        char path[FS_PATH_MAX];
        if (fs_path_of(G.dir, path, sizeof path) <= 0) path[0] = 0;
        fm_text(&s, cx - ui_text_w(12, 0, path, (int)strlen(path)) / 2, FM_HEAD_H + 174, 12, 0,
                FM_MUTED, path, G.sw - 80, FM_BG);
    }

    int vis = fm_rows_visible(G.sh);
    int list_clip[4];
    ws_push_clip(&s, 0, FM_HEAD_H, G.sw, G.sh, list_clip);
    int first = G.scroll;
    if (G.scroll_off && first > 0) first--;      // the row peeking above the list
    for (int i = first; i < G.n && i < G.scroll + vis + 2; i++) {
        int y = fm_row_y(i);
        if (y >= G.sh - FM_PAD) break;
        if (y + FM_ROW_H <= FM_HEAD_H) continue;
        int row_w = G.sw - FM_PAD * 2;
        uint32_t bg = FM_CARD;
        if (i == G.hover || i == G.sel) bg = FM_CARD_HI;
        int edge = (i == G.sel) ? FM_ACCENT : (i == G.hover ? 0x3A4350 : 0);
        int rx = FM_PAD + nav_dx;
        if (edge) ui_rrect(&s, rx, y, row_w, FM_ROW_H, 9, edge);
        ui_rrect(&s, rx + (edge ? 1 : 0), y + (edge ? 1 : 0),
                 row_w - (edge ? 2 : 0), FM_ROW_H - (edge ? 2 : 0), 8, bg);

        int icon_kind = G.ent[i].type == FS_DIR ? ICON_FOLDER : ICON_FILE_TEXT;
        uint32_t tint = G.ent[i].type == FS_DIR ? FM_FOLDER : FM_FILE;
        icon_draw_tinted(&s, icon_kind, rx + 16, y + 13, FM_ICON, FM_TEXT, tint, 255);

        int tx = rx + 58;
        int maxw = G.sw - tx - FM_PAD - 96;
        fm_text(&s, tx, y + 21, 15, 1, FM_TEXT, G.ent[i].name, maxw, bg);
        fm_text(&s, tx, y + 40, 11, 0, FM_SUB, G.ent[i].path, maxw, bg);

        if (G.ent[i].type == FS_DIR) {
            fm_arrow(&s, rx + row_w - 17, y + FM_ROW_H / 2, 1, FM_MUTED);
        } else {
            char sz[16]; fm_size_text(sz, sizeof sz, G.ent[i].size);
            fm_text(&s, rx + row_w - 20 - ui_text_w(11, 0, sz, (int)strlen(sz)),
                    y + FM_ROW_H / 2, 11, 0, FM_MUTED, sz, 70, bg);
        }
    }
    ws_pop_clip(&s, list_clip);

    if (G.n > vis && vis > 0) {
        int track_y = FM_HEAD_H;
        int track_h = G.sh - FM_HEAD_H - FM_PAD;
        int thumb_h = track_h * vis / G.n;
        if (thumb_h < 28) thumb_h = 28;
        int maxs = G.n - vis;
        int frac_q = FM_ROW_STEP > 0 ? G.scroll_off * 256 / FM_ROW_STEP : 0;
        int pos_q = G.scroll * 256 + frac_q;
        int denom = maxs * 256;
        int thumb_y = track_y + (denom > 0 ? (track_h - thumb_h) * pos_q / denom : 0);
        ui_rrect(&s, G.sw - 7, track_y, 3, track_h, 1, 0x262B33);
        ui_rrect(&s, G.sw - 7, thumb_y, 3, thumb_h, 1, 0x5A6270);
    }

    window_set_dirty(G.win);
    window_dirty_pixels(G.win, 0, 0, G.sw, G.sh);
}

static uint32_t fm_draw_sig(void) {
    uint32_t h = G.world;
    h = fm_hash(h, (uint32_t)G.dir);
    h = fm_hash(h, (uint32_t)G.n);
    h = fm_hash(h, (uint32_t)G.sel);
    h = fm_hash(h, (uint32_t)G.hover);
    h = fm_hash(h, (uint32_t)G.scroll);
    h = fm_hash(h, (uint32_t)G.scroll_off);
    h = fm_hash(h, (uint32_t)G.back_n);
    for (int i = 0; i < G.n; i++) {
        h = fm_hash(h, (uint32_t)G.ent[i].id);
        h = fm_hash(h, (uint32_t)G.ent[i].type);
        h = fm_hash(h, (uint32_t)G.ent[i].size);
        for (int k = 0; G.ent[i].name[k]; k++) h = fm_hash(h, (uint8_t)G.ent[i].name[k]);
    }
    return h;
}

static void fm_nav(int id, int push) {
    if (id < 0) id = 0;
    struct fs_node* nd = fs_node_at(id);
    if (!nd || nd->type != FS_DIR) return;
    if (id == G.dir) return;
    int forward = nd->parent == G.dir;   // entering a child, not going back/up
    if (push && G.back_n < FM_BACK_MAX) G.back[G.back_n++] = G.dir;
    G.dir = id;
    G.scroll = 0;
    G.scroll_off = 0;
    G.scroll_anim = 0;
    G.sel = -1;
    G.hover = -1;
    G.nav_anim = 1;
    G.nav_t0 = tick_count;
    G.nav_dir = forward ? 1 : -1;
    G.force = 1;
    fm_rebuild();
    char path[FS_PATH_MAX];
    if (fs_path_of(id, path, sizeof path) > 0) serial_printf("[files] dir=%s\n", path);
}

static void fm_open_entry(int idx) {
    if (idx < 0 || idx >= G.n) return;
    if (G.ent[idx].type == FS_DIR) {
        fm_nav(G.ent[idx].id, 1);
        return;
    }
    if (fm_is_exe(G.ent[idx].name)) {
        serial_printf("[files] launch=%s\n", G.ent[idx].path);
        int pid = lx_launch(G.ent[idx].path, -1);
        if (pid < 0) serial_printf("[files] launch failed: %d\n", pid);
        return;
    }
    serial_printf("[files] open=%s\n", G.ent[idx].path);
    int ed = editor_open(G.ent[idx].path);
    if (ed >= 0) {
        struct editor* e = editor_get(ed);
        if (e && e->win_id >= 0) window_set_focus(e->win_id);
    }
}

void fileman_open(void) {
    if (G.win >= 0) {
        struct window* w = window_get(G.win);
        if (w) {
            window_restore(G.win);
            window_set_focus(G.win);
            return;
        }
        fm_reset();
    }
    fm_reset();
    int x = (SCREEN_W - FM_WIN_W) / 2;
    int y = (SCREEN_H - TASKBAR_H - FM_WIN_H) / 2;
    if (x < 20) x = 20;
    if (y < 30) y = 30;
    G.win = window_create("files", x, y, FM_WIN_W, FM_WIN_H);
    if (G.win < 0) { fm_reset(); return; }
    window_set_close_button(G.win, 1);
    window_set_minimize_button(G.win, 1);
    window_set_content_bg_rgb(G.win, FM_BG);
    window_set_focus(G.win);
    G.inited = 1;
    G.world = fm_world_hash();
    fm_rebuild();
    G.force = 1;
    serial_printf("[files] open win=%d dir=/k:\n", G.win);
}

void fileman_close(void) {
    if (G.win < 0) { fm_reset(); return; }
    int w = G.win;
    serial_printf("[files] close win=%d\n", w);
    G.win = -1;
    window_destroy(w);
    if (G.px) { kfree(G.px); G.px = 0; }
    fm_reset();
}

void fileman_poll(void) {
    if (G.win < 0) return;
    struct window* w = window_get(G.win);
    if (!w || !w->visible) {
        if (!w) fileman_close();
        return;
    }
    if (w->minimized) return;

    int cw = w->w - 2 * WIN_BORDER;
    int ch = w->h - (w->no_titlebar ? 0 : WIN_TITLE_H) - 2 * WIN_BORDER;
    if (cw < 200 || ch < 120) return;
    if (cw != G.sw || ch != G.sh) {
        size_t need = (size_t)cw * (size_t)ch;
        uint32_t* np = (uint32_t*)kmalloc(need * sizeof(uint32_t));
        if (!np) return;
        uint32_t* old = G.px;
        G.px = np;
        G.sw = cw;
        G.sh = ch;
        window_set_pixels(G.win, G.px, 0, 0, cw, ch, cw);
        if (old) kfree(old);
        G.force = 1;
        fm_rebuild();
    }

    uint32_t tick = tick_count;
    if (G.force || tick - G.last_scan >= 8) {
        G.last_scan = tick;
        uint32_t wh = fm_world_hash();
        if (wh != G.world) {
            G.world = wh;
            fm_rebuild();
            G.force = 1;
        }
    }

    int mx = mouse_get_x(), my = mouse_get_y();
    int hover = -1;
    if (window_from_point(mx, my) == G.win) {
        int ox = w->x + WIN_BORDER;
        int oy = w->y + WIN_BORDER + (w->no_titlebar ? 0 : WIN_TITLE_H);
        hover = fm_row_at(mx - ox, my - oy);
    }
    if (hover != G.hover) { G.hover = hover; G.force = 1; }
    int vis = fm_rows_visible(G.sh);
    if (G.nav_anim) {
        G.force = 1;
        if ((int)(tick_count - G.nav_t0) >= FM_NAV_TICKS) G.nav_anim = 0;
    }
    // Time-based wheel glide: the list scrolls in whole pixels over 180 ms,
    // so a three-row notch is 180 px of motion instead of three hard jumps.
    if (G.scroll_anim) {
        int maxs = G.n - vis;
        if (maxs < 0) maxs = 0;
        int max_px = maxs * FM_ROW_STEP;
        if (G.scroll_target > maxs) G.scroll_target = maxs;
        if (G.scroll_target < 0) G.scroll_target = 0;
        if (G.scroll_target_px > max_px) G.scroll_target_px = max_px;
        if (G.scroll_target_px < 0) G.scroll_target_px = 0;
        uint32_t elapsed = tick_count - G.scroll_t0;
        int pos = G.scroll_target_px;
        if ((int)elapsed < FM_SCROLL_TICKS) {
            int e = fm_ease(elapsed, FM_SCROLL_TICKS);
            pos = G.scroll_start_px + (G.scroll_target_px - G.scroll_start_px) * e / 256;
        }
        int cur = G.scroll * FM_ROW_STEP + G.scroll_off;
        if (pos != cur) {
            G.scroll = pos / FM_ROW_STEP;
            G.scroll_off = pos % FM_ROW_STEP;
            if (G.scroll < 0) { G.scroll = 0; G.scroll_off = 0; }
            G.force = 1;
        }
        if ((int)elapsed >= FM_SCROLL_TICKS || pos == G.scroll_target_px) G.scroll_anim = 0;
    }
    if (vis > 0 && G.scroll > G.n - vis) {
        G.scroll = G.n - vis;
        if (G.scroll < 0) G.scroll = 0;
        G.scroll_off = 0;
        G.scroll_anim = 0;
        G.force = 1;
    }

    uint32_t sig = fm_draw_sig();
    if (G.force || sig != G.sig) {
        fm_draw();
        G.sig = sig;
        G.force = 0;
    }
}

static void fm_scroll_sel_into_view(void) {
    G.scroll_anim = 0;
    G.scroll_off = 0;
    int vis = fm_rows_visible(G.sh);
    if (vis <= 0) return;
    if (G.sel < G.scroll) G.scroll = G.sel;
    if (G.sel >= G.scroll + vis) G.scroll = G.sel - vis + 1;
    if (G.scroll < 0) G.scroll = 0;
    if (G.scroll > G.n - vis) G.scroll = G.n - vis;
    if (G.scroll < 0) G.scroll = 0;
    G.scroll_target = G.scroll;
}

void fileman_click(int x, int y) {
    if (G.win < 0 || !G.px) return;
    serial_printf("[files] click x=%d y=%d\n", x, y);
    if (y >= 14 && y < 48) {
        if (x >= 16 && x < 50) {
            if (G.back_n > 0) fm_nav(G.back[--G.back_n], 0);
            return;
        }
        if (x >= 56 && x < 90) {
            struct fs_node* nd = fs_node_at(G.dir);
            int up = (nd && nd->parent >= 0) ? nd->parent : 0;
            if (up != G.dir) fm_nav(up, 1);
            return;
        }
        for (int i = 0; i < G.crumb_n; i++) {
            if (x >= G.crumb[i].x0 && x < G.crumb[i].x1) {
                fm_nav(G.crumb[i].id, 1);
                return;
            }
        }
    }
    int idx = fm_row_at(x, y);
    if (idx >= 0) {
        G.sel = idx;
        G.force = 1;
        fm_open_entry(idx);
    }
}

void fileman_key(char c) {
    if (G.win < 0) return;
    if (c == 0x11) {
        if (G.n > 0) {
            G.sel = G.sel < 0 ? 0 : (G.sel > 0 ? G.sel - 1 : 0);
            fm_scroll_sel_into_view();
            G.force = 1;
        }
    } else if (c == 0x10) {
        if (G.n > 0) {
            G.sel = G.sel < 0 ? 0 : (G.sel + 1 < G.n ? G.sel + 1 : G.n - 1);
            fm_scroll_sel_into_view();
            G.force = 1;
        }
    } else if (c == '\n' || c == '\r') {
        fm_open_entry(G.sel);
    } else if (c == 8) {
        struct fs_node* nd = fs_node_at(G.dir);
        int up = (nd && nd->parent >= 0) ? nd->parent : 0;
        if (up != G.dir) fm_nav(up, 1);
    } else if (c == 27) {
        G.sel = -1;
        G.force = 1;
    }
}

void fileman_wheel(int notches) {
    if (G.win < 0 || notches == 0) return;
    G.nav_anim = 0;
    int vis = fm_rows_visible(G.sh);
    int maxs = G.n - vis;
    if (maxs < 0) maxs = 0;
    int target = (G.scroll_anim ? G.scroll_target : G.scroll) + notches * 3;
    if (target < 0) target = 0;
    if (target > maxs) target = maxs;
    G.scroll_target = target;
    G.scroll_target_px = target * FM_ROW_STEP;
    G.scroll_start_px = G.scroll * FM_ROW_STEP + G.scroll_off;
    G.scroll_t0 = tick_count;
    if (G.scroll_start_px == G.scroll_target_px) { G.scroll_anim = 0; return; }
    G.scroll_anim = 1;
    G.force = 1;
}
