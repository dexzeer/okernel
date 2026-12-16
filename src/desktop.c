#include "net/pci.h"
#include "net/e1000.h"
#include "net/network.h"
#include "net/fetch.h"
#include "net/desync.h"
#include "net/e1000.h"
#include "crypto/tls_client.h"  // TLS_FAIL_* reason codes for the no-downgrade gate
#include "rtc.h"
#include "winfx.h"
#include "taskbar.h"
#include "graphics.h"
#include "web/image.h"
#include "web/wjs.h"
#include "web/css.h"
#include "web/wdoc.h"
#include "web/paint.h"
#include "window.h"
#include "paging.h"
#include "memlayout.h"
#include "gdt.h"
#include "syscall.h"
#include "idt.h"
#include "keyboard.h"
#include "memory.h"
#include "serial.h"
#include "io.h"
#include "filesystem.h"
#include "editor.h"
#include "okai.h"
#include "ablock.h"
#include "bw.h"
#include "media/meng.h"

#include "theme.h"
#include "crypto/rand.h"
#include "string.h"
#include "crypto/ec.h" // ec_init() eager curve build (see ec.h)
#include "process.h"
#include "sched.h"
#include "sys_proc.h"
#include "spinlock.h"
#include "pfs.h"
#include "ata.h"
#include "userland_seed.h"
#include "acpi.h"
#include "xhci.h"
#include "i2chid.h"
#include "klog.h"
#include "recovery.h"
#include "lx.h"
extern int lx_fb_win(void);
extern int lx_okwin_is(int wid);
#include "textview.h"
#include "devlog.h"
#include "rtw/rtw.h"
#include "rtw/rtw_pci.h"
#include "wifigui.h"
#include "gamewin.h"
#include "fileman.h"
#include "smp.h"
#include "prof.h"
#include "fpu.h"
#include "cpufreq.h"
#include "lapic.h"
#include "cursor.h"
#include "simd.h"
#include "i915.h"
#include "audio.h"
#include "mplay.h"
#include "display.h"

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

static int mouse_down = 0;
static int drag_win = -1;
static int drag_off_x = 0;
static int drag_off_y = 0;
static int drag_old_x, drag_old_y, drag_old_w, drag_old_h;
static int resize_win = -1;
static int resize_off_w = 0;
static int resize_off_h = 0;
static int resize_old_x, resize_old_y, resize_old_w, resize_old_h;
static int settle_pending;
static int settle_x, settle_y, settle_w, settle_h;

// Terminal management
#define MAX_TERMINALS 8
static int term_wins[MAX_TERMINALS];
static int term_count = 0;
static int active_term_idx = 0;

// Per-terminal shell state. cwd is a VFS node id, or SHELL_SYS_ROOT for
// the system root (where `ls` shows only /k).
#define SHELL_SYS_ROOT (-1)
static char term_bufs[MAX_TERMINALS][256];
static int term_lens[MAX_TERMINALS];
static int term_cwds[MAX_TERMINALS];

static int crash_win = -1;    // recovery: the last boot's crash

uint32_t tick_count = 0;
uint64_t tick_count64 = 0;   // the same tick, 64 bits (uptime: the 32-bit counter wraps after 497 days)
int needs_redraw = 1; // Global flag: wallpaper + windows need full redraw
// Booted with `recovery` on the command line (GRUB's recovery entry: the known-good kernel from the read-only partition,
// part.h): a reduced desktop with one recovery terminal (recovery.c). The data partition is not mounted and the log of
// the crashed boot is not overwritten.
int recovery_mode;

// FPS tracking
static uint32_t frame_count = 0;
static uint32_t fps = 0;
static uint32_t last_fps_tick = 0;

// Desktop icon system (compact 32px boxes so the wallpaper shows through
// and icon repairs stay cheap)
#define ICON_SIZE 32
#define ICON_LABEL_H (CHAR_H + 4) // one text row + margin
#define ICON_SPACING 12
#define ICONS_PER_ROW 10
#define ICON_START_X 16
#define ICON_START_Y 16
// Label column pitch: 128px = 8 glyphs at 16px. Long names (e.g. readme.txt)
// truncate with '~' — the price of compact icons.
// 10 columns x 128px + 16px margin = 1296px < 1920px screen width.
#define ICON_CELL_W 128
#define ICON_LABEL_CHARS (ICON_CELL_W / CHAR_W)

// 16x16 .txt file icon bitmap (1=white, 0=transparent)
// A document with folded corner and horizontal lines
static const uint8_t txt_icon[16][2] = {
    {0x7F, 0xE0}, //  01111111 11100000  - top edge
    {0x40, 0x20}, //  01000000 00100000  - left edge + fold
    {0x40, 0x20}, //  01000000 00100000
    {0x41, 0xE0}, //  01000001 11100000  - fold corner
    {0x41, 0x00}, //  01000001 00000000  - fold bottom
    {0x41, 0x00}, //  01000001 00000000
    {0x41, 0x00}, //  01000001 00000000
    {0x41, 0xFC}, //  01000001 11111100  - line 1
    {0x41, 0x00}, //  01000001 00000000
    {0x41, 0xFC}, //  01000001 11111100  - line 2
    {0x41, 0x00}, //  01000001 00000000
    {0x41, 0xFC}, //  01000001 11111100  - line 3
    {0x41, 0x00}, //  01000001 00000000
    {0x41, 0x00}, //  01000001 00000000
    {0x7F, 0xFE}, //  01111111 11111110  - bottom edge
    {0x00, 0x00}, //  00000000 00000000
};

static void draw_txt_icon(int x, int y) {
    rect_fill(x, y, ICON_SIZE, ICON_SIZE, 0x00AAAAAA);
    rect_outline(x, y, ICON_SIZE, ICON_SIZE, 0x00555555, 2);

    int ox = x + 8;
    int oy = y + 4;
    for (int row = 0; row < 16; row++) {
        for (int col = 0; col < 16; col++) {
            int byte_idx = col / 8;
            int bit_idx = 7 - (col % 8);
            if (txt_icon[row][byte_idx] & (1 << bit_idx)) {
                putpixel(ox + col, oy + row, 0x00000000);
            }
        }
    }
}

// Binary/program icon: same document silhouette, but dark-blue box + white
// glyph so ELF files are visibly distinct from .txt files BEFORE opening.
// Without this every icon looked like a text document and the read-only
// view on open felt like a bug.
static void draw_bin_icon(int x, int y) {
    rect_fill(x, y, ICON_SIZE, ICON_SIZE, 0x00204080);
    rect_outline(x, y, ICON_SIZE, ICON_SIZE, 0x0090C0FF, 2);

    int ox = x + 8;
    int oy = y + 2;
    for (int row = 0; row < 16; row++) {
        for (int col = 0; col < 16; col++) {
            int byte_idx = col / 8;
            int bit_idx = 7 - (col % 8);
            if (txt_icon[row][byte_idx] & (1 << bit_idx)) {
                putpixel(ox + col, oy + row, 0x00FFFFFF);
            }
        }
    }
    // No ">_" prompt marker: at 16x32 1x glyphs it no longer fits inside a
    // 32px box (it would paint over the label). The blue box + white glyph
    // already reads as executable.
}

// Mirrors editor.c's binary sniff (NUL => binary, >5% C0 controls/DEL =>
// binary) so the icon predicts the actual open mode: text icon => editable
// text view, blue icon => read-only text view. Peek is capped at 256 bytes
// (enough to hit ELF headers) to keep region repairs cheap.
static int icon_is_binary(const char* name) {
    int sz = fs_get_size(name);
    if (sz <= 0) return 0; // empty/missing opens as text
    uint8_t peek[256];
    int n = sz < 256 ? sz : 256;
    int r = fs_read(name, peek, n);
    if (r <= 0) return 0;
    int ctrl = 0;
    for (int i = 0; i < r; i++) {
        if (peek[i] == 0) return 1;
        if ((peek[i] < 32 && peek[i] != '\t' && peek[i] != '\n' && peek[i] != '\r') || peek[i] == 127)
            ctrl++;
    }
    return (ctrl * 20 > r);
}

// Cached binary sniff per fs index: icon_is_binary() does an fs_read per
// icon, and region repairs (cursor erase, drags) run constantly — without a
// cache every mouse move re-reads every file. Validated by name pointer +
// size (slots are stable; delete compacts indices so the ptr mismatches and
// the entry recomputes; writes change size).
static struct { const char* name; int size; int is_bin; } icon_bin_cache[16];
static int icon_bin_cache_init = 0;

static int icon_is_binary_cached(int fs_idx, const char* name) {
    if (!icon_bin_cache_init) {
        for (int i = 0; i < 16; i++) icon_bin_cache[i].name = 0;
        icon_bin_cache_init = 1;
    }
    int sz = fs_get_size(name);
    if (fs_idx >= 0 && fs_idx < 16 &&
        icon_bin_cache[fs_idx].name == name &&
        icon_bin_cache[fs_idx].size == sz)
        return icon_bin_cache[fs_idx].is_bin;
    int r = icon_is_binary(name);
    if (fs_idx >= 0 && fs_idx < 16) {
        icon_bin_cache[fs_idx].name = name;
        icon_bin_cache[fs_idx].size = sz;
        icon_bin_cache[fs_idx].is_bin = r;
    }
    return r;
}
// Draw desktop icons, optionally limited to those intersecting a repair rect
// (pass 0,0,SCREEN_W,SCREEN_H to draw everything)
static const char* icon_basename(const char* name);
static int icon_file_hidden(const char* name);
static int icon_slot_of(int fs_idx);
static void draw_desktop_icons_in(int rx, int ry, int rw, int rh) {
    int count = fs_get_count();
    for (int i = 0; i < count; i++) {
        const char* name = fs_get_name(i);
        if (!name) continue;
        int slot = icon_slot_of(i);
        if (slot < 0) continue; // hidden (dotfiles) — no icon, no click target

        int row = slot / ICONS_PER_ROW;
        int col = slot % ICONS_PER_ROW;
        int ix = ICON_START_X + col * ICON_CELL_W;
        int iy = ICON_START_Y + row * (ICON_SIZE + ICON_LABEL_H + ICON_SPACING);
        int bx = ix + (ICON_CELL_W - ICON_SIZE) / 2; // box centered in cell

        // Icon + label footprint (label sits at iy+ICON_SIZE+4, 32px tall)
        if (ix >= rx + rw || ix + ICON_CELL_W <= rx ||
            iy >= ry + rh || iy + ICON_SIZE + ICON_LABEL_H <= ry) {
            continue;
        }

        if (icon_is_binary_cached(i, name)) draw_bin_icon(bx, iy);
        else draw_txt_icon(bx, iy);

        // Draw the BASENAME centered in the cell ("/bin/hello" -> "hello":
        // full paths all share a prefix, which is what made every label an
        // identical "/b~" at 3-char budgets).
        const char* base = icon_basename(name);
        int name_len = 0;
        while (base[name_len]) name_len++;

        int max_chars = ICON_LABEL_CHARS;
        char label[32];
        if (max_chars > 31) max_chars = 31;
        int li = 0;
        while (li < max_chars && base[li]) {
            label[li] = base[li];
            li++;
        }
        label[li] = 0;
        if (name_len > max_chars && li > 0) {
            label[li - 1] = '~';
        }
        int label_x = ix + (ICON_CELL_W - li * CHAR_W) / 2;
        if (label_x < ix) label_x = ix;

        draw_string(label_x, iy + ICON_SIZE + 4, label, 0x00FFFFFF, 0x00000000);
    }
}

// Recomposite a screen region purely from the scene model:
// wallpaper -> icons -> window stack (back-to-front) -> taskbar.
// This is the single authoritative repair path — used to erase the cursor
// sprite and any other region whose pixels must return to model truth.
// skip_win: window id to leave out of the recomposite (-1 = none) — used
// by the drag path when the dragged window's pixels were already blitted.
static void desktop_paint_rect_z(int skip_win, int zlimit, int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > SCREEN_W) w = SCREEN_W - x;
    if (y + h > SCREEN_H) h = SCREEN_H - y;
    if (w <= 0 || h <= 0) return;

    // All repair drawing is clip-limited so only the damaged rows/columns
    // get marked dirty (keeps flush volume proportional to repair size)
    int oc0, oc1, oc2, oc3;
    graphics_get_clip(&oc0, &oc1, &oc2, &oc3);       // nested use (rounded corners recomposite what is below a window)
    graphics_set_clip(x, y, w, h);

    graphics_blit_wallpaper_rect(x, y, w, h);
    draw_desktop_icons_in(x, y, w, h);

    // Windows back-to-front by z (highest z = topmost, painted last so it
    // covers any lower-z okai chrome/heading that would otherwise bleed
    // through). Same order as the main draw loop in window_draw_all.
    int vis[MAX_WINDOWS], nv = 0;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        struct window* win = window_get(i);
        if (!win || !win->visible || win->minimized || i == skip_win || win->z >= zlimit || winfx_hides(i)) continue;
        int bx, by, bw, bh;
        winfx_shadow_bounds(i, &bx, &by, &bw, &bh);                  // a window whose shadow reaches into the region counts too
        if (bx < x + w && bx + bw > x && by < y + h && by + bh > y)
            vis[nv++] = i;
    }
    for (int a = 1; a < nv; a++) {
        int id = vis[a], zb = window_get(id)->z, b = a - 1;
        while (b >= 0 && window_get(vis[b])->z > zb) { vis[b + 1] = vis[b]; b--; }
        vis[b + 1] = id;
    }
    for (int a = 0; a < nv; a++) {
        int id = vis[a];
        struct window* vw = window_get(id);
        winfx_shadow(id, x, y, w, h, 0);                              // its shadow on everything painted so far
        if (!(vw->x < x + w && vw->x + vw->w > x && vw->y < y + h && vw->y + vw->h > y)) continue;   // only the shadow reaches here
        window_paint_region(id, x, y, w, h);
        int ob = okai_find_by_win(id);
        if (ob >= 0) { okai_paint_overlays(ob); winfx_round_corners(id, x, y, x + w, y + h); }
    }

    // The dock is not part of the scene model: it is a final overlay painted
    // after every window. Just remember that this repair touched its band.
    taskbar_damage(x, y, w, h);

    graphics_set_clip(oc0, oc1, oc2 - oc0, oc3 - oc1);
}

static void desktop_paint_rect_skip(int skip_win, int x, int y, int w, int h) {
    desktop_paint_rect_z(skip_win, 0x7fffffff, x, y, w, h);
}

static void desktop_paint_rect(int x, int y, int w, int h) {
    desktop_paint_rect_skip(-1, x, y, w, h);
}

// The scene below a window (wallpaper, icons, windows with a lower z, taskbar) into a region: what shows through its
// rounded corners.
void desktop_paint_below(int zlimit, int x, int y, int w, int h) {
    desktop_paint_rect_z(-1, zlimit, x, y, w, h);
}

// Window `id` drawn alone over the scene below it (the animations take their snapshot from this).
void desktop_paint_window_alone(int id) {
    struct window* w = window_get(id);
    if (!w) return;
    desktop_paint_rect_z(-1, w->z, w->x, w->y, w->w, w->h);
    int oc0, oc1, oc2, oc3;
    graphics_get_clip(&oc0, &oc1, &oc2, &oc3);
    graphics_set_clip(w->x, w->y, w->w, w->h);
    window_paint_region(id, w->x, w->y, w->w, w->h);
    int ob = okai_find_by_win(id);
    if (ob >= 0) { okai_paint_overlays(ob); winfx_round_corners(id, w->x, w->y, w->x + w->w, w->y + w->h); }
    graphics_set_clip(oc0, oc1, oc2 - oc0, oc3 - oc1);
}

// Public wrapper so other modules (e.g. window.c on close/minimize) can repair
// a screen region now that the backbuffer is persistent and we no longer do a
// full repaint every frame.
void desktop_paint_rect_pub(int x, int y, int w, int h) {
    desktop_paint_rect_skip(-1, x, y, w, h);
}

// Cursor compositor state: where the sprite was painted last frame.
// The backbuffer is only ever "model + this one sprite".
static int g_last_mouse_x = -1;
static inline uint64_t rdtsc_now(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}
static int g_last_mouse_y = -1;

// Icon visibility: dotfiles (/.pins, /.rngseed, ...) are system state, not
// user documents — they get no desktop icon (and no click target). Without
// this every boot/browsing session pops a new cryptic icon onto the desktop.
// Names are the VFS's rendered "/k:..." paths, so split on ':' as well as '/'.
static const char* icon_basename(const char* name) {
    int last = 0;
    for (int i = 0; name[i]; i++) if (name[i] == '/' || name[i] == ':') last = i + 1;
    return name + last;
}

static int icon_file_hidden(const char* name) {
    if (!name || !name[0] || recovery_mode) return 1;     // the recovery desktop has no icons
    if (icon_basename(name)[0] == '.') return 1; // dotfiles
    // Seeded system files live under bin/ and sbin/ and readme.txt: needed on
    // disk, but an eyesore as desktop icons. User documents still get icons.
    if (!strncmp(name, "/k:bin", 6) && (name[6] == 0 || name[6] == ':' || name[6] == '/')) return 1;
    if (!strncmp(name, "/k:sbin", 7) && (name[7] == 0 || name[7] == ':' || name[7] == '/')) return 1;
    if (!strcmp(name, "/k:readme.txt")) return 1;
    return 0;
}

// Visible-slot index of fs_idx (grid positions derive from it). Draw and
// hit-test MUST share this mapping or clicks land on the wrong files.
static int icon_slot_of(int fs_idx) {
    int count = fs_get_count();
    if (fs_idx < 0 || fs_idx >= count) return -1;
    int slot = 0;
    for (int i = 0; i < fs_idx; i++) {
        const char* nm = fs_get_name(i);
        if (nm && !icon_file_hidden(nm)) slot++;
    }
    const char* self = fs_get_name(fs_idx);
    if (!self || icon_file_hidden(self)) return -1;
    return slot;
}

// Returns file index if icon clicked, -1 otherwise
static int check_icon_click(int mx, int my) {
    int count = fs_get_count();
    for (int i = 0; i < count; i++) {
        int slot = icon_slot_of(i);
        if (slot < 0) continue;
        int row = slot / ICONS_PER_ROW;
        int col = slot % ICONS_PER_ROW;
        int ix = ICON_START_X + col * ICON_CELL_W;
        int iy = ICON_START_Y + row * (ICON_SIZE + ICON_LABEL_H + ICON_SPACING);

        if (mx >= ix && mx < ix + ICON_CELL_W &&
            my >= iy && my < iy + ICON_SIZE + ICON_LABEL_H) {
            return i;
        }
    }
    return -1;
}

static void shell_prompt(int win_id);
// Foreground-run waiter: armed by `run` (shell IRQ context, never blocks),
// consumed by the main-loop drain after the matching pid exits. The shell
// runs as pid 0 with no PCB-parent link to spawned children, so the waiter
// records pid+window explicitly; the drain matches zombie→waiter and prints
// the exit status into the owning window.
static int run_wait_pid = -1;
static int run_wait_win = -1;
void run_wait_arm(int pid, int win) {
    run_wait_pid = pid;
    run_wait_win = win;
}
// Offer-wake flag: set by on_keypress (keyboard IRQ context — must NEVER
// IRET there) after staging a kbd offer; consumed by the main loop (plain
// thread context) which wake-enters the oldest BLOCKED entered reader.
static volatile int kbd_wake_armed = 0;

static int str_eq(const char* a, const char* b) {
    while (*a && *b) {
        if (*a != *b) return 0;
        a++; b++;
    }
    return *a == *b;
}

// Resolve a shell word to a VFS binary path: exact name first, /bin/<name>.
// Writes into `out` (64B) and returns out, or 0 when neither exists.
static const char *binpath_of(const char *name) {
    static char bins[2][64];
    static int flip = 0;
    char *out = bins[flip]; flip ^= 1;
    uint32_t bi = 0;
    if (name[0] == '/') {
        while (name[bi] && bi < 63) { out[bi] = name[bi]; bi++; }
        out[bi] = 0;
        return fs_exists(out) ? out : 0;
    }
    const char *prefix = "/bin/";
    bi = 0;
    while (prefix[bi]) { out[bi] = prefix[bi]; bi++; }
    uint32_t ni = 0;
    while (name[ni] && bi < 63) { out[bi] = name[ni]; bi++; ni++; }
    out[bi] = 0;
    return fs_exists(out) ? out : 0;
}

// Linux subsystem: `lx <path> [args...] [&]` starts an x86-64 Linux program from the Linux file system. The terminal
// belongs to it (keys go to its tty) until it exits; the prompt comes back then.
static int lx_fg_pid = 0, lx_fg_win = -1;
static void shell_execute_lx(int win_id, const char *rest) {
    char argbuf[512];
    uint32_t alen = 0;
    while (rest[alen] && alen < 511) { argbuf[alen] = rest[alen]; alen++; }
    argbuf[alen] = 0;
    const char *av[33];
    int ac = 0, bg = 0;
    // words split at spaces; '...' and "..." group (the quotes are dropped), a backslash takes the next character
    uint32_t i = 0, o = 0;
    while (i < alen && ac < 32) {
        while (i < alen && argbuf[i] == ' ') i++;
        if (i >= alen) break;
        uint32_t s = o;
        int quoted = 0;
        char q = 0;
        while (i < alen && (q || argbuf[i] != ' ')) {
            char ch = argbuf[i];
            if (q) { if (ch == q) q = 0; else argbuf[o++] = ch; i++; }
            else if (ch == '\'' || ch == '"') { q = ch; quoted = 1; i++; }
            else if (ch == '\\' && i + 1 < alen) { argbuf[o++] = argbuf[i + 1]; i += 2; }
            else { argbuf[o++] = ch; i++; }
        }
        int last = (i >= alen);
        if (last && !quoted && o - s == 1 && argbuf[s] == '&') { bg = 1; break; }
        if (i < alen) i++;                  // the delimiter is consumed before the terminator may overwrite it
        argbuf[o++] = 0;
        av[ac++] = &argbuf[s];
    }
    av[ac] = 0;
    if (ac == 0) { window_puts(win_id, "usage: lx <path> [args]\n"); return; }
    if (str_eq(av[0], "trace")) { extern int lx_trace; lx_trace = ac > 1 ? str_eq(av[1], "on") : !lx_trace; window_puts(win_id, lx_trace ? "trace on\n" : "trace off\n"); return; }
    char xp[LX_PATH_MAX];
    if (lx_kpath_to_lx(av[0], xp, sizeof xp)) av[0] = xp;
    static const char *const env[] = { "PATH=/bin:/usr/bin:/sbin:/usr/sbin", "HOME=/root", "TERM=xterm", "USER=root", "SHELL=/bin/sh", "LANG=C", 0 };
    { extern void lx_refresh_resolv(void); lx_refresh_resolv(); }
    int pid = lx_spawn(av[0], av, env, win_id);
    if (pid < 0) {
        window_puts(win_id, av[0]);
        window_puts(win_id, pid == -LX_ENOENT ? ": not found\n" : pid == -LX_ENOEXEC ? ": not an x86-64 program\n" : ": cannot start\n");
        return;
    }
    if (!bg) { lx_fg_pid = pid; lx_fg_win = win_id; }
}

// Shared `run` implementation (used by the `run` builtin AND the Unknown:
// filesystem fallback below). Parses `rest` (program + args + optional `&`),
// spawns via sched_spawn_elf, stages the entry drain, arms foreground wait.
// Runs in keyboard-IRQ context — never iret here, only stage.
static void shell_execute_run(int win_id, const char *rest) {
    char argbuf[256];
    uint32_t alen = 0;
    while (rest[alen] && alen < 255) { argbuf[alen] = rest[alen]; alen++; }
    argbuf[alen] = 0;
    // Tokenize (in place, max 16 argv entries incl. program name).
    char *rargv[17];
    uint32_t rargc = 0;
    uint32_t i = 0;
    int background = 0;
    while (i < alen && rargc < 16) {
        while (i < alen && argbuf[i] == ' ') i++;
        if (i >= alen) break;
        uint32_t s = i;
        while (i < alen && argbuf[i] != ' ') i++;
        int is_last = (i >= alen);
        // `&` as the final token means background (not an argument).
        uint32_t tlen = i - s;
        if (is_last && tlen == 1 && argbuf[s] == '&') {
            background = 1;
            break;
        }
        argbuf[i] = 0; // NUL-terminate (i<alen here, or trailing NUL)
        rargv[rargc++] = &argbuf[s];
        if (i < alen) i++;
    }
    rargv[rargc] = 0;
    if (rargc == 0) {
        window_puts(win_id, "usage: run <path> [args...] [&]\n");
        return;
    }
    // Resolve the path: exact VFS name first, then /bin/<name>.
    const char *resolved = binpath_of(rargv[0]);
    if (!resolved) {
        window_puts(win_id, "run: cannot load ");
        window_puts(win_id, rargv[0]);
        window_put_char(win_id, '\n');
        return;
    }
    // PID 1 (lazy, first-run): the boot-time spawn raced init's fork/exec
    // children against the entry drain (see kernel_main note). Spawn init
    // here instead — the drain is live (we're past boot) and the run path
    // is proven. One-shot (init_armed); fail-soft when /sbin/init missing.
    // ORDER: the requested program's entry is queued below AFTER this block
    // runs — so enqueue init FIRST here would jump the queue. Instead this
    // block only ARMS (spawns the PCB); the init ENTRY is enqueued after the
    // program entry below. (Spawn-then-enqueue split keeps FIFO correct.)
    // RE-ENTRANCY GUARD: shell_execute_run runs in keyboard-IRQ context
    // while the main loop may ALSO be inside the entry drain (a tick stole
    // ring 3 mid-program and a keystroke landed). init_armed is set BEFORE
    // the spawn (not after) so a nested run can't double-spawn init; and
    // the program-entry enqueue below is skipped when the queue is full
    // (spawn is destroyed instead of wedging the drain — see below).
    int init_pid = -1;
    {
        static int init_armed = 0;
        if (!init_armed) {
            init_armed = 1;
            char *init_argv[] = { "/sbin/init", 0 };
            init_pid = sched_spawn_elf("/sbin/init", init_argv, 0, win_id);
            if (init_pid >= 0) {
                struct process *ip = process_get((uint32_t)init_pid);
                serial_printf("[boot] init pid=%d spawned from /sbin/init\n",
                              init_pid);
                if (ip) ip->term_win = win_id;
            } else {
                serial_puts("[boot] no /sbin/init — kernel shell only\n");
            }
        }
    }
    char path[64];
    {
        uint32_t pi = 0;
        while (resolved[pi] && pi < 63) { path[pi] = resolved[pi]; pi++; }
        path[pi] = 0;
    }
    if (entry_pending_any()) {
        window_puts(win_id, "run: another program is starting\n");
        return;
    }
    int pid = sched_spawn_elf(path, rargv, 0, win_id);
    if (pid < 0) {
        window_puts(win_id, "run: cannot load ");
        window_puts(win_id, path);
        window_put_char(win_id, '\n');
        return;
    }
    struct process *rp = process_get((uint32_t)pid);
    serial_printf("[run] pid=%d '%s' argc=%d bg=%d\n",
                  pid, path, rargc, background);
    window_puts(win_id, "starting ");
    window_puts(win_id, path);
    window_put_char(win_id, '\n');
    syscall_can_exit = 1;
    // Enqueue the program entry; if the queue is FULL (a fork child or an
    // earlier spawn still staged — possible when a tick stole ring 3 and a
    // keystroke landed mid-drain), destroy the fresh spawn and fail LOUD
    // instead of silently dropping the entry (which wedges the waiter: the
    // drain announces Back/exit for a pid that never runs).
    if (rp) {
        if (entry_enqueue(pid, rp->user_rip, rp->user_rsp, win_id)) {
            serial_printf("[run] pid=%d entry queue full — dropped\n", pid);
            window_puts(win_id, "run: system busy, try again\n");
            sched_reap((uint32_t)pid);
            if (init_pid >= 0) {
                struct process *ip = process_get((uint32_t)init_pid);
                if (ip) sched_reap((uint32_t)init_pid);
            }
            syscall_can_exit = 0;
            return;
        }
    } else {
        entry_enqueue(pid, 0x08048000, PROC_STACK_TOP, win_id);
    }
    // Init entry goes second (FIFO after the program that triggered first-run).
    if (init_pid >= 0) {
        struct process *ip = process_get((uint32_t)init_pid);
        if (ip && entry_enqueue(init_pid, ip->user_rip, ip->user_rsp, win_id)) {
            // Queue filled between the two enqueues (absurd — 4 slots):
            // reap init, keep the program (fail-soft, no wedge).
            serial_puts("[run] init entry dropped (queue full)\n");
            sched_reap((uint32_t)init_pid);
        }
    }
    if (!background) {
        // Foreground: the main loop waits (blocking) and prints the exit
        // status (run_wait_arm — armed here, consumed in the drain loop;
        // the shell IRQ thread itself never blocks or irets).
        extern void run_wait_arm(int pid, int win);
        run_wait_arm(pid, win_id);
    } else {
        serial_printf("[run] pid=%d background\n", pid);
        window_puts(win_id, "[bg] pid ");
        {
            char pb[12]; int pbi = 0, tv = pid;
            char rv[12]; int ri = 0;
            if (tv == 0) pb[pbi++] = '0';
            while (tv > 0 && pbi < 11) { rv[ri++] = '0' + (tv % 10); tv /= 10; }
            while (ri > 0) pb[pbi++] = rv[--ri];
            pb[pbi] = 0;
            window_puts(win_id, pb);
        }
        window_put_char(win_id, '\n');
    }
}

void timekeeping_test_drop(uint32_t n);   // timer interrupts lost on purpose (see on_timer)
static void shell_execute(int win_id, const char* input);

static volatile int gfxsum_pending, gfxsum_y0, gfxsum_y1;
static void gfxsum_report(void) {
    static uint32_t hs[72];
    graphics_block_hashes(hs);
    int cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
    int cr = cursor_rect(&cx0, &cy0, &cx1, &cy1);
    serial_printf("[gfx] sum backend=%s cursor=%d,%d,%d,%d\n", graphics_display() ? "gpu" : "fb",
                  cr ? cx0 : 0, cr ? cy0 : 0, cr ? cx1 : 0, cr ? cy1 : 0);
    for (int b = 0; b < 68; b++) serial_printf("[gfx] blk %d %x\n", b, hs[b]);
    int y1 = gfxsum_y1 > SCREEN_H ? SCREEN_H : gfxsum_y1;
    for (int y = gfxsum_y0; y < y1; y++) {
        uint32_t rh[30];
        graphics_row_hashes(y, rh);
        serial_printf("[gfx] row %d", y);
        for (int c = 0; c < 30; c++) serial_printf(" %x", rh[c]);
        serial_puts("\n");
    }
    serial_puts("[gfx] sum done\n");
}

// smp output: one line to the terminal and to the serial log.
struct smp_out { int win; };
static void smp_out_line(const char* line, void* ud) {
    struct smp_out* o = (struct smp_out*)ud;
    serial_printf("[smp] %s\n", line);
    window_puts(o->win, line);
    window_put_char(o->win, '\n');
}

// Int to string helper
static void put_uint(char* buf, uint32_t val) {
    if (val == 0) { buf[0] = '0'; buf[1] = 0; return; }
    char rev[16];
    int ri = 0;
    while (val > 0) { rev[ri++] = '0' + (val % 10); val /= 10; }
    int i = 0;
    while (ri > 0) { buf[i++] = rev[--ri]; }
    buf[i] = 0;
}

// `ls [path]`: the kanarchy files and the Linux/Windows subsystem root, or one subsystem directory
static void ls_lx(int win_id, const char *path) {
    int err = 0;
    struct lx_node *d = lxfs_resolve(lxfs_root(), path, 1, &err);
    if (!d) { window_puts(win_id, path); window_puts(win_id, ": not found\n"); return; }
    if (d->type != LXN_DIR) {
        char b[24];
        window_puts(win_id, "  "); window_puts(win_id, path); window_puts(win_id, "  (");
        put_uint(b, (uint32_t)d->size); window_puts(win_id, b); window_puts(win_id, " bytes)\n");
        return;
    }
    const char *name;
    for (uint64_t i = 2; lxfs_dir_entry(d, i, &name); i++) {
        struct lx_node *n = lxfs_dir_entry(d, i, &name);
        window_puts(win_id, "  "); window_puts(win_id, name);
        if (n->type == LXN_DIR) window_puts(win_id, "/");
        else if (n->type == LXN_LNK) { window_puts(win_id, " -> "); window_puts(win_id, n->target ? n->target : "?"); }
        else if (n->type == LXN_REG) {
            char b[24];
            window_puts(win_id, "  (");
            put_uint(b, (uint32_t)n->size); window_puts(win_id, b); window_puts(win_id, " bytes)");
        }
        window_puts(win_id, "\n");
    }
}

// ---- system information (shell `neofetch`) -------------------------------------------
// One text block built from live facts (CPU, memory, display backend, network, audio, uptime).

struct sxb { char* p; int n, cap; };
static void sx_s(struct sxb* b, const char* s) { for (; *s && b->n < b->cap - 1; s++) b->p[b->n++] = (*s >= 'A' && *s <= 'Z') ? (char)(*s + 32) : *s; b->p[b->n] = 0; }
static void sx_u(struct sxb* b, uint32_t v) { char t[16]; put_uint(t, v); sx_s(b, t); }
static void sx_pad(struct sxb* b, const char* label) {         // "label    " (9 columns)
    int l = 0;
    while (label[l]) l++;
    sx_s(b, label);
    for (; l < 9; l++) sx_s(b, " ");
}

// CPUID brand string (leaves 0x80000002-4), leading blanks removed; "" when the CPU has none
static void sx_cpu_brand(char* out, int cap) {
    uint32_t r[13];
    uint32_t max;
    out[0] = 0;
    __asm__ volatile("cpuid" : "=a"(max) : "a"(0x80000000u) : "ebx", "ecx", "edx");
    if (max < 0x80000004u) return;
    for (uint32_t i = 0; i < 3; i++)
        __asm__ volatile("cpuid" : "=a"(r[i * 4]), "=b"(r[i * 4 + 1]), "=c"(r[i * 4 + 2]), "=d"(r[i * 4 + 3]) : "a"(0x80000002u + i));
    r[12] = 0;
    const char* s = (const char*)r;
    while (*s == ' ') s++;
    int n = 0;
    while (s[n] && n < cap - 1) { out[n] = s[n]; n++; }
    while (n > 0 && out[n - 1] == ' ') n--;
    out[n] = 0;
}

static void sysinfo_text(char* out, int cap) {
    struct sxb b = { out, 0, cap };
    out[0] = 0;
    sx_s(&b, "kanarchy os - okapi desktop\n");
    sx_s(&b, "---------------------------\n");
    sx_pad(&b, "os");      sx_s(&b, "kanarchy os, build " __DATE__ " " __TIME__ "\n");
    sx_pad(&b, "kernel");  sx_s(&b, "okernel (x86-64, high-half, preemptive, smp)\n");
    char brand[56];
    sx_cpu_brand(brand, sizeof brand);
    sx_pad(&b, "cpu");
    sx_s(&b, brand[0] ? brand : "unknown x86 cpu");
    sx_s(&b, "\n");
    sx_pad(&b, "");
    uint32_t mhz = cpufreq_mhz();
    if (mhz) { sx_u(&b, mhz); sx_s(&b, " mhz, "); }
    sx_u(&b, (uint32_t)smp_ncpu());
    sx_s(&b, smp_ncpu() == 1 ? " cpu, speed x" : " cpus, speed x");
    sx_u(&b, (uint32_t)cpufreq_slow_factor());
    sx_s(&b, "\n");
    sx_pad(&b, "memory");
    {
        uint32_t ht, hu, hp, hl;
        heap_stats(&ht, &hu, &hp, &hl);
        sx_u(&b, pmm_get_total_pages() * 4 / 1024);
        sx_s(&b, " mb ram, heap ");
        sx_u(&b, hu / (1024 * 1024));
        sx_s(&b, " / ");
        sx_u(&b, ht / (1024 * 1024));
        sx_s(&b, " mb used (peak ");
        sx_u(&b, hp / (1024 * 1024));
        sx_s(&b, ")\n");
    }
    sx_pad(&b, "display");
    sx_u(&b, (uint32_t)gfx_w); sx_s(&b, "x"); sx_u(&b, (uint32_t)gfx_h);
    sx_s(&b, ", "); sx_s(&b, graphics_display_name());
    sx_s(&b, "\n");
    sx_pad(&b, "network");
    if (rtw_net_up()) sx_s(&b, "wi-fi (realtek rtl8821c)");
    else if (e1000_present()) sx_s(&b, "intel e1000 ethernet");
    else sx_s(&b, "none");
    {
        uint8_t* ip = net_get_ip();
        if (ip[0] | ip[1] | ip[2] | ip[3]) {
            sx_s(&b, ", ");
            for (int i = 0; i < 4; i++) { if (i) sx_s(&b, "."); sx_u(&b, ip[i]); }
        }
    }
    sx_s(&b, "\n");
    sx_pad(&b, "audio");   sx_s(&b, audio_ready() ? "intel hd audio, running\n" : "none\n");
    sx_pad(&b, "uptime");
    {
        uint32_t sec = tick_count / 100;
        sx_u(&b, sec / 3600); sx_s(&b, "h ");
        sx_u(&b, (sec % 3600) / 60); sx_s(&b, "m ");
        sx_u(&b, sec % 60); sx_s(&b, "s\n");
    }
}

static int create_terminal(void) {
    if (term_count >= MAX_TERMINALS) return -1;
    int x = 80 + (term_count % 4) * 80;
    int y = 60 + (term_count % 4) * 60;
    int win_id = window_create("terminal", x, y, 900, 650);
    window_set_close_button(win_id, 1);
    window_set_minimize_button(win_id, 1);
    window_set_terminal(win_id, 1);
    term_wins[term_count] = win_id;
    term_lens[term_count] = 0;
    // the k: root (node 0) — the same state the boot terminal's zero-init
    // gives it. SHELL_SYS_ROOT (-1) made shell_prompt skip the path part
    // ("kanarchy>" instead of "kanarchy k:>") and left the shell's cwd
    // somewhere the boot shell never was.
    term_cwds[term_count] = 0;
    term_bufs[term_count][0] = 0;
    term_count++;
    return win_id;
}

static int find_term_idx(int win_id);

// Dock click: terminal/browser/files launch if absent, otherwise restore and
// focus the existing window. This is the only launcher surface on the desktop.
static void desktop_launch_app(int app) {
    if (app == TB_APP_TERM) {
        int pick = -1;
        if (active_term_idx >= 0 && active_term_idx < term_count) {
            struct window* w = window_get(term_wins[active_term_idx]);
            if (w && w->visible) pick = active_term_idx;
        }
        if (pick < 0) {
            for (int i = 0; i < term_count; i++) {
                struct window* w = window_get(term_wins[i]);
                if (w && w->visible) { pick = i; break; }
            }
        }
        if (pick >= 0) {
            window_restore(term_wins[pick]);
            window_set_focus(term_wins[pick]);
            active_term_idx = pick;
        } else {
            // New terminal through the dock: focus it AND draw the prompt —
            // the `terminal` shell command path does both, and without the
            // prompt the fresh window looked dead ("kanarchy k:>" missing).
            int nw = create_terminal();
            active_term_idx = term_count - 1;
            if (nw >= 0) {
                window_set_focus(nw);
                shell_prompt(nw);
            }
        }
    } else if (app == TB_APP_WEB) {
        if (okai_window_count() > 0) {
            struct okai* k = okai_get(0);
            if (k) { window_restore(k->win_id); window_set_focus(k->win_id); }
        } else {
            okai_open(OKAI_HOME_URL);
        }
    } else if (app == TB_APP_FILES) {
        fileman_open();
    }
}

static void shell_prompt(int win_id) {
    window_set_text_color(win_id, 12, 0); // Anarchy red on black
    if (recovery_mode) {
        window_puts(win_id, "recovery# ");
    } else {
        int ti = find_term_idx(win_id);
        int cwd = ti >= 0 ? term_cwds[ti] : SHELL_SYS_ROOT;
        window_puts(win_id, "kanarchy");
        if (cwd >= 0) {
            char path[FS_PATH_MAX];
            if (fs_path_of(cwd, path, sizeof path) > 0) {
                window_put_char(win_id, ' ');
                window_puts(win_id, path);
            }
        }
        window_puts(win_id, "> ");
    }
    window_set_text_color(win_id, 15, 0); // Back to white on black
}

static int find_term_idx(int win_id) {
    for (int i = 0; i < term_count; i++) {
        if (term_wins[i] == win_id) return i;
    }
    return -1;
}

static void destroy_terminal(int idx) {
    if (idx < 0 || idx >= term_count) return;
    // Any terminal can close, including idx 0 (closing the last one leaves
    // a bare desktop — Ctrl+Alt+T reopens from anywhere). Callers refocus
    // only when terminals remain (see exit + title-X paths).

    window_destroy(term_wins[idx]);

    // Shift remaining terminals down
    for (int i = idx; i < term_count - 1; i++) {
        term_wins[i] = term_wins[i + 1];
        term_lens[i] = term_lens[i + 1];
        term_cwds[i] = term_cwds[i + 1];
        for (int j = 0; j < 256; j++) term_bufs[i][j] = term_bufs[i + 1][j];
    }
    term_count--;

    // Fix active index
    if (active_term_idx >= term_count) active_term_idx = term_count - 1;
}

static int shell_cwd_of(int win_id) {
    int ti = find_term_idx(win_id);
    return ti >= 0 ? term_cwds[ti] : SHELL_SYS_ROOT;
}

// Join a relative path onto a VFS directory, producing "/k:dir:rel".
static int shell_join_vfs(int dir, const char* rel, char* out, int cap) {
    int n = fs_path_of(dir, out, cap);
    if (n <= 0) return 0;
    while (*rel == ':' || *rel == '/') rel++;
    if (out[n - 1] != ':') {
        if (n + 1 >= cap) return 0;
        out[n++] = ':';
    }
    while (*rel) {
        if (n + 1 >= cap) return 0;
        out[n++] = *rel++;
    }
    out[n] = 0;
    return 1;
}

// Resolve a shell path to the VFS. Returns 1 and writes an absolute "/k..."
// path when the argument names something in the KAnarchy tree, 0 when it is a
// legacy subsystem path (ls /bin and friends still work).
static int shell_vfs_path(int win_id, const char* arg, char* out, int cap) {
    if (!arg || !arg[0]) return 0;
    if (arg[0] == '/') {
        if (arg[1] == 0) return 0;                 // "/" is the system root
        if (arg[1] == 'k' && (arg[2] == 0 || arg[2] == ':' || arg[2] == '/')) {
            int i = 0;
            while (arg[i] && i + 1 < cap) { out[i] = arg[i]; i++; }
            out[i] = 0;
            return 1;
        }
        return 0;
    }
    int cwd = shell_cwd_of(win_id);
    if (cwd >= 0) return shell_join_vfs(cwd, arg, out, cap);
    if (arg[0] == 'k' && (arg[1] == 0 || arg[1] == ':')) {
        int i = 0;
        out[i++] = '/';
        const char* p = arg;
        while (*p && i + 1 < cap) out[i++] = *p++;
        out[i] = 0;
        return 1;
    }
    return 0;
}

static void shell_put_uint(int win_id, unsigned v) {
    char b[12];
    int i = 0;
    if (v == 0) b[i++] = '0';
    else {
        char rev[12];
        int r = 0;
        while (v > 0) { rev[r++] = (char)('0' + v % 10); v /= 10; }
        while (r > 0) b[i++] = rev[--r];
    }
    b[i] = 0;
    window_puts(win_id, b);
}

struct shell_vfs_ent {
    int id;
    int type;
    int size;
    char name[FS_MAX_NAME];
};

static int shell_path_cmp(const struct shell_vfs_ent* a, const struct shell_vfs_ent* b) {
    if (a->type != b->type) return a->type == FS_DIR ? -1 : 1;
    return strcmp(a->name, b->name);
}

// Recursive VFS listing with the canonical /k:... path on every line.
static int ls_vfs_tree(int win_id, int dir, int depth) {
    struct shell_vfs_ent e[FS_MAX_FILES];
    int n = 0;
    int cap = fs_capacity();
    for (int id = 0; id < cap && n < FS_MAX_FILES; id++) {
        struct fs_node* nd = fs_node_at(id);
        if (!nd || !nd->used || id == 0 || nd->parent != dir) continue;
        e[n].id = id;
        e[n].type = nd->type;
        e[n].size = nd->size;
        int i = 0;
        while (nd->name[i] && i + 1 < FS_MAX_NAME) { e[n].name[i] = nd->name[i]; i++; }
        e[n].name[i] = 0;
        n++;
    }
    // Folders first, then alphabetical — the tree reads like a tree.
    for (int i = 1; i < n; i++) {
        struct shell_vfs_ent key = e[i];
        int j = i - 1;
        while (j >= 0 && shell_path_cmp(&e[j], &key) > 0) { e[j + 1] = e[j]; j--; }
        e[j + 1] = key;
    }
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < depth; k++) window_puts(win_id, "  ");
        char path[FS_PATH_MAX];
        if (fs_path_of(e[i].id, path, sizeof path) <= 0) continue;
        window_puts(win_id, path);
        if (e[i].type == FS_FILE) {
            window_puts(win_id, "  (");
            shell_put_uint(win_id, (unsigned)e[i].size);
            window_puts(win_id, " bytes)");
        }
        window_put_char(win_id, '\n');
        if (e[i].type == FS_DIR && depth < 20) ls_vfs_tree(win_id, e[i].id, depth + 1);
    }
    return n;
}

static void shell_cd(int win_id, const char* args) {
    int ti = find_term_idx(win_id);
    if (ti < 0) return;
    int cwd = term_cwds[ti];
    int target = cwd;
    char path[FS_PATH_MAX];

    if (!args[0] || str_eq(args, "~")) {
        target = 0;                                  // home is the /k tree
    } else if (str_eq(args, "/")) {
        target = SHELL_SYS_ROOT;
    } else if (str_eq(args, "..")) {
        if (cwd < 0) {
            window_puts(win_id, "cd: already at /\n");
            return;
        }
        if (cwd == 0) target = SHELL_SYS_ROOT;
        else {
            struct fs_node* nd = fs_node_at(cwd);
            target = (nd && nd->parent >= 0) ? nd->parent : 0;
        }
    } else if (str_eq(args, ".")) {
        target = cwd;
    } else {
        if (shell_vfs_path(win_id, args, path, sizeof path)) {
            int id = fs_resolve(path, 0);
            struct fs_node* nd = id >= 0 ? fs_node_at(id) : 0;
            if (!nd || nd->type != FS_DIR) {
                window_puts(win_id, "cd: not a folder: ");
                window_puts(win_id, args);
                window_put_char(win_id, '\n');
                return;
            }
            target = id;
        } else if (cwd < 0 && args[0] != '/') {
            window_puts(win_id, "cd: use /k or cd /k first\n");
            return;
        } else {
            window_puts(win_id, "cd: only /k is navigable\n");
            return;
        }
    }

    term_cwds[ti] = target;
    if (target < 0) {
        window_puts(win_id, "cwd: /\n");
        serial_puts("[sh] cd /\n");
    } else {
        if (fs_path_of(target, path, sizeof path) <= 0) path[0] = 0;
        window_puts(win_id, "cwd: ");
        window_puts(win_id, path);
        window_put_char(win_id, '\n');
        serial_puts("[sh] cd ");
        serial_puts(path);
        serial_putchar('\n');
    }
}

static void shell_execute(int win_id, const char* input) {
    while (*input == ' ') input++;
    if (*input == 0) return;

    char cmd_buf[32];
    int cmd_len = 0;
    while (input[cmd_len] && input[cmd_len] != ' ') cmd_len++;
    if (cmd_len > 31) cmd_len = 31;
    for (int i = 0; i < cmd_len; i++) cmd_buf[i] = input[i];
    cmd_buf[cmd_len] = 0;

    serial_puts("[sh] exec: ");
    serial_puts(cmd_buf);
    serial_putchar('\n');

    const char* args = input + cmd_len;
    while (*args == ' ') args++;

    if (recovery_mode) {
        if (recovery_command(win_id, cmd_buf, *args ? args : 0)) return;
        if (str_eq(cmd_buf, "help")) {
            recovery_help(win_id);
            window_puts(win_id, "clear  mem  run  reboot  shutdown\n");
            return;
        }
        // only what `help` lists: okai, games etc. do not exist here
        if (!str_eq(cmd_buf, "clear") && !str_eq(cmd_buf, "mem") && !str_eq(cmd_buf, "run") &&
            !str_eq(cmd_buf, "reboot") && !str_eq(cmd_buf, "shutdown")) {
            window_puts(win_id, cmd_buf);
            window_puts(win_id, ": not found\n");
            serial_puts("[recovery] not found\n");
            return;
        }
    }

    if (str_eq(cmd_buf, "help")) {
        // Everyday commands only; networking utils and half-done tools
        // live behind `help --a` so a casual user isn't offered them.
        int adv = str_eq(args, "--a") || str_eq(args, "-a");
        window_puts(win_id, adv ? "commands (advanced):\n" : "commands:\n");
        window_puts(win_id, "  help      - show this\n");
        window_puts(win_id, "  clear     - clear terminal\n");
        window_puts(win_id, "  echo      - print text\n");
        window_puts(win_id, "  mem       - memory info\n");
        window_puts(win_id, "  uptime    - system uptime\n");
        window_puts(win_id, "  about     - about kanarchy\n");
        window_puts(win_id, "  neofetch  - system info\n");
        window_puts(win_id, "  terminal  - open new terminal\n");
        window_puts(win_id, "  exit      - close this terminal\n");
        window_puts(win_id, "  okai      - web browser [url]\n");
        window_puts(win_id, "  wifigui   - wi-fi window (scan, connect)\n");
        window_puts(win_id, "  game      - kanarchy wheels (game | game 1 | game file)\n");
        window_puts(win_id, "  play      - play a webm url; stopplay stops it\n");
        window_puts(win_id, "  ls        - list /k; ls <folder> lists a subtree\n");
        window_puts(win_id, "  cd        - move around /k; cd / returns to the system root\n");
        window_puts(win_id, "  mkdir     - make a folder: mkdir /k:name\n");
        window_puts(win_id, "  mkfile    - make a file: mkfile /k:name [text]\n");
        window_puts(win_id, "  files     - open the file manager\n");
        window_puts(win_id, "  edit      - text editor: edit file\n");
        window_puts(win_id, "  open      - open a file in the editor\n");
        window_puts(win_id, "  save      - force one file to disk\n");
        window_puts(win_id, "  ps        - list processes\n");
        window_puts(win_id, "  run       - run a kanarchy elf program [&]\n");
        window_puts(win_id, "  lx        - run a linux or windows program [&]; lx trace on|off\n");
        window_puts(win_id, "  deltarune - launch DELTARUNE\n");
        window_puts(win_id, "  reboot    - reboot system\n");
        window_puts(win_id, "  shutdown  - power off\n");
        if (adv) {
            window_puts(win_id, "  wifi      - wi-fi adapter: start | scan | list |\n");
            window_puts(win_id, "              connect name [pass] | disconnect |\n");
            window_puts(win_id, "              status | log | ch n\n");
            window_puts(win_id, "  wifigui demo - wi-fi window, simulated adapter\n");
            window_puts(win_id, "  dhcp      - ask the router for an address\n");
            window_puts(win_id, "  ipconfig  - address, mask, gateway, dns\n");
            window_puts(win_id, "  ip        - show ip address\n");
            window_puts(win_id, "  ping      - ping gateway\n");
            window_puts(win_id, "  resolve   - dns lookup\n");
            window_puts(win_id, "  doh       - dns over https on|off\n");
            window_puts(win_id, "  bw desync - anti-dpi tcp desync: on|off|tspu|split|seqovl|<methods>\n");
            window_puts(win_id, "  nettrace  - per-packet serial trace on|off\n");
            window_puts(win_id, "  fetchdump - dump youtubei/jnn/googlevideo request bodies to serial on|off\n");
            window_puts(win_id, "  netdrop n - drop 1-in-n tcp pkts (test)\n");
            window_puts(win_id, "  usb       - usb controller and devices\n");
            window_puts(win_id, "  touchpad  - i2c touchpad status\n");
            window_puts(win_id, "  cpu       - core clock, speed factor; cpu slow n|auto\n");
            window_puts(win_id, "  smp       - cpus; smp test runs the job selftest\n");
            window_puts(win_id, "  simd      - sse2 selftest\n");
            window_puts(win_id, "  gpu       - display hardware report\n");
            window_puts(win_id, "  audio     - sound card report\n");
            window_puts(win_id, "  beep      - test tone: beep [hz] [ms]\n");
            window_puts(win_id, "  disk      - disk + persistent fs status\n");
            window_puts(win_id, "  prof      - on|off: per-second cycle profile\n");
            window_puts(win_id, "  jit       - js jit on|off|eager|n\n");
            window_puts(win_id, "  gcpar     - js gc on every cpu on|off\n");
            window_puts(win_id, "  damage    - page repaint on|off|check\n");
            window_puts(win_id, "  progress  - video during render on|off\n");
            window_puts(win_id, "  vp9par    - vp9 multi-cpu decode on|off\n");
            window_puts(win_id, "  vidfps    - video frame-rate counter\n");
            window_puts(win_id, "  gfxcheck  - framebuffer vs backbuffer check\n");
            window_puts(win_id, "  gfxsum    - hash the backbuffer bands\n");
            window_puts(win_id, "  memtouch  - first-write page cost: memtouch [mb]\n");
            window_puts(win_id, "  tickdrop  - lose timer interrupts (test)\n");
            window_puts(win_id, "  audiorate - sound card speed; audiotest, audiotrace\n");
            window_puts(win_id, "  locktest  - spinlock/mutex selftest\n");
        } else {
            window_puts(win_id, "  help --a  - show advanced commands\n");
        }
    }
    else if (str_eq(cmd_buf, "ping")) {
        uint8_t* gw = net_get_gateway();
        window_puts(win_id, "pinging gateway ");
        char ip_buf[16];
        int idx = 0;
        for (int i = 0; i < 4; i++) {
            uint8_t v = gw[i];
            if (v >= 100) { ip_buf[idx++] = '0' + v/100; v %= 100; }
            if (v >= 10) { ip_buf[idx++] = '0' + v/10; v %= 10; }
            ip_buf[idx++] = '0' + v;
            if (i < 3) ip_buf[idx++] = '.';
        }
        ip_buf[idx] = 0;
        window_puts(win_id, ip_buf);
        window_puts(win_id, "...\n");
        icmp_send_ping(gw, 0x1234, 1);
    }
    else if (str_eq(cmd_buf, "ip")) {
        uint8_t* ip = net_get_ip();
        window_puts(win_id, "ip: ");
        char ip_buf[16];
        int idx = 0;
        for (int i = 0; i < 4; i++) {
            uint8_t v = ip[i];
            if (v >= 100) { ip_buf[idx++] = '0' + v/100; v %= 100; }
            if (v >= 10) { ip_buf[idx++] = '0' + v/10; v %= 10; }
            ip_buf[idx++] = '0' + v;
            if (i < 3) ip_buf[idx++] = '.';
        }
        ip_buf[idx] = 0;
        window_puts(win_id, ip_buf);
        window_puts(win_id, "\n");
    }
    else if (str_eq(cmd_buf, "vp9par")) {
        // VP9 tile columns and loop filter on several CPUs (needs -smp 3 or more); `vp9par off` / `vp9par on`
        if (str_eq(args, "off")) meng_set_parallel(0);
        else if (str_eq(args, "on")) meng_set_parallel(1);
        window_puts(win_id, meng_get_parallel() ? "vp9 multi-cpu decode: on\n" : "vp9 multi-cpu decode: off\n");
    }
    else if (str_eq(cmd_buf, "vidfps")) {
        // Frame-rate counter on video corners (dec = frames the decoder handed over, scr = frames that reached the screen); also logged as [vidfps]
        okai_vidfps_set(!okai_vidfps_get());
        window_puts(win_id, okai_vidfps_get() ? "video fps counter on.\n" : "video fps counter off.\n");
    }
    else if (str_eq(cmd_buf, "nettrace")) {
        // Per-packet serial tracing (frames, TCP segments) on/off
        net_trace = !net_trace;
        window_puts(win_id, net_trace ? "packet tracing on (serial).\n" : "packet tracing off.\n");
    }
    else if (str_eq(cmd_buf, "fetchdump")) {
        // Dump bodies of youtubei/jnn/googlevideo requests+responses to serial (attestation debugging)
        extern int okai_fdbg;
        okai_fdbg = !okai_fdbg;
        window_puts(win_id, okai_fdbg ? "fetchdump on.\n" : "fetchdump off.\n");
    }
    else if (str_eq(cmd_buf, "netdrop")) {
        // Test hook: drop every Nth received TCP packet (netdrop 0 = off)
        int n = 0;
        for (int i = 0; args[i] >= '0' && args[i] <= '9'; i++) {
            n = n * 10 + (args[i] - '0');
        }
        net_set_drop_rate(n);
        if (n > 0) {
            window_puts(win_id, "dropping 1 in ");
            char buf[8];
            put_uint(buf, (uint32_t)n);
            window_puts(win_id, buf);
            window_puts(win_id, " packets.\n");
        } else {
            window_puts(win_id, "packet drop disabled.\n");
        }
    }
    else if (str_eq(cmd_buf, "resolve")) {
        if (args[0] == 0) {
            window_puts(win_id, "usage: resolve <hostname>\n");
        } else {
            window_puts(win_id, "resolving ");
            window_puts(win_id, args);
            window_puts(win_id, "...\n");
            dns_resolve(args);
        }
    }
    else if (str_eq(cmd_buf, "audiorate")) {
        // `audiorate` prints the sound card's measured speed against real time; `audiorate 118` pretends it is 18% fast (tests the
        // correction: the sound is stretched, the media clock follows); `audiorate 0` measures again
        if (args[0]) {
            uint32_t n = 0;
            for (const char* a = args; *a >= '0' && *a <= '9'; a++) n = n * 10 + (uint32_t)(*a - '0');
            audio_rate_force(n);
        }
        uint32_t r = audio_rate_q16();
        char t[64];
        int k = 0;
        const char* pre = "the card runs at ";
        while (*pre) t[k++] = *pre++;
        t[k++] = (char)('0' + (r >> 16) % 10); t[k++] = '.';
        t[k++] = (char)('0' + ((r & 0xFFFF) * 10 >> 16)); t[k++] = (char)('0' + ((r & 0xFFFF) * 100 / 65536) % 10); t[k++] = (char)('0' + ((r & 0xFFFF) * 1000 / 65536) % 10);
        const char* post = " x real time\n";
        while (*post) t[k++] = *post++;
        t[k] = 0;
        window_puts(win_id, t);
    }
    else if (str_eq(cmd_buf, "jit")) {
        // `jit on` (tiered: hot functions are compiled to machine code), `jit off`, `jit eager` (everything at its first call), `jit N` (calls before a function is compiled)
        extern void ojs_jit_set_mode(int), ojs_jit_set_threshold(uint32_t), ojs_jit_report(char*, int);
        if (str_eq(args, "on")) ojs_jit_set_mode(1);
        else if (str_eq(args, "off")) ojs_jit_set_mode(0);
        else if (str_eq(args, "eager")) ojs_jit_set_mode(2);
        else if (args[0] >= '0' && args[0] <= '9') { uint32_t n = 0; for (const char* a = args; *a >= '0' && *a <= '9'; a++) n = n * 10 + (uint32_t)(*a - '0'); ojs_jit_set_threshold(n); }
        char t[256];
        ojs_jit_report(t, sizeof t);
        serial_printf("[jit] %s\n", t);
        window_puts(win_id, t);
    }
    else if (str_eq(cmd_buf, "gcpar")) {
        // `gcpar off` marks the page JS heap on one CPU only, `gcpar on` (default) on every CPU: [js-gc] lines in the serial log show the pause
        wjs_sys_parallel_gc(!str_eq(args, "off"));
        window_puts(win_id, str_eq(args, "off") ? "JS garbage collection: one CPU\n" : "JS garbage collection: all CPUs\n");
    }
    else if (str_eq(cmd_buf, "damage")) {
        // `damage off` repaints whole pages every time, `damage check` compares every damage-based repaint with a full paint
        // ([paint] MISMATCH in the serial log), `damage on` is the default
        wpaint_inc_enabled = !str_eq(args, "off");
        wdoc_paint_check = str_eq(args, "check");
        window_puts(win_id, str_eq(args, "off") ? "damage-based repaint off\n" : str_eq(args, "check") ? "damage-based repaint on, checked against full paints\n" : "damage-based repaint on\n");
    }
    else if (str_eq(cmd_buf, "jstrace")) {
        // `jstrace on` logs every exception thrown in page realms to the serial log (message + stack), `jstrace 2` adds the
        // raw value; `jsmiss on` logs every failed property lookup (which browser API a page probed and did not find)
        extern void (*ojs_trace_sink)(const char* s);
        extern int ojs_trace_throw_on, ojs_trace_miss_on;
        ojs_trace_sink = serial_puts;
        if (str_eq(args, "off")) ojs_trace_throw_on = 0;
        else if (str_eq(args, "3")) ojs_trace_throw_on = 3;
        else ojs_trace_throw_on = args[0] == '2' ? 2 : 1;
        window_puts(win_id, ojs_trace_throw_on ? "JS throw trace on (serial)\n" : "JS throw trace off\n");
    }
    else if (str_eq(cmd_buf, "jsmiss")) {
        extern void (*ojs_trace_sink)(const char* s);
        extern int ojs_trace_throw_on, ojs_trace_miss_on;
        ojs_trace_sink = serial_puts;
        if (str_eq(args, "off")) ojs_trace_miss_on = 0;
        else ojs_trace_miss_on = args[0] == '2' ? 2 : 1;
        window_puts(win_id, ojs_trace_miss_on ? "JS miss trace on (serial)\n" : "JS miss trace off\n");
    }
    else if (str_eq(cmd_buf, "progress")) {
        // `progress off` / `progress on`: whether style, layout and paint passes keep the video going (okai.c render_progress); for A/B tests
        okai_set_render_progress(!str_eq(args, "off"));
        window_puts(win_id, str_eq(args, "off") ? "render progress hook off\n" : "render progress hook on\n");
    }
    else if (str_eq(cmd_buf, "audiotest")) {
        // for audio experiments: no speed correction, and the card position is traced once 8 s of sound have played
        audio_rate_force(100);
        audio_trace(1);
        window_puts(win_id, "audio test armed\n");
    }
    else if (str_eq(cmd_buf, "audiotrace")) {
        // `audiotrace` records the sound card's position at 400 timer ticks; `audiotrace dump` prints it to the serial log
        if (str_eq(args, "dump")) { audio_trace(0); window_puts(win_id, "trace printed to the serial log\n"); }
        else { audio_trace(1); window_puts(win_id, "recording 400 ticks; run `audiotrace dump` after ~5 s\n"); }
    }
    else if (str_eq(cmd_buf, "tickdrop")) {
        uint32_t n = 0;
        for (const char* a = args; *a >= '0' && *a <= '9'; a++) n = n * 10 + (uint32_t)(*a - '0');
        timekeeping_test_drop(n);
        window_puts(win_id, n ? "losing timer interrupts (test)\n" : "timer interrupts normal\n");
    }
    else if (str_eq(cmd_buf, "memtouch")) {
        // How much does the FIRST write to a page of RAM cost? (a hypervisor backs guest memory lazily: one trap per 4 KB page)
        int mb = args[0] ? 0 : 32;
        for (const char* a = args; *a >= '0' && *a <= '9'; a++) mb = mb * 10 + (*a - '0');
        if (mb < 1) mb = 1;
        if (mb > 256) mb = 256;
        uint8_t* p = (uint8_t*)kmalloc((size_t)mb << 20);
        if (!p) { window_puts(win_id, "out of memory\n"); }
        else {
            uint32_t mhz = cpufreq_tsc_mhz();
            uint64_t t0 = rdtsc_now();
            for (size_t i = 0; i < ((size_t)mb << 20); i += 4096) p[i] = 1;      // first touch of every page
            uint64_t t1 = rdtsc_now();
            for (size_t i = 0; i < ((size_t)mb << 20); i += 4096) p[i] = 2;      // second write
            uint64_t t2 = rdtsc_now();
            uint32_t pages = (uint32_t)(((size_t)mb << 20) >> 12);
            serial_printf("[memtouch] %u MB: first touch %u cycles/page (%u us), second %u cycles/page\n", mb,
                          (uint32_t)((t1 - t0) / pages), mhz ? (uint32_t)((t1 - t0) / pages / mhz) : 0, (uint32_t)((t2 - t1) / pages));
            kfree(p);
            window_puts(win_id, "see the serial log: [memtouch]\n");
        }
    }
    else if (str_eq(cmd_buf, "hosts")) {
        if (str_eq(args, "")) {
            char st[512];
            hosts_status(st, sizeof st);
            window_puts(win_id, st);
        } else if (str_eq(args, "clear")) {
            hosts_clear();
            window_puts(win_id, "cleared\n");
        } else if (args[0] == 'a' && args[1] == 'd' && args[2] == 'd' && args[3] == ' ' && args[4]) {
            char* name = (char*)(args + 4);
            char* ipp = name;
            while (*ipp && *ipp != ' ') ipp++;
            int ok = 0;
            if (*ipp) {
                *ipp = 0; ipp++;
                while (*ipp == ' ') ipp++;
                ok = *name && *ipp && hosts_set(name, ipp);
            }
            window_puts(win_id, ok ? "added\n" : "usage: hosts add <name> <a.b.c.d>\n");
        } else if (args[0] == 'd' && args[1] == 'e' && args[2] == 'l' && args[3] == ' ' && args[4]) {
            window_puts(win_id, hosts_set(args + 4, 0) ? "removed\n" : "no such entry\n");
        } else {
            window_puts(win_id, "usage: hosts [add <name> <a.b.c.d>|del <name>|clear]\n");
        }
    }
    else if (str_eq(cmd_buf, "doh")) {
        if (str_eq(args, "on")) dns_doh_set(1);
        else if (str_eq(args, "off")) dns_doh_set(0);
        char st[96];
        int n = dns_doh_status(st, sizeof st);
        window_puts(win_id, st);
        window_puts(win_id, n ? " (answers received: " : " (no answers received yet");
        if (n) { char d[12]; int k = 0, v = n; char t[12]; int tl = 0; while (v) { t[tl++] = (char)('0' + v % 10); v /= 10; } while (tl) d[k++] = t[--tl]; d[k] = 0; window_puts(win_id, d); }
        window_puts(win_id, ")\n");
    }
    else if (str_eq(cmd_buf, "okai")) {
        // One browser window: reuse it and open the URL as a new tab; with no
        // argument, open the internal homepage.
        const char* target = args[0] ? args : OKAI_HOME_URL;
        if (okai_window_count() > 0) {
            okai_new_tab(0, target);
            window_set_focus(okai_get(0)->win_id);
            window_puts(win_id, "new tab: ");
            window_puts(win_id, target);
            window_put_char(win_id, '\n');
        } else {
            int ok = okai_open(target);
            if (ok >= 0) {
                window_puts(win_id, "opened: ");
                window_puts(win_id, target);
                window_put_char(win_id, '\n');
            } else {
                window_puts(win_id, "cannot open okai.\n");
            }
        }
    }
    else if (str_eq(cmd_buf, "edit")) {
        if (args[0] == 0) {
            window_puts(win_id, "usage: edit <filename>\n");
            window_puts(win_id, "example: edit readme.txt\n");
        } else {
            char ep[FS_PATH_MAX];
            const char* target = args;
            if (shell_vfs_path(win_id, args, ep, sizeof ep)) target = ep;
            int ed = editor_open(target);
            if (ed >= 0) {
                window_puts(win_id, "opened editor: ");
                window_puts(win_id, target);
                window_put_char(win_id, '\n');
            } else {
                window_puts(win_id, "cannot open editor.\n");
            }
        }
    }
    else if (str_eq(cmd_buf, "ls")) {
        int cwd = shell_cwd_of(win_id);
        char path[FS_PATH_MAX];
        if (!args[0]) {
            if (cwd < 0) {
                // The system root stays uncluttered: only the KAnarchy tree.
                window_puts(win_id, "/k\n");
            } else {
                if (fs_path_of(cwd, path, sizeof path) <= 0) path[0] = 0;
                window_puts(win_id, path);
                window_put_char(win_id, '\n');
                if (!ls_vfs_tree(win_id, cwd, 0)) window_puts(win_id, "(empty)\n");
            }
        } else if (str_eq(args, "/")) {
            window_puts(win_id, "/k\n");
        } else if (str_eq(args, ".") && cwd >= 0) {
            if (fs_path_of(cwd, path, sizeof path) <= 0) path[0] = 0;
            window_puts(win_id, path);
            window_put_char(win_id, '\n');
            if (!ls_vfs_tree(win_id, cwd, 0)) window_puts(win_id, "(empty)\n");
        } else if (str_eq(args, "..") && cwd >= 0) {
            int up = cwd == 0 ? -1 : (fs_node_at(cwd) ? fs_node_at(cwd)->parent : -1);
            if (up < 0) window_puts(win_id, "/k\n");
            else {
                if (fs_path_of(up, path, sizeof path) <= 0) path[0] = 0;
                window_puts(win_id, path);
                window_put_char(win_id, '\n');
                if (!ls_vfs_tree(win_id, up, 0)) window_puts(win_id, "(empty)\n");
            }
        } else if (shell_vfs_path(win_id, args, path, sizeof path)) {
            int id = fs_resolve(path, 0);
            struct fs_node* nd = id >= 0 ? fs_node_at(id) : 0;
            if (!nd) {
                window_puts(win_id, "ls: not found: ");
                window_puts(win_id, path);
                window_put_char(win_id, '\n');
            } else if (nd->type == FS_DIR) {
                window_puts(win_id, path);
                window_put_char(win_id, '\n');
                if (!ls_vfs_tree(win_id, id, 0)) window_puts(win_id, "(empty)\n");
            } else {
                window_puts(win_id, path);
                window_puts(win_id, "  (");
                shell_put_uint(win_id, (unsigned)nd->size);
                window_puts(win_id, " bytes)\n");
            }
        } else {
            // Explicit legacy paths still list the Linux/Windows subsystem.
            ls_lx(win_id, args);
        }
    }
    else if (str_eq(cmd_buf, "cd")) {
        shell_cd(win_id, args);
    }
    else if (str_eq(cmd_buf, "mkdir")) {
        char path[FS_PATH_MAX];
        if (!args[0]) {
            window_puts(win_id, "usage: mkdir /k:name  (or /k:a:b)\n");
        } else if (!shell_vfs_path(win_id, args, path, sizeof path)) {
            // Convenience from the system root: mkdir name means /k:name.
            if (shell_cwd_of(win_id) < 0 && args[0] != '/') {
                int i = 0;
                const char* pfx = "/k:";
                while (pfx[i]) { path[i] = pfx[i]; i++; }
                const char* p = args;
                while (*p && i + 1 < (int)sizeof path) path[i++] = *p++;
                path[i] = 0;
            } else {
                window_puts(win_id, "mkdir: only /k is writable\n");
                return;
            }
        }
        int r = fs_mkdir(path);
        int id = fs_resolve(path, 0);
        if (id >= 0 && fs_path_of(id, path, sizeof path) <= 0) path[0] = 0;
        window_puts(win_id, r > 0 ? "created: " : r == 0 ? "exists: " : "cannot create: ");
        window_puts(win_id, path);
        window_put_char(win_id, '\n');
        serial_puts("[sh] mkdir ");
        serial_puts(path);
        serial_putchar('\n');
    }
    else if (str_eq(cmd_buf, "mkfile")) {
        char path[FS_PATH_MAX];
        int pi = 0;
        while (args[pi] && args[pi] != ' ' && pi + 1 < (int)sizeof path) { path[pi] = args[pi]; pi++; }
        path[pi] = 0;
        if (!path[0]) {
            window_puts(win_id, "usage: mkfile /k:name [text]\n");
            return;
        }
        char abs[FS_PATH_MAX];
        int vfs = shell_vfs_path(win_id, path, abs, sizeof abs);
        if (!vfs) {
            if (shell_cwd_of(win_id) < 0 && path[0] != '/') {
                int i = 0;
                const char* pfx = "/k:";
                while (pfx[i]) { abs[i] = pfx[i]; i++; }
                const char* p = path;
                while (*p && i + 1 < (int)sizeof abs) abs[i++] = *p++;
                abs[i] = 0;
                vfs = 1;
            }
        }
        if (!vfs) {
            window_puts(win_id, "mkfile: only /k is writable\n");
            return;
        }
        int id = fs_resolve(abs, 0);
        if (id >= 0) {
            struct fs_node* nd = fs_node_at(id);
            if (nd && nd->type == FS_DIR) {
                window_puts(win_id, "mkfile: is a folder: ");
                window_puts(win_id, abs);
                window_put_char(win_id, '\n');
            } else {
                window_puts(win_id, "exists: ");
                window_puts(win_id, abs);
                window_put_char(win_id, '\n');
            }
            return;
        }
        const char* txt = args + pi;
        while (*txt == ' ') txt++;
        int tl = (int)strlen(txt);
        if (tl >= 2 && txt[0] == '"' && txt[tl - 1] == '"') { txt++; tl -= 2; }
        static char body[FS_MAX_SIZE + 1];
        int bl = 0;
        while (bl < tl && bl < FS_MAX_SIZE) { body[bl] = txt[bl]; bl++; }
        if (bl > 0 && bl < FS_MAX_SIZE) body[bl++] = '\n';
        int wr = fs_write(abs, (const uint8_t*)body, bl);
        if (wr < 0) {
            window_puts(win_id, "mkfile: cannot create: ");
            window_puts(win_id, abs);
            window_put_char(win_id, '\n');
            return;
        }
        if (fs_path_of(fs_resolve(abs, 0), abs, sizeof abs) <= 0) abs[0] = 0;
        window_puts(win_id, "created: ");
        window_puts(win_id, abs);
        window_puts(win_id, "  (");
        shell_put_uint(win_id, (unsigned)bl);
        window_puts(win_id, " bytes)\n");
        serial_puts("[sh] mkfile ");
        serial_puts(abs);
        serial_putchar('\n');
    }
    else if (str_eq(cmd_buf, "files")) {
        fileman_open();
    }
    else if (str_eq(cmd_buf, "open")) {
        if (args[0] == 0) {
            window_puts(win_id, "usage: open <filename>\n");
        } else {
            char op[FS_PATH_MAX];
            const char* target = args;
            if (shell_vfs_path(win_id, args, op, sizeof op)) target = op;
            if (!fs_exists(target)) {
                window_puts(win_id, "file not found: ");
                window_puts(win_id, target);
                window_put_char(win_id, '\n');
            } else {
                int ed = editor_open(target);
                if (ed >= 0) {
                    window_puts(win_id, "opened: ");
                    window_puts(win_id, target);
                    window_put_char(win_id, '\n');
                } else {
                    window_puts(win_id, "cannot open editor.\n");
                }
            }
        }
    }
    else if (str_eq(cmd_buf, "disk")) {
        // Disk + persistent-FS diagnostics: presence, mount, table.
        serial_puts("[sh] disk status\n");
        if (!ata_present()) {
            window_puts(win_id, "disk: no ata disk (vfs only)\n");
        } else {
            window_puts(win_id, "disk: ata present, ");
            window_puts(win_id, pfs_mounted() ? "pfs mounted\n" : "pfs not mounted\n");
        }
        pfs_status(); // serial table dump (names/sizes/sectors)
        window_puts(win_id, "(see serial for pfs table)\n");
    }
    else if (str_eq(cmd_buf, "save")) {
        // save <file>: force one VFS file through to disk now (normally
        // write-through is automatic — this is the manual override + proof).
        if (args[0] == 0) {
            window_puts(win_id, "usage: save <filename>\n");
        } else {
            char sp[FS_PATH_MAX];
            const char* target = args;
            if (shell_vfs_path(win_id, args, sp, sizeof sp)) target = sp;
            if (!fs_exists(target)) {
                window_puts(win_id, "file not found: ");
                window_puts(win_id, target);
                window_put_char(win_id, '\n');
            } else if (!ata_present()) {
                window_puts(win_id, "save: no disk (vfs only)\n");
            } else {
                int rc = pfs_sync_file(target);
                window_puts(win_id, rc == 0 ? "saved to disk\n" : "save failed\n");
            }
        }
    }
    else if (str_eq(cmd_buf, "simd")) {
        // SSE2 helpers: correctness vs reference loops, FXSAVE round trip, copy throughput
        struct smp_out o = { win_id };
        simd_selftest(smp_out_line, &o);
    }
    else if (str_eq(cmd_buf, "audio")) {
        struct smp_out o = { win_id };
        audio_describe(smp_out_line, &o);
    }
    else if (str_eq(cmd_buf, "beep")) {
        // beep [hz] [ms]: a test tone through the HD Audio output
        int hz = 440, ms = 1000, i = 0;
        if (args[0] >= '0' && args[0] <= '9') { hz = 0; while (args[i] >= '0' && args[i] <= '9') hz = hz * 10 + (args[i++] - '0'); }
        while (args[i] == ' ') i++;
        if (args[i] >= '0' && args[i] <= '9') { ms = 0; while (args[i] >= '0' && args[i] <= '9') ms = ms * 10 + (args[i++] - '0'); }
        if (!audio_ready()) window_puts(win_id, "no audio output\n");
        else { audio_beep(hz, ms); window_puts(win_id, "beep done\n"); }
    }
    else if (str_eq(cmd_buf, "play")) {
        // play <url>: a WebM file with Opus audio, over HTTP(S), through the HD Audio output
        if (!args[0]) window_puts(win_id, "usage: play http://host/file.webm\n");
        else if (mplay_start(args) == 0) window_puts(win_id, "playing (see serial for progress)\n");
        else window_puts(win_id, "play: could not start\n");
    }
    else if (str_eq(cmd_buf, "stopplay")) {
        mplay_stop();
        window_puts(win_id, "stopped\n");
    }
    else if (str_eq(cmd_buf, "gpu")) {
        // read-only report on the display hardware (pipes, planes, cursor, GTT
        // entry of the scanout buffer) — plus, on the real laptop, the flip
        // experiments: `gpu flip gop|stolen|stolenplain|ram|ramplain`
        struct smp_out o = { win_id };
        const struct display_ops* d = graphics_display();
        int fm = -1;
        if (str_eq(args, "flip gop")) fm = 0;
        else if (str_eq(args, "flip ram")) fm = 1;
        else if (str_eq(args, "flip ram2")) fm = 2;
        else if (str_eq(args, "flip ram3")) fm = 3;
        else if (str_eq(args, "flip take")) fm = 4;
        if (fm >= 0) {
            i915_flip_apply(fm, smp_out_line, &o);
        } else if (str_eq(args, "cursor on")) {
            const struct display_ops* cb = i915_cursor_backend();
            if (!cb) smp_out_line("no Intel graphics device or no live pipe", &o);
            else {
                cursor_set_display(cb);   // cursor.c re-asserts: sprite defined + shown within a second
                smp_out_line("hardware cursor requested (sprite appears within a second)", &o);
            }
        } else if (str_eq(args, "cursor off")) {
            cursor_set_display(0);
            i915_cursor_off();
            smp_out_line("hardware cursor off (software cursor returns)", &o);
        } else if (args[0] == 'c' && args[1] == 'u' && args[2] == 'r' && args[3] == 's' && args[4] == 'o' && args[5] == 'r' &&
                   args[6] == ' ' && args[7] == 'c' && args[8] == 'a' && args[9] == 'l' && args[10] == ' ') {
            // `gpu cursor cal <dx> <dy>`: dial the CURPOS hot-spot anchor in on
            // the real panel (the silicon's convention beat the spec)
            int k = 11, dx = 0, dy = 0, neg = 1;
            while (args[k] == ' ') k++;
            if (args[k] == '-') { neg = -1; k++; }
            while (args[k] >= '0' && args[k] <= '9') dx = dx * 10 + (args[k++] - '0');
            dx *= neg;
            while (args[k] == ' ') k++;
            neg = 1;
            if (args[k] == '-') { neg = -1; k++; }
            while (args[k] >= '0' && args[k] <= '9') dy = dy * 10 + (args[k++] - '0');
            dy *= neg;
            i915_cursor_cal(dx, dy);
            smp_out_line("cursor calibration set", &o);
        } else if (args[0]) {
            smp_out_line("usage: gpu flip gop|ram|ram2|ram3|take, gpu cursor on|off|cal <dx> <dy>", &o);
        } else {
            smp_out_line(d ? d->name : "display: GRUB framebuffer (no GPU backend)", &o);
            if (!i915_report(smp_out_line, &o) && !d) smp_out_line("(nothing to report)", &o);
        }
    }
    else if (str_eq(cmd_buf, "gfxcheck")) {
        // framebuffer == backbuffer outside the cursor? (damage tracking self check)
        int fx, fy;
        int bad = graphics_verify(&fx, &fy);
        serial_printf("[gfx] verify: %d mismatching pixels (first at %d,%d)\n", bad, fx, fy);
        window_puts(win_id, bad ? "gfxcheck: mismatch (see serial)\n" : "gfxcheck: framebuffer matches\n");
    }
    else if (str_eq(cmd_buf, "gfxsum")) {
        // Hash every 16-row band of the backbuffer (and, for "gfxsum Y0 Y1", the
        // column chunks of those rows) to compare against a host screendump. Done
        // by the main loop after the next flush so the command's own output and
        // the new prompt are part of what is hashed.
        gfxsum_pending = 1;
        gfxsum_y0 = gfxsum_y1 = 0;
        if (args[0] >= '0' && args[0] <= '9') {
            int i = 0;
            while (args[i] >= '0' && args[i] <= '9') gfxsum_y0 = gfxsum_y0 * 10 + (args[i++] - '0');
            while (args[i] == ' ') i++;
            while (args[i] >= '0' && args[i] <= '9') gfxsum_y1 = gfxsum_y1 * 10 + (args[i++] - '0');
        }
    }
    else if (str_eq(cmd_buf, "prof")) {
        // "prof on|off": per-second cycle profile of the desktop loop on the serial log
        prof_on = str_eq(args, "on");
        window_puts(win_id, prof_on ? "profiler on (serial [prof] lines)\n" : "profiler off\n");
    }
    else if (str_eq(cmd_buf, "cpu") && str_eq(args, "msrtest")) {
        int msr_ok = cpufreq_msr_selftest();
        window_puts(win_id, msr_ok ? "msr fault-safety: pass\n" : "msr fault-safety: fail\n");
        serial_puts(msr_ok ? "[cpu] msrtest PASS\n" : "[cpu] msrtest FAIL\n");
    }
    else if (str_eq(cmd_buf, "jsprof")) {
        // sample the running JS function and print the hottest as [profjs] lines (debug aid)
        wjs_host.jsprof = !wjs_host.jsprof;
        window_puts(win_id, wjs_host.jsprof ? "jsprof on\n" : "jsprof off\n");
    }
    else if (str_eq(cmd_buf, "scheme")) {
        // "scheme dark|light": the prefers-color-scheme media feature pages see
        // (dark is the default). Restyles every open page; future loads inherit it.
        if (str_eq(args, "light")) {
            okai_set_color_scheme(0);
            window_puts(win_id, "color scheme: light\n");
            serial_puts("[ui] color scheme: light\n");
        } else if (str_eq(args, "dark")) {
            okai_set_color_scheme(1);
            window_puts(win_id, "color scheme: dark\n");
            serial_puts("[ui] color scheme: dark\n");
        } else {
            window_puts(win_id, "color scheme: ");
            window_puts(win_id, css_color_scheme() ? "dark" : "light");
            window_puts(win_id, " (scheme dark|light)\n");
        }
    }
    else if (str_eq(cmd_buf, "cpu")) {
        // "cpu": clock measurements; "cpu slow N" forces the slow-CPU factor (script time limits, muted-autoplay block,
        // video size cap: 1 = fast desktop), "cpu slow auto" goes back to the boot-time benchmark.
        if (args[0] == 's' && args[1] == 'l' && args[2] == 'o' && args[3] == 'w') {
            const char* a = args + 4;
            while (*a == ' ') a++;
            if (str_eq(a, "auto")) wjs_host.budget_scale = cpufreq_slow_factor();
            else if (*a >= '0' && *a <= '9') {
                int n = 0;
                while (*a >= '0' && *a <= '9' && n < 100) n = n * 10 + (*a++ - '0');
                wjs_host.budget_scale = n < 1 ? 1 : n > 16 ? 16 : n;
            }
        }
        char rep[1200];
        cpufreq_report(rep, sizeof rep);
        window_puts(win_id, rep);
        char t[16];
        window_puts(win_id, "\nslow factor in use: ");
        put_uint(t, (uint32_t)(wjs_host.budget_scale > 1 ? wjs_host.budget_scale : 1));
        window_puts(win_id, t);
        window_puts(win_id, " (benchmark: ");
        put_uint(t, (uint32_t)cpufreq_slow_factor());
        window_puts(win_id, t);
        window_puts(win_id, ")\n");
    }
    else if (str_eq(cmd_buf, "smp")) {
        // "smp" lists the CPUs; "smp test" runs the job-system self test.
        struct smp_out o = { win_id };
        if (str_eq(args, "test")) smp_selftest(smp_out_line, &o);
        else smp_describe(smp_out_line, &o);
    }
    else if (str_eq(cmd_buf, "locktest")) {
        // Exercise spinlock/mutex primitives (no SMP needed) — serial PASS/FAIL.
        sys_proc_lock_selftest();
        window_puts(win_id, "lock selftest ran (see serial)\n");
    }
    else if (str_eq(cmd_buf, "clear")) {
        window_clear(win_id);
    }
    else if (str_eq(cmd_buf, "echo")) {
        window_puts(win_id, args);
        window_put_char(win_id, '\n');
    }
    else if (str_eq(cmd_buf, "mem")) {
        uint32_t total = pmm_get_total_pages() * 4 / 1024;
        uint32_t used = pmm_get_used_pages() * 4 / 1024;
        uint32_t free = pmm_get_free_pages() * 4 / 1024;
        char buf[16];

        window_puts(win_id, "memory:\n");
        put_uint(buf, total); window_puts(win_id, "  total: "); window_puts(win_id, buf); window_puts(win_id, " mb\n");
        put_uint(buf, used);  window_puts(win_id, "  used:  "); window_puts(win_id, buf); window_puts(win_id, " mb\n");
        put_uint(buf, free);  window_puts(win_id, "  free:  "); window_puts(win_id, buf); window_puts(win_id, " mb\n");
        uint32_t ht, hu, hp, hl;
        heap_stats(&ht, &hu, &hp, &hl);
        window_puts(win_id, "kernel heap:\n");
        put_uint(buf, ht >> 20); window_puts(win_id, "  size:  "); window_puts(win_id, buf); window_puts(win_id, " mb\n");
        put_uint(buf, hu >> 10); window_puts(win_id, "  used:  "); window_puts(win_id, buf); window_puts(win_id, " kb\n");
        put_uint(buf, hp >> 10); window_puts(win_id, "  peak:  "); window_puts(win_id, buf); window_puts(win_id, " kb\n");
        put_uint(buf, hl >> 10); window_puts(win_id, "  largest free: "); window_puts(win_id, buf); window_puts(win_id, " kb\n");
    }
    else if (str_eq(cmd_buf, "uptime")) {
        uint32_t seconds = tick_count / 100;
        uint32_t h = seconds / 3600;
        uint32_t m = (seconds % 3600) / 60;
        uint32_t s = seconds % 60;
        char buf[16];

        put_uint(buf, h); int i = 0; while (buf[i]) window_put_char(win_id, buf[i++]);
        window_put_char(win_id, 'h');
        if (m < 10) window_put_char(win_id, '0');
        put_uint(buf, m); i = 0; while (buf[i]) window_put_char(win_id, buf[i++]);
        window_put_char(win_id, 'm');
        if (s < 10) window_put_char(win_id, '0');
        put_uint(buf, s); i = 0; while (buf[i]) window_put_char(win_id, buf[i++]);
        window_puts(win_id, "s\n");
    }
    else if (str_eq(cmd_buf, "about")) {
        window_set_text_color(win_id, 12, 0); // Anarchy red
        window_puts(win_id, "  _  __      _                                      _\n");
        window_puts(win_id, " | |/ /     / \\     _ __     __ _    _ __    ___   | |__     _   _\n");
        window_puts(win_id, " | ' /     / _ \\   | '_ \\   / _` |  | '__|  / __|  | '_ \\   | | | |\n");
        window_puts(win_id, " | . \\    / ___ \\  | | | | | (_| |  | |    | (__   | | | |  | |_| |\n");
        window_puts(win_id, " |_|\\_\\  /_/   \\_\\ |_| |_|  \\__,_|  |_|     \\___|  |_| |_|   \\__, |\n");
        window_puts(win_id, "                            |___/                            |___/\n\n");
        window_set_text_color(win_id, 15, 0); // White
        window_puts(win_id, "kanarchy os - okapi desktop\n");
        window_puts(win_id, "built from scratch in c and x86 assembly\n");
    }
    else if (str_eq(cmd_buf, "neofetch")) {
        static char text[1024];
        sysinfo_text(text, sizeof text);
        window_puts(win_id, text);
    }
    else if (str_eq(cmd_buf, "terminal")) {
        int new_win = create_terminal();
        if (new_win >= 0) {
            // Focus the new terminal
            active_term_idx = term_count - 1;
            window_set_focus(new_win);
            shell_prompt(new_win);
            window_puts(win_id, "terminal opened.\n");
        } else {
            window_puts(win_id, "max terminals reached.\n");
        }
    }
    else if (str_eq(cmd_buf, "exit")) {
        int idx = find_term_idx(win_id);
        if (idx >= 0) {
            destroy_terminal(idx);
            // Focus the newest live terminal, if any (closing the last one
            // leaves a bare desktop — Ctrl+Alt+T reopens from anywhere).
            if (term_count > 0) {
                active_term_idx = term_count - 1;
                window_set_focus(term_wins[active_term_idx]);
            } else {
                window_set_focus(-1);   // no window left: clear, don't park the focus on the dead one
            }
        }
    }
    else if (str_eq(cmd_buf, "reboot")) {
        window_puts(win_id, "rebooting...\n");
        acpi_pm_reboot(acpi_get_pm());               // ACPI reset register, keyboard controller, PCI reset, triple fault
    }
    else if (str_eq(cmd_buf, "ps")) {
        window_puts(win_id, "pid  state\n");
        // use process_get_by_slot
        for (int i = 0; i < 16; i++) {
            struct process *p = process_get_by_slot(i);
            if (p && p->state != 0) {
                char buf[32];
                int n = 0;
                uint32_t tmp = p->pid;
                if (tmp == 0) buf[n++] = '0';
                else {
                    char rev[8]; int ri = 0;
                    while (tmp > 0) { rev[ri++] = '0' + (tmp % 10); tmp /= 10; }
                    while (ri > 0) buf[n++] = rev[--ri];
                }
                while (n < 4) buf[n++] = ' ';
                buf[n] = 0;
                window_puts(win_id, buf);
                const char *st = (p->state==2) ? "RUNNING" :
                                 (p->state==1) ? "READY" :
                                 (p->state==3) ? "BLOCKED" :
                                 (p->state==5) ? "ZOMBIE" : "EXITED";
                window_puts(win_id, st);
                window_put_char(win_id, '\n');
            }
        }
    }
    else if (str_eq(cmd_buf, "usermode")) {
        // Retired 2026-09-10: the legacy ring-3 smoke test (raw
        // user_test image via sched_spawn_user) is superseded by
        // `run /bin/hello` (ELF spawn through the entry drain,
        // covered by tests/headless/test_sh_hello.py).
        window_puts(win_id, "usermode retired; use run /bin/hello\n");
    }
    else if (str_eq(cmd_buf, "lx")) {
        shell_execute_lx(win_id, args);
    }
    else if (str_eq(cmd_buf, "deltarune")) {
        shell_execute_lx(win_id, "/k:games:deltarune/DELTARUNE.exe");
    }
    else if (str_eq(cmd_buf, "run")) {
        // run <path> [args...] [&]: spawn an ELF program from the VFS and
        // enter it through the main-loop drain (same path as usermode, but
        // ELF-aware via sched_spawn_elf with argc/argv on the user stack).
        // Foreground (default): the main loop waits and prints status.
        // Background (`&` last): enqueue and return to the prompt at once.
        // Runs in keyboard-IRQ context — never iret here, only stage.
        shell_execute_run(win_id, args);
    }
    else if (str_eq(cmd_buf, "touchpad")) {
        static char tb[2048];
        if (args[0] && str_eq(args, "off")) { i2chid_enable(0); i2chid_status(tb, sizeof tb); }
        else if (args[0] && str_eq(args, "on")) { i2chid_enable(1); i2chid_status(tb, sizeof tb); }
        else if (args[0] && str_eq(args, "aml")) i2chid_aml(tb, sizeof tb);
        else if (args[0] && (str_eq(args, "rescan") || str_eq(args, "scan"))) { i2chid_rescan(); i2chid_status(tb, sizeof tb); }
        else { if (args[0] && str_eq(args, "retry")) i2chid_retry(); i2chid_status(tb, sizeof tb); }
        window_puts(win_id, tb);
    }
    else if (str_eq(cmd_buf, "dhcp")) {
        static char nb[400];
        net_dhcp();
        (void)nb;
        window_puts(win_id, "dhcp: asking the router (`ipconfig` shows the result)\n");
        serial_puts("[dhcp] requested from the shell\n");
    }
    else if (str_eq(cmd_buf, "ipconfig")) {
        static char nb[400];
        net_status(nb, sizeof nb);
        window_puts(win_id, nb);
        serial_puts(nb);
    }
    else if (str_eq(cmd_buf, "game")) {
        const char* gm = gamewin_open(args);       // a level number or a script in the file system; no argument lists the levels
        window_puts(win_id, gm ? gm : "game started.\n");
    }
    else if (str_eq(cmd_buf, "wifigui")) {
        wifigui_open(args[0] && str_eq(args, "demo"));
        window_puts(win_id, "wi-fi window opened.\n");
    }
    else if (str_eq(cmd_buf, "wifi")) {
        static char wb[2048];
        if (args[0] && str_eq(args, "log")) { wb[0] = 0; devlog_tail('w', wb, sizeof wb, 0, 24); }
        else rtw_command(args, wb, sizeof wb);
        window_puts(win_id, wb);
        serial_puts(wb);              // the headless tests read the serial log
    }
    else if (str_eq(cmd_buf, "usb")) {
        static char ub[2048];
        if (args[0] && str_eq(args, "rescan")) { xhci_rescan(); window_puts(win_id, "usb: rescanning the ports (run `usb` again in a second)\n"); }
        else if (args[0] && str_eq(args, "selftest")) { xhci_selftest(ub, sizeof ub); window_puts(win_id, ub); }
        else if (args[0] && str_eq(args, "selftest stop")) { xhci_selftest_stop(ub, sizeof ub); window_puts(win_id, ub); }
        else { xhci_status(ub, sizeof ub); window_puts(win_id, ub); }
    }
    else if (str_eq(cmd_buf, "bw")) {
        static char bb[1600];
        bb[0] = 0;
        if (str_eq(args, "log")) bw_log_tail(bb, (int)sizeof bb);
        else if (str_eq(args, "tiers")) bw_tiers(bb, (int)sizeof bb);
        else if (str_eq(args, "desync")) ds_status(bb, (int)sizeof bb);
        else if (args[0] && !strncmp(args, "desync ", 7)) {
            ds_configure(args + 7);
            ds_status(bb, (int)sizeof bb);
        }
        else if (str_eq(args, "trust reset") || (args[0] && !strncmp(args, "trust reset ", 12))) {
            int n = bw_trust_reset(str_eq(args, "trust reset") ? "" : args + 12);
            const char* pre = "reset ";
            int k = 0;
            while (pre[k]) { bb[k] = pre[k]; k++; }
            if (n == 0) bb[k++] = '0';
            else { char d[12]; int dn = 0; while (n) { d[dn++] = (char)('0' + n % 10); n /= 10; } while (dn) bb[k++] = d[--dn]; }
            bb[k++] = '\n'; bb[k] = 0;
        }
        else {
            int n = bw_status(bb, (int)sizeof bb);
            if (n > 0 && n < (int)sizeof bb - 1) ds_status(bb + n, (int)sizeof bb - n);   // + desync posture
        }
        window_puts(win_id, bb);
        serial_puts(bb);           // headless tests read the serial log
    }
    else if (str_eq(cmd_buf, "shutdown")) {
        window_puts(win_id, "shutting down...\n");
        acpi_pm_poweroff(acpi_get_pm());             // ACPI S5; the emulator ports are its fallback
        window_puts(win_id, "power-off did not work: hold the power button.\n");
        while (1) { __asm__ volatile("hlt"); }
    }
    else {
        // Filesystem fallback (userland cutover): `run` resolution for
        // anything not a builtin — exact VFS name, then /bin/<cmd>. Pipes
        // and redirection are NOT interpreted here (print a hint instead of
        // silently misbehaving). Keeps `usermode` working until Phase 5
        // retires it in favor of `run /bin/hello`.
        const char *arrow = 0;
        for (const char *p = input; *p; p++) {
            if (*p == '|' || *p == '>') { arrow = p; break; }
        }
        if (arrow) {
            window_puts(win_id, "pipes/redirection are not supported yet\n");
        } else if (fs_exists(cmd_buf) || fs_exists(binpath_of(cmd_buf))) {
            shell_execute_run(win_id, input);
        } else {
            window_puts(win_id, "unknown: ");
            window_puts(win_id, cmd_buf);
            window_put_char(win_id, '\n');
        }
    }
}

// Keystrokes are QUEUED by the keyboard IRQ and dispatched from the main
// loop (2026-10-08). on_keypress used to run inside the IRQ: shell commands,
// okai navigation (frees the document, cancels requests), page keydown/input
// JS (the ojs realm is not reentrant) and page scrolls (multi-MB memmoves) all
// executed on top of whatever the main loop was doing — often okai_poll on
// the very same document — and a busy page could swallow or garble a typed
// URL. Single producer (IRQ1) / single consumer (main loop): head is only
// written by the IRQ, tail only by the loop; a full queue drops the key.
// Modifier state is sampled at press time and travels with the key (the
// loop may dispatch it after Alt was already released).
#define KEYQ_SIZE 256
static volatile char key_q[KEYQ_SIZE];
static volatile uint8_t key_alt[KEYQ_SIZE];
static volatile uint32_t key_head, key_tail;

static void on_key_irq(char c) {
    if (key_head - key_tail >= KEYQ_SIZE) return;
    key_q[key_head % KEYQ_SIZE] = c;
    key_alt[key_head % KEYQ_SIZE] = (uint8_t)(keyboard_alt_held() != 0);
    __asm__ volatile("" ::: "memory");   // slot written before it is published
    key_head++;
}

// Keys without a character share the queue, with the top bit set (the scancode tables stop at 0x7F).
static void on_key_ext_irq(int code) { on_key_irq((char)(0x80 | code)); }

static void on_keypress(char c, int alt);
static void keys_dispatch(void) {
    while (key_tail != key_head) {
        char c = key_q[key_tail % KEYQ_SIZE];
        int alt = key_alt[key_tail % KEYQ_SIZE];
        __asm__ volatile("" ::: "memory");
        key_tail++;
        on_keypress(c, alt);
    }
}

static void on_keypress(char c, int alt) {
    // Global hotkey: Ctrl+Alt+T opens a terminal from anywhere — editor,
    // browser, bare desktop with zero terminals. Ctrl+T arrives as 0x14
    // (driver control-code mapping); Alt is driver-tracked. Checked before
    // focus routing so the shell is never more than a chord away.
    if (c == 0x14 && alt) {
        int id = create_terminal();
        if (id >= 0) {
            window_set_focus(id);
            active_term_idx = term_count - 1;
            shell_prompt(id);
        }
        return;
    }
    int win_id = window_get_focused();
    struct window* fw = win_id >= 0 ? window_get(win_id) : 0;
    if (!fw || !fw->visible) {
        // Focus died with its window (editor Ctrl+X close, closed okai
        // tab/window, ...): fall back to the first live terminal so keyboard
        // input never goes nowhere. Mouse users recover with one click;
        // keyboard-only input would be stuck forever otherwise.
        if (term_wins[0] >= 0) {
            struct window* tw = window_get(term_wins[0]);
            if (tw && tw->visible) {
                window_set_focus(term_wins[0]);
                active_term_idx = 0;
                win_id = term_wins[0];
            } else return;
        } else return;
    }

    if ((unsigned char)c >= 0x80) {
        int code = (unsigned char)c & 0x7F;
        extern int lx_tty_ext(int win, int code);
        if (lx_tty_ext(win_id, code)) return;                 // a Linux program owns this terminal
        // Everyone else knows the old scroll codes, and only those.
        if (code == KEY_EXT_UP || code == KEY_EXT_LEFT) c = 0x11;
        else if (code == KEY_EXT_DOWN || code == KEY_EXT_RIGHT) c = 0x10;
        else return;
    }
    if (win_id >= 0 && win_id == wifigui_win()) { wifigui_key(c); return; }
    if (win_id >= 0 && win_id == fileman_win()) { fileman_key(c); return; }
    if (win_id >= 0 && win_id == gamewin_win()) { gamewin_key(c); return; }
    { extern int lx_okwin_char(int wid, int c); if (win_id >= 0 && lx_okwin_char(win_id, (unsigned char)c)) return; }   // a window of a Linux/Windows program

    if (textview_owns(win_id)) { textview_key(win_id, c); return; }

    // Check if this is an editor window
    int ed_id = editor_find_by_win(win_id);
    if (ed_id >= 0) {
        editor_handle_key(ed_id, c);
        editor_draw(ed_id);
        return;
    }

    // Check if this is a okai window
    int br_id = okai_find_by_win(win_id);
    if (br_id >= 0) {
        okai_handle_key(br_id, c);
        return;
    }

    int tidx = find_term_idx(win_id);
    if (tidx < 0) return; // Not a terminal window
    { extern int lx_tty_key(int win, int c); if (lx_tty_key(win_id, (unsigned char)c)) return; }   // a Linux program owns this terminal

    // Control codes (Ctrl+letter from the keyboard driver) are not terminal
    // input — ignore them here (the editor handles its own Ctrl+S/Ctrl+X;
    // the terminal has no control semantics yet).
    if ((unsigned char)c < 32 && c != '\b' && c != '\n' && c != '\t') return;

    if (c == '\b') {
        if (term_lens[tidx] > 0) {
            term_lens[tidx]--;
            window_put_char(win_id, '\b');
        }
    } else if (c == '\n') {
        window_put_char(win_id, '\n');
        term_bufs[tidx][term_lens[tidx]] = 0;
        // Offer the completed line to any ring-3 reader on fd 0 (keyboard
        // line queue — sys_read(0) drains; non-blocking, drops when full).
        // Arm the offer-wake ONLY when the line was actually queued: arming
        // on a dropped bootstrap line left a stale flag that later woke the
        // wrong process (wait-parked init stole sh's input — the offer scan
        // takes the oldest BLOCKED slot, so a stale arm fired it with no
        // fresh line behind it).
        if (sys_proc_kbd_offer(term_bufs[tidx], term_lens[tidx]))
            kbd_wake_armed = 1;
        // OFFER-WAKE SHAPE (2026-09-09: waking the reader INLINE (IRET
        // from inside the keyboard IRQ) faulted — #PF err=4 at the resume RIP
        // with pid=0 live: the IRQ trap frame (keyboard IRQ entered via
        // irq_common_stub on the CURRENT trap stack) is buried under our IRET
        // — enter's caller-frame save + iret discards it, and the IRQ never
        // returns (EOI already sent? no — we never reach irq_handler's EOI...
        // actually EOI ran (irq_handler prologue); the fault is CR3/RSP0: we
        // prepared the reader's space but IRETed from IRQ context whose stack
        // is the interrupted thread's — trampoline resumes the IRQ stub frame
        // as if it were the drain caller → garbage). Correct shape: ARM a
        // flag; the MAIN LOOP (plain thread context, next iteration) performs
        // the wake-enter. One flag word (kbd_wake_armed): set here, consumed
        // + cleared by the loop before its poll/draw tail.
        // FOREGROUND GATE (2026-09-08: sh read the STALE `run /bin/sh` line
        // because the kernel shell consumes every line even while a userland
        // foreground process owns the terminal — fresh keystrokes then race
        // the kernel shell vs the ring-3 reader, and the kernel usually wins
        // (offers+executes as a kernel command, e.g. `Unknown:`). While a
        // foreground `run` child (or init's shell — any non-zombie userland
        // process with term_win == this window) is live, the line belongs
        // to IT: offer only, never kernel-execute.
        {
            extern struct process *process_get_by_slot(int slot);
            int fg_live = 0;
            if (run_wait_pid >= 0) {
                extern struct process *process_get(uint32_t pid);
                struct process *w = process_get((uint32_t)run_wait_pid);
                if (w && w->term_win == win_id) fg_live = 1;
            }
            if (!fg_live) {
                for (int s = 0; s < 16; s++) {
                    struct process *p = process_get_by_slot(s);
                    if (!p) continue;
                    if (p->pid == 0) continue;
                    if (p->term_win != win_id) continue;
                    fg_live = 1;
                    break;
                }
            }
            if (!fg_live) shell_execute(win_id, term_bufs[tidx]);
        }
        term_lens[tidx] = 0;
        if (!(lx_fg_pid > 0 && lx_fg_win == win_id)) shell_prompt(win_id);
    } else {
        if (term_lens[tidx] < 255) {
            term_bufs[tidx][term_lens[tidx]++] = c;
            window_put_char(win_id, c);
        }
    }
}

// The 100 Hz tick counter is the kernel's clock (Date.now(), timers, timeouts, the clock in the taskbar). QEMU on Windows delivers its PIT
// interrupts from a host timer of coarse resolution and loses some when the host is busy: the kernel clock was measured 15% slow (the media
// clock, which follows the sound card, ran 1.18 s per kernel second), so every page timer and everything YouTube compares against the
// media time ran slow. The interrupt count is therefore only a lower bound: when the TSC says more time has passed, the counter jumps to it.
static uint64_t tk_tsc0;
static uint32_t tk_div;                  // TSC cycles per tick (0 = TSC not used)
static uint32_t pit_ticks, tk_base, tk_lost_logged, tk_irq;
static uint32_t tk_last32;               // the 32-bit tick the 64-bit counter was last advanced from
static uint32_t tk_test_drop;            // shell `tickdrop N`: lose every Nth timer interrupt (what a busy host does to QEMU), to test the correction
void timekeeping_test_drop(uint32_t n) { tk_test_drop = n; }
static void timekeeping_init(void) {
    uint32_t mhz = cpufreq_tsc_mhz();
    if (!mhz || !cpufreq_tsc_reliable()) return;
    tk_tsc0 = rdtsc_now();
    tk_div = mhz * 10000u;
    pit_ticks = tk_base = tick_count;
}

static void on_timer(void) {
    if (!(tk_test_drop && ++tk_irq % tk_test_drop == 0)) pit_ticks++;
    uint32_t now_tick = pit_ticks;
    if (tk_div) {
        uint32_t want = tk_base + (uint32_t)((rdtsc_now() - tk_tsc0) / tk_div);
        if ((int32_t)(want - now_tick) > 0) now_tick = want;
        if (!((now_tick / 100) % 10) && now_tick / 100 != tk_lost_logged && now_tick - pit_ticks > 20) {   // every 10 s: how much did the interrupts lose
            tk_lost_logged = now_tick / 100;
            serial_printf("[time] %u of %u ticks were not delivered (%u%%)\n", now_tick - pit_ticks, now_tick, (now_tick - pit_ticks) * 100 / now_tick);
        }
    }
    {   // TEMP: JIT compilation stats every 30 s so headless runs can see the tiered compiler working
        static uint32_t jit_logged;
        if (now_tick - jit_logged >= 3000) {
            jit_logged = now_tick;
            extern void ojs_jit_report(char*, int);
            extern void ojs_jit_top_stepped(char*, int);
            char jr[256], jt2[160];
            ojs_jit_report(jr, sizeof jr);
            ojs_jit_top_stepped(jt2, sizeof jt2);
            serial_printf("[jit30s] %s | %s\n", jr, jt2);
        }
    }
    tick_count = now_tick;
    tick_count64 += (uint32_t)(now_tick - tk_last32);   // unsigned delta: exact across the 32-bit wrap
    tk_last32 = now_tick;
    audio_tick();           // HD Audio play position (no-op without audio)
    // Scheduler tick FIRST (cheap, runs at IRQ): count down the running
    // user process's slice and round-robin on expiry. No-op when only the
    // kernel idle process exists — zero behavior change for existing flows.
    sched_tick();
    // Continuous entropy upkeep (review 2026-09-10 #4): every tick folds an
    // RDTSC sample into the fast pool (TIMER class); every 16th stir the
    // pool reseeds the key (see rand.c). Per-tick cost is a 32B memcpy —
    // the reseed's two SHA-256 passes amortize to ~2us/160ms. The MAC is
    // deliberately NOT mixed here (public, static — not entropy).
    {
        uint8_t sample[32];
        uint64_t t = 0;
        { uint32_t tsc_lo_, tsc_hi_; __asm__ volatile("rdtsc" : "=a"(tsc_lo_), "=d"(tsc_hi_)); t = ((uint64_t)tsc_hi_ << 32) | tsc_lo_; }
        for (int i = 0; i < 32; i++)
            sample[i] = (uint8_t)((t >> ((i & 7) * 8)) & 0xFF);
        rand_stir(sample); // TIMER class (wrapper)
    }
}

// Network event callback — prints to first terminal window
static void on_net_event(const char* msg) {
    if (term_wins[0] >= 0) {
        window_puts(term_wins[0], msg);
        shell_prompt(term_wins[0]);
    } else {
        serial_puts("[on_net_event] term_wins[0] invalid!\n");
    }
}


// Desktop-only syscall helpers (need paging.o + window.o + process.o):
// fd-1 terminal output for SYS_WRITE, page-granular user mapping for
// SYS_MMAP_USER. Installed via syscall_install at boot (see kernel_main).
// fd routing: SYS_WRITE fd 1/2 resolve through the CALLING process's fd
// table (PROC_FD_TERM → owning window, real ofd → sys_proc_write_fd), so
// later redirection/close/dup2 change where output goes instead of always
// hitting the focused window.
static int sys_write_to_terminal(const char *buf, uint32_t len) {
    // Legacy hook: terminal output with no fd context (sys_print mirror).
    // Routes to the focused window (best effort when no process owns it).
    if (!buf) return -1;
    int fw = window_get_focused();
    if (fw < 0) return -1;
    for (uint32_t i = 0; i < len; i++) window_put_char(fw, buf[i]);
    return 0;
}
// Owning-window write: used by the fd-aware SYS_WRITE path (fd 1/2 bound to
// the spawning window). Falls back to focused when the owner is gone.
static int sys_write_to_window(int win_id, const char *buf, uint32_t len) {
    if (!buf) return -1;
    if (win_id < 0 || !window_get(win_id)) win_id = window_get_focused();
    if (win_id < 0) return -1;
    for (uint32_t i = 0; i < len; i++) window_put_char(win_id, buf[i]);
    return (int)len;
}
void desktop_mmap_user(uint64_t virt, uint64_t phys) {
    paging_map_user(virt, phys);
}
static int desktop_current_pid(void) {
    struct process *cur = process_current();
    return cur ? (int)cur->pid : 0;
}
static void desktop_sched_yield(void) {
    sched_yield();
}

// Device pollers that must keep running while a page script is busy (okai.c engine_pump, on the main stack): pointer
// reports, network receive/transmit and the TLS handshakes, the log on the boot stick. Nothing here draws or reaches
// the page. The main loop runs the same calls once per pass.
// Put one window's pending pixel damage on the screen right now (okai.c: a video frame that arrived while a page script is running).
void desktop_present_window(int win_id) {
    if (window_draw(win_id)) {
        // window_draw paints the client surface only: without this the okai chrome band
        // (tab strip + toolbar) is shown as the bare content-bg fill for one presented
        // frame, and a mid-load present pump makes the chrome flicker and disappear.
        // Compose the overlay over the window exactly like the main compositor pass.
        int ob = okai_find_by_win(win_id);
        if (ob >= 0) {
            struct window* w = window_get(win_id);
            int oc0, oc1, oc2, oc3;
            graphics_get_clip(&oc0, &oc1, &oc2, &oc3);
            graphics_set_clip(w->x, w->y, w->w, w->h);
            okai_paint_overlays(ob);
            winfx_shadows_above(w->z, w->x, w->y, w->w, w->h);
            winfx_round_corners(win_id, w->x, w->y, w->x + w->w, w->y + w->h);
            graphics_set_clip(oc0, oc1, oc2 - oc0, oc3 - oc1);
        }
        {
            // Windows slide under the dock: this present just painted over the
            // dock's band and the main loop may be busy in a page script for a
            // long time. Recomposite the band (scene + floating widgets) now,
            // before the flush below, or the dock flickers away under a busy page.
            struct window* w = window_get(win_id);
            if (w && w->y + w->h > SCREEN_H - TASKBAR_H) {
                extern void taskbar_paint(void);
                taskbar_paint();
            }
        }
        graphics_flush(); okai_note_flush();
    }
}

void desktop_mouse_input(int mx, int my, int mb);

void desktop_bg_poll(void) {
    e1000_poll();
    xhci_poll();
    rtw_poll();
    i2chid_poll();
    if (!recovery_mode) klog_poll();     // recovery keeps the crashed boot's log
    net_poll();
    fetch_poll();
    okai_poll_deliveries();              // completed fetches reach the page even mid-script (nested delivery,
                                         // the same sub_complete path okai_poll always ran at task ends)
    // A fresh mouse-button press while a page script hogs the main loop: dispatch it now (the
    // main loop may not run for the whole challenge's async chain). The press/release edge is
    // tracked by mouse_down inside desktop_mouse_input; a click must be armed by a release, so
    // the pump only dispatches a press the main loop has not seen yet.
    // (desktop_mouse_input re-entrancy-guards itself: a pump inside its own
    // dispatch must not re-enter with the same press)
    desktop_mouse_input(mouse_get_x(), mouse_get_y(), mouse_get_left_button());
    {   extern void okai_bg_render(void);
        okai_bg_render();            // pending page/frame repaints + the css animation clock (C-only)
    }
    {   // mouse wheel: scroll the okai page under the cursor (or a terminal's scrollback)
        // while a page script holds the main loop — the wheel deltas otherwise pile up and
        // the whole scroll lands as one 5-second jolt when the hook ends
        int wheel = mouse_get_scroll();
        if (wheel) {
            int wid = window_from_point(mouse_get_x(), mouse_get_y());
            if (wid >= 0) {
                int br_id = okai_find_by_win(wid);
                if (br_id >= 0) {
                    okai_handle_wheel_at(br_id, wheel, mouse_get_x(), mouse_get_y());
                    desktop_present_window(wid);   // the scroll must reach the screen even while a page script holds the main loop
                }
                else if (find_term_idx(wid) >= 0) window_scroll_view(wid, wheel);
            }
        }
    }
    {   // okai-window keystrokes while a page script holds the main loop: typing must land in
        // the page's fields. The kernel-side field edit is C-only and the page's key events
        // dispatch nested here (the same supported shape as the pump's fetch deliveries).
        // Every other window kind stays queued for the main loop: shell commands and editor
        // state must never run mid-script.
        int win_id = window_get_focused();
        if (win_id >= 0 && key_tail != key_head) {
            int br_id = okai_find_by_win(win_id);
            if (br_id >= 0) keys_dispatch();
        }
    }
    // okai_pump_due();                  // TEMP disabled: the nested due-timer slice corrupts engine state (panics; see turn log)
}



static int in_desktop_click;
// (in_desktop_click is defined here; used by desktop_bg_poll below)

// The desktop's mouse-button handling (clicks, drag starts, window focus), extracted so the
// engine pump can dispatch clicks while a page script hogs the main loop (the challenge's async
// chain runs tasks back-to-back; without this a click waits for the whole chain). Safe here: the
// pump runs on the main stack and in_engine is set, so run_job executes the JS inline - the same
// shape as the proven fetch-delivery path.
void desktop_mouse_input(int mx, int my, int mb) {
        // A pump can run INSIDE this dispatch (a click that navigates renders
        // the new page, the render pumps the engine, the pump re-dispatches
        // mouse input). The nested call must not see the press again -
        // mouse_down is still 0 until this dispatch finishes - or every chrome
        // click fires twice.
        if (in_desktop_click) return;
        in_desktop_click = 1;
        if (mb && !mouse_down) {
            int clicked = 0;

            // Dock clicks (geometry from taskbar.c's layout). Only the slots
            // are interactive; anywhere else in the bottom band belongs to
            // whatever window is underneath the floating overlay.
            if (my >= SCREEN_H - TASKBAR_H) {
                int hit = taskbar_hit(mx, my);
                if (hit >= 0) {
                    serial_printf("[dock] click app=%d\n", hit);
                    desktop_launch_app(hit);
                    clicked = 1;
                }
            }

            // Check desktop icon clicks. Windows (and their chrome) always
            // win over icons: the icon grid sits at the top-left UNDER the
            // default terminal, so an unchecked icon test steals clicks
            // meant for windows (opening the editor on background files).
            // Icons live on bare desktop — only test when no window is hit.
            if (!clicked && window_from_point(mx, my) < 0) {
                int icon_idx = check_icon_click(mx, my);
                if (icon_idx >= 0) {
                    const char* name = fs_get_name(icon_idx);
                    if (name) {
                        int ed = editor_open(name);
                        if (ed >= 0) {
                            // Editor opened
                        }
                    }
                    clicked = 1;
                }
            }

            // Check window buttons and title bars
            if (!clicked) {
                // Topmost window first (by z, not slot index): with okai in
                // slot 1 and the terminal in slot 0, an index-ordered scan gave
                // clicks on the terminal's overlapping area — and its buttons —
                // to the browser underneath, so typing went to okai.
                int order[MAX_WINDOWS], no = 0;
                for (int i = 0; i < MAX_WINDOWS; i++) {
                    struct window* w = window_get(i);
                    if (!w || !w->visible || w->minimized) continue;
                    int k = no++;
                    while (k > 0 && window_get(order[k - 1])->z < w->z) { order[k] = order[k - 1]; k--; }
                    order[k] = i;
                }
                for (int oi = 0; oi < no; oi++) {
                    int i = order[oi];
                    struct window* w = window_get(i);

                    if (window_check_close_click(i, mx, my)) {
                        int tidx = find_term_idx(i);
                        if (tidx >= 0) {
                            destroy_terminal(tidx);
                            if (term_count > 0) {
                                active_term_idx = 0;
                                window_set_focus(term_wins[0]);
                            } else {
                                window_set_focus(-1);   // the last terminal closed: the focus must not point at the dead window
                            }
                        } else if (i == crash_win) {
                            window_destroy(crash_win);
                            crash_win = -1;
                            serial_puts("[recovery] crash window closed\n");
                            if (term_count > 0) { active_term_idx = 0; window_set_focus(term_wins[0]); }
                            else window_set_focus(-1);
                        } else if (i == wifigui_win()) {
                            wifigui_close();
                        } else if (i == gamewin_win()) {
                            gamewin_close();
                        } else if (i == fileman_win()) {
                            fileman_close();
                        } else if (lx_okwin_is(i)) {
                            extern void lx_okwin_close_request(int);
                            lx_okwin_close_request(i);
                        } else if (i == lx_fb_win()) {
                            extern void lx_fb_close(void);
                            lx_fb_close();
                        } else if (textview_owns(i)) {
                            textview_close(i);
                        } else {
                            int ed_id = editor_find_by_win(i);
                            if (ed_id >= 0) {
                                editor_close(ed_id);
                            } else {
                                int br_id = okai_find_by_win(i);
                                if (br_id >= 0) {
                                    okai_close(br_id);
                                }
                            }
                        }
                        clicked = 1;
                        break;
                    }

                    if (window_check_minimize_click(i, mx, my)) {
                        window_minimize(i);
                        serial_printf("[win] %d minimized\n", i);
                        // window_minimize sets needs_redraw — the periodic
                        // full-redraw section rebuilds wallpaper and marks all
                        // remaining windows dirty later this same frame
                        clicked = 1;
                        break;
                    }

                    if (window_check_maximize_click(i, mx, my)) {
                        window_toggle_maximize(i);
                        window_set_focus(i);
                        serial_printf("[win] %d %s\n", i, window_is_maximized(i) ? "maximized" : "restored");
                        int br_id = okai_find_by_win(i);
                        if (br_id >= 0) okai_render_content(br_id); // new viewport
                        clicked = 1;
                        break;
                    }

                    if (window_check_resize_grip(i, mx, my)) {
                        resize_win = i;
                        resize_off_w = w->w - (mx - w->x);
                        resize_off_h = w->h - (my - w->y);
                        resize_old_x = w->x;
                        resize_old_y = w->y;
                        resize_old_w = w->w;
                        resize_old_h = w->h;
                        window_restore(i);
                        window_set_focus(i);
                        int tidx = find_term_idx(i);
                        if (tidx >= 0) active_term_idx = tidx;
                        clicked = 1;
                        break;
                    }

                    // Click anywhere inside the window selects/focuses it (the
                    // whole window, not just the title bar) and routes keyboard
                    // input to it. A terminal also becomes the active terminal.
                    if (mx >= w->x && mx < w->x + w->w &&
                        my >= w->y && my < w->y + w->h) {
                        int tidx = find_term_idx(i);
                        if (tidx >= 0) active_term_idx = tidx;
                        window_restore(i);
                        window_set_focus(i);

                        // Tab strip: switch tabs / close via ×, then toolbar
                        // nav buttons — both before the drag/link branches that
                        // would otherwise claim the top chrome band.
                        {
                            int br_id = okai_find_by_win(i);
                            if (br_id >= 0) {
                                struct okai* ok = okai_get(br_id);
                                // Lock icon toggles a security popup; any other
                                // click inside the window dismisses it first.
                                if (okai_lock_hit(br_id, mx, my)) {
                                    ok->show_security = !ok->show_security;
                                    serial_printf("[okai] security popup %s\n", ok->show_security ? "open" : "closed");
                                    ok->chrome_dirty = 1;
                                    needs_redraw = 1;
                                    clicked = 1;
                                    break;
                                }
                                if (ok->show_security) { ok->show_security = 0; ok->chrome_dirty = 1; needs_redraw = 1; }
                                int on_close = 0;
                                int ti = okai_tab_hit(br_id, mx, my, &on_close);
                                if (ti >= 0) {
                                    if (on_close) okai_close_tab(br_id, ti);
                                    else okai_switch_tab(br_id, ti);
                                    clicked = 1;
                                    break;
                                }
                                int nav = okai_check_nav_click(br_id, mx, my);
                                if (nav != NAV_NONE) {
                                    serial_printf("[okai] nav action=%d (mx=%d my=%d)\n", nav, mx, my);
                                    if (nav == NAV_BACK) okai_nav_back(br_id);
                                    else if (nav == NAV_FWD) okai_nav_fwd(br_id);
                                    else if (nav == NAV_RELOAD) okai_nav_reload(br_id);
                                    else if (nav == NAV_HOME) okai_nav_home(br_id);
                                    else if (nav == NAV_NEWTAB) okai_new_tab(br_id, OKAI_HOME_URL);
                                    clicked = 1;
                                    break;
                                }
                            }
                        }

                        // Grid top mirrors window_paint_region: a no_titlebar
                        // window's content grid starts right below the border
                        // (the old +WIN_TITLE_H offset put every click ~1.25
                        // rows below the link it was aimed at — links never
                        // hit).
                        int grid_top = w->y + WIN_BORDER +
                                       (w->no_titlebar ? 0 : WIN_TITLE_H);
                        // Top chrome band: drag the window by it — except the
                        // address bar, which click-focuses for typing (like
                        // pressing 'g'). Anything else must NOT clear the URL
                        // display or fall through to content/link hit-testing;
                        // stray chrome clicks used to wipe it or trigger link
                        // navigation. For a no-titlebar browser the chrome is the
                        // whole tab strip + toolbar; for a titled window it is
                        // just the title bar (above grid_top).
                        if (w->no_titlebar
                                ? (my <= grid_top + CHROME_TAB_H + CHROME_TOOL_H)
                                : (my < grid_top)) {
                            int br_id2 = okai_find_by_win(i);
                            if (br_id2 >= 0 && okai_addr_bar_hit(br_id2, mx, my)) {
                                struct okai* ok = okai_get(br_id2);
                                if (ok && !ok->addr_bar_focused) {
                                    serial_printf("[okai] address bar focused\n");
                                    ok->addr_bar_focused = 1;
                                    ok->addr_input_len = 0;
                                    ok->addr_input[0] = 0;
                                    ok->chrome_dirty = 1;
                                }
                            } else {
                                drag_win = i;
                                drag_off_x = mx - w->x;
                                drag_off_y = my - w->y;
                                drag_old_x = w->x;
                                drag_old_y = w->y;
                                drag_old_w = w->w;
                                drag_old_h = w->h;
                            }
                        }
                        // Okai page area → pixel hit test (links, form
                        // controls) against the engine's layout.
                        else if (i == wifigui_win()) {
                            wifigui_click(mx - (w->x + WIN_BORDER), my - grid_top);
                        }
                        else if (i == fileman_win()) {
                            fileman_click(mx - (w->x + WIN_BORDER), my - grid_top);
                        }
                        else {
                            int br_id = okai_find_by_win(i);
                            if (br_id >= 0) okai_content_click(br_id, mx, my);
                        }
                        clicked = 1;
                        break;
                    }
                }
            }
        }

        // (drag/resize repair runs after the cursor erase below — the drag
        // blit must copy pixels that contain no cursor sprite)

        if (!mb) {
            // Settle a move/resize from the scene model over the union of
            // the start and end footprints (shadows included). The per-frame
            // strip repairs are for latency; this is the correctness net for
            // a release after a fast diagonal move, when a strip can miss a
            // corner or an old row and needs_redraw alone no longer repaints
            // the whole screen (it only schedules a compose).
            int sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0, have_settle = 0;
            if (drag_win >= 0) {
                struct window* w = window_get(drag_win);
                if (w) {
                    int ax = drag_old_x, ay = drag_old_y, aw = drag_old_w, ah = drag_old_h;
                    winfx_grow_rect(&ax, &ay, &aw, &ah);
                    int bx, by, bw, bh;
                    winfx_shadow_bounds(drag_win, &bx, &by, &bw, &bh);
                    sx0 = ax < bx ? ax : bx;
                    sy0 = ay < by ? ay : by;
                    sx1 = ax + aw > bx + bw ? ax + aw : bx + bw;
                    sy1 = ay + ah > by + bh ? ay + ah : by + bh;
                    have_settle = 1;
                }
            } else if (resize_win >= 0) {
                struct window* w = window_get(resize_win);
                if (w) {
                    int ax = resize_old_x, ay = resize_old_y, aw = resize_old_w, ah = resize_old_h;
                    winfx_grow_rect(&ax, &ay, &aw, &ah);
                    int bx, by, bw, bh;
                    winfx_shadow_bounds(resize_win, &bx, &by, &bw, &bh);
                    sx0 = ax < bx ? ax : bx;
                    sy0 = ay < by ? ay : by;
                    sx1 = ax + aw > bx + bw ? ax + aw : bx + bw;
                    sy1 = ay + ah > by + bh ? ay + ah : by + bh;
                    have_settle = 1;
                }
            }
            if (have_settle) {
                settle_x = sx0; settle_y = sy0;
                settle_w = sx1 - sx0; settle_h = sy1 - sy0;
                settle_pending = 1;
            }
            if (drag_win >= 0 || resize_win >= 0) needs_redraw = 1; // settle on release
            // A resize changes the content-grid geometry: re-lay-out browser
            // pages now (the old layout plus blank fill would otherwise stay
            // as black dead area). Terminals/editors keep their grids.
            if (resize_win >= 0) {
                int br_id = okai_find_by_win(resize_win);
                if (br_id >= 0) okai_render_content(br_id);
            }
            mouse_down = 0; drag_win = -1; resize_win = -1;
        }
        else { mouse_down = 1; }
        in_desktop_click = 0;
}

void kernel_main(uint32_t mboot_phys) {
    // mboot_phys is PHYS (GRUB via trampoline). GRUB structs live low, so
    // read through the boot PD's 0-4M LOW identity window (valid pre- and
    // post-paging_init: the full map keeps the low half). Use plain phys
    // derefs here (mboot_phys + off); P2V forms are for high-kernel math.
    serial_init();
    gdt_init();
    idt_init();
    // x87 FPU for ojs (okai page scripts): CR0.EM=0 (no emulation trap),
    // MP=1, NE=1 (native error reporting; every exception stays masked),
    // TS=0. Preemptive switches FNSAVE/FRSTOR per thread (process.c).
    fpu_init_cpu();   // also CR4.OSFXSR/OSXMMEXCPT when the CPU has SSE2 (see fpu.c)
    memory_init(mboot_phys);
    if (*(volatile uint32_t*)(uintptr_t)(mboot_phys + 0) & (1u << 2)) {        // the command line: "/known/kanarchy.bin recovery"
        const volatile char* cl = (const volatile char*)(uintptr_t)*(volatile uint32_t*)(uintptr_t)(mboot_phys + 16);
        for (int i = 0; i < 240 && cl[i]; i++) {
            if ((i == 0 || cl[i - 1] == ' ') && cl[i] == 'r' && cl[i + 1] == 'e' && cl[i + 2] == 'c' && cl[i + 3] == 'o' &&
                cl[i + 4] == 'v' && cl[i + 5] == 'e' && cl[i + 6] == 'r' && cl[i + 7] == 'y' && (!cl[i + 8] || cl[i + 8] == ' '))
                recovery_mode = 1;
            if ((i == 0 || cl[i - 1] == ' ') && cl[i] == 'n' && cl[i + 1] == 'o' && cl[i + 2] == 'm' && cl[i + 3] == 'a' &&
                cl[i + 4] == 'c' && cl[i + 5] == 'r' && cl[i + 6] == 'a' && cl[i + 7] == 'n' && cl[i + 8] == 'd' &&
                (!cl[i + 9] || cl[i + 9] == ' '))
                bw_set_nomacrand(1);
            if ((i == 0 || cl[i - 1] == ' ') && cl[i] == 'n' && cl[i + 1] == 'o' && cl[i + 2] == 'd' && cl[i + 3] == 'e' &&
                cl[i + 4] == 's' && cl[i + 5] == 'y' && cl[i + 6] == 'n' && cl[i + 7] == 'c' &&
                (!cl[i + 8] || cl[i + 8] == ' '))
                ds_set_enabled(0);            // boot flag: disable the anti-DPI desync
            if ((i == 0 || cl[i - 1] == ' ') && cl[i] == 'n' && cl[i + 1] == 'o' && cl[i + 2] == 'g' && cl[i + 3] == 'c' &&
                cl[i + 4] == 'p' && cl[i + 5] == 'a' && cl[i + 6] == 'r' && (!cl[i + 7] || cl[i + 7] == ' '))
                wjs_sys_parallel_gc(0);       // boot flag: page-JS GC marks on one CPU (A/B for the par-GC panic)
            if ((i == 0 || cl[i - 1] == ' ') && cl[i] == 'g' && cl[i + 1] == 'c' && cl[i + 2] == 'p' && cl[i + 3] == 'r' &&
                cl[i + 4] == 'o' && cl[i + 5] == 'b' && cl[i + 6] == 'e' && (!cl[i + 7] || cl[i + 7] == ' ')) {
                extern void ojs_kernel_gc_probe(int on);
                ojs_kernel_gc_probe(1);       // TEMP: arm the [gc] ftempl-sweep probe (kernel_gc_probe_on)
                serial_puts("[boot] gcprobe\n");
            }
            if ((i == 0 || cl[i - 1] == ' ') && cl[i] == 'n' && cl[i + 1] == 'o' && cl[i + 2] == 'j' && cl[i + 3] == 'i' &&
                cl[i + 4] == 't' && cl[i + 5] == 'd' && cl[i + 6] == 'i' && cl[i + 7] == 'r' && cl[i + 8] == 'e' &&
                cl[i + 9] == 'c' && cl[i + 10] == 't' && (!cl[i + 11] || cl[i + 11] == ' ')) {
                extern int ojs_jit_direct;
                ojs_jit_direct = 0;           // boot flag: calls take the C roads (A/B for the gen_call_fast vstack leak)
                serial_puts("[boot] nojitdirect\n");
            }
        }
        if (recovery_mode) serial_puts("[boot] recovery mode\n");
    }

    // mboot_info.framebuffer_addr is the uint64 at offset 88 (NOT 44: count
    // the packed struct above — 4+4+4*9+2*4 = 88). A wrong offset reads
    // vbe_mode_info/garbage as fb (0x90 class) and paging maps nothing.
    uint32_t mboot_flags = *(volatile uint32_t*)(uintptr_t)(mboot_phys + 0);
    uint64_t mboot_fb = *(volatile uint64_t*)(uintptr_t)(mboot_phys + 88);
    uint64_t fb_addr = 0, fb_bytes = 0;
    if (mboot_flags & (1 << 12)) {
        fb_addr = mboot_fb;
        // pitch (96) x height (104): how much address space the mapping must cover
        fb_bytes = *(volatile uint32_t*)(uintptr_t)(mboot_phys + 96) * *(volatile uint32_t*)(uintptr_t)(mboot_phys + 104);
        if (fb_bytes > 48u * 1024 * 1024) fb_bytes = 48u * 1024 * 1024;
    }
    serial_printf("[boot] mboot phys=%x flags=%x fb=%lx\n",
                  mboot_phys, mboot_flags, fb_addr);
    // paging_init BEFORE process_init: the boot PD maps only 0-4M, but .bss
    // statics (page_directory at phys ~0x2C00000, processes, bitmap tail)
    // live at phys 1M-14M. process_init's first .bss touch faults without
    // the full map (CR2=0xC0xxxxxx class, e=0002). FB addr 0 = still map.
    paging_init(fb_addr, fb_bytes);
    acpi_init(mboot_phys);   // needs the paging windows; reads GRUB's memory map
    process_init();

    // Syscall ABI hooks (syscall.c is COMMON so text links too; the
    // implementations need paging.o + window.o + process.o = desktop-only).
    // Installed once here: validation + terminal/keyboard + fd/process/VM.
    syscall_install(paging_user_range_valid, sys_write_to_terminal);
    syscall_install_winwrite(sys_write_to_window);
    syscall_install_proc(desktop_current_pid, desktop_sched_yield);
    syscall_install_mmap(desktop_mmap_user);
    syscall_install_full(sys_proc_munmap, sys_proc_kbd_read,
                          sys_proc_open, sys_proc_close,
                          sys_proc_write_fd, sys_proc_read_fd,
                          sys_proc_fork, sys_proc_exec,
                          sys_proc_sbrk, sys_proc_pipe,
                          sys_proc_dup, sys_proc_wait,
                           sys_proc_kill, sys_proc_mmap_anon);
    // NOTE (retired 2026-09-10): the legacy user_test image staging
    // (syscall_install_usertest*) lived here for sched_spawn_user; both are
    // gone with the `usermode` command. Ring-3 entry now serves ELF spawns
    // (run/init/fork) through the entry queue below.
    graphics_init(mboot_phys);
    window_init();
    fs_init();
    if (recovery_mode) pfs_init_recovery();
    else pfs_init(); // ATA disk + mount-or-format (diskless = VFS-only, safe)
    userland_seed(); // /bin/* + /sbin/init from embedded ELFs (skips present)
    lx_init();       // Linux subsystem: root file system (boot module tar), SYSCALL setup
    // TOFU pin persistence (P2): reload last boot's verified pins so
    // a reboot doesn't re-open the first-visit window to a network-only
    // attacker. Malformed files are ignored (fail-open to empty store =
    // plain TOFU, never a wedge).
    {
        extern int tls_pin_import(const uint8_t* in, uint32_t len);
        if (fs_exists("/.pins")) {
            static uint8_t pinbuf[1024];
            int n = fs_read("/.pins", pinbuf, sizeof(pinbuf));
            if (n > 0 && tls_pin_import(pinbuf, (uint32_t)n) == 0)
                serial_puts("[pins] restored pin store\n");
        }
    }
    // RNG seed continuity (cryptoholes follow-up — Linux random-seed
    // pattern): stir last boot's refreshed seed (if any) as BOOT-class
    // input, so two bit-identical VM boots still diverge. Fixed 64B raw;
    // wrong size or unreadable = ignored (never a wedge). Threat note:
    // the file is disk-readable — it is continuity bonus inside the
    // tiered model (never sufficient alone for readiness), and the
    // network-attacker model doesn't grant disk reads (same bar as pins).
    {
        extern void rand_stir_src(const uint8_t e[32], int src);
        if (fs_exists("/.rngseed")) {
            static uint8_t seedfile[64];
            int n = fs_read("/.rngseed", seedfile, sizeof(seedfile));
            if (n == (int)sizeof(seedfile)) {
                rand_stir_src(seedfile, RAND_SRC_BOOT);
                rand_stir_src(seedfile + 32, RAND_SRC_BOOT);
                serial_puts("[rand] stirred saved seed file\n");
            }
        }
    }
    // Local revocation blocklist (cryptoholes follow-up — CRLSet-nano):
    // curated (issuer, serial) pairs in /.revoked (see tls_blocklist_*
    // for the wire format). Malformed files are ignored (fail-open to
    // an empty list — plain Web-PKI validation, never a wedge). Place
    // entries with external tooling; this just loads them.
    {
        extern int tls_blocklist_import(const uint8_t* in, uint32_t len);
        if (fs_exists("/.revoked")) {
            static uint8_t rvkbuf[512];
            int n = fs_read("/.revoked", rvkbuf, sizeof(rvkbuf));
            if (n > 0 && tls_blocklist_import(rvkbuf, (uint32_t)n) == 0)
                serial_puts("[revoke] restored serial blocklist\n");
        }
    }
    // PID 1 is spawned LAZILY (first terminal creation) instead of here:
    // sched_spawn_elf needs the PFS/VFS settled AND the entry drain must be
    // reachable (main loop running). Spawning here (pre-loop) wedges the
    // drain ordering vs init's fork/exec children (bisected 2026-09-08:
    // boot-spawned init forked sh but the exec never dispatched — the boot
    // entry raced the first terminal's drain). kernel_shell_ready() below
    // fires once the first terminal exists; the shell path stays fully
    // working until then (fail-soft: no userland, no wedge).
    editor_init();
    okai_init();
    ablock_init();    // the adblock lists ship as the "ablock" boot module (src/ablock.c)

    // Cache wallpaper for fast blitting
    {
        extern const uint8_t wp_jpg[], wp_jpg_end[];
        int ww = 0, wh = 0;
        uint32_t* wpx = 0;
        if (wimage_decode(wp_jpg, (int)(wp_jpg_end - wp_jpg), 0, &ww, &wh, &wpx) &&
            ww == SCREEN_W && wh == SCREEN_H) {
            graphics_set_wallpaper(wpx);
        } else if (wpx && ww > 0 && wh > 0) {
            // the wallpaper is authored at 1920x1080: fit it to this screen
            uint32_t* fit = graphics_scale_to_screen(wpx, ww, wh);
            kfree(wpx);
            if (fit) graphics_set_wallpaper(fit);
            else serial_puts("[gfx] wallpaper scale failed\n");
        } else {
            serial_puts("[gfx] wallpaper decode failed\n");
            if (wpx) kfree(wpx);
        }
    }

    // The recovery desktop: the same wallpaper, dark and red
    if (recovery_mode && graphics_wallpaper()) {
        uint32_t* px = (uint32_t*)graphics_wallpaper();
        for (int i = 0; i < SCREEN_W * SCREEN_H; i++) {
            uint32_t c = px[i], l = (((c >> 16) & 0xFF) * 3 + ((c >> 8) & 0xFF) * 5 + (c & 0xFF) * 2) / 10;
            px[i] = ((l * 5 / 8 + 0x18) << 16) | ((l / 6 + 0x04) << 8) | (l / 5 + 0x08);
        }
    }

    // Draw initial wallpaper
    graphics_blit_wallpaper();

    irq_register_handler(0, on_timer);

    // Raise the PIT from the BIOS-default 18.2 Hz to 100 Hz. Vsync-less
    // software rendering needs a fine-grained tick to cap the redraw rate
    // without busy-looping the whole screen hundreds of times per second.
    outb(0x43, 0x36);            // channel 0, mode 3, 16-bit binary
    outb(0x40, 0x9C);            // divisor lo  (1193182 / 100 = 11932 = 0x2E9C)
    outb(0x40, 0x2E);            // divisor hi

    // Wake the other CPUs (they only run smp_parallel_for jobs). Interrupts are
    // still off; the PIT is programmed, so the boot CPU's tick is unaffected.
    cpufreq_init();    // measure the core clock and request the top ratio (Atom); the other CPUs repeat the request as they start
    timekeeping_init();   // from here the tick counter cannot fall behind the TSC (see on_timer)
    wjs_host.budget_scale = cpufreq_slow_factor();   // a slow CPU gets proportionally longer script time budgets
    smp_init();
    audio_init();      // HD Audio output (QEMU: -device intel-hda -device hda-output); failure leaves the system silent

    // Create main terminal: a plain shell, just the prompt (no banner).
    // 72x24 cells (12x24 content glyphs), left of the wallpaper emblem and
    // below the first desktop-icon row.
    // 24 rows on a 1080p screen; fewer where the screen is shorter (stay above the taskbar)
    int term_rows = (SCREEN_H - TASKBAR_H - 128 - WIN_TITLE_H - 2 * WIN_BORDER - 8) / CONTENT_GH;
    if (term_rows > 24) term_rows = 24;
    if (term_rows < 8) term_rows = 8;
    term_wins[0] = window_create("terminal", 16, 128, 72 * CONTENT_GW + 2 * WIN_BORDER,
                                 term_rows * CONTENT_GH + WIN_TITLE_H + 2 * WIN_BORDER);
    window_set_close_button(term_wins[0], 1);
    window_set_minimize_button(term_wins[0], 1);
    window_set_terminal(term_wins[0], 1);
    term_count = 1;
    active_term_idx = 0;
    window_set_focus(term_wins[0]);

    window_set_text_color(term_wins[0], 15, 0);
    if (recovery_mode) window_set_title(term_wins[0], "recovery");
    shell_prompt(term_wins[0]);
    if (recovery_mode && (crash_win = recovery_crash_window()) >= 0) window_set_focus(crash_win);

    // PID 1 is spawned on FIRST `run` (lazy): the boot-time spawn raced
    // init's fork/exec children against the entry drain (bisected 2026-09-08:
    // boot-spawned init forked sh but exec never dispatched AND the run path
    // wedged while init's wait-storm owned ring 3). Deferring to first use
    // keeps boot deterministic; the shell path stays fully working until
    // then (fail-soft: no userland, no wedge). See shell_execute_run().
    // (No code here — the arm lives in shell_execute_run, first call.)

    // Init networking (full stack: PCI + RTL8139 + ARP + IP + ICMP)
    net_init();
    net_set_event_callback(on_net_event);

    // Seed the ChaCha20 CPRNG used by the TLS client for key material.
    // Honest model (review 2026-09-10 #4, tiers cryptoholes #1): the MAC
    // is PUBLIC — it enters only as domain separation (rand_personalize,
    // never counted). Real classes here: BOOT (RDTSC/RTC). RDRAND/RDSEED
    // opportunistically (rand_hw_init establishes the hardware tier when
    // the CPU has it). Readiness comes later: with hardware, a reseed
    // compressing >= 64B from a window with 2 classes; without, >= 128B
    // with BOOT+TIMER+INPUT lifetime classes (keystrokes typed for the
    // fetch URL and NIC RX both stir INPUT, so the first user-initiated
    // fetch always follows qualifying input). rand_bytes() fails closed
    // until then — no TLS without established entropy.
    {
        uint8_t* mac = e1000_get_mac();
        rand_personalize(mac, 6);
        uint8_t seed[32];
        uint64_t tsc = 0;
        { uint32_t tsc_lo_, tsc_hi_; __asm__ volatile("rdtsc" : "=a"(tsc_lo_), "=d"(tsc_hi_)); tsc = ((uint64_t)tsc_hi_ << 32) | tsc_lo_; }
        for (int i = 0; i < 32; i++)
            seed[i] = (uint8_t)(((tsc >> ((i & 7) * 8)) & 0xFF) ^ (i * 0x9E));
        rand_seed(seed);
        for (int s = 0; s < 16; s++) {
            uint64_t t2 = 0;
            { uint32_t tsc_lo_, tsc_hi_; __asm__ volatile("rdtsc" : "=a"(tsc_lo_), "=d"(tsc_hi_)); t2 = ((uint64_t)tsc_hi_ << 32) | tsc_lo_; }
            uint8_t sample[32];
            for (int i = 0; i < 32; i++)
                sample[i] = (uint8_t)(((t2 >> ((i & 7) * 8)) & 0xFF) ^ (s * 37 + i));
            rand_stir_src(sample, RAND_SRC_BOOT);
        }
        // Jitter entropy (cryptoholes follow-up): time tight loops of
        // port-I/O + memory churn with RDTSC. Each delta's low bits carry
        // host scheduling/interrupt jitter — the one source even a coarse
        // virtual TSC cannot fully flatten (jitterentropy-lite). Stirred
        // as BOOT class (boot-time source by definition); the tier gates
        // still require TIMER+INPUT (or hardware) before readiness.
        // ~16k port reads ≈ milliseconds at boot.
        for (int s = 0; s < 16; s++) {
            uint64_t t0 = 0, t1 = 0;
            { uint32_t tsc_lo_, tsc_hi_; __asm__ volatile("rdtsc" : "=a"(tsc_lo_), "=d"(tsc_hi_)); t0 = ((uint64_t)tsc_hi_ << 32) | tsc_lo_; }
            uint8_t sink = 0;
            for (volatile int k = 0; k < 1000; k++)
                sink ^= inb(0x80);
            { uint32_t tsc_lo_, tsc_hi_; __asm__ volatile("rdtsc" : "=a"(tsc_lo_), "=d"(tsc_hi_)); t1 = ((uint64_t)tsc_hi_ << 32) | tsc_lo_; }
            uint64_t dt = t1 - t0;
            uint8_t sample[32];
            for (int i = 0; i < 32; i++)
                sample[i] = (uint8_t)(((dt >> ((i & 3) * 8)) & 0xFF) ^ (uint8_t)(s * 53 + i) ^ sink);
            rand_stir_src(sample, RAND_SRC_BOOT);
        }
        serial_printf("[rand] CPRNG seeded (hw=%d), ready=%d (TIMER class pending)\n",
                      rand_hw_init(), rand_ready());
    }

    // Eager ECDSA curve contexts (Montgomery params for P-256/P-384) so no
    // first-verify lazy build can race preemption (review 2026-09-10 #11).
    ec_init();

    // Wall clock for certificate validity checking (CMOS RTC, port I/O).
    {
        x509_time now;
        if (rtc_read(&now) == 0) {
            x509_set_now(&now);
            serial_printf("[rtc] wall clock: %04d-%02d-%02d %02d:%02d:%02d\n",
                          now.year, now.month, now.day,
                          now.hour, now.minute, now.second);
        } else {
            // No clock: cert_verify now FAILS CLOSED (review 2026-09-10 #2)
            // — HTTPS refuses every chain rather than trusting build-date
            // validity forever. HTTP still works; fix the CMOS battery.
            serial_puts("[rtc] CMOS read failed, no clock: HTTPS disabled (fail-closed)\n");
        }
    }

    // Init input
    mouse_init_fb();
    xhci_init(mboot_phys);      // USB controller + a USB mouse (laptops without a PS/2 pointer); fail-safe
    rtwpci_init();              // the built-in Realtek Wi-Fi card, if any (registers mapped now; started by `wifi start` / wifigui)
    i2chid_init(mboot_phys);    // I2C-HID touchpad (only when the AML describes one); fail-safe
    keyboard_init();
    keyboard_set_callback(on_key_irq);
    keyboard_set_ext_callback(on_key_ext_irq);
    // Capture the main-loop thread's live RSP/RBP into pid 0 BEFORE sti:
    // the preemption stub saves/restores p->rsp per thread, and process_init
    // ran one frame up (its RSP capture is stale by a frame). This is the
    // exact thread the timer will preempt — seed it precisely. Also arm
    // pid 0's slice (first tick decrements instead of expiring at boot).
    {
        extern void process_capture_idle_rsp(void);
        process_capture_idle_rsp();
    }
    process_idle_arm();
    sti();

    // Main loop
    static uint32_t why_composed, why_cursor, why_mouse, why_fetch, why_okai, why_mplay;
    static uint32_t main_loops = 0;
    static uint64_t halted_cyc = 0, busy_t0 = 0;
    while (1) {
        main_loops++;
        if (prof_on) stall_report();
        stall_beat = tick_count;
        { PROF_BEGIN(PZ_KEYS); keys_dispatch(); PROF_END(PZ_KEYS); }
        {   // Linux subsystem: every runnable program gets a slice; the shell prompt returns when the foreground one exits
            lx_poll();
            { extern void lx_fb_poll(void); lx_fb_poll(); extern void lx_okwin_poll(void); lx_okwin_poll(); }
            if (lx_fg_pid > 0 && !lx_pid_alive(lx_fg_pid)) { lx_fg_pid = 0; shell_prompt(lx_fg_win); }
        }
        textview_redraw_if_resized();
        // Ring-3 entry drain: the shell (and fork) stage pid+rip+rsp+window
        // into the entry run queue; here is plain ring-0 thread context, so
        // prepare (CR3+RSP0) + IRET below is safe. sys_exit resumes right
        // after the call (trampoline restores the caller frame:
        // RBP/RSI/RDI/RSP + segments): drain signals, unprepare, reap (or
        // leave zombies for wait()), announce, re-enable, loop on.
        // (The legacy single-slot usermode path was retired 2026-09-10;
        // only the queue remains.)
        for (;;) {
            uint64_t rip = 0, rsp = 0;
            int pid = -1, win_id = -1, is_fork_child = 0;
            if (!entry_dequeue(&pid, &rip, &rsp, &win_id)) {
                // queued entry (fork child or run-spawn)
            } else {
                break; // queue empty
            }
            is_fork_child = (pid >= 0) ? sched_fork_take_child((uint32_t)pid) : 0;
            // EXITED-SKIP (2026-09-09: post-hello #PF err=0 cr2=0 rip=0 — a
            // wait-parked parent was re-entered, reaped its zombie, and
            // EXITED... then a STALE queued entry for the same pid (staged
            // before the exit, e.g. fork-child entry + park-resume entry
            // both queued) dequeued into prepare+IRET with user_rip/rsp from
            // a FREED address space (destroy poisoned rsp/rsp0/page_dir to 0
            // → CR3=kernel-PD-fallback... actually page_dir=0 → kernel PD,
            // rip/rsp=stale user values → #PF at CR2==RIP==0 class). Never
            // enter a pid whose slot is UNUSED or whose state is
            // ZOMBIE/EXITED (reaped or awaiting reap — wait() owns it now).
            if (pid >= 0) {
                struct process *chk = process_get((uint32_t)pid);
                if (!chk || chk->state == PROC_ZOMBIE || chk->state == PROC_EXITED) {
                    serial_printf("[drain] skip dead pid=%d\n", pid);
                    continue;
                }
            }
            // WAKE ORDER: a BLOCKED parker with a staged resume whose wake
            // condition holds is re-entered through THIS drain (not its own
            // iret — its trap frame was discarded by the park trampoline).
            // Conditions: wait-park → a matching child is ZOMBIE now;
            // yield/read-park → any queued entry or READY sibling exists, or
            // (read) the kbd queue is non-empty. Otherwise skip (stay
            // BLOCKED until the tick WAKE pass or SIG_CHLD wakes us).
            // Pre-entry fork children (never entered) always run: their
            // queued entry IS their first frame.
            uint32_t park_ret = 0;
            int is_park_resume = 0;
            if (pid >= 0 && !is_fork_child) {
                struct process *dp = process_get((uint32_t)pid);
                if (dp && dp->state == PROC_BLOCKED && dp->entered_ring3) {
                    extern int sched_park_resume(uint32_t, uint64_t *, uint64_t *);
                    extern int sched_park_take(uint32_t, uint32_t*);
                    uint64_t p_rip = 0, p_rsp = 0;
                    if (sched_park_resume((uint32_t)pid, &p_rip, &p_rsp)) {
                        // Staged resume exists: check its wake condition.
                        // Wait-park (ret == -2): wake iff a matching child
                        // is a zombie NOW (reaped by the drain below after
                        // re-entry... actually reaped HERE would be simpler,
                        // but the retry path expects -2-then-reap; instead
                        // wake only on zombie and let the retry reap).
                        uint32_t pret = 0;
                        sched_park_take((uint32_t)pid, &pret);
                        // Peek only (take consumed the flag — re-stage).
                        extern void sched_park_stage(uint32_t, uint64_t, uint64_t, uint32_t);
                        sched_park_stage((uint32_t)pid, p_rip, p_rsp, pret);
                        int wake = 0;
                        if (pret == (uint32_t)-2) {
                            // wait-park: wake iff matching zombie exists
                            struct process *me = process_get((uint32_t)pid);
                            if (me) {
                                for (int s = 0; s < MAX_PROCESSES; s++) {
                                    struct process *c = process_get_by_slot(s);
                                    if (!c) continue;
                                    if (c->parent_pid != me->pid) continue;
                                    if (c->state == PROC_ZOMBIE || c->state == PROC_EXITED) { wake = 1; break; }
                                }
                            }
                        } else {
                            // yield/read-park: wake iff work exists.
                            // READ-PARK EXTRA RULE (2026-09-09: sh typed
                            // /bin/hello but never ran it — the offer sat in
                            // the queue while sh slept BLOCKED: yield-wake
                            // needs a queued entry or READY sibling, but a
                            // kbd offer is neither. A parked READER with a
                            // non-empty kbd queue is ALWAYS woken (the line
                            // it waits for is already there).
                            extern int sys_proc_kbd_pending(void);
                            wake = entry_pending_any() ? 1 : 0;
                            if (!wake && sys_proc_kbd_pending()) wake = 1;
                            if (!wake) {
                                for (int s = 0; s < MAX_PROCESSES; s++) {
                                    struct process *c = process_get_by_slot(s);
                                    if (!c || c->pid == 0) continue;
                                    if (c->state == PROC_READY && c->entered_ring3) { wake = 1; break; }
                                }
                            }
                        }
                        if (wake) {
                            // Consume the staged resume for real this time.
                            sched_park_take((uint32_t)pid, &park_ret);
                            // WAKE-TRACE (bisect 2026-09-09: post-hello #PF
                            // rip=rsp=0 — find who enters zeros).
                            serial_printf("[wake] pid=%d rip=%lx rsp=%lx ret=%d\n",
                                          pid, p_rip, p_rsp, (int)park_ret);
                            rip = p_rip; rsp = p_rsp;
                            is_park_resume = 1;
                            dp->state = PROC_READY;
                            dp->ticks_left = SCHED_SLICE_TICKS;
                        } else {
                            continue; // stay parked
                        }
                    } else {
                        continue; // BLOCKED with no resume (legacy) — skip
                    }
                }
            }
            // Fork children resume via the entry drain (no live frame yet):
            // DEFERRAL GUARD (bisected 2026-09-08: exec garbage + child #PF —
            // a tick between drain-dequeue and IRET captures the DRAIN's
            // half-built register frame as the child's "thread", then the
            // drain IRETs anyway: two entries, one pid, garbage resume).
            // entered=0/unseed did NOT fix it (tick still raced the window).
            // Correct fix: CLOSE the window — hold the switch busy-guard
            // across the whole dequeue→IRET sequence so the tick CANNOT
            // switch mid-drain (it returns immediately, retries next tick —
            // by then the child has entered and owns a real frame). The IRET
            // itself runs with IF clear on this path (IRQ gates), and the
            // drain re-enables after resume; the guard is released on every
            // exit path below (park-continue, post-exit) — grep switch_busy.
            {
                extern volatile int switch_busy;
                switch_busy = 1;
                __asm__ volatile("cli" ::: "memory");
            }
            if (is_fork_child) {
                struct process *fc = process_get((uint32_t)pid);
                if (fc) fc->entered_ring3 = 1;
            }
            serial_puts("[usermode] entering ring 3 from main loop\n");
            // Stash the drain pid BEFORE the IRET (locals go stale across
            // enter/exit — re-captured after resume for the reap check).
            if (pid >= 0) drain_stash_pid(pid);
            // Activate the process's private address space + trap stack BEFORE
            // the IRET: ring-3 fetches and INT 0x80 traps must land in ITS
            // space, not the kernel PD. (Previously mapped into the shared
            // kernel PD — leaked user bits there permanently.)
            if (pid >= 0) sched_prepare((uint32_t)pid);
            // Mark entered BEFORE the IRET (preemption then treats this as
            // a live thread with a real saved frame — which it is after the
            // first tick saves it; the seed frame covers the gap before).
            if (pid >= 0) {
                struct process *ent = process_get((uint32_t)pid);
                if (ent) ent->entered_ring3 = 1;
            }
            // Fork child: RAX forced 0 by the enter path (see isr.asm), so
            // ring-3 observes fork() == 0. Park resume: staged RAX likewise.
            // Plain calls BEFORE the enter asm (flags live in .bss — safe
            // against the asm's RAX clobber). Never both (a pid is either a
            // fresh child or a resumed parker, not both — fork wins).
            // FORK-TRACE (input-bug bisect 2026-09-08): prove the flag path.
            if (is_fork_child) {
                serial_printf("[fork-enter] pid=%d rip=%lx rsp=%lx RAX=0\n",
                              pid, rip, rsp);
            }
            if (is_fork_child) enter_user_mode_fork_child();
            else if (is_park_resume) { enter_user_mode_park_ret(park_ret); syscall_load_park_regs((uint32_t)pid); }
            // ENTER-TRACE (bisect 2026-09-09: post-hello #PF rip=rsp=0 —
            // prove every IRET's target; the crash enters pid 4 with zeros
            // and NO [wake]/[fork-enter]/[kbd-wake] line precedes it).
            serial_printf("[enter] pid=%d rip=%lx rsp=%lx fork=%d park=%d\n",
                          pid, rip, rsp, is_fork_child, is_park_resume);
            enter_user_mode(rip, rsp);
            // RESUMED VIA TRAMPOLINE: sys_exit or a park jumped here with the callee-saved registers and the stack pointer restored.
            // NOTE: NO sti here. The trampoline ran cli, and the preemptive
            // scheduler needs IF managed by the switch paths, not blanket
            // set: an sti here opens a preemption window INSIDE the exit
            // sequence (unprepare/reap touch CR3 + free pages — a tick there
            // switches onto freed stacks/PDs → #PF at CR2==RIP in
            // context_switch, bisected 2026-09-08). IRQs stay off until the
            // exit sequence completes; the next loop iteration's hlt (idle)
            // or the next switch_to's sti re-enables.
            // Re-capture the drain pid (locals lived in registers/stack slots
            // across the IRET — the trampoline restored RBP/RSI/RDI/RSP but
            // RBX/RAX/RCX/RDX are STALE (entry clobbered RBX, idt hijack
            // clobbered RAX). The reap probe proved it: pid read 0 post-resume
            // (should be 1) → reap skipped → zombie never freed → next tick
            // switched to the dead slot (bisected 2026-09-08: [reapchk] pid=0
            // post-Back, then [sw] 0->1 into the zombie).
            // Parked return: the drain IRETed into ring 3, but the process
            // PARKED (wait-no-zombie / yield / read-empty) instead of
            // exiting — the park trampoline resumed the main loop right here
            // (same resume path as sys_exit: caller frame restored, pid
            // re-captured from the stash). Distinguish exit from park via
            // PCB state: ZOMBIE/EXITED = real exit (reap path below); anything
            // else = parked (reap NOTHING, announce NOTHING — the thread is
            // live and will be re-entered by the drain once woken).
            pid = -1;
            {
                extern int drain_last_pid(void);
                pid = drain_last_pid();
            }
            // Parked? (process alive, not a zombie) → stage its resume
            // (BLOCKED + trapped RIP/RSP/retval already saved by the arm),
            // re-arm the exit latch, sti, and continue the drain loop so
            // queued siblings run THIS iteration. The parker is re-entered
            // later via enter_user_mode(park_rip/rsp) with the staged RAX
            // (park_ret_pending flag, fork-child-style).
            {
                struct process *pp = (pid >= 0) ? process_get((uint32_t)pid) : 0;
                if (pp && pp->state != PROC_ZOMBIE && pp->state != PROC_EXITED) {
                    // Drain-side pid getters (NOT self-slot: the drain runs
                    // as pid 0; self-slot reads slot 0's empty park state —
                    // bisected 2026-09-09: parked readers staged RIP=RSP=0
                    // and slept forever).
                    extern uint64_t syscall_park_rip_for(uint32_t pid);
                    extern uint64_t syscall_park_rsp_for(uint32_t pid);
                    extern uint32_t syscall_take_park_ret_for(uint32_t pid);
                    extern void sched_park_stage(uint32_t pid, uint64_t rip, uint64_t rsp, uint32_t ret);
                    uint64_t p_rip = syscall_park_rip_for((uint32_t)pid);
                    uint64_t p_rsp = syscall_park_rsp_for((uint32_t)pid);
                    uint32_t pret = syscall_take_park_ret_for((uint32_t)pid);
                    // PARK-TRACE (bisect 2026-09-09): prove the drain stages
                    // the parker's real resume (not slot-0 zeros).
                    serial_printf("[park] pid=%d rip=%lx rsp=%lx ret=%d\n",
                                  pid, p_rip, p_rsp, (int)pret);
                    pp->state = PROC_BLOCKED;
                    pp->ticks_left = SCHED_SLICE_TICKS;
                    sched_park_stage((uint32_t)pid, p_rip, p_rsp, pret);
                    syscall_can_exit = 1;
                    // PARK-HOME INVARIANT (2026-09-08: e1000_poll #PF err=0
                    // cr2=0x8001c rsp=garbage after park cycles — the park
                    // trampoline resumes the drain with the PARKED process's
                    // PD still live + ITS RSP0 armed. Any IRQ before the next
                    // prepare (timer → sched_tick → e1000_poll → DMA decode)
                    // runs on the wrong address space/stack. Restore kernel
                    // PD + idle RSP0 here (same as the exit path below); the
                    // parker's resume re-prepares at re-entry.)
                    sched_unprepare();
                    {
                        extern volatile int switch_busy;
                        switch_busy = 0;
                    }
                    __asm__ volatile("sti" ::: "memory");
                    continue;
                }
            }
            syscall_can_exit = 0;
            // Safe-point signal drain (default actions: TERM→zombie+notify).
            sys_proc_drain_signals();
            // Back on the kernel PD + idle trap stack: the process's private
            // space was live during ring 3. Restore both BEFORE touching any
            // kernel state (window buffers, serial-adjacent heap) — the user
            // PD shares the high map, but its low half is private and its TLB
            // entries are stale for kernel work.
            sched_unprepare();
            // Reap policy: the legacy usermode path (parent_pid == 0, no
            // waiter) reaps immediately; `run` foreground leaves the zombie
            // for the waiter below (which prints status); fork children stay
            // for ring-3 wait(). Exited-without-zombie (legacy stub) reaps.
            int run_done_code = -1;
            {
                struct process *done = (pid >= 0) ? process_get((uint32_t)pid) : 0;
                if (done && done->state == PROC_ZOMBIE) {
                    if (pid == run_wait_pid) {
                        // Foreground run child: capture status, reap now,
                        // disarm waiter (announced below with the code).
                        run_done_code = done->exit_code;
                        sched_reap((uint32_t)pid);
                        // keep run_wait_win for the announcement below
                        run_wait_pid = -1;
                    } else if (done->parent_pid == 0) {
                        if (pid >= 0) sched_reap((uint32_t)pid);
                    }
                } else if (pid >= 0) {
                    // Exited without zombie (legacy stub path) — reap now.
                    struct process *d2 = process_get((uint32_t)pid);
                    if (d2) sched_reap((uint32_t)pid);
                }
            }
            {
                int fw = window_get_focused();
                if (fw >= 0) {
                    window_puts(fw, "back from user mode.\n");
                    shell_prompt(fw);
                }
            }
            serial_puts("Back from user mode.\n");
            // Foreground-run status line (into the OWNING window, not
            // focused — the user may have clicked elsewhere mid-run).
            if (run_done_code >= 0) {
                int ow = run_wait_win;
                if (ow < 0 || !window_get(ow)) ow = window_get_focused();
                if (ow >= 0) {
                    window_puts(ow, "[run] exit code ");
                    {
                        char cb[12]; int cbi = 0, tv = run_done_code;
                        char rv[12]; int ri = 0;
                        if (tv == 0) cb[cbi++] = '0';
                        while (tv > 0 && cbi < 11) { rv[ri++] = '0' + (tv % 10); tv /= 10; }
                        while (ri > 0) cb[cbi++] = rv[--ri];
                        cb[cbi] = 0;
                        window_puts(ow, cb);
                    }
                    window_put_char(ow, '\n');
                    shell_prompt(ow);
                }
                serial_printf("[run] exit code %d\n", run_done_code);
                run_wait_win = -1;
            }
            // Exit sequence done (CR3 home, slot reaped-or-zombied): IRQs
            // back on for the poll/draw tail of this iteration. Also release
            // the drain deferral guard (held since dequeue — see above) so
            // the tick can switch again (the entered child now owns a real
            // frame; races are over). Release ONLY when the drain queue is
            // empty: with entries still staged (fork child behind a finished
            // parent, init behind run) the next for-iteration dequeues
            // straight into another IRET — keep the guard across it (it
            // re-arms at the top of the loop anyway; releasing here would
            // open the race window between iterations).
            {
                extern volatile int switch_busy;
                extern int entry_pending_any(void);
                if (!entry_pending_any()) switch_busy = 0;
            }
            __asm__ volatile("sti" ::: "memory");
        }
        // OFFER-WAKE CONSUME (see on_keypress: IRQ context must never IRET).
        // Plain thread context here: wake-enter the oldest BLOCKED entered
        // reader with a staged resume so it consumes the just-offered line.
        // Runs BEFORE the poll/draw tail (the reader may exit/park again —
        // its tail is the drain's abbreviated resume path, same as the IRQ
        // attempt but on a valid caller frame).
        if (kbd_wake_armed) {
            kbd_wake_armed = 0;
            extern int sched_park_resume(uint32_t, uint64_t *, uint64_t *);
            extern int sched_park_take(uint32_t, uint32_t*);
            extern void enter_user_mode_park_ret(uint32_t v);
            for (int s = 0; s < 16; s++) {
                struct process *rp = process_get_by_slot(s);
                if (!rp || rp->pid == 0) continue;
                if (rp->state != PROC_BLOCKED) continue;
                if (!rp->entered_ring3) continue;
                uint64_t r_rip = 0, r_rsp = 0;
                uint32_t rret = 0;
                if (!sched_park_resume((uint32_t)rp->pid, &r_rip, &r_rsp)) continue;
                sched_park_take((uint32_t)rp->pid, &rret);
                if (rret == (uint32_t)-2) {
                    // WAIT-park, not a reader: a keyboard line is never
                    // actionable for a waiter (it only wakes on zombie
                    // children). Re-stage untouched and keep scanning —
                    // taking the oldest BLOCKED slot unconditionally let
                    // wait-parked init steal every line sh was parked on
                    // (slot 1 always beat slot 2: deterministic starvation).
                    extern void sched_park_stage(uint32_t, uint64_t, uint64_t, uint32_t);
                    sched_park_stage((uint32_t)rp->pid, r_rip, r_rsp, rret);
                    continue;
                }
                serial_printf("[kbd-wake] pid=%d rip=%lx rsp=%lx\n",
                              rp->pid, r_rip, r_rsp);
                {
                    extern volatile int switch_busy;
                    switch_busy = 1;
                    __asm__ volatile("cli" ::: "memory");
                }
                drain_stash_pid(rp->pid);
                // READY BEFORE prepare (process_switch refuses BLOCKED —
                // the parked thread has no live frame; its resume is an
                // entry-drain IRET, never a CR3 handoff. Mark READY first so
                // the handoff is legal; the IRET below is the real resume).
                rp->state = PROC_READY;
                rp->ticks_left = SCHED_SLICE_TICKS;
                sched_prepare((uint32_t)rp->pid);
                rp->entered_ring3 = 1;
                rp->ticks_left = SCHED_SLICE_TICKS;
                enter_user_mode_park_ret(rret);
                syscall_load_park_regs((uint32_t)rp->pid);
                serial_printf("[enter] pid=%d rip=%lx rsp=%lx fork=0 park=1 (kbd-wake)\n",
                              rp->pid, r_rip, r_rsp);
                enter_user_mode(r_rip, r_rsp);
                // Resumed via trampoline (park or exit — same resume shape
                // as the drain: caller frame restored, pid from the stash).
                {
                    extern int drain_last_pid(void);
                    int wpid = drain_last_pid();
                    struct process *wpp = (wpid >= 0) ? process_get((uint32_t)wpid) : 0;
                    if (wpp && wpp->state != PROC_ZOMBIE && wpp->state != PROC_EXITED) {
                        uint64_t wp_rip = syscall_park_rip_for((uint32_t)wpid);
                        uint64_t wp_rsp = syscall_park_rsp_for((uint32_t)wpid);
                        uint32_t wpret = syscall_take_park_ret_for((uint32_t)wpid);
                        wpp->state = PROC_BLOCKED;
                        wpp->ticks_left = SCHED_SLICE_TICKS;
                        sched_park_stage((uint32_t)wpid, wp_rip, wp_rsp, wpret);
                    }
                    sched_unprepare();
                    {
                        extern volatile int switch_busy;
                        extern int entry_pending_any(void);
                        if (!entry_pending_any()) switch_busy = 0;
                    }
                    __asm__ volatile("sti" ::: "memory");
                }
                break; // one wake per offer
            }
        }
        // Poll network for incoming packets
        { PROF_BEGIN(PZ_NET); e1000_poll(); PROF_END(PZ_NET); }
        { PROF_BEGIN(PZ_XHCI); xhci_poll(); PROF_END(PZ_XHCI); }     // USB mouse reports and hot-plug (polled; nothing interrupts for it)
        { PROF_BEGIN(PZ_RTW); rtw_poll(); PROF_END(PZ_RTW); }        // Wi-Fi adapter: received frames, scanning
        wifigui_poll();   // the Wi-Fi window
        fileman_poll();   // the /k file manager (hover, VFS refresh)
        textview_tick();  // smooth wheel in text viewers
        window_scroll_tick(); // smooth terminal scrollback
        gamewin_poll();   // the game window (held keys, physics, picture)
        graphics_display_poll(); // the Cherry Trail display block wakes late: adopt the i915 backend when it does
        { PROF_BEGIN(PZ_I2C); i2chid_poll(); PROF_END(PZ_I2C); }     // I2C-HID touchpad reports (polled, 100 Hz)
        if (!recovery_mode) { PROF_BEGIN(PZ_KLOG); klog_poll(); PROF_END(PZ_KLOG); }     // the log on the boot stick (only when the flash tool marked it)
        { PROF_BEGIN(PZ_NET); net_poll(); PROF_END(PZ_NET); }
        { PROF_BEGIN(PZ_FETCH); fetch_poll(); PROF_END(PZ_FETCH); }  // drive the HTTP/HTTPS fetch engine (parallel, keep-alive)
        // Persist TOFU pins on change (write-through VFS, same as editor).
        {
            extern int tls_pin_dirty(void);
            extern void tls_pin_clean(void);
            extern uint32_t tls_pin_export(uint8_t* out, uint32_t cap);
            if (tls_pin_dirty()) {
                static uint8_t pinbuf[1024];
                uint32_t n = tls_pin_export(pinbuf, sizeof(pinbuf));
                if (n > 0 && fs_write("/.pins", pinbuf, (int)n) > 0) {
                    tls_pin_clean();
                    serial_puts("[pins] pin store saved\n");
                }
            }
        }
        // Refresh the RNG seed file once per boot after readiness
        // (cryptoholes follow-up — Linux random-seed pattern): the next
        // boot stirs these bytes, so even two bit-identical VM boots
        // diverge. Write-once gust (flag-gated); failures are silent —
        // the seed is continuity bonus, never a readiness input.
        {
            extern int rand_ready(void);
            extern int rand_bytes(uint8_t* out, uint32_t len);
            static int seed_saved = 0;
            if (!seed_saved && rand_ready()) {
                static uint8_t seedbuf[64];
                if (rand_bytes(seedbuf, sizeof(seedbuf))) {
                    if (fs_write("/.rngseed", seedbuf, sizeof(seedbuf)) > 0)
                        serial_puts("[rand] seed file refreshed\n");
                    seed_saved = 1;
                }
            }
        }

        // Legacy completion poll: the trampoline path above already announces
        // inline AND latches user_exited (hijack calls note_exited) — so by
        // the time we get here the latch is ALWAYS set after a trampoline
        // exit. Drain it silently (no second announcement).
        user_mode_poll_finished();

        int mx = mouse_get_x();
        int my = mouse_get_y();
        int mb = mouse_get_left_button();

        // Mouse wheel → scroll the okai window under the cursor, or the
        // terminal's scrollback (same wheel model as the browser).
        int wheel = mouse_get_scroll();
        { extern void lx_okwin_wheel(int); if (wheel) lx_okwin_wheel(wheel); }
        if (wheel != 0) {
            int wid = window_from_point(mx, my);
            if (wid >= 0) {
                int br_id = okai_find_by_win(wid);
                if (br_id >= 0) okai_handle_wheel_at(br_id, wheel, mx, my);
                else if (wid == wifigui_win()) wifigui_wheel(wheel);
                else if (wid == fileman_win()) fileman_wheel(wheel);
                else if (textview_owns(wid)) textview_wheel(wid, wheel);
                else if (find_term_idx(wid) >= 0) window_scroll_view(wid, wheel);
            }
        }

        // Button transitions latched by the mouse IRQ (see cursor.c): a fast
        // click's press+release can land entirely between two polls — no
        // polled edge, the click just vanished. Replay each transition through
        // the normal press/release logic at its exact position first.
        { int bx, by, bb;
          while (mouse_button_event(&bb, &bx, &by)) desktop_mouse_input(bx, by, bb & 1); }
        // Press-state watchdog: a garbled pointer packet can leave the press
        // or a drag armed while the hardware button says up — the loop then
        // never halts (spins at 100%) and every next click misfires as a drag
        // (2026-12-02, real panel: "clicks hit wrong things, pretty random").
        // The hardware button state is the truth: drop stale state after a
        // few passes with the button up.
        static int mb_up_passes;
        if (!mb && (mouse_down || drag_win >= 0 || resize_win >= 0)) {
            if (++mb_up_passes >= 3) {
                if (mouse_down || drag_win >= 0 || resize_win >= 0)
                    serial_printf("[mse] stale press state dropped (drag %d resize %d)\n", drag_win, resize_win);
                mouse_down = 0; drag_win = -1; resize_win = -1;
                mb_up_passes = 0;
            }
        } else {
            mb_up_passes = 0;
        }
        desktop_mouse_input(mx, my, mb);


        // Check for pending HTTP responses to save


        // Drive okai: main-document + sub-resource fetches over the single
        // global connection (okai_fetch_owner), coalesced page renders, and
        // the fetch-pill erase. See okai_poll().
        { PROF_BEGIN(PZ_OKAI); okai_poll(); PROF_END(PZ_OKAI); }
        mplay_poll();


        // ---- Window drag: blit, don't re-render ----
        // A move doesn't change the window's own pixels, and the dragged
        // window is focused (topmost), so copying its old rectangle to the
        // new position is pixel-identical to re-rendering — then only the
        // exposed L-strips need recompositing. Re-rendering every cell via
        // the union repair pushed FPS from ~200 to ~15 during drags.
        if (mb && drag_win >= 0) {
            struct window* w = window_get(drag_win);
            if (w) {
                int nx = mx - drag_off_x;
                int ny = my - drag_off_y;
                if (nx < 0) nx = 0;
                if (ny < 0) ny = 0;
                // Windows may slide under the dock: it is an overlay painted
                // after every window, not a reserved work area.
                if (nx + w->w > SCREEN_W) nx = SCREEN_W - w->w;
                if (ny + w->h > SCREEN_H) ny = SCREEN_H - w->h;
                if (ny < 0) ny = 0;

                if (nx != w->x || ny != w->y) {
                    int ox = w->x, oy = w->y, ow = w->w, oh = w->h;
                    // A dirty window below cannot overwrite this dragged window:
                    // it is topmost, and window_draw clips lower repaints to the
                    // uncovered part. Never skip the blit here: doing so left the
                    // window unpainted at its new position while its old pixels
                    // stayed behind (the file manager being dirty triggered it).
                    w->x = nx; w->y = ny;
                    graphics_blit_rect(ox, oy, ow, oh, nx - ox, ny - oy);

                    // The shadow moves with the window: recomposite (without it) the union of the old and the new
                    // footprint including shadows, except the window's new rectangle, then cast its shadow there again.
                    int ux, uy, uw, uh, gx = ox, gy = oy, gw = ow, gh = oh;
                    winfx_grow_rect(&gx, &gy, &gw, &gh);
                    winfx_shadow_bounds(drag_win, &ux, &uy, &uw, &uh);
                    { int x1 = gx + gw > ux + uw ? gx + gw : ux + uw, y1 = gy + gh > uy + uh ? gy + gh : uy + uh;
                      if (gx < ux) ux = gx;
                      if (gy < uy) uy = gy;
                      uw = x1 - ux; uh = y1 - uy; }
                    int strip[4][4] = {
                        { ux, uy, uw, ny - uy },                                   // above the new rectangle
                        { ux, ny + oh, uw, uy + uh - (ny + oh) },                  // below
                        { ux, ny, nx - ux, oh },                                   // left
                        { nx + ow, ny, ux + uw - (nx + ow), oh } };                // right
                    for (int s = 0; s < 4; s++) {
                        if (strip[s][2] <= 0 || strip[s][3] <= 0) continue;
                        desktop_paint_rect_skip(drag_win, strip[s][0], strip[s][1], strip[s][2], strip[s][3]);
                        winfx_shadow(drag_win, strip[s][0], strip[s][1], strip[s][2], strip[s][3], 0);
                    }
                    // the blit carried the old corner squares (and what was behind them) along
                    winfx_round_corners(drag_win, nx, ny, nx + ow, ny + oh);
                    // Only the part of the old+new footprint that reaches the dock band can
                    // have overwritten the overlay. Damaging the whole band on every drag
                    // frame repainted ~160K pixels and the full dock for nothing.
                    taskbar_damage(ux, uy, uw, uh);
                }
            }
        }

        // ---- Live resize: band repair ----
        // Interior cells are anchored top-left and unchanged; only the
        // changed bands (old border/grip residue + newly exposed area)
        // need repaint. Content buffers are slack-allocated, no realloc.
        if (mb && resize_win >= 0) {
            struct window* w = window_get(resize_win);
            if (w) {
                int ow = w->w, oh = w->h;
                int was_redraw = needs_redraw;
                window_resize(resize_win,
                              (mx - w->x) + resize_off_w,
                              (my - w->y) + resize_off_h);
                if (!was_redraw && (w->w != ow || w->h != oh)) {
                    int dw = w->w > ow ? w->w - ow : ow - w->w;
                    int dh = w->h > oh ? w->h - oh : oh - w->h;
                    // covers stale border + grip pixels left inside
                    int band = WIN_BORDER + WIN_GRIP_SIZE + 2;
                    if (w->w != ow) {
                        int bx0 = w->x + (ow < w->w ? ow : w->w) - band;
                        int hmax = oh > w->h ? oh : w->h;
                        desktop_paint_rect(bx0, w->y - 10, dw + band + 16, hmax + 32);       // (and the shadow beside and below)
                    }
                    if (w->h != oh) {
                        int by0 = w->y + (oh < w->h ? oh : w->h) - band;
                        int wmax = ow > w->w ? ow : w->w;
                        desktop_paint_rect(w->x - 16, by0, wmax + 32, dh + band + 22);
                    }
                    needs_redraw = 0; // bands above already repaired
                }
            }
        }

        // Mouse movement since the last iteration (FPS accounting; hover
        // state is polled by the chrome/taskbar themselves).
        int cmx, cmy;
        int cursor_moved = 0;
        mouse_get_position(&cmx, &cmy);
        cursor_moved = (cmx != g_last_mouse_x || cmy != g_last_mouse_y);

        // Full redraw on demand (events / mouse movement), capped to at most
        // one per timer tick (100 Hz after the PIT bump), plus a 1-second idle
        // throttle so animations (cursor blink, clock) still advance.
        static uint32_t last_redraw_tick = 0;
        static uint32_t chrome_last_paint = 0; // okai overlay throttle (~33Hz)
        int composed = (needs_redraw || (tick_count - last_redraw_tick >= 100));
        if (composed) {
            // The wallpaper and desktop icons already live in the persistent
            // backbuffer (blitted once at init, repaired per-region on window
            // close/move). We no longer repaint the whole screen every frame,
            // and windows only repaint when they flagged themselves dirty
            // (keystroke, scroll, network data, cursor blink) — see window_draw.
            // Icons are the exception that proves the rule: repainting them
            // on every composed frame draws them OVER clean windows (whose
            // repaint is skipped), so icon boxes bled through terminal title
            // bars. Repaint only when the SET changes (create/delete alters
            // the count; writes never affect icons) — and repair through
            // desktop_paint_rect, not draw_desktop_icons directly: a bare
            // icon repaint would itself cover windows (the /.rngseed write
            // lands mid-session with terminal windows already up). The
            // region repair recomposites wallpaper -> icons -> windows in
            // z-order, so occluded icons stay occluded.
            {
                static int last_icon_count = -1;
                int nc = fs_get_count();
                if (nc != last_icon_count) {
                    int slots = 0;
                    for (int i = 0; i < nc; i++) {
                        const char* nm = fs_get_name(i);
                        if (nm && !icon_file_hidden(nm)) slots++;
                    }
                    int rows = (slots + ICONS_PER_ROW - 1) / ICONS_PER_ROW;
                    if (rows < 1) rows = 1;
                    desktop_paint_rect(0, 0, SCREEN_W,
                        ICON_START_Y + rows * (ICON_SIZE + ICON_LABEL_H + ICON_SPACING));
                    last_icon_count = nc;
                }
            }
            needs_redraw = 0;
            last_redraw_tick = tick_count;
        }

        // Draw windows back-to-front by z-stack. Each okai window's chrome and
        // heading overlay are painted right after the window itself, clipped to
        // the part of the window NOT covered by a higher-z window — so the
        // overlay never bleeds over a covering window, and that covering window
        // does NOT need a forced full repaint every frame (which tanked FPS when
        // a window sat over okai).
        int fx_was_active = winfx_active();
        winfx_step();
        if (fx_was_active) taskbar_damage(0, SCREEN_H - TASKBAR_H, SCREEN_W, TASKBAR_H);
        if (settle_pending) {
            settle_pending = 0;
            desktop_paint_rect(settle_x, settle_y, settle_w, settle_h);
        }
        PROF_BEGIN(PZ_WINDOWS);
        {
            int vis[MAX_WINDOWS], nv = 0;
            for (int i = 0; i < MAX_WINDOWS; i++) {
                struct window* w = window_get(i);
                if (w && w->visible && !w->minimized && !winfx_hides(i)) vis[nv++] = i;
            }
            // insertion sort by z ascending (back to front)
            for (int a = 1; a < nv; a++) {
                int id = vis[a], z = window_get(id)->z, b = a - 1;
                while (b >= 0 && window_get(vis[b])->z > z) { vis[b + 1] = vis[b]; b--; }
                vis[b + 1] = id;
            }
            for (int a = 0; a < nv; a++) {
                int id = vis[a];
                struct window* w = window_get(id);
                int painted = window_draw(id);
                int touched = painted;
                int ob = okai_find_by_win(id);
                if (ob >= 0) {
                    // Clip okai's overlay to the part of its window NOT covered
                    // by a higher-z window, so the overlay never paints over a
                    // covering window (which would otherwise need a forced full
                    // repaint every frame and tank FPS when a window sits over
                    // okai). The covering window is drawn later (higher z) and
                    // already occludes okai's content; okai's overlay only shows
                    // in the uncovered region.
                    //
                    // Throttle: the overlay (tab strip + toolbar + headings)
                    // repaints only when it can visibly change — its window
                    // repainted (scroll/content, which blanks chrome rows),
                    // chrome state changed (addr typing, popup, tabs), a tab
                    // animation runs — plus a ~1Hz safety net so a missed
                    // dirty flag self-heals instead of going stale forever.
                    // (No blinking chrome exists; all inputs are state-driven.)
                    struct okai* okw = okai_get(ob);
                    int want = painted ||
                        (okw && okw->chrome_dirty) ||
                        okai_is_animating(ob) ||
                        okai_ui_needs_paint(ob) ||
                        (tick_count - chrome_last_paint >= 120);
                    if (want) {
                        touched = 1;
                        int rects[64][4], nr = 1;
                        rects[0][0] = w->x; rects[0][1] = w->y;
                        rects[0][2] = w->w; rects[0][3] = w->h;
                        for (int c = a + 1; c < nv; c++) {
                            struct window* hw = window_get(vis[c]);
                            int hx0 = hw->x, hy0 = hw->y,
                                hx1 = hw->x + hw->w, hy1 = hw->y + hw->h;
                            int nr2 = 0, r2[64][4];
                            for (int i = 0; i < nr; i++) {
                                int rx = rects[i][0], ry = rects[i][1],
                                    rw = rects[i][2], rh = rects[i][3];
                                int rx1 = rx + rw, ry1 = ry + rh;
                                if (hx0 >= rx1 || hx1 <= rx || hy0 >= ry1 || hy1 <= ry) {
                                    r2[nr2][0]=rx; r2[nr2][1]=ry; r2[nr2][2]=rw; r2[nr2][3]=rh; nr2++;
                                    continue;
                                }
                                if (rx < hx0) { r2[nr2][0]=rx; r2[nr2][1]=ry; r2[nr2][2]=hx0-rx; r2[nr2][3]=rh; nr2++; }
                                if (rx1 > hx1) { r2[nr2][0]=hx1; r2[nr2][1]=ry; r2[nr2][2]=rx1-hx1; r2[nr2][3]=rh; nr2++; }
                                int lx = rx > hx0 ? rx : hx0, rxr = rx1 < hx1 ? rx1 : hx1;
                                if (ry < hy0) { r2[nr2][0]=lx; r2[nr2][1]=ry; r2[nr2][2]=rxr-lx; r2[nr2][3]=hy0-ry; nr2++; }
                                if (ry1 > hy1) { r2[nr2][0]=lx; r2[nr2][1]=hy1; r2[nr2][2]=rxr-lx; r2[nr2][3]=ry1-hy1; nr2++; }
                            }
                            if (nr2 > 64) nr2 = 64;
                            nr = nr2;
                            for (int i = 0; i < nr; i++) {
                                rects[i][0]=r2[i][0]; rects[i][1]=r2[i][1];
                                rects[i][2]=r2[i][2]; rects[i][3]=r2[i][3];
                            }
                        }
                        okai_paint_overlays_rects(ob, rects, nr);
                        for (int k = 0; k < nr; k++) winfx_shadows_above(w->z, rects[k][0], rects[k][1], rects[k][2], rects[k][3]);   // the overlay repaint erased shadows of windows above
                        for (int k = 0; k < nr; k++) winfx_round_corners(id, rects[k][0], rects[k][1], rects[k][0] + rects[k][2], rects[k][1] + rects[k][3]);
                        // Clear chrome-dirty only once the paint was visible:
                        // a fully-covered window (nr==0) keeps it until the
                        // repair path repaints the overlay on uncover.
                        if (nr > 0) {
                            if (okw) okw->chrome_dirty = 0;
                            chrome_last_paint = tick_count;
                        }
                    }
                }
                if (touched)
                    taskbar_damage(w->x - 24, w->y - 24, w->w + 48, w->h + 48);
            }
        }
        PROF_END(PZ_WINDOWS);
        // FPS: frames actually presented per second (serial is ground truth).
        if (tick_count - last_fps_tick >= 100) {
            fps = frame_count;
            frame_count = 0;
            last_fps_tick = tick_count;
            // loops = main-loop iterations; busy = share of CPU time NOT
            // spent halted (per-frame cost / headroom).
            uint64_t now = rdtsc_now();
            uint64_t span = now - busy_t0;
            // 32-bit math only (no __udivdi3): ~1 s of TSC >> 16 fits easily
            uint32_t sp_k = (uint32_t)(span >> 16), ht_k = (uint32_t)(halted_cyc >> 16);
            if (ht_k > sp_k) ht_k = sp_k;
            unsigned busy = sp_k ? 100 - ht_k * 100 / sp_k : 100;
            serial_printf("[fps] %u loops=%u busy=%u%% awake: composed=%u cursor=%u mouse=%u fetch=%u okai=%u mplay=%u\n", fps, main_loops, busy,
                          why_composed, why_cursor, why_mouse, why_fetch, why_okai, why_mplay); // 1Hz, headless perf ground truth
            extern void okai_jsdbg_dump(void); okai_jsdbg_dump();   // [JSPUMP-DBG]
            { extern uint32_t lx_okwin_presents; if (lx_okwin_presents) { serial_printf("[okwin] presents=%u\n", lx_okwin_presents); lx_okwin_presents = 0; } }
            why_composed = why_cursor = why_mouse = why_fetch = why_okai = why_mplay = 0;
            prof_report();
            main_loops = 0; halted_cyc = 0; busy_t0 = now;
        }
        // Dock: the final overlay. It recomposites the scene under its band
        // and paints the floating plate/clock only when its own state or that
        // band changed. Windows can run behind it; the cursor is still topmost.
        // Drag/resize repairs already damaged the dock band when their rectangles
        // reached it; the overlay itself is unchanged otherwise.
        { PROF_BEGIN(PZ_TASKBAR); taskbar_update(fps); PROF_END(PZ_TASKBAR); }

        // The cursor is not drawn here: it lives on the framebuffer only and
        // is moved by the mouse IRQ (cursor.c); graphics_flush re-blends it
        // over any rows it copies. Moving the mouse costs the scene nothing.
        if (cursor_moved) { g_last_mouse_x = cmx; g_last_mouse_y = cmy; }
        // Honest FPS: count actually-presented frames (a composite or a cursor
        // movement), not main-loop spins.
        if (composed || cursor_moved) frame_count++;

        { PROF_BEGIN(PZ_FLUSH); graphics_flush(); PROF_END(PZ_FLUSH); }
        okai_note_flush();
        if (gfxsum_pending) { gfxsum_pending = 0; gfxsum_report(); }
        static int cursor_live = 0;
        if (!cursor_live) { cursor_enable(); cursor_live = 1; }
        cursor_reassert();

        // Idle: nothing composed, no mouse motion/buttons/wheel, no drag, no
        // fetch in flight, no browser work -> halt until the next interrupt
        // (timer <= 10 ms, keyboard, mouse). The cursor is IRQ-driven, so
        // this costs no pointer latency. Busy-spinning here hammered the
        // e1000's MMIO so hard that QEMU's timer starved and PIT ticks were
        // lost (the kernel clock ran ~30% slow under TCG).
        int ow_now = okai_wants_cpu();    // 0 idle, 1 CPU work, 2 waiting for the network, 3 waiting for a timed animation/render
        {   // why the loop did not sleep (counted per pass, printed with the 1 Hz [fps] line)
            if (composed) why_composed++;
            if (cursor_moved) why_cursor++;
            if (mb || wheel || drag_win >= 0 || resize_win >= 0) why_mouse++;
            if (fetch_free_slots() != FETCH_MAX) why_fetch++;
            if (ow_now == 1) why_okai++;
            if (mplay_wants_cpu()) why_mplay++;
        }
        // Waiting for the network only (a fetch in flight, nothing else to run): packets are polled, so sleep in
        // half-millisecond steps (local APIC timer) instead of spinning; with nothing at all to do, sleep to the next tick.
        int net_wait = fetch_free_slots() != FETCH_MAX || ow_now == 2;
        int lx_soon = lapic_timer_available() && lx_timer_soon();
        int tb_anim = taskbar_busy();
        int timed_wait = ow_now == 3 || winfx_active() || lx_soon || tb_anim;
        if (!composed && !cursor_moved && !mb && !wheel && drag_win < 0 && resize_win < 0 &&
            ow_now != 1 && !mplay_wants_cpu() && !lx_busy() && !tb_anim && ((!net_wait && !timed_wait) || lapic_timer_available())) {
            if (net_wait) lapic_timer_oneshot_us(500);
            else if (lx_soon) lapic_timer_oneshot_us(1000);
            else if (timed_wait) lapic_timer_oneshot_us(3000);
            {   // idle: pay the hypervisor's first-touch cost of heap pages now instead of in the middle of a page load (memory.c)
                uint32_t mhz = cpufreq_tsc_mhz();
                heap_pretouch(mhz ? mhz * (net_wait || timed_wait ? 300u : 6000u) : 400000u);   // 0.3 ms between packet polls, 6 ms when fully idle
                // and parse the adblock filter lists the same way (ablock.c)
                ablock_parse_step(mhz ? mhz * (net_wait || timed_wait ? 300u : 6000u) : 400000u);
            }
            uint64_t h0 = rdtsc_now();
            // A key queued after this iteration's dispatch must not sleep
            // until the next timer tick: check with interrupts off, then
            // "sti; hlt" (sti's one-instruction shadow makes the pair atomic
            // — an IRQ in between still wakes the hlt).
            __asm__ volatile("cli" ::: "memory");
            stall_halted = 1;
            if (key_head == key_tail) __asm__ volatile("sti; hlt" ::: "memory");
            else __asm__ volatile("sti" ::: "memory");
            stall_halted = 0;
            halted_cyc += rdtsc_now() - h0;
            if (prof_on) { prof_cyc[PZ_HALT] += rdtsc_now() - h0; prof_cnt[PZ_HALT]++; }
        }
    }
}
