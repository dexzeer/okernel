// Intel integrated graphics: detection and a read-only report (see i915.h).
#include "i915.h"
extern int gfx_w, gfx_h;
extern int graphics_fb_pitch(void);
#include "devlog.h"
#include "klog.h"

// ---- pure helpers (host-tested, tests/test_i915.c) ------------------------------

struct i915_gen i915_classify(uint16_t id) {
    struct i915_gen g = { 0, "unknown Intel graphics" };
    uint16_t hi = id & 0xFF00;
    switch (hi) {
    case 0x2500: case 0x2700: g.gen = 3; g.name = "i915/i945 (Gen3)"; break;
    case 0x2900: g.gen = 4; g.name = "i965/G33/Q35 (Gen3-4)"; break;
    case 0x2A00: g.gen = 4; g.name = "GM965/GM45 (Gen4)"; break;
    case 0x2E00: g.gen = 4; g.name = "G45/G41 (Gen4)"; break;
    case 0xA000: g.gen = 3; g.name = "Pineview (Gen3)"; break;
    case 0x0000: if (id == 0x0042 || id == 0x0046) { g.gen = 5; g.name = "Ironlake (Gen5)"; } break;
    case 0x0100:                                        // 0x01xx: Sandy Bridge below 0x50, Ivy Bridge above
        if ((id & 0xFF) >= 0x50) { g.gen = 7; g.name = "Ivy Bridge (Gen7)"; }
        else { g.gen = 6; g.name = "Sandy Bridge (Gen6)"; }
        break;
    case 0x0F00: g.gen = 7; g.name = "Bay Trail (Gen7)"; break;
    case 0x0400: case 0x0A00: case 0x0C00: case 0x0D00: g.gen = 7; g.name = "Haswell (Gen7.5)"; break;
    case 0x1600: g.gen = 8; g.name = "Broadwell (Gen8)"; break;
    case 0x2200: g.gen = 8; g.name = "Cherry Trail (Gen8)"; break;
    case 0x1900: g.gen = 9; g.name = "Skylake (Gen9)"; break;
    case 0x5900: g.gen = 9; g.name = "Kaby Lake (Gen9.5)"; break;
    case 0x3E00: g.gen = 9; g.name = "Coffee Lake (Gen9.5)"; break;
    case 0x9B00: g.gen = 9; g.name = "Comet Lake (Gen9.5)"; break;
    case 0x3100: g.gen = 9; g.name = "Gemini Lake (Gen9)"; break;
    case 0x5A00: case 0x1A00: g.gen = 9; g.name = "Broxton (Gen9)"; break;
    case 0x8A00: g.gen = 11; g.name = "Ice Lake (Gen11)"; break;
    case 0x4500: g.gen = 11; g.name = "Elkhart Lake (Gen11)"; break;
    case 0x9A00: g.gen = 12; g.name = "Tiger Lake (Gen12)"; break;
    case 0x4C00: g.gen = 12; g.name = "Rocket Lake (Gen12)"; break;
    case 0x4600: case 0x4680: g.gen = 12; g.name = "Alder Lake (Gen12)"; break;
    case 0x4900: g.gen = 12; g.name = "DG1 (Gen12)"; break;
    case 0xA700: g.gen = 12; g.name = "Raptor Lake (Gen12)"; break;
    case 0x7D00: g.gen = 12; g.name = "Meteor Lake (Xe-LPG)"; break;
    default: break;
    }
    if (g.gen == 0 && (id & 0xFF00) == 0x3E00) { g.gen = 9; g.name = "Coffee Lake (Gen9.5)"; }
    return g;
}

// Valleyview (Bay Trail 0F30-0F33) and Cherryview (Cherry Trail/Braswell 22B0-22B3) put the whole display engine
// 0x180000 bytes into BAR0; every other generation has it at offset 0. (The first `gpu` from a real Cherry Trail
// laptop read all pipes as 0 because of this.)
uint32_t i915_display_base(uint16_t id) {
    return ((id & 0xFFF0) == 0x0F30 || (id & 0xFFF0) == 0x22B0) ? 0x180000u : 0;
}

// Plane control register: display plane A..C control (DSPCNTR on gen<=8,
// PLANE_CTL on gen>=9). Bit 31 enables the plane in both.
int i915_plane_enabled(uint8_t gen, uint32_t ctl) { (void)gen; return (ctl >> 31) & 1; }

const char* i915_plane_format(uint8_t gen, uint32_t ctl) {
    if (gen >= 9) {                                     // PLANE_CTL bits 27:24
        switch ((ctl >> 24) & 0xF) {
        case 0x2: return "YUV 4:2:2";
        case 0x4: return "XRGB 8888";
        case 0x5: return "XBGR 8888";
        case 0x6: return "XRGB 2:10:10:10";
        case 0x7: return "XBGR 2:10:10:10";
        case 0x8: return "RGB 565";
        case 0xC: return "XRGB 16:16:16:16 float";
        default: return "other";
        }
    }
    switch ((ctl >> 26) & 0xF) {                        // DSPCNTR bits 29:26
    case 0x2: return "8bpp indexed";
    case 0x5: return "RGB 565";
    case 0x6: return "XRGB 8888";
    case 0x7: return "ARGB 8888";
    case 0x8: return "XRGB 2:10:10:10";
    case 0xA: return "XBGR 2:10:10:10";
    default: return "other";
    }
}

int i915_plane_tiling(uint8_t gen, uint32_t ctl) {
    if (gen >= 9) {                                     // PLANE_CTL bits 12:10
        uint32_t t = (ctl >> 10) & 7;
        return t == 0 ? 0 : t == 1 ? 1 : t == 4 ? 2 : 3;
    }
    return (ctl >> 10) & 1 ? 1 : 0;                     // DSPCNTR bit 10: X tiled
}

int i915_pte_valid(uint8_t gen, uint32_t lo) { (void)gen; return lo & 1; }

uint64_t i915_pte_phys(uint8_t gen, uint32_t lo, uint32_t hi) {
    if (gen >= 8)                                       // 64-bit PTE: address bits 38:12
        return ((uint64_t)(hi & 0x7F) << 32) | (lo & 0xFFFFF000u);
    if (gen >= 6)                                       // 32-bit PTE: bits 11:4 hold address bits 39:32
        return ((uint64_t)((lo >> 4) & 0xFF) << 32) | (lo & 0xFFFFF000u);
    return lo & 0xFFFFF000u;
}

// Is this pipe healthy enough to take over: geometry and stride match our
// backbuffer, and (when a bootloader framebuffer exists) the plane's GTT entry
// points exactly at it - the register map is then known-good, not guessed.
int i915_pipe_healthy(const struct i915_pipe* pi, int w, int h, uint64_t fbphys, uint32_t fbpidx) {
    if (pi->w != (uint32_t)w || pi->h != (uint32_t)h) return 0;
    // The GRUB framebuffer lives in STOLEN memory behind the aperture: its mboot address is the
    // aperture window (BAR2 + k*4K), while the plane's PTE targets the stolen page under it. Compare
    // by the aperture page index (fbphys may not be a real physical at all on this bus).
    // The stride is NOT checked on the takeover path: the GOP pads the 1366-wide panel to a
    // 1376-pixel stride (5504) and the takeover reprograms DSPSTRIDE to w*4 anyway.
    if (fbpidx != 0xFFFFFFFFu) return pi->surf_valid && (pi->surf >> 12) == fbpidx;
    if (fbphys) return pi->surf_valid && pi->surf_phys == fbphys;
    return pi->stride == (uint32_t)w * 4;
}

// `gpu flip MODE` selector: exact words, no library dependency (the pure section
// also builds on the host, where string.h is not included).
int i915_flip_mode(const char* s) {
    static const char* names[] = { "gop", "ram", "ram2", "ram3", "take" };
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
        const char* a = s, * b = names[i];
        while (*a && *a == *b) { a++; b++; }
        if (*a == *b) return (int)i;                    // both ended: exact match
    }
    return -1;
}

#ifdef KERNEL
#include "display.h"
#include "memlayout.h"
#include "memory.h"
#include "paging.h"
#include "pcix.h"
#include "lapic.h"
#include "serial.h"
#include "string.h"

static struct {
    int found;
    struct pci_loc loc;
    uint16_t did;
    uint8_t rev;
    struct i915_gen g;
    uint64_t bar0, bar0_size, bar2, bar2_size;
    volatile uint8_t* mmio;       // BAR0, uncached (0 if it could not be mapped)
    uint32_t mmio_len;
} I;

// Find the device and map BAR0. Idempotent; 0 = present.
static int i915_locate(void) {
    if (I.found) return I.mmio ? 0 : -1;
    struct pci_loc loc;
    for (int n = 0; pcix_find_class(0x03, 0xFF, n, &loc); n++) {
#ifdef I915_TEST_VENDOR        /* test build: pose as the Intel device (QEMU has none) */
        if ((pcix_read32(loc, 0) & 0xFFFF) != I915_TEST_VENDOR) continue;
#else
        if ((pcix_read32(loc, 0) & 0xFFFF) != 0x8086) continue;
#endif
        I.found = 1;
        I.loc = loc;
        I.did = (uint16_t)(pcix_read32(loc, 0) >> 16);
        I.rev = pcix_read8(loc, 0x08);
        I.g = i915_classify(I.did);
#ifdef I915_TEST_GEN
        I.g.gen = I915_TEST_GEN;
#endif
        int is_mem, above;
        I.bar0 = pcix_bar(loc, 0, &is_mem, &above);
        I.bar0_size = pcix_bar_size(loc, 0);
        I.bar2 = pcix_bar(loc, 2, &is_mem, &above);
        I.bar2_size = pcix_bar_size(loc, 2);
        serial_printf("[i915] Intel graphics %x:%x rev %x at %d:%d.%d: %s, BAR0 %x (%u KB), aperture %x (%u MB)\n",
                      0x8086, I.did, I.rev, loc.bus, loc.dev, loc.fn, I.g.name,
                      (uint32_t)I.bar0, (uint32_t)(I.bar0_size >> 10), (uint32_t)I.bar2, (uint32_t)(I.bar2_size >> 20));
        if (I.bar0 && I.bar0_size && I.bar0_size <= 16u * 1024 * 1024) {
            I.mmio = (volatile uint8_t*)paging_map_mmio(I.bar0, I.bar0_size);
            I.mmio_len = I.bar0_size;
        }
        break;
    }
    if (!I.found) return -1;
    return I.mmio ? 0 : -1;
}

static uint32_t rd(uint32_t off) {
    if (!I.mmio || off + 4 > I.mmio_len) return 0xFFFFFFFFu;
    return *(volatile uint32_t*)(I.mmio + off);
}

extern uint64_t graphics_fb_phys(void);   // graphics.c: the bootloader framebuffer's physical address (0 = none)
extern uint32_t* graphics_get_buffer(void);   // graphics.c: the backbuffer (V2P of it feeds the GTT)
extern int graphics_scanout_alloc(void);      // graphics.c: the kernel's own 5504-strided scanout buffer
extern uint32_t* graphics_scanout_base(void);
extern uint64_t graphics_scanout_phys(void);  // V2P of the allocation (never V2P the WC alias: it is 0)
extern void graphics_scanout_use(int on);     // point the flush/cursor path at it (1) or the GOP fb (0)

static void wr(uint32_t off, uint32_t v) {
    if (!I.mmio || off + 4 > I.mmio_len) return;
    *(volatile uint32_t*)(I.mmio + off) = v;
    (void)*(volatile uint32_t*)(I.mmio + off);      // post the write (uncached MMIO)
}

// ---- the display backend: the GOP scanout taken over ---------------------------
//
// The firmware's GOP hands GRUB a configured panel (PLL, DDI, pipe, plane all
// running). We keep that pipeline exactly as it is and only re-point the plane
// surface into the GGTT entries we write ourselves, so the kernel scans out of
// its own backbuffer: no framebuffer copy, no dependence on the bootloader's
// buffer surviving, hardware cursor included. If anything about the pipeline
// does not look exactly like what GRUB was showing, we refuse and log - the
// stick log carries the state for the next iteration.

// CONF/DSP register offsets are WITHIN a pipe's block (pipe_base(p) + offset; the block already
// includes the display base). PIPESRC is its own family: display base + offset + p*0x1000.
// (2026-12-02: adding the display base twice put every pipe read at dbase+0x26xxxx, deep in the
// GTT region — zeros forever, the entire "the block reads flat zero at boot" mystery.)
#define PIPECONF_OFS    0x8u
#define PIPESRC_OFS     0x6001Cu
#define DSPCNTR_OFS     0x180u
#define DSPSTRIDE_OFS   0x188u
#define DSPSURF_OFS     0x19Cu
#define CURA_OFS        0x70080u          // cursor A/B/C do NOT follow the pipe stride
#define CURB_OFS        0x700C0u
#define CURC_OFS        0x700E0u          // CHV only

#define PIPE_ENABLE     0x80000000u
// Cursor control (i915_reg.h): since gen6 (VLV/CHV) there is NO enable bit —
// a non-zero MODE field IS enable. Bits 5:0 = mode: 0x27 = 64x64 ARGB (the
// 8xx-style CURSOR_ENABLE bit 31 is not implemented on this silicon; writing
// it made the readback look like the write was refused when it wasn't).
#define CUR_MODE_64_ARGB 0x27u            // 64x64 ARGB, 256-byte rows
#define CUR_MODE_MASK    0x27u

// struct i915_pipe and i915_pipe_healthy live above (pure section).

// per-pipe register base inside BAR0: A 0x70000, B 0x71000, C 0x74000 on CHV (0x72000 elsewhere)
static uint32_t pipe_base(int pipe) {
    uint32_t dbase = i915_display_base(I.did);
    if (pipe == 0) return dbase + 0x70000u;
    if (pipe == 1) return dbase + 0x71000u;
    return dbase + ((I.did & 0xFFF0) == 0x22B0 ? 0x74000u : 0x72000u);
}

// Find the enabled pipe whose plane scans a linear XRGB8888 surface.
static int i915_scan_pipe(struct i915_pipe* out) {
    for (int p = 0; p < 3; p++) {
        uint32_t base = pipe_base(p);
        uint32_t conf = rd(PIPECONF_OFS + base);
        if (conf == 0xFFFFFFFFu) continue;              // no such pipe
        if (!(conf & PIPE_ENABLE)) continue;            // pipe off
        // PIPESRC does NOT live in the pipe-base family: its own per-pipe stride is 0x1000
        // (A=0x6001C, B=0x6101C, C=0x6201C relative to the display base). The 2026-12-02 sweep on the
        // real laptop found the live PIPESRC at BAR0+0x1E101C = pipe B; reading it with +pipe_base
        // landed at 0x25101C, outside the display window, which is why the boot-time reads saw zeros.
        uint32_t src = rd(i915_display_base(I.did) + PIPESRC_OFS + (uint32_t)p * 0x1000);
        uint32_t pw = (src >> 16) + 1, ph = (src & 0xFFFF) + 1;
        // A live pipe can read PIPECONF=0 (offsets/quirks): the source size is the fingerprint —
        // a sane full-screen size keeps the pipe in the game even without the enable bit.
        if (!(conf & PIPE_ENABLE) && !(pw >= 320 && ph >= 200)) continue;
        uint32_t ctl = rd(DSPCNTR_OFS + base);
        if (!i915_plane_enabled(I.g.gen, ctl)) continue;
        if (strcmp(i915_plane_format(I.g.gen, ctl), "XRGB 8888") != 0) continue;
        if (i915_plane_tiling(I.g.gen, ctl) != 0) continue;
        uint32_t stride = rd(DSPSTRIDE_OFS + base);
        uint32_t surf = rd(DSPSURF_OFS + base);
        uint32_t gtt = (uint32_t)(I.bar0_size / 2);     // GTT = upper half of BAR0
        uint32_t esz = I.g.gen >= 8 ? 8 : 4;
        uint32_t idx = surf >> 12;
        uint32_t lo = 0, hi = 0;
        if (gtt + (idx + 1) * esz <= I.mmio_len) {
            lo = rd(gtt + idx * esz);
            if (esz == 8) hi = rd(gtt + idx * esz + 4);
        }
        out->pipe = p;
        out->w = (src >> 16) + 1;
        out->h = (src & 0xFFFF) + 1;
        out->stride = stride;
        out->conf = conf;
        out->ctl = ctl;
        out->surf = surf;
        out->surf_phys = i915_pte_phys(I.g.gen, lo, hi);
        out->surf_valid = i915_pte_valid(I.g.gen, lo);
        return 0;
    }
    return -1;
}

// First run of npages free GTT entries (entry 0 stays reserved), or -1.
// Entries above the framebuffer's aperture pages, or -1. On the laptop the whole GTT maps stolen
// memory (every aperture page is a valid PTE), so "free" entries do not exist: the takeover instead
// HIJACKS the first npages entries above the fb's range (post-handoff nothing uses the aperture
// beyond the visible framebuffer). The GTT covers the aperture: one 8-byte PTE per 4K page.
static int i915_gtt_free_run(int npages, int from) {
    int n = (int)(I.bar2_size >> 12);
    if (from < 1) from = 1;
    if (from + npages <= n) return from;
    return -1;
}

static void i915_pte_write(int entry, uint64_t phys) {
    uint32_t gtt = (uint32_t)(I.bar0_size / 2);
    uint32_t esz = I.g.gen >= 8 ? 8 : 4;
    uint32_t lo = (uint32_t)(phys & 0xFFFFF000u) | 1;
    if (esz == 8) {
        wr(gtt + (uint32_t)entry * esz + 4, (uint32_t)((phys >> 32) & 0x7F));   // address complete before valid
        wr(gtt + (uint32_t)entry * esz, lo);
    } else {
        wr(gtt + (uint32_t)entry * esz, lo | (uint32_t)(((phys >> 32) & 0xFF) << 4));
    }
}

static struct {
    int active;
    int pipe;
    int bb_entry, bb_npages;
    uint32_t curbase;         // cursor register base (per pipe)
    int cur_entry;            // first GTT entry of the cursor image, -1
    uint32_t* cur_img;        // 64x64 ARGB
    int cur_hot_x, cur_hot_y;
    int cur_cal_x, cur_cal_y; // CURPOS offset dial-in (`gpu cursor cal`, see i915_cursor_move)
                              // measured on the real panel 2026-12-02: -35,-2 puts the tip on the pointer
    int cur_ok, cur_shown;
    struct display_ops ops;
} D = { .cur_cal_x = -35, .cur_cal_y = -2 };

static void i915_present(const struct display_rect* r, int n) {
    (void)r; (void)n;         // the plane scans our pages live: nothing to push
}

static void i915_cursor_move(int x, int y) {
    if (!D.cur_ok || !D.cur_shown) return;
    // CURPOS: x magnitude in bits 14:0 with the sign at bit 15, y magnitude in
    // bits 30:16 with the sign at bit 31 (a signed half slides the sprite off
    // that edge; the magnitude is clamped to the field). The hot-spot anchor
    // convention of this silicon was MEASURED on the panel, not read from the
    // spec: the raw pointer position needed CURPOS = pointer - 35,-2 to put
    // the sprite's tip on the pointer (probably the plane centers the 64x64
    // image on the register value). Dialled in live with `gpu cursor cal`,
    // default baked below.
    x += D.cur_cal_x;
    y += D.cur_cal_y;
    uint32_t pos = 0;
    if (x < 0) { pos |= 0x8000u; x = 0; }
    if (y < 0) { pos |= 0x80000000u; y = 0; }
    pos |= ((uint32_t)x & 0x7FFu) | (((uint32_t)y & 0x7FFu) << 16);
    wr(D.curbase + 0x08, pos);
}

static void i915_cursor_show(int on) {
    if (!D.cur_ok) return;
    if (D.cur_shown == on) return;         // no change: no write, no log spam
    D.cur_shown = on;
    serial_printf("[i915] cursor %s\n", on ? "shown" : "hidden");   // hide/show transitions matter for click offsets
    uint32_t c = rd(D.curbase);
    if (c == 0xFFFFFFFFu) return;
    if (on) wr(D.curbase, (c & ~CUR_MODE_MASK) | CUR_MODE_64_ARGB);   // non-zero mode = enabled
    else wr(D.curbase, c & ~CUR_MODE_MASK);                          // mode 0 = disabled
}

static int i915_cursor_define(const uint32_t* argb, int w, int h, int hot_x, int hot_y) {
    if (!D.active || !D.curbase || w > 64 || h > 64) return -1;
    if (!D.cur_img) {
        D.cur_img = (uint32_t*)kmalloc(64 * 64 * sizeof(uint32_t));   // 64x64x4 = 4 pages, contiguous (heap < 3 GB)
        if (!D.cur_img) return -1;
        // past the fb's own run (0..npages-1), the flip's run (npages..2*npages-1)
        // AND the over-fetch band blacked above (2*npages..2*npages+63): entries 1..
        // would re-point visible fb pages
        uint32_t np = ((uint32_t)gfx_w * (uint32_t)gfx_h * 4u + 4095u) / 4096u;
        int e = i915_gtt_free_run(4, (int)(2 * np + 64));   // never overlap the scanout's own entries
        if (e < 0) { kfree(D.cur_img); D.cur_img = 0; serial_puts("[i915] no free GTT entries for the cursor\n"); return -1; }
        D.cur_entry = e;
        uint64_t phys = V2P((uintptr_t)D.cur_img);
        for (int i = 0; i < 4; i++) i915_pte_write(e + i, phys + (uint64_t)i * 4096);
        (void)rd((uint32_t)(I.bar0_size / 2) + (uint32_t)e * 8);
    }
    memset(D.cur_img, 0, 64 * 64 * sizeof(uint32_t));
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) D.cur_img[y * 64 + x] = argb[y * w + x];
    D.cur_hot_x = hot_x; D.cur_hot_y = hot_y;
    wr(D.curbase, CUR_MODE_64_ARGB);                       // non-zero mode = enabled on CHV
    wr(D.curbase + 0x04, (uint32_t)D.cur_entry << 12);     // CURBASE: first GTT entry of the image
    wr(D.curbase + 0x08, 0);                               // park at 0,0 until the first move
    uint32_t c = rd(D.curbase);
    serial_printf("[i915] cursor readback: cntr %08x base %08x pos %08x\n",
                  c, rd(D.curbase + 0x04), rd(D.curbase + 0x08));
    if ((c & CUR_MODE_MASK) != CUR_MODE_64_ARGB) {
        serial_printf("[i915] cursor control did not take: %x\n", c);
        return -1;
    }
    D.cur_ok = 1;
    D.cur_shown = 1;
    i915_cursor_move(0, 0);
    return 0;
}

// One safe read of the GTT's first entry. On the laptop the display block reads flat zero for the
// first seconds and both boots where it was seen alive had had a GTT read + aperture traffic before
// it; this poke (plus an aperture write from graphics.c) mimics those triggers every retry tick.
void i915_wake_poke(void) {
    if (!I.found || !I.mmio) return;
    // Historical: the "block reads flat zero at boot" was scan_pipe's own double-counted display
    // base (reads at dbase+0x26xxxx = the GTT region), not a sleeping power well. The poke now just
    // reads the one GTT entry the takeover depends on; harmless, kept for the retry pacing.
    (void)rd((uint32_t)(I.bar0_size / 2));
}

// Health report before any write: 1 when the GOP pipeline is alive and usable
// as scanout (adopting its geometry). Used by graphics.c when the bootloader
// framebuffer is unusable.
int i915_gop_ready(uint32_t* w, uint32_t* h) {
    if (i915_locate() != 0) return 0;
    struct i915_pipe pi;
    if (i915_scan_pipe(&pi) != 0) {
        serial_puts("[i915] no enabled pipe with a linear XRGB plane: the GOP display is not alive\n");
        return 0;
    }
    if (w) *w = pi.w;
    if (h) *h = pi.h;
    return 1;
}

const struct display_ops* i915_probe(uint32_t* backbuffer, int w, int h) {
    if (i915_locate() != 0) return 0;
    struct i915_pipe pi;
    if (i915_scan_pipe(&pi) != 0) {
        for (int p = 0; p < 3; p++) {           // dump every pipe so a refusal on the laptop says WHY
            uint32_t base = pipe_base(p);
            uint32_t conf = rd(PIPECONF_OFS + base);
            if (conf == 0xFFFFFFFFu) { serial_printf("[i915] pipe %c: no such pipe\n", 'A' + p); continue; }
            uint32_t ctl = rd(DSPCNTR_OFS + base), src = rd(i915_display_base(I.did) + PIPESRC_OFS + (uint32_t)p * 0x1000);
            uint32_t stride = rd(DSPSTRIDE_OFS + base), surf = rd(DSPSURF_OFS + base);
            serial_printf("[i915] pipe %c: conf %08x ctl %08x src %08x (%ux%u) stride %u surf %08x\n",
                          'A' + p, conf, ctl, src, (src >> 16) + 1, (src & 0xFFFF) + 1, stride, surf);
        }
        serial_puts("[i915] no enabled pipe with a linear XRGB plane: not taking over\n");
        return 0;
    }
    uint64_t fbphys = graphics_fb_phys();
    uint32_t fbpidx = 0xFFFFFFFFu;
    if (fbphys && I.bar2 && fbphys >= I.bar2 && fbphys < I.bar2 + I.bar2_size)
        fbpidx = (uint32_t)((fbphys - I.bar2) >> 12);   // the fb is a page of the aperture window
    if (!i915_pipe_healthy(&pi, w, h, fbphys, fbpidx)) {
        serial_printf("[i915] pipe %c %ux%u stride %u surf %x (aperture page %u, fb page %u) does not match the %dx%d backbuffer: not taking over\n",
                      'A' + pi.pipe, pi.w, pi.h, pi.stride, pi.surf, pi.surf >> 12, fbpidx, w, h);
        return 0;
    }
    // 2026-12-02 bisect: EVERY boot with the run starting at entry 1025 displayed (garble → white
    // line), EVERY boot at 1089+ was black — 2048 = the end of the stolen mapping (8 MB); the run
    // may collide with GOP/BIOS allocations above it. Back to the white-line shape: content pages
    // only, entry 1025. The over-fetch tail stays blacked within the allocation.
    int npages = (w * h * (int)sizeof(uint32_t) + 4095) / 4096;
    int e = i915_gtt_free_run(npages, fbpidx != 0xFFFFFFFFu ? (int)fbpidx + npages : 1);
    if (e < 0) { serial_printf("[i915] no free GTT run for %d pages: not taking over\n", npages); return 0; }
    uint64_t bbphys = V2P((uintptr_t)backbuffer);
    // Diagnostic paint: a solid teal frame before the surface flip. The compositor repaints within a
    // second; a green flash on the panel proves the scan path, black-at-boot means the path itself.
    // EXACTLY the allocation (npages pages): the previous "w*h + npages*1024" double-counted the
    // content and wrote ~4 MB past the buffer, wrecking the heap (black screen, keypress = reboot).
    for (uint32_t i = 0; i < (uint32_t)npages * 1024; i++) backbuffer[i] = 0xFF206040u;
    for (int i = 0; i < npages; i++) i915_pte_write(e + i, bbphys + (uint64_t)i * 4096);
    serial_printf("[i915] backbuffer phys %llx, PTE %d readback %llx, PTE %d readback %llx\n",
                  (unsigned long long)bbphys, e,
                  (unsigned long long)((uint64_t)rd((uint32_t)(I.bar0_size / 2) + (uint32_t)e * 8) | ((uint64_t)rd((uint32_t)(I.bar0_size / 2) + (uint32_t)e * 8 + 4) << 32)),
                  e + npages - 1,
                  (unsigned long long)((uint64_t)rd((uint32_t)(I.bar0_size / 2) + (uint32_t)(e + npages - 1) * 8) | ((uint64_t)rd((uint32_t)(I.bar0_size / 2) + (uint32_t)(e + npages - 1) * 8 + 4) << 32)));
    (void)rd((uint32_t)(I.bar0_size / 2) + (uint32_t)e * (I.g.gen >= 8 ? 8 : 4));   // post the GTT writes
    uint32_t base = pipe_base(pi.pipe);
    if (pi.stride != (uint32_t)w * 4) wr(DSPSTRIDE_OFS + base, (uint32_t)w * 4);
    wr(DSPSURF_OFS + base, (uint32_t)e << 12);
    (void)rd(DSPSURF_OFS + base);
    // The 2026-12-02 garble: the surf flip went live while the ACTIVE scan kept the GOP's stride —
    // the panel sheared our rows (40 bytes per row). On gen8 DSPSTRIDE latches together with a plane
    // control update. 2026-12-02 bisect: the ONLY boot that ever displayed used the hard off→on
    // toggle; the single-write variant stayed black even at the white-line entry. Toggle restored.
    {
        uint32_t c = rd(DSPCNTR_OFS + base);
        wr(DSPCNTR_OFS + base, c & ~0x80000000u);
        wr(DSPCNTR_OFS + base, c);
        (void)rd(DSPCNTR_OFS + base);
    }
    // If the GOP left the pipe cursor enabled it would draw its own buffer over our scanout: park it.
    {
        uint32_t cu = rd(base + 0x80u);
        if (cu & 1) { wr(base + 0x80u, cu & ~1u); serial_printf("[i915] pipe cursor was on (%08x): disabled\n", cu); }
    }
    // Read the whole plane block back: a latched-but-stale SURF or a non-zero LINOFF shows up here
    // instead of as an un diagnosable garble on the panel. Any mismatch = restore the GOP state and
    // refuse (the GRUB framebuffer keeps the panel alive).
    uint32_t rb_surf = 0;
    pit_delay_us(20000);                            // let the plane update latch across a vblank
    for (int i = 0; i < 30; i++) {                  // DSPSURF latches at vblank: give it up to ~30 ms
        rb_surf = rd(DSPSURF_OFS + base);
        if (rb_surf == (uint32_t)e << 12) break;
        pit_delay_us(1000);
    }
    uint32_t rb_cntr = rd(DSPCNTR_OFS + base), rb_stride = rd(DSPSTRIDE_OFS + base);
    serial_printf("[i915] plane block after: cntr %08x stride %08x surf %08x pos %08x size %08x off %08x linoff %08x\n",
                  rb_cntr, rb_stride, rb_surf, rd(base + 0x18C), rd(base + 0x190), rd(base + 0x1A4), rd(base + 0x1A8));
    if (rb_surf != (uint32_t)e << 12 || (pi.stride != (uint32_t)w * 4 && rb_stride != (uint32_t)w * 4)) {
        serial_puts("[i915] the surface write did not take: restoring the GOP framebuffer\n");
        wr(DSPSURF_OFS + base, pi.surf);
        if (pi.stride != (uint32_t)w * 4) wr(DSPSTRIDE_OFS + base, pi.stride);
        return 0;
    }
    D.active = 1;
    // The 2026-12-02 laptop showed one white line at the very bottom: the panel fetches one row's
    // worth of bytes past the painted area, into the allocation's page-rounding slack (fresh heap
    // = 0xFF = white). graphics.c allocates the backbuffer page-rounded, so blacking the tail is
    // inside our own allocation.
    memset((uint8_t*)backbuffer + (size_t)w * h * 4, 0, 64 * 4096);   // black tail (see graphics.c)
    D.pipe = pi.pipe;
    D.bb_entry = e;
    D.bb_npages = npages;
    D.curbase = (pi.pipe == 0 ? CURA_OFS : pi.pipe == 1 ? CURB_OFS : CURC_OFS) + i915_display_base(I.did);
    if (pi.pipe != 0) D.curbase = 0;   // cursor B/C offsets need real-hardware confirmation first
    D.ops.name = "i915 (GOP takeover)";
    D.ops.present = i915_present;
    D.ops.cursor_define = i915_cursor_define;
    D.ops.cursor_move = i915_cursor_move;
    D.ops.cursor_show = i915_cursor_show;
    serial_printf("[i915] scanout taken over: pipe %c %dx%d scans our pages (GTT %d..%d), bootloader framebuffer idle\n",
                  'A' + pi.pipe, w, h, e, e + npages - 1);
    return &D.ops;
}

#include <stdarg.h>
static void put_dec(char** p, uint32_t v) {
    char t[12]; int k = 0;
    if (!v) t[k++] = '0';
    while (v) { t[k++] = (char)('0' + v % 10); v /= 10; }
    while (k) *(*p)++ = t[--k];
}
static void put_hex(char** p, uint32_t v) {
    char t[9]; int k = 0;
    if (!v) t[k++] = '0';
    while (v) { uint32_t d = v & 15; t[k++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v >>= 4; }
    while (k) *(*p)++ = t[--k];
}
static void line(void (*out)(const char*, void*), void* ud, const char* fmt, ...) {
    char b[160], *p = b;
    va_list ap;
    va_start(ap, fmt);
    for (const char* f = fmt; *f && p < b + 140; f++) {
        if (*f != '%') { *p++ = *f; continue; }
        f++;
        if (*f == 'u') put_dec(&p, va_arg(ap, uint32_t));
        else if (*f == 'x') put_hex(&p, va_arg(ap, uint32_t));
        else if (*f == 's') { const char* s = va_arg(ap, const char*); while (s && *s && p < b + 150) *p++ = *s++; }
        else *p++ = *f;
    }
    va_end(ap);
    *p = 0;
    out(b, ud);
}

// Run only from the `gpu` shell command, never at boot: it reads every dword of BAR0, and a read
// somewhere in there (DPIO/sideband territory) can hang the fabric. The user can reboot from a hang
// in the shell; a hang in graphics_init is a dead machine.
static void i915_fingerprint_scan(void (*out)(const char*, void*), void* ud) {
    uint32_t fbw = (uint32_t)gfx_w, fbh = (uint32_t)gfx_h, pitch = (uint32_t)graphics_fb_pitch();
    uint32_t wantsrc = fbw ? (((fbw - 1) << 16) | (fbh - 1)) : 0;
    uint64_t fbphys = graphics_fb_phys();
    uint32_t fbpte = fbphys ? (uint32_t)((fbphys >> 12) | 1) : 0;
    int ns = 0, nsrc = 0, ngtt = 0;
    // A GTT probe first: the bootloader framebuffer's PTE is a known value (fb_phys>>12 | 1). The gen8
    // GTTMMADR layout has GTT candidates at +2 MB (2 MB MMIO then GTT), +4 MB, or +8 MB ("upper half", the
    // takeover's current assumption). GTT reads are memory-like and safe; one match pins the layout.
    if (fbpte && I.bar2) {
        static const uint32_t bases[] = { 2u << 20, 4u << 20, 8u << 20 };
        uint32_t idx = (uint32_t)(((fbphys - I.bar2) >> 12) & 0x1FFFFF);   // PTE index is APERTURE-relative; the fb is usually the aperture's first page
        for (unsigned b = 0; b < 3; b++) {
            uint32_t off = bases[b] + idx * 8;   // gen8 PTEs are 8 bytes
            if (off >= I.mmio_len) continue;
            uint32_t lo = rd(off), hi = rd(off + 4);
            uint64_t pte = lo | ((uint64_t)hi << 32);
            line(out, ud, "GTT probe: PTE at BAR0+%06x = %llx (fb phys %llx, PTE would be %08llx)",
                 off, (unsigned long long)pte, (unsigned long long)fbphys, (unsigned long long)fbpte);
            devlog('r', "i915 gtt probe +%06x = %llx", off, (unsigned long long)pte);
        }
        klog_flush();
    }
    // Then sweep ONLY the display-register window (0x180000..0x200000 on VLV/CHV): every hang so far was
    // in the chipset/MIPI tail below it, and the display block reads safe. 4 KB heartbeat crumb per chunk.
    // The poller reads PIPECONF_B (0x1F1008) as 0 while THIS sweep later reads it live: something the
    // sweep touches wakes the block mid-sweep. Trace PIPECONF_B at every 64 KB to name the wake chunk.
    #define WAKE_TRACE(o) do { uint32_t wc = rd(o); devlog('r', "i915 PIPECONF_B at %06x = %08x", (o), wc); } while (0)
    WAKE_TRACE(0x1F1008u);
    static const uint32_t hang_chunks[] = {
        0x1ED000,   // 2026-12-02: the sweep froze here (last heartbeat "ok to 1ed000", nothing after)
        0x1EE000,
        0x1EF000,
    };
    for (uint32_t o = 0x180000u; o < 0x200000u && o < I.bar0_size; o += 4) {
        int skip = 0;
        for (unsigned h = 0; h < sizeof hang_chunks / sizeof hang_chunks[0]; h++) if (hang_chunks[h] == (o & ~0xFFFu)) skip = 1;
        if (skip) continue;
        if ((o & 0xFFFu) == 0) {                          // heartbeat: proves progress and names the hang block
            devlog('r', "i915 scan ok to %x", o);
            if ((o & 0xFFFFu) == 0) WAKE_TRACE(o);        // where did the block wake?
            klog_flush();
        }
        uint32_t v = rd(o);
        if (pitch && v == pitch && ns < 12) { devlog('r', "i915 stride %u at BAR0+%06x", pitch, o); klog_flush(); line(out, ud, "fingerprint: stride %u at BAR0+%06x", pitch, o); ns++; }
        if (wantsrc && v == wantsrc && nsrc < 6) { devlog('r', "i915 pipesrc %08x at BAR0+%06x", wantsrc, o); klog_flush(); line(out, ud, "fingerprint: pipesrc %08x at BAR0+%06x", wantsrc, o); nsrc++; }
        if (fbpte && v == fbpte && ngtt < 6) { devlog('r', "i915 fb PTE %08x at BAR0+%06x", fbpte, o); klog_flush(); line(out, ud, "fingerprint: fb PTE %08x at BAR0+%06x", fbpte, o); ngtt++; }
    }
    devlog('r', "i915 scan done");
    WAKE_TRACE(0x1F1008u);
    klog_flush();
    if (!ns && !nsrc && !ngtt) out("fingerprint: no stride/pipesrc/PTE anywhere in BAR0 (registers read flat)", ud);
    // The live pipe (pipe B on the laptop: PIPESRC 1366x768, DSPSTRIDE 5504) shows DSPCNTR = 0: the GOP
    // is driving a different plane (sprite?) or a register quirk hides the control. Dump EVERY non-zero
    // dword of the pipe B blocks (both register families) — both were swept read-safe on the laptop.
    {
        static const uint32_t blocks[] = { 0x1E1000u, 0x1F1000u };
        for (unsigned bi = 0; bi < sizeof blocks / sizeof blocks[0]; bi++) {
            for (uint32_t o = blocks[bi]; o < blocks[bi] + 0x1000; o += 4) {
                uint32_t v = rd(o);
                if (v && v != 0xFFFFFFFFu) { line(out, ud, "pipe B block: +06%x = %08x", o, v); devlog('r', "i915 pipe B +06%x = %08x", o, v); }
            }
            klog_flush();
        }
    }
}

// ---- `gpu flip MODE`: controlled plane-flip experiments (real hardware only) ----
//
// 2026-12-02 state of the takeover hunt (see the boot-time probe above): the
// GTT is PROVEN at BAR0+0x800000 (the firmware's own entry-0 PTE 0x7ce00001 =
// the BDSM stolen base, so entry 0 scans the stolen framebuffer).
//
// FIRST LIVE RUN (sticklogV, all latched, panel watched):
//   stolen        "desktop visible" — but BLIND by design: entry 1025 aliased
//                 the same stolen pages as entry 0, so a no-op looks identical.
//                 Dropped. (It did prove the plane toggle never kills the pipe.)
//   plain variants  nothing happened — a DSPSURF write without a plane update
//                 never goes active (double-buffered), and it POISONED the next
//                 restore (the toggle applied the stale request: entry 1025 ->
//                 restored firmware PTEs -> dense static). Dropped.
//   ram/ramplain  garbled — surf applied, ACTIVE stride stayed 5504 (shear).
// SECOND LIVE RUN (panel watched; readbacks in the stick log):
//   ram55         nothing — consistent with the toggle consuming the OLD
//                 pending request (active stayed entry 0).
//   ram2          LIVE SCANOUT OF OUR BACKBUFFER: typing visible (garbled) —
//                 the plane fetched SYSTEM RAM through our PTEs in real time.
//                 The stride still didn't follow (shear). System-RAM fetch is
//                 PROVEN; only the active DSPSTRIDE is left.
//   gop after ram2  static — the enable applied the STALE pending request
//                 (entry 1025 -> restored firmware PTEs). The restore must
//                 consume the stale pending first: double write + double
//                 toggle (converges under every latch model seen so far).
// THIRD LIVE RUN (sticklogX, panel watched):
//   ram3          STILL GARBLED — the stride did not latch even with a full
//                 PIPE toggle (plane off, pipe off, regs while everything is
//                 off, pipe on, plane on). The panel's ACTIVE DSPSTRIDE is
//                 hard-latched at the GOP's 5504 at every reachable level.
//                 Verdict: the scanout must BE 5504-strided; changing the
//                 stride needs a full modeset (PLL/DDI from scratch) — a
//                 different, much larger driver arc.
// So the plan changed (and the mode set with it):
//   take    the takeover, plan B: `graphics_scanout_alloc()` gives the kernel
//           its OWN 5504-strided scanout buffer (pads + over-fetch tail
//           blacked), the PTEs point the plane at it, the surf is flipped with
//           the PROVEN enable-transition shape (ram2's — it applied live), the
//           stride register is rewritten to the GOP's own value (no-op vs the
//           active latch, harmless) and the compositor's flush path is pointed
//           at the new buffer. Everything on screen — desktop, software cursor,
//           gfxcheck — keeps working, now scanned out of our memory.
//   gop     restore: surf back to entry 0 (double-toggle against stale
//           pending), PTE run restored, flush back on the bootloader
//           framebuffer.
//   cursor  separate, plane-independent: `gpu cursor on` hands cursor.c the
//           i915 cursor backend (CURA/B/C offsets for the LIVE pipe, the old
//           pipe-B refusal dropped — this experiment confirms them), and the
//           existing re-assert loop defines the sprite and drives it from the
//           mouse IRQ. `gpu cursor off` hides it again.

int i915_flip_apply(int mode, void (*out)(const char*, void*), void* ud) {
#ifdef I915_TEST_VENDOR
    (void)mode; (void)out; (void)ud;
    return -1;                       // the QEMU test build has no display engine to flip
#else
    if (mode < 0 || mode > 4) return -1;
    if (i915_locate() != 0) { out("no Intel graphics device", ud); return -1; }
    struct i915_pipe pi;
    if (i915_scan_pipe(&pi) != 0) { out("no live pipe: nothing to flip (reboot to recover)", ud); return -1; }
    const char* name = mode == 0 ? "gop" : mode == 1 ? "ram" : mode == 2 ? "ram2" : mode == 3 ? "ram3" : "take";
    uint32_t base = pipe_base(pi.pipe);
    uint32_t gtt = (uint32_t)(I.bar0_size / 2);
    uint32_t esz = I.g.gen >= 8 ? 8 : 4;
    uint32_t fbpitch = (uint32_t)graphics_fb_pitch();
    uint32_t npages = (pi.w * pi.h * 4u + 4095u) / 4096u;   // the fb's own entry run: 0..npages-1
    uint32_t e = npages;                                   // our run starts right past it
    line(out, ud, "flip %s: pipe %c %ux%u ctl %x stride %u surf %x", name, 'A' + pi.pipe, pi.w, pi.h, pi.ctl, pi.stride, pi.surf);
    devlog('r', "i915 flip %s pipe %d ctl %x stride %u surf %x", name, pi.pipe, pi.ctl, pi.stride, pi.surf);
    klog_flush();

    // The GOP scanout state, saved from the first flip: entry 0 (the firmware
    // fb's own GTT entry, never rewritten) and the GOP's padded stride.
    static uint32_t* saved;                // original PTEs of the run (lo, hi pairs)
    static uint32_t saved_n;
    if (mode != 0) {
        uint64_t phys;
        {
            if (mode == 4) {
                if (graphics_scanout_alloc() != 0) { out("flip: no memory for the scanout buffer", ud); return -1; }
                phys = graphics_scanout_phys();
                if (!phys) { out("flip: scanout buffer has no physical address", ud); return -1; }
                line(out, ud, "flip: scanout buffer phys %x%08x (register left alone)",
                     (uint32_t)(phys >> 32), (uint32_t)phys);
            } else {
                uint32_t* bb = graphics_get_buffer();
                if (!bb) { out("flip: no backbuffer", ud); return -1; }
                phys = V2P((uintptr_t)bb);
                line(out, ud, "flip: backbuffer phys %x%08x", (uint32_t)(phys >> 32), (uint32_t)phys);
            }
        }
        if (!saved || saved_n < npages * 2) {
            if (saved) kfree(saved);
            saved = (uint32_t*)kmalloc(npages * 2 * sizeof(uint32_t));
            if (!saved) { saved_n = 0; out("flip: no memory to save the PTE run", ud); return -1; }
            saved_n = npages * 2;
        }
        for (uint32_t k = 0; k < npages; k++) {            // save, then re-point
            saved[k * 2] = rd(gtt + (e + k) * esz);
            if (esz == 8) saved[k * 2 + 1] = rd(gtt + (e + k) * esz + 4);
        }
        for (uint32_t k = 0; k < npages; k++) i915_pte_write((int)(e + k), phys + (uint64_t)k * 4096);
        if (mode == 4) {
            // The panel over-fetches past the last painted row (the GOP-path
            // white line): through the aperture that hit blacked stolen pages,
            // but here the entries right after the run are the CURSOR IMAGE's —
            // the panel read its ARGB bytes as a scanline ("a line of static at
            // the bottom"). Point the whole over-fetch band at the scanout's own
            // blacked tail pages, and start the cursor's entries past it.
            for (uint32_t k = 0; k < 64; k++)
                i915_pte_write((int)(e + npages + k), phys + (uint64_t)(npages + k) * 4096);
        }
        (void)rd(gtt + e * esz);                           // post the GTT writes
        devlog('r', "i915 flip %s: PTE run %u..%u -> phys %llx", name, e, e + npages - 1, (unsigned long long)phys);
        line(out, ud, "flip %s: GTT %u..%u -> phys %x%08x", name, e, e + npages - 1, (uint32_t)(phys >> 32), (uint32_t)phys);
        klog_flush();
        if (mode >= 1) {
            // the panel over-fetches one row past the painted area into the
            // allocation's page slack (fresh heap = 0xFF = white): black the
            // tail inside our own page-rounded allocation (see graphics.c)
            memset((uint8_t*)graphics_get_buffer() + (size_t)pi.w * pi.h * 4, 0, 64 * 4096);
        }
    }

    // ram/ram2/ram3 want the backbuffer's tight stride (they are the shear
    // controls); take writes the GOP's own value (matches the scanout buffer,
    // a no-op vs the active latch); gop restores it. NOTE: the GOP stride comes
    // from the fb pitch, NOT from scan_pipe's pi.stride — after a ram flip the
    // DSPSTRIDE readback holds the REQUESTED value (5464), not the GOP's 5504.
    uint32_t want_stride = mode == 1 || mode == 2 || mode == 3 ? pi.w * 4u : fbpitch;
    uint32_t want_surf = mode == 0 ? 0u : e << 12;         // gop: back to entry 0
    if (mode == 0 && saved && saved_n >= npages * 2) {     // put the firmware's PTE run back first
        for (uint32_t k = 0; k < npages; k++) {
            uint32_t lo = saved[k * 2], hi = saved[k * 2 + 1];
            if (esz == 8) wr(gtt + (e + k) * esz + 4, hi);
            wr(gtt + (e + k) * esz, lo);
        }
        (void)rd(gtt + e * esz);
        devlog('r', "i915 flip gop: PTE run %u..%u restored", e, e + npages - 1);
    }
    {
        uint32_t c = pi.ctl;
        uint32_t pconf = rd(PIPECONF_OFS + base);
        if (mode == 0) {
            graphics_scanout_use(0);                       // the flush feeds the bootloader's framebuffer again
            // The take's PROVEN apply shape, run with the GOP values: disable
            // FIRST, write stride+surf while off (twice), enable. (The old
            // restore wrote while enabled first and its updates never became
            // active — the panel kept the previous flip's surface.)
            wr(DSPCNTR_OFS + base, c & ~0x80000000u);      // plane off
            pit_delay_us(40000);
            if (pi.stride != want_stride) wr(DSPSTRIDE_OFS + base, want_stride);
            wr(DSPSURF_OFS + base, want_surf);
            pit_delay_us(40000);
            if (pi.stride != want_stride) wr(DSPSTRIDE_OFS + base, want_stride);
            wr(DSPSURF_OFS + base, want_surf);
            wr(DSPCNTR_OFS + base, c);                     // plane on: applies our values
        } else if (mode == 4) {
            // take: the proven apply shape (plane off, write surf while
            // disabled, re-write, enable) — this is what made ram2 render live.
            // The stride write is a deliberate no-op vs the active latch: the
            // requested value converges to the GOP's 5504, which the scanout
            // buffer already uses.
            wr(DSPCNTR_OFS + base, c & ~0x80000000u);
            pit_delay_us(40000);
            wr(DSPSTRIDE_OFS + base, want_stride);
            wr(DSPSURF_OFS + base, want_surf);
            pit_delay_us(40000);
            wr(DSPSTRIDE_OFS + base, want_stride);
            wr(DSPSURF_OFS + base, want_surf);
            wr(DSPCNTR_OFS + base, c);
        } else if (mode == 3) {
            // ram3: the stride's real test — DSPSTRIDE double-buffers with the
            // PIPE, not the plane. Plane off, PIPE off, regs written while
            // everything is off, pipe back on, plane on. If the panel still
            // shears after this, the stride latch needs a different level
            // (then the production path pads the scanout to the GOP stride).
            wr(DSPCNTR_OFS + base, c & ~0x80000000u);      // plane off
            pit_delay_us(40000);
            wr(PIPECONF_OFS + base, pconf & ~PIPE_ENABLE); // pipe off (DDI/PLL stay as the GOP set them)
            pit_delay_us(40000);
            wr(DSPSTRIDE_OFS + base, want_stride);
            wr(DSPSURF_OFS + base, want_surf);
            (void)rd(DSPSURF_OFS + base);
            wr(PIPECONF_OFS + base, pconf);                // pipe on
            pit_delay_us(40000);
            wr(DSPCNTR_OFS + base, c);                     // plane on
        } else if (mode == 2) {
            // ram2 (known: surf applies, stride does not) - the enable-transition control
            wr(DSPCNTR_OFS + base, c & ~0x80000000u);
            pit_delay_us(40000);
            if (pi.stride != want_stride) wr(DSPSTRIDE_OFS + base, want_stride);
            wr(DSPSURF_OFS + base, want_surf);
            pit_delay_us(40000);
            if (pi.stride != want_stride) wr(DSPSTRIDE_OFS + base, want_stride);
            wr(DSPSURF_OFS + base, want_surf);
            wr(DSPCNTR_OFS + base, c);
        } else {
            // ram (mode 1): the original shape - regs written while enabled +
            // one plane off->on toggle. Known-garbled control (shear).
            if (pi.stride != want_stride) wr(DSPSTRIDE_OFS + base, want_stride);
            wr(DSPSURF_OFS + base, want_surf);
            wr(DSPCNTR_OFS + base, c & ~0x80000000u);
            pit_delay_us(20000);
            wr(DSPCNTR_OFS + base, c);
        }
    }
    (void)rd(DSPSURF_OFS + base);
    uint32_t rb_surf = 0;
    for (int i = 0; i < 30; i++) {                         // DSPSURF latches at vblank: ~30 ms
        rb_surf = rd(DSPSURF_OFS + base);
        if (rb_surf == want_surf) break;
        pit_delay_us(1000);
    }
    uint32_t rb_cntr = rd(DSPCNTR_OFS + base), rb_stride = rd(DSPSTRIDE_OFS + base);
    // base+0x18C is the SURFLIVE-style register on some gens: the ACTIVE
    // surface, as opposed to the requested DSPSURF — a mismatch here is the
    // stale-pending signature (the register took the write, the engine did not).
    serial_printf("[i915] flip %s readback: cntr %08x stride %08x surf %08x (want %08x) surflive? %08x linoff %08x pipeconf %08x\n",
                  name, rb_cntr, rb_stride, rb_surf, want_surf, rd(base + 0x18Cu), rd(base + 0x1A8u), rd(PIPECONF_OFS + base));
    line(out, ud, "flip %s: cntr %x stride %u surf %x (want %x)", name, rb_cntr, rb_stride, rb_surf, want_surf);
    devlog('r', "i915 flip %s readback cntr %x stride %x surf %x want %x", name, rb_cntr, rb_stride, rb_surf, want_surf);
    klog_flush();
    if (rb_surf != want_surf || rb_stride != want_stride) {
        out("flip: DID NOT LATCH - panel state unchanged or garbled; run `flip gop`", ud);
        return 1;
    }
    if (mode == 4) graphics_scanout_use(1);   // the compositor now feeds our scanout (full repaint marked)
    line(out, ud, "flip %s: latched - watch the panel now (no cursor in this mode; `flip gop` restores)", name);
    return 0;
#endif
}

// The boot-time scanout takeover: the exact `flip take` sequence, run from
// graphics_init. Proven on the real panel (2026-12-02: the desktop scans out
// of the kernel's own write-combined buffer, the stride register untouched,
// `flip gop` restores). Nonzero = stay on the bootloader framebuffer — nothing
// was changed before the flip latched.
static void boot_line(const char* s, void* ud) { (void)ud; serial_printf("[i915] %s\n", s); }
int i915_boot_takeover(void) {
#ifdef I915_TEST_VENDOR
    return -1;                      // the QEMU test build has no display engine
#else
    return i915_flip_apply(4, boot_line, 0);
#endif
}

// ---- the hardware cursor backend (plane-independent, `gpu cursor on`) ----
//
// The cursor unit has its own fetch path (CURCNTR/CURBASE/CURPOS + its own GTT
// entries), so it can be brought up on the GOP scanout regardless of the plane
// flip. 2026-12-02: the old "cursor B/C offsets unconfirmed" refusal is dropped
// — this experiment IS the confirmation (the sprite appearing/moving proves
// the offsets; if nothing appears, the readback in the log says why).
const struct display_ops* i915_cursor_backend(void) {
#ifdef I915_TEST_VENDOR
    return 0;                       // the QEMU test build has no display engine
#else
    if (i915_locate() != 0) return 0;
    struct i915_pipe pi;
    if (i915_scan_pipe(&pi) != 0) return 0;
    D.active = 1;                   // shares the flip-state guard with cursor_define
    D.pipe = pi.pipe;
    D.curbase = (pi.pipe == 0 ? CURA_OFS : pi.pipe == 1 ? CURB_OFS : CURC_OFS) + i915_display_base(I.did);
    serial_printf("[i915] cursor backend on pipe %c at %x\n", 'A' + pi.pipe, D.curbase);
    D.ops.name = "i915 (hw cursor)";
    D.ops.present = i915_present;
    D.ops.cursor_define = i915_cursor_define;
    D.ops.cursor_move = i915_cursor_move;
    D.ops.cursor_show = i915_cursor_show;
    return &D.ops;
#endif
}

void i915_cursor_off(void) {
    if (!D.curbase) return;
    uint32_t c = rd(D.curbase);
    if (c != 0xFFFFFFFFu) wr(D.curbase, c & ~CUR_MODE_MASK);   // mode 0 = disabled on CHV
    D.cur_ok = 0;
}

// Live CURPOS calibration (`gpu cursor cal <dx> <dy>`): the panel renders the
// sprite's hot-spot anchor at CURPOS and the convention was dialled in on the
// real panel rather than guessed from the spec. Re-applies immediately.
void i915_cursor_cal(int dx, int dy) {
    D.cur_cal_x = dx;
    D.cur_cal_y = dy;
    if (D.cur_ok && D.cur_shown) {
        extern int mouse_get_x(void);
        extern int mouse_get_y(void);
        i915_cursor_move(mouse_get_x(), mouse_get_y());
    }
}

int i915_report(void (*out)(const char*, void*), void* ud) {
    // locate on demand: since the boot-time takeover probe was shelved nothing
    // calls i915_probe at boot, so the report must look for the device itself
    // (read-only: identity, BARs, MMIO mapping — the risky sweep stays in the
    // `gpu`-only fingerprint scan below).
    if (!I.found && i915_locate() != 0) { out("no Intel graphics device found", ud); return 0; }
    uint8_t gen = I.g.gen;
    line(out, ud, "Intel %x:%x rev %x - %s", 0x8086, I.did, I.rev, I.g.name);
    line(out, ud, "BAR0 (regs+GTT) %x size %u KB, BAR2 (aperture) %x size %u MB, mapped %s",
         (uint32_t)I.bar0, (uint32_t)(I.bar0_size >> 10), (uint32_t)I.bar2, (uint32_t)(I.bar2_size >> 20), I.mmio ? "yes" : "no");
    if (gen >= 6) {
        uint32_t gmch = pcix_read16(I.loc, 0x50);
        uint32_t bdsm = pcix_read32(I.loc, gen >= 9 ? 0xB0 : 0x5C);
        line(out, ud, "GMCH_CTL %x  BDSM (stolen memory base) %x", gmch, bdsm);
    }
    {
        extern uint64_t graphics_fb_phys(void);
        uint64_t fb = graphics_fb_phys();
        const char* where = (I.bar2 && fb >= I.bar2 && fb < I.bar2 + I.bar2_size) ? "inside the aperture" : "outside the aperture";
        line(out, ud, "GRUB framebuffer at %x (%s), aperture offset %x", (uint32_t)fb, where, (uint32_t)(fb - I.bar2));
    }
    if (!I.mmio) { out("registers not mapped: no further data", ud); return 1; }
    uint32_t dbase = i915_display_base(I.did);
    if (dbase) line(out, ud, "display registers at BAR0 + %x (Valleyview/Cherryview layout)", dbase);
    if (D.active)
        line(out, ud, "scanout taken over: pipe %s scans our pages (GTT %u..%u), cursor %s",
             D.pipe == 0 ? "A" : D.pipe == 1 ? "B" : "C", (uint32_t)D.bb_entry, (uint32_t)(D.bb_entry + D.bb_npages - 1),
             D.cur_ok ? (D.cur_shown ? "hardware, shown" : "hardware, hidden") : "not available");
    else if (gen >= 8)
        i915_fingerprint_scan(out, ud);
    for (int p = 0; p < 3; p++) {
        uint32_t base = pipe_base(p);                       // A 0x70000, B 0x71000, C 0x74000 on CHV
        uint32_t curofs = (p == 0 ? CURA_OFS : p == 1 ? CURB_OFS : CURC_OFS) + dbase;   // cursors do NOT follow the pipe stride
        uint32_t conf = rd(PIPECONF_OFS + base), src = rd(PIPESRC_OFS + base);
        uint32_t htot = rd(0x60000 + base), vtot = rd(0x6000C + base);
        uint32_t pctl = rd(DSPCNTR_OFS + base), pstr = rd(DSPSTRIDE_OFS + base), psurf = rd(DSPSURF_OFS + base);
        uint32_t ccn = rd(curofs), cba = rd(curofs + 0x04), cpos = rd(curofs + 0x08);
        if (conf == 0xFFFFFFFFu || (!(conf & 0x80000000u) && !i915_plane_enabled(gen, pctl))) {
            line(out, ud, "pipe %s: off (PIPECONF %x)", p == 0 ? "A" : p == 1 ? "B" : "C", conf);
            continue;
        }
        line(out, ud, "pipe %s: PIPECONF %x  size %ux%u  htotal %u vtotal %u", p == 0 ? "A" : p == 1 ? "B" : "C",
             conf, (src >> 16) + 1, (src & 0xFFFF) + 1, (htot & 0xFFFF) + 1, (vtot & 0xFFFF) + 1);
        line(out, ud, "  plane1: ctl %x %s %s tiling %u stride %u surf %x", pctl,
             i915_plane_enabled(gen, pctl) ? "enabled" : "disabled", i915_plane_format(gen, pctl),
             (uint32_t)i915_plane_tiling(gen, pctl), pstr, psurf);
        line(out, ud, "  cursor: ctl %x base %x pos %x", ccn, cba, cpos);
        // where the scanout buffer lives: GTT entry for the plane's surface address
        if (I.mmio && gen >= 6 && i915_plane_enabled(gen, pctl)) {
            uint32_t gtt = I.bar0_size / 2;                        // GTT = upper half of BAR0
            uint32_t idx = psurf >> 12;
            uint32_t esz = gen >= 8 ? 8 : 4;
            if (gtt + (idx + 1) * esz <= I.mmio_len) {
                uint32_t lo = rd(gtt + idx * esz), hi = gen >= 8 ? rd(gtt + idx * esz + 4) : 0;
                uint64_t phys = i915_pte_phys(gen, lo, hi);
                line(out, ud, "  surf GTT entry %x:%x valid %u -> phys %x", hi, lo,
                     (uint32_t)i915_pte_valid(gen, lo), (uint32_t)phys);
            }
        }
    }
    return 1;
}
#endif
