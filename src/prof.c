#include "memlayout.h"
#include "prof.h"
#include "serial.h"
#include "string.h"   // TEMP probe: strncmp for the JIT stall buckets

volatile int prof_on;
uint64_t prof_cyc[PZ_COUNT];
uint32_t prof_cnt[PZ_COUNT];

static const char* const names[PZ_COUNT] = {
    "keys", "okai", "windows", "taskbar", "flush", "halt", "job", "paint", "scroll", "blit",
    "net", "fetch", "tls", "rtw", "klog", "xhci", "i2c", "j_load", "j_fetch", "j_js", "j_event", "j_media"
};

extern uint32_t tick_count;
volatile uint32_t stall_beat;
volatile int stall_halted;
#define STALL_SLOTS 48
struct stall_ent { uint32_t rip, w0, w1, n; };
static struct stall_ent stall_tab[STALL_SLOTS];
static uint32_t stall_total, stall_t0;

#define JIT_STALL_SLOTS 16
struct jit_stall_ent { char name[48]; uint32_t n; };
static struct jit_stall_ent jit_stalls[JIT_STALL_SLOTS];

uint32_t s_ent, s_off, s_halt, s_beat;   // TEMP probe (file-scope: stall_sample counts, stall_report prints)
uint64_t s_last_drop;            // TEMP probe: the last unattributable kernel rip (raw)

void stall_sample(uint64_t trap_rip, uint32_t cs, uint64_t rsp) {
    s_ent++;
    if (!prof_on) { s_off++; return; }
    if (stall_halted) { s_halt++; return; }
    if ((uint32_t)(tick_count - stall_beat) < 10) { s_beat++; return; }   // the main loop ran within the last 100 ms: no stall to attribute
    uint32_t rip = cs == 0x08 ? (uint32_t)(trap_rip - KERNEL_VBASE) : 0;   // image offsets (stallsym.py); ring 3: no address worth keeping
    if (!stall_total) stall_t0 = stall_beat;
    stall_total++;
    // TEMP probe: a rip inside JIT'd code is outside the image - bucket it by the owning function's name
    if (cs == 0x08 && (trap_rip < KERNEL_VBASE || rip > 0x1000000u)) {
        extern const char* jit_rip_owner(uint64_t rip, char* out, int cap);
        static char jn[64];
        if (jit_rip_owner(trap_rip, jn, (int)sizeof jn)) {
            for (int i = 0; i < JIT_STALL_SLOTS; i++) {
                if (!jit_stalls[i].n) {
                    int k = 0;
                    for (const char* a = jn; *a && k < (int)sizeof jit_stalls[i].name - 1; a++) jit_stalls[i].name[k++] = *a;
                    jit_stalls[i].name[k] = 0;
                    jit_stalls[i].n = 1;
                    return;
                }
                if (!strncmp(jit_stalls[i].name, jn, sizeof jit_stalls[i].name)) { jit_stalls[i].n++; return; }
            }
            return;
        }
        s_last_drop = trap_rip;   // unknown non-image kernel rip (heap pages etc.): not attributable, drop it
        return;
    }
    // who called a leaf function (memset, memcpy): code addresses found near the top of the stack
    uint32_t w0 = 0, w1 = 0;
    if (cs == 0x08) {                                               // the first two words of the top of the stack that look like kernel code addresses
        for (int i = 0; i < 12; i++) {
            uint64_t w = ((const volatile uint64_t*)rsp)[i];
            if (w < KERNEL_VBASE + 0x100000u || w >= KERNEL_VBASE + 0x4000000u) continue;
            if (!w0) w0 = (uint32_t)(w - KERNEL_VBASE); else { w1 = (uint32_t)(w - KERNEL_VBASE); break; }
        }
    }
    for (int i = 0; i < STALL_SLOTS; i++) {
        if (stall_tab[i].n && stall_tab[i].rip == rip && stall_tab[i].w0 == w0) { stall_tab[i].n++; return; }
        if (!stall_tab[i].n) { stall_tab[i].rip = rip; stall_tab[i].w0 = w0; stall_tab[i].w1 = w1; stall_tab[i].n = 1; return; }
    }
}

void stall_report(void) {
    static uint32_t rep_n;
    if (!stall_total) {
        {
            extern uint32_t s_irq0;   // TEMP probe: timer IRQ count from idt.c
            if (++rep_n >= 1) {
                rep_n = 0;
                serial_printf("[stallstat] ent=%u beat=%u off=%u halt=%u irq0=%u drop=%lx (0 samples)\n", s_ent, s_beat, s_off, s_halt, s_irq0, s_last_drop);
                s_ent = s_beat = s_off = s_halt = 0;
                s_irq0 = 0;
            }
        }
        return;
    }
    serial_printf("[stall] ent=%u beat=%u off=%u halt=%u ", s_ent, s_beat, s_off, s_halt);
    s_beat = 0;
    rep_n = 0;
    uint32_t total = stall_total, t0 = stall_t0;
    struct stall_ent top[6] = {{0, 0, 0, 0}};
    for (int i = 0; i < STALL_SLOTS; i++) {                     // six biggest
        uint32_t n = stall_tab[i].n;
        if (!n) continue;
        for (int k = 0; k < 6; k++)
            if (n > top[k].n) { for (int j = 5; j > k; j--) top[j] = top[j - 1]; top[k] = stall_tab[i]; break; }
        stall_tab[i].n = 0;
    }
    struct jit_stall_ent jtop[4] = {{{0}}};
    for (int i = 0; i < JIT_STALL_SLOTS; i++) {                 // four biggest JIT buckets
        uint32_t n = jit_stalls[i].n;
        if (!n) continue;
        for (int k = 0; k < 4; k++)
            if (n > jtop[k].n) { for (int j = 3; j > k; j--) jtop[j] = jtop[j - 1]; jtop[k] = jit_stalls[i]; break; }
        jit_stalls[i].n = 0;
        jit_stalls[i].name[0] = 0;
    }
    stall_total = 0;
    serial_printf("[stall] %u ms (%u samples) since tick %u:", (tick_count - t0) * 10, total, t0);
    for (int k = 0; k < 4 && jtop[k].n; k++) serial_printf(" jit:%s*%u", jtop[k].name, jtop[k].n);
    for (int k = 0; k < 6 && top[k].n; k++) serial_printf(" %x<%x,%x>*%u", top[k].rip, top[k].w0, top[k].w1, top[k].n);
    serial_puts("\n");
}

void prof_report(void) {
    if (!prof_on) return;
    serial_puts("[prof]");
    for (int i = 0; i < PZ_COUNT; i++) {
        uint32_t mc = (uint32_t)(prof_cyc[i] >> 20);       // ~Mcycles (2^20)
        serial_printf(" %s=%u/%u", names[i], mc, prof_cnt[i]);
        prof_cyc[i] = 0;
        prof_cnt[i] = 0;
    }
    serial_puts("\n");
}
