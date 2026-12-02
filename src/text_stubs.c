// The text-mode kernel stays on the boot page tables (the first 4 GB identity-mapped) and has no graphics layer: the
// pieces of the desktop kernel that i915.c (used for the read-only `gpu` report) refers to.
#include <stdint.h>

void* paging_map_mmio(uint64_t phys_addr, uint64_t len) { (void)len; return phys_addr >> 32 ? 0 : (void*)(uintptr_t)phys_addr; }
uint8_t* graphics_fb_base(void) { return 0; }
uint64_t graphics_fb_phys(void) { return 0; }
uint32_t* graphics_get_buffer(void) { return 0; }   // no backbuffer in the text kernels: the flip experiments refuse
int mouse_get_x(void) { return 0; }                 // no pointer either: the calibration re-apply is a no-op
int mouse_get_y(void) { return 0; }
int graphics_scanout_alloc(void) { return -1; }
uint32_t* graphics_scanout_base(void) { return 0; }
uint64_t graphics_scanout_phys(void) { return 0; }
void graphics_scanout_use(int on) { (void)on; }
int gfx_w = 0, gfx_h = 0;
int graphics_fb_pitch(void) { return 0; }
void devlog(char tag, const char* fmt, ...) { (void)tag; (void)fmt; }
void klog_flush(void) {}
void pit_delay_us(uint32_t us) { (void)us; }
