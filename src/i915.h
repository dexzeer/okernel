#ifndef I915_H
#define I915_H

#include <stdint.h>

// Intel integrated graphics (display controller 8086:xxxx, PCI class 3).
//
// Status: groundwork. Boot-time probing only reads PCI configuration space
// (identity, BARs, GMCH/stolen-memory registers) and maps BAR0 - no register is
// touched, so the GRUB framebuffer keeps working exactly as before. The shell
// command `gpu` prints a read-only report of the display engine (pipes, planes,
// cursor, where the scanout buffer lives in the GTT) so the next steps can be
// written against what the real machine does. Nothing here changes the display.

struct i915_gen {
    uint8_t gen;            // 2..12, 0 = unknown
    const char* name;       // platform / codename ("Skylake", ...)
};

// Classify a device id (pure function; the only part tested on the host).
struct i915_gen i915_classify(uint16_t device_id);

// Offset of the display engine registers inside BAR0 (0x180000 on Valleyview/Cherryview, else 0).
uint32_t i915_display_base(uint16_t device_id);

// Decode helpers for the report (pure functions, host-tested).
const char* i915_plane_format(uint8_t gen, uint32_t plane_ctl);
int i915_plane_enabled(uint8_t gen, uint32_t plane_ctl);
int i915_plane_tiling(uint8_t gen, uint32_t plane_ctl);        // 0 linear, 1 X, 2 Y, 3 other
// GTT page-table entry -> physical page address (bits 31:12; gen8+ also bits 38:32 in the high dword).
uint64_t i915_pte_phys(uint8_t gen, uint32_t lo, uint32_t hi);
int i915_pte_valid(uint8_t gen, uint32_t lo);

// A display pipe as the register scan saw it (pure data).
struct i915_pipe {
    int pipe;                 // 0..2
    uint32_t w, h;            // PIPESRC size
    uint32_t stride;          // plane bytes/row
    uint32_t conf, ctl, surf;
    uint64_t surf_phys;       // scanout buffer through the plane's GTT entry
    int surf_valid;
};

// Take-over health rule (pure function, host-tested): the pipe's geometry and
// stride match our backbuffer, and when a bootloader framebuffer exists the
// plane's GTT entry points exactly at it (the register map is then proven).
int i915_pipe_healthy(const struct i915_pipe* pi, int w, int h, uint64_t fbphys, uint32_t fbpidx);
void i915_wake_poke(void);

// `gpu flip MODE` selector (pure parse, host-tested): 0 = gop (double-toggle
// restore of the firmware scanout: writes the GOP values, consumes any stale
// pending plane request with a first toggle, then applies ours with a second),
// 1 = ram (the original shape: regs written while enabled + one plane off->on
// toggle - known to apply the surf but leave the ACTIVE stride at 5504, the
// shear control), 2 = ram2 (plane DISABLED first, regs written while off, then
// enabled - known to apply the surf and still not the stride), 3 = ram3 (the
// stride's real test: plane off, PIPE off, regs written while everything is
// off, pipe back on, plane on - DSPSTRIDE double-buffers with the pipe, not
// the plane). The stolen variant was dropped: entry 1025 aliased the same
// stolen pages as entry 0, so its "desktop visible" was indistinguishable from
// a no-op (sticklogV). The plain (no-toggle) variants were dropped earlier:
// a DSPSURF write without a plane update never goes active and poisons the
// next toggle (sticklogV). -1 = unknown word.
int i915_flip_mode(const char* s);

#ifdef KERNEL
// Print the report through `out`. Safe to call at any time; returns 0 when no
// Intel display device was found.
int i915_report(void (*out)(const char* line, void* ud), void* ud);

// 1 when the firmware's GOP display pipeline is alive (an enabled pipe with a
// linear XRGB plane) and can be taken over; *w/*h get the pipe's geometry. No
// register is written. graphics.c uses this to adopt the panel's mode when the
// bootloader framebuffer is unusable.
int i915_gop_ready(uint32_t* w, uint32_t* h);

// Live, reversible plane-flip experiment for the real laptop (i915.c for the
// full story): runs one flip variant and logs every readback to serial, the
// shell window and the stick log. `flip gop` restores the firmware scanout.
// Returns 0 latched, 1 not latched (try `flip gop`), -1 not possible here.
int i915_flip_apply(int mode, void (*out)(const char* line, void* ud), void* ud);

// The hardware-cursor backend for the live pipe (plane-independent): hand it
// to cursor_set_display and cursor.c drives the sprite from the mouse IRQ.
// 0 = no device / no live pipe. `i915_cursor_off` hides the cursor plane.
const struct display_ops* i915_cursor_backend(void);
void i915_cursor_off(void);
void i915_cursor_cal(int dx, int dy);   // live CURPOS offset (`gpu cursor cal <dx> <dy>`)

// The boot-time scanout takeover (graphics_init): the proven `flip take`
// sequence with the compositor switched onto the kernel's own scanout buffer.
// Nonzero = stay on the bootloader framebuffer.
int i915_boot_takeover(void);
#endif

#endif
