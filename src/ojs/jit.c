// jit.c — the baseline compiler (see jit.h). Included by vm.c: it shares the interpreter's helpers and the frame layout.
//
// Registers in compiled code:  rbx = f->locals (the operand stack follows the locals: slot k is [rbx + 8k]), r12 = J, r13 = f,
// rbp = the C frame. rax/rcx/rdx/rsi/rdi/r8/r9 are scratch. The C frame has a result slot for jit_step at [rsp], and rsp stays
// 16-byte aligned, so C can be called at any point.
//
// Every value is a jv in the frame; nothing lives in a register across instructions. Instructions this file translates have a fast path
// that handles the common types inline; if a guard fails (or the instruction is not translated at all) the instruction is executed by
// vm_step, which is the interpreter body for exactly one instruction, and compiled code continues wherever the interpreter says.

#include "jit.h"
#if !(defined(KERNEL) && KERNEL)
#include <sys/mman.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdlib.h>
#include <time.h>
#endif

#if defined(KERNEL) && KERNEL
int ojs_jit_mode = 1;               // the kernel compiles hot functions by default (shell `jit off` to turn it off)
#else
int ojs_jit_mode = 0;               // the host engine: OJS_JIT=1|2
#endif
int ojs_jit_direct = 1;             // gen_call_fast on/off: OP_CALL inline callees vs the C roads (kernel boot flag `nojitdirect`)
uint32_t ojs_jit_threshold = 40;
struct jit_stats ojs_jit_stats;
#if !(defined(KERNEL) && KERNEL)
static double jit_ms;
#endif

// Machine code lives in pools of whole pages that hold nothing else. Mixing it with data pages is expensive twice over: an emulator that
// translates guest code (QEMU's TCG) invalidates its translations on every write to such a page (the page-JS tests ran 9x slower), and a
// CPU treats a store near code it is executing as self-modifying code and flushes its pipeline. The heap's own allocator would put the
// bytes next to other objects.
#define POOL_BYTES (256 * 1024)
struct jpool { struct jpool* next; uint8_t* raw; uint8_t* base; size_t size, used; uint32_t live; };
static struct jpool* pools;
static struct jpool* pool_cur;

// TEMP probe: registry of compiled functions
extern int ojs_kernel_probe_on(void);   // gc.c: the kernel boot probe flag (gates the TEMP logs), for the stall sampler to attribute rip inside JIT'd code
struct jreg { struct jitcode* c; struct ftempl* t; uint64_t crc; char name[48]; struct jreg* next; };
static struct jreg* jit_reg_head;
static int jit_reg_ptr_ok(struct jreg* r) {
    uintptr_t p = (uintptr_t)r;
#if defined(KERNEL) && KERNEL
    return p >= 0xffff800000000000ull && p < 0xffffffff80000000ull;   // the direct map / heap range
#else
    return p >= 0x1000;                                   // host: any sane malloc pointer
#endif
}
// Fault-safe registry walk: a wild write into a registry node (the corruption family's
// victim, see the jit_call_fast page fault on the YouTube load) makes r->next garbage;
// a plain walk then page-faults WITHOUT dumping the evidence. Validate every node is a
// kernel-heap pointer before dereferencing; on a bad node hand it back and let the
// caller dump-and-panic with names.
// fault-safe registry walk. ret: 1 found, 0 not found, -1 bad POINTER (head or a
// node's next), -2 a node's CONTENTS changed after registration (the crc no longer
// matches: a wild write landed inside the node - the hexdump identifies the writer).
// bad_out: the bad pointer (ret -1) or the corrupt node (ret -2).
static uint64_t jreg_crc_of(const struct jreg* r) {
    const uint8_t* p = (const uint8_t*)r;
    // everything except the crc field itself: c, t, next and name all covered (a wild
    // write ANYWHERE in the node breaks the checksum; ->next is re-hashed on unlink)
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < offsetof(struct jreg, crc); i++) { h ^= p[i]; h *= 0x100000001b3ull; }
    for (size_t i = offsetof(struct jreg, crc) + 8; i < sizeof *r; i++) { h ^= p[i]; h *= 0x100000001b3ull; }
    return h;
}
static int jit_reg_walk_safe(struct jitcode* c, struct jreg** bad_out) {   // 1 found, 0 not found, -1 corrupt node
    struct jreg* r = jit_reg_head;
    if (r && !jit_reg_ptr_ok(r)) { if (bad_out) *bad_out = r; return -1; }
    for (; r; r = r->next) {
        if (r->crc != jreg_crc_of(r)) { if (bad_out) *bad_out = r; return -2; }
        if (r->c == c) return 1;
        struct jreg* n = r->next;
        if (n && !jit_reg_ptr_ok(n)) { if (bad_out) *bad_out = n; return -1; }
    }
    return 0;
}
static void jit_reg_add(struct jitcode* c, struct ftempl* t, ojs* J) {
    struct jreg* r = (struct jreg*)ojs_sys_malloc(sizeof *r);
    if (!r) return;
#if !(defined(KERNEL) && KERNEL)
    { char nm[64]; size_t nl = 0;                       // TEMP probe: compile-time name print
      while (t->name && nl < str_len(t->name) && nl < sizeof nm - 1) nm[nl] = (char)str_at(t->name, nl++);
      nm[nl] = 0;
      fprintf(stderr, "[jitcomp] %s len=%u ops=%u\n", nm[0] ? nm : "(anon)", (unsigned)t->code_len, (unsigned)c->n); }
#endif
    r->name[0] = 0;
    if (t->name) {   // TEMP probe: copy the function name (latin-1 or UTF-16 -> ascii-ish)
        uint32_t sl = str_len(t->name);
        if (sl > 46) sl = 46;
        for (uint32_t q = 0; q < sl; q++) { uint32_t ch = str_at(t->name, q); r->name[q] = ch < 128 ? (char)ch : '?'; }
        r->name[sl] = 0;
    }
    if (!r->name[0]) ojs_snprintf(r->name, sizeof r->name, "jit@%p", (void*)(uintptr_t)c->mem);
    {   // TEMP probe: checksum the finished code; the sweep re-verifies (a mismatch = something wrote
        // into jitcode after compile - the wild-write family's definitive signal)
        const uint8_t* p = c->mem;
        uint64_t h = 0xcbf29ce484222325ull;
        for (size_t i = 0; i < c->size; i++) { h ^= p[i]; h *= 0x100000001b3ull; }
        c->crc = h;
    }
    r->t = t;
    r->c = c; r->next = jit_reg_head; jit_reg_head = r;
    r->crc = jreg_crc_of(r);
}
static void jit_reg_del(struct jitcode* c) {
    for (struct jreg** pp = &jit_reg_head; *pp; pp = &(*pp)->next)
        if ((*pp)->c == c) {
            struct jreg* d = *pp;
            *pp = d->next;                    // rewrites the predecessor's next (or the head)
            if (pp != (struct jreg**)&jit_reg_head)
                ((struct jreg*)((uint8_t*)pp - offsetof(struct jreg, next)))->crc =
                    jreg_crc_of((struct jreg*)((uint8_t*)pp - offsetof(struct jreg, next)));
            ojs_sys_free(d);
            return;
        }
}
static struct jreg* jit_reg_find(struct jitcode* c) {   // registry membership = the jitcode is alive:
    if (jit_reg_walk_safe(c, 0) == 1) {                 // a corrupt node is handled at the call sites
        for (struct jreg* r = jit_reg_head; r; r = r->next) if (r->c == c) return r;   // entries are added at
    }
    return 0;                                              // compile time and removed ONLY in jit_free
}
// Registry corruption evidence: what was in the walk, the function that referenced it, the raw
// node bytes (a bad CONTENTS node is hexdumped: the garbage identifies the writer), then die.
static void jit_reg_node_dump(const struct jreg* r) {
    extern int serial_printf(const char* fmt, ...);
    const uint8_t* p = (const uint8_t*)r;
    serial_printf("[jitreg] node dump c=%p t=%p next=%p name=%.16s\n",
                  (void*)r->c, (void*)r->t, (void*)r->next, r->name);
    for (size_t i = 0; i < sizeof *r; i += 16) {
        serial_printf("[jitreg]   +%02zx:", i);
        for (size_t q = 0; q < 16 && i + q < sizeof *r; q++) serial_printf(" %02x", p[i + q]);
        serial_printf("\n");
    }
}
static void jit_reg_corrupt_panic(struct jreg* bad, const char* where, struct func* fn, struct ftempl* t) {
    extern int serial_printf(const char* fmt, ...);
    serial_printf("[jitreg] CORRUPT node %p (head %p) at %s fn=%p t=%p jit=%p\n",
                  (void*)bad, (void*)jit_reg_head, where, (void*)fn, (void*)t,
                  t ? (void*)t->jit : (void*)0);
    if (jit_reg_ptr_ok(bad)) jit_reg_node_dump(bad);
    if (t && t->jit) {
        struct jitcode* jc = t->jit;
        serial_printf("[jitreg] victim jitcode mem=%p size=%lu\n", (void*)jc->mem, (unsigned long)jc->size);
    }
#if defined(KERNEL) && KERNEL
    extern void kpanic(const char* fmt, ...);
    kpanic("[jitreg] registry node corrupted (%s)", where);
#else
    fprintf(stderr, "[jitreg] registry node corrupted (%s)\n", where);
    abort();
#endif
}
const char* jit_rip_owner(uint64_t rip, char* out, int cap) {   // 0: not JIT'd code; else the function name
    for (struct jreg* r = jit_reg_head; r; r = r->next) {
        struct jitcode* c = r->c;
        if ((uint64_t)(uintptr_t)c->mem <= rip && rip < (uint64_t)(uintptr_t)c->mem + c->size) {
            ojs_snprintf(out, cap, "%s+%zu", r->name, (size_t)(rip - (uint64_t)(uintptr_t)c->mem));
            return out;
        }
    }
    return 0;
}

// Is this jitcode still alive? The registry is the authority: an entry is added right after the
// jitcode is fully built and removed ONLY inside jit_free, so membership ⟺ allocated. (The earlier
// probe compared the jitcode STRUCT's heap address against the pools' CODE ranges — different heap
// regions, so it failed for every healthy jitcode and panicked jit_call_fast right after each
// compile; the tsW46 dump proved it: reg found, pool header intact with live=9.)
int jit_pool_has(struct jitcode* c) {
    if (!c || (uintptr_t)c < 0x1000) return 0;
    return jit_reg_find(c) != 0;
}

// TEMP probe: sweep-time integrity check of every registered jitcode. Log-only: a mismatch means
// something wrote into jitcode after compile; the corrupted code may never execute, so the flow
// keeps running and the serial log accumulates the corruption timeline.
int jit_verify_all(void) {
    int bad = 0;
    {   // fault-safe head check first: a corrupt node must not page-fault the sweep probe
        struct jreg* badn = 0;
        int w = jit_reg_walk_safe(0, &badn);
        if (w < 0) {
            extern int serial_printf(const char* fmt, ...);
            serial_printf("[jitreg] sweep: corrupt registry (%s)\n", w == -2 ? "node contents" : "bad pointer");
            if (jit_reg_ptr_ok(badn)) jit_reg_node_dump(badn);
            jit_reg_corrupt_panic(badn, "verify", 0, 0);
        }
    }
    for (struct jreg* r = jit_reg_head; r; r = r->next) {
        struct jitcode* c = r->c;
        if (!c || !c->mem || !c->size) continue;
        const uint8_t* p = c->mem;
        uint64_t h = 0xcbf29ce484222325ull;
        for (size_t i = 0; i < c->size; i++) { h ^= p[i]; h *= 0x100000001b3ull; }
        if (h != c->crc) {
            bad++;
            extern int serial_printf(const char* fmt, ...);
            serial_printf("[jitcrc] CORRUPT c=%p mem=%p size=%lu name=%s stored=%016llx now=%016llx head:",
                          (void*)c, (void*)c->mem, (unsigned long)c->size, r->name,
                          (unsigned long long)c->crc, (unsigned long long)h);
            for (int i = 0; i < 8 && i < (int)c->size; i++) serial_printf(" %02x", p[i]);
            serial_printf("\n");
        }
    }
    return bad;
}

// TEMP probe: engine-stack JS sampler. Called from the pump (which runs INSIDE the JS execution, on
// the engine stack): every jit return address still live on the stack counts as one sample of that
// function. Reported by the pump every 2 s ([jstack]). Also attributes sampled rips to the BYTECODE
// OPCODE that emitted the native code (via the jitcode's pcs/addr maps) for an op-level profile.
struct jsamp { char name[48]; uint32_t n; };
static struct jsamp jsamps[32];
struct jsampop { uint8_t op; uint32_t n; };
static struct jsampop jsops[48];
static void js_op_count(uint8_t op) {
    for (int i = 0; i < 48; i++) {
        if (!jsops[i].n) { jsops[i].op = op; jsops[i].n = 1; return; }
        if (jsops[i].op == op) { jsops[i].n++; return; }
    }
}
static void js_op_attrib(struct jreg* r, uint64_t rip) {   // rip is inside r->c's code
    struct jitcode* c = r->c;
    int best = -1;
    for (uint32_t k = 0; k < c->n; k++) {
        uint64_t a = (uint64_t)c->addr[k];
        if (a <= rip) best = (int)k; else break;
    }
    if (best >= 0 && r->t) js_op_count(r->t->code[c->pcs[best]]);
}
void js_stack_sample(void* top_sp) {
    if (!top_sp) return;   // not called mid-JS
    static int skip;
    if (skip++ & 3) return;   // TEMP: sample at ~25/s — the scan must not tax the challenge's compute budget
    uint64_t sp = (uint64_t)top_sp;
    uint64_t top = sp + 64 * 1024;   // the JS frames live just above the pump frame
    char sn[32][48];                 // scan-local dedupe list: one count per function per scan
    uint32_t sc[32];
    int nn = 0, nattr = 0;           // nattr: opcode attributions capped (the walk is expensive)
    for (int i = 0; i < 32; i++) sc[i] = 0;
    for (uint64_t a = sp; a < top; a += 8) {
        if (a - sp > 32 * 1024) break;   // cap the scan window
        uint64_t w = *(volatile uint64_t*)a;
        if (w < 0x10000) continue;

        uint64_t pbase = 0;
        for (struct jpool* p = pools; p; p = p->next)   // cheap pool-range pre-filter first
            if ((uint64_t)(uintptr_t)p->base <= w && w < (uint64_t)(uintptr_t)p->base + p->used) { pbase = (uint64_t)(uintptr_t)p->base; break; }
        if (!pbase) continue;
        // a real return address sits right after a `call rel32` (e8): our only in-pool call sites
        // are call_c's. Without this filter, saved-register junk that happens to point into a
        // jitcode poisons the per-op histogram (the challenge's stack window is full of it).
        if (w - pbase >= 5 && *(volatile uint8_t*)(w - 5) != 0xE8) continue;
        if (w - pbase < 5) continue;
        for (struct jreg* r = jit_reg_head; r; r = r->next) {
            struct jitcode* c = r->c;
            uint64_t lo = (uint64_t)(uintptr_t)c->mem, hi = lo + c->size;
            if (w < lo || w >= hi) continue;
            if (nattr < 64) { js_op_attrib(r, w); nattr++; }   // opcode attribution capped: the addr[] walk is expensive
            int hit = -1;
            for (int i = 0; i < nn; i++) if (!strncmp(sn[i], r->name, sizeof sn[i])) { hit = i; break; }
            if (hit >= 0) { sc[hit]++; break; }
            if (nn < 32) {
                int k = 0;
                for (const char* p = r->name; p[k] && k < 47; k++) sn[nn][k] = p[k];
                sn[nn][k] = 0;
                sc[nn] = 1;
                nn++;
            }
            break;
        }
    }
    for (int i = 0; i < nn; i++) {   // merge the scan-local counts into the report buckets
        int b = -1;
        for (int j = 0; j < 32; j++) if (jsamps[j].n && !strncmp(jsamps[j].name, sn[i], sizeof jsamps[j].name)) { b = j; break; }
        if (b < 0) for (int j = 0; j < 32; j++) if (!jsamps[j].n) {
            b = j;
            for (int k = 0; k < 48; k++) jsamps[j].name[k] = sn[i][k];
            break;
        }
        if (b >= 0) jsamps[b].n += sc[i];
    }
}
void js_stack_report(void) {
#if defined(KERNEL) && KERNEL
    extern int serial_printf(const char* fmt, ...);   // TEMP probe
    extern void serial_puts(const char* s);
    extern const char* op_name(int op);
    {   // TEMP probe: JIT exception unwinds since the last report
        extern unsigned long long jit_thrown;
        serial_printf("[jthrows] %llu\n", jit_thrown);
        jit_thrown = 0;
    }
    for (int k = 0; k < 6; k++) {   // six biggest
        int best = -1;
        for (int i = 0; i < 32; i++) if (jsamps[i].n && (best < 0 || jsamps[i].n > jsamps[best].n)) best = i;
        if (best < 0) break;
        serial_printf(" %s*%u", jsamps[best].name, jsamps[best].n);
        jsamps[best].n = 0;
        jsamps[best].name[0] = 0;
    }
    // top-8 opcodes sampled inside JIT'd code
    serial_puts(" | ops:");
    for (int k = 0; k < 8; k++) {
        int best = -1;
        for (int i = 0; i < 48; i++) if (jsops[i].n && (best < 0 || jsops[i].n > jsops[best].n)) best = i;
        if (best < 0) break;
        serial_printf(" %s*%u", op_name(jsops[best].op), jsops[best].n);
        jsops[best].n = 0;
    }
    serial_puts("\n");
#else
    (void)0;
#endif
}

static void* raw_alloc(size_t n) {
#if defined(KERNEL) && KERNEL
    return ojs_sys_malloc(n);       // the kernel's pages are all executable
#else
    void* p = mmap(0, n, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? 0 : p;
#endif
}
static void raw_free(void* p, size_t n) {
#if defined(KERNEL) && KERNEL
    (void)n;
    ojs_sys_free(p);
#else
    munmap(p, n);
#endif
}

static void* code_alloc(size_t n, struct jpool** out) {
    n = (n + 63) & ~(size_t)63;
    struct jpool* p = pool_cur;
    if (!p || p->size - p->used < n) {
        size_t sz = n > POOL_BYTES ? ((n + 4095) & ~(size_t)4095) : POOL_BYTES;
        p = (struct jpool*)ojs_sys_malloc(sizeof *p);
        if (!p) return 0;
        p->raw = (uint8_t*)raw_alloc(sz + 4096);
        if (!p->raw) { ojs_sys_free(p); return 0; }
        p->base = (uint8_t*)(((uintptr_t)p->raw + 4095) & ~(uintptr_t)4095);     // whole pages: nothing else shares them
        p->size = sz; p->used = 0; p->live = 0;
        p->next = pools; pools = p;
        pool_cur = p;
#if defined(KERNEL) && KERNEL
        if (ojs_kernel_probe_on()) {   // TEMP probe: pool lifetime (matched against the callfast panic's pool pointer)
            extern int serial_printf(const char* fmt, ...);
            serial_printf("[jpool] new pool=%p base=%p size=%lu\n", (void*)p, (void*)p->base, (unsigned long)p->size);
        }
#endif
    }
    void* m = p->base + p->used;
    p->used += n;
    p->live++;
    *out = p;
    return m;
}
static void code_release(struct jpool* p) {
    if (!p || --p->live) return;
    if (p == pool_cur) {
#if defined(KERNEL) && KERNEL
        if (ojs_kernel_probe_on()) {   // TEMP probe: the reuse path — used rolls back to 0, the pool stays linked
            extern int serial_printf(const char* fmt, ...);
            serial_printf("[jpool] reset pool=%p base=%p used=%lu\n", (void*)p, (void*)p->base, (unsigned long)p->used);
        }
#endif
        p->used = 0; return;            // keep the current pool for the next function
    }
#if defined(KERNEL) && KERNEL
    {   // TEMP probe: the unlink+free path — anything still pointing into base is now dangling
        extern int serial_printf(const char* fmt, ...);
        serial_printf("[jpool] free pool=%p base=%p size=%lu used=%lu\n", (void*)p, (void*)p->base, (unsigned long)p->size, (unsigned long)p->used);
    }
#endif
    for (struct jpool** pp = &pools; *pp; pp = &(*pp)->next) if (*pp == p) { *pp = p->next; break; }
    raw_free(p->raw, p->size + 4096);
    ojs_sys_free(p);
}

void jit_free(struct jitcode* c) {
    if (!c) return;
#if defined(KERNEL) && KERNEL
    {   // TEMP probe: every jitcode release (matched against jitset/callfast victims)
        extern int serial_printf(const char* fmt, ...);
        serial_printf("[jitfree] c=%p pool=%p\n", (void*)c, (void*)c->pool);
    }
#endif
    jit_reg_del(c);   // TEMP probe
    code_release((struct jpool*)c->pool);
    ojs_sys_free(c->pcs);
    ojs_sys_free(c->addr);
    ojs_sys_free(c);
}

void* jit_native_at(const struct jitcode* c, uint32_t pc_off) {
    // a freed/corrupt jitcode must never fault the kernel (a GP here once panicked the box when the
    // challenge's deep recursion unwound through JIT'd frames): validate the record before touching it
    if ((uintptr_t)c < 0x1000 || ((uintptr_t)c & 7)) return 0;
    if (!c->pcs || !c->addr || !c->n || c->n > (1u << 22)) return 0;
    uint32_t lo = 0, hi = c->n;
    while (lo < hi) {
        uint32_t m = (lo + hi) / 2;
        if (c->pcs[m] < pc_off) lo = m + 1; else hi = m;
    }
    return lo < c->n && c->pcs[lo] == pc_off ? c->addr[lo] : 0;
}

// ---------------------------------------------------------------- helpers compiled code calls directly (cheaper than a vm_step)

// the inline global IC's miss roads: fill the entry from the op's own name (opcode, u32 name, u16 cache index = 7 bytes) and
// load/store again. 1: done (the value is where the inline path would have left it); 0: the generic lookup must run (ReferenceError,
// accessors, exotic globals, holes) — vm_step handles those and fills the cache itself.
static int jit_gl_get_fill(ojs* J, struct ftempl* t, uint32_t ici, uint32_t ci, jv* dst) {
    jv v;
    if (!ic_global_get(J, t, ici, &v)) {
        ic_fill_global(J, t, ici, atom_key(J, t->consts[ci]), 0);
        if (!ic_global_get(J, t, ici, &v)) return 0;
    }
    *dst = v;
    return 1;
}
static int jit_gl_put_fill(ojs* J, struct ftempl* t, uint32_t ici, uint32_t ci, jv* top) {
    if (!ic_global_put(J, t, ici, *top)) {
        ic_fill_global(J, t, ici, atom_key(J, t->consts[ci]), 1);
        if (!ic_global_put(J, t, ici, *top)) return 0;
    }
    return 1;
}

static int jit_ic_define(ojs* J, struct ftempl* t, uint32_t ici, jv* slot) { return ic_define(J, t, ici, jv_obj(slot[0]), slot[1]); }

// OP_CALL / OP_CALL_METHOD / OP_NEW: f->pc and f->sp are set; args points at the first argument, [-2] is the function, [-1] this / new.target
static jv jit_call(ojs* J, struct ojs_frame* f, jv* args, int argc) {
    (void)f;
    if (--J->interrupt_counter == 0 && interrupt_check(J) < 0) return JV_EXC;
    jv a = args[-2], b = args[-1];
    if (jv_is_obj(a) && obj_class(jv_obj(a)) == OC_FUNCTION && !(((struct func*)jv_obj(a))->t->flags & TF_NOT_PLAIN))
        return call_plain(J, (struct func*)jv_obj(a), b, argc, args);
    if (!is_callable(a)) { throw_not_callable(J, a, 0); return JV_EXC; }
    return vm_call(J, a, b, argc, args, JV_UNDEFINED);
}

// compiled code's fast call: the emitter has already checked that the callee is a plain closure
// (OC_FUNCTION, none of TF_NOT_PLAIN) — skipping vm_call's dispatch and the jit_run_frame
// indirection takes three nested C calls per JS call down to one.
#if defined(KERNEL) && KERNEL
static void callfast_victim_dump(struct func* fn, struct ftempl* t) {   // TEMP: dump then die
    extern int serial_printf(const char* fmt, ...);
    serial_printf("[ojs] callfast gone: t=%p jit=%p", (void*)t, (void*)t->jit);
    if (t->name && (((uint64_t)(uintptr_t)t->name >> 47) & 0x1ffff)) serial_printf(" name=%S", t->name);
    serial_printf(" code_len=%u flags=%x hot=%u fn=%p\n", t->code_len, (unsigned)t->flags, (unsigned)t->hot, (void*)fn);
    {   // the jitcode struct's own view of its pool and code (guarded: a freed/reused struct could hold anything)
        const uint64_t* w = (const uint64_t*)t->jit;
        uint64_t wm = w[0], w1 = w[1];
        struct jpool* p = 0;
        for (struct jpool* q = pools; q; q = q->next)
            if (q == (struct jpool*)w1 || (((uint64_t)(uintptr_t)wm >> 47) && (uint8_t*)wm >= q->base && (uint8_t*)wm < q->base + q->size)) { p = q; break; }
        if (p) serial_printf("[ojs] pool found: base=%p size=%lu used=%lu live=%u raw=%p\n", (void*)p->base, (unsigned long)p->size, (unsigned long)p->used, p->live, (void*)p->raw);
        else serial_printf("[ojs] pool NOT FOUND: the jitcode's pool is freed or never registered\n");
        // the registry settles freed-vs-orphaned: entries are removed ONLY inside jit_free,
        // so a hit here means the jitcode was never released and its pool was unlinked early
        struct jreg* r = jit_reg_find(t->jit);
        if (r) serial_printf("[ojs] reg found: c registered, regt=%p regname=%s (same t: %d)\n", (void*)r->t, r->name, r->t == t);
        else serial_printf("[ojs] reg GONE: jit_free ran on this jitcode while t stayed live\n");
    }
    {   // freed (poison) vs overwritten (foreign data): the jitcode struct's first fields + the code at entry
        const uint64_t* w = (const uint64_t*)t->jit;
        serial_printf("[ojs] jitstruct: mem=%016llx pool=%016llx size=%llu entry=%016llx n=%u\n",
                      (unsigned long long)w[0], (unsigned long long)w[1], (unsigned long long)w[2],
                      (unsigned long long)w[3], (unsigned)(w[4] & 0xffffffff));
        // the jpool header the struct names: does it still say it owns this jitcode?
        const struct jpool* jp = (const struct jpool*)w[1];
        if ((((uint64_t)(uintptr_t)jp >> 47) & 0x1ffff) == 0x1ffff)
            serial_printf("[ojs] poolhdr: next=%016llx raw=%016llx base=%016llx size=%lu used=%lu live=%u\n",
                          (unsigned long long)(uintptr_t)jp->next, (unsigned long long)(uintptr_t)jp->raw,
                          (unsigned long long)(uintptr_t)jp->base, (unsigned long)jp->size, (unsigned long)jp->used, jp->live);
        const uint64_t* m = (const uint64_t*)(uintptr_t)w[0];
        if ((((uint64_t)(uintptr_t)m >> 47) & 0x1ffff) == 0x1ffff)
            serial_printf("[ojs] code[0..3]: %016llx %016llx\n", (unsigned long long)m[0], (unsigned long long)m[1]);
    }
}
#endif
static void callfast_panic(const char* msg) {   // a dead jitcode must never be called: fatal on the kernel
#if defined(KERNEL) && KERNEL
    extern void kpanic(const char* fmt, ...);
    (void)msg;
    kpanic("[ojs] callfast jitcode gone");
#else
    fprintf(stderr, "[ojs] %s\n", msg);
    abort();
#endif
}
static jv jit_call_fast(ojs* J, struct ojs_frame* cf, jv* args, int argc) {
    (void)cf;
    if (--J->interrupt_counter == 0 && interrupt_check(J) < 0) return JV_EXC;
    jv a = args[-2], b = args[-1];
    if (!jv_is_obj(a)) { throw_not_callable(J, a, 0); return JV_EXC; }
    struct func* fn = (struct func*)jv_obj(a);
    struct ftempl* t = fn->t;
    if (!t) callfast_panic("callfast t gone");
#if defined(KERNEL) && KERNEL
    {   // TEMP probe: verify the jitcode is still registered before calling it. The walk is
        // fault-safe: a corrupt registry node (a wild write's victim) is dumped with names
        // instead of dying in a raw page fault mid-walk.
        struct jreg* bad = 0;
        int w = t->jit ? jit_reg_walk_safe(t->jit, &bad) : 0;
        if (w < 0) jit_reg_corrupt_panic(bad, "callfast", fn, t);
        if (t->jit && w == 0) callfast_victim_dump(fn, t);   // dump the victim first
    }
#endif
    if (t->jit && !jit_pool_has(t->jit)) { callfast_panic("callfast jitcode gone"); return JV_EXC; }
    if (t->flags & TF_LAZY && !lazy_compile_body(J, t)) return JV_EXC;
    if (t->jit && !jit_pool_has(t->jit)) callfast_panic("callfast jitcode gone (post-lazy)");   // TEMP
    if (t->flags & TF_ARROW) b = fn->this_val;
    else if (!(t->flags & TF_STRICT) && !jv_is_obj(b)) {
        b = coerce_this(J, b);
        if (b == JV_EXC) return JV_EXC;
    }
    if (++J->call_depth > 14000) { J->call_depth--; return throw_stack_overflow(J); }
    uint32_t n = (uint32_t)t->nlocals + t->stack_size;
    jv* block = vstack_alloc(J, n);
    if (!block) { J->call_depth--; return JV_EXC; }
    struct ojs_frame f;
    frame_init(J, &f, fn, block, n, b, argc, args, JV_UNDEFINED);
    struct ojs_frame* saved = J->frame;
    f.prev = saved;
    J->frame = &f;
    jv r = t->jit ? ((jv (*)(ojs*, struct ojs_frame*, void*))t->jit->entry)(J, &f, t->jit->start)
                  : vm_run(J, &f);
#if defined(KERNEL) && KERNEL
    if (f.locals != block || f.block != block) {   // TEMP probe: the frame struct lives on the C
        // stack; frame_init set locals/block to the vstack allocation and nothing reassigns them
        // while the body runs. A jv landing here = the wild writer (dump names it by shape).
        extern int serial_printf(const char* fmt, ...);
        serial_printf("[frmc] frame clobbered: block=%p locals=%p blockf=%p\n",
                      (void*)block, (void*)f.locals, (void*)f.block);
        const uint64_t* w = (const uint64_t*)&f;
        for (size_t i = 0; i < sizeof f / 8; i++)
            serial_printf("[frmc]  +%d %p\n", (int)(i * 8), (void*)w[i]);
        extern void kpanic(const char* fmt, ...);
        kpanic("[frmc] jit_call_fast frame fields overwritten");
    }
#endif
    if (f.open) close_upvals(J, &f, f.locals);
    J->frame = saved;
    vstack_free(J, block, n);
    J->call_depth--;
    return r;
}
static jv jit_new(ojs* J, struct ojs_frame* f, jv* args, int argc) {
    (void)f;
    jv a = args[-2], b = args[-1];
    if (!is_constructor(a)) { throw_not_callable(J, a, 1); return JV_EXC; }
    return vm_call(J, a, JV_UNDEFINED, argc, args, b);
}

static int jit_h_rest(ojs* J, struct ojs_frame* f, jv* s, uint32_t from) {          // push the rest array into s[0]
    s[0] = rest_array(J, f, (int)from);
    return 1;
}
static int jit_h_append(ojs* J, struct ojs_frame* f, jv* s, uint32_t one) {         // [arr, v|iterable] -> [arr]: array-literal append
    (void)f;
    if (!jv_is_obj(s[0])) { throw_type(J, "Cannot append to a non-object"); return 0; }
    if (one) {
        if (array_push_fast(J, jv_obj(s[0]), s[1]) < 0) return 0;
        return 1;
    }
    jv list = iter_to_list(J, s[1]);
    if (list == JV_EXC) return 0;
    struct obj* src = jv_obj(list);
    struct obj* dst = jv_obj(s[0]);
    for (uint32_t i = 0; i < src->elen; i++) if (array_push_fast(J, dst, src->elems[i]) < 0) return 0;
    return 1;
}

// ---- the slow roads of instructions the compiled code handles inline for the common types. Same contract for all of them: f->pc / f->sp are
// set (the sp the interpreter has when the instruction starts), `s` is the lowest operand slot, the result replaces the operands; 0 =
// an exception is pending (the caller jumps to the unwinder), 1 = done.

static int jit_h_truthy(jv* p) { return to_boolean(*p); }       // JF / JT on a value that is not a bool / int: never throws, never allocates
static int jit_h_not(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) { (void)J; (void)f; (void)arg; s[0] = jv_bool(!to_boolean(s[0])); return 1; }
static int jit_h_typeof(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) { (void)f; (void)arg; s[0] = typeof_value(J, s[0]); return 1; }
static int jit_h_seq(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {         // arg 1: !==
    (void)f;
    int r = strict_equals(J, s[0], s[1]);
    s[0] = jv_bool(arg ? !r : r);
    return 1;
}
static int jit_h_eq(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {          // arg 1: !=
    (void)f;
    int r = loose_equals(J, s[0], s[1]);
    if (r < 0) return 0;
    s[0] = jv_bool(arg ? !r : r);
    return 1;
}
static int jit_h_arith(ojs* J, struct ojs_frame* f, jv* s, uint32_t op) {
    (void)f;
    jv a = s[0], b = s[1], v;
    if (jv_is_number(a) && jv_is_number(b) && (op == OP_ADD || op == OP_SUB || op == OP_MUL || op == OP_DIV)) {
        double x = jv_num(a), y = jv_num(b);
        s[0] = jv_number(op == OP_ADD ? x + y : op == OP_SUB ? x - y : op == OP_MUL ? x * y : x / y);
        return 1;
    }
    v = op_binary(J, (int)op, a, b);
    if (v == JV_EXC) return 0;
    s[0] = v;
    return 1;
}
static int jit_h_getelem(ojs* J, struct ojs_frame* f, jv* s, uint32_t keep) {    // [obj, key] -> [value]  (keep: [value, obj])
    (void)f;
    jv a = s[0], v = get_elem(J, a, s[1]);
    if (v == JV_EXC) return 0;
    s[0] = v;
    if (keep) s[1] = a;
    return 1;
}
static int jit_h_putelem(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {     // [obj, key, value] -> [value]
    (void)arg;
    if (put_elem(J, s[0], s[1], s[2], (f->t->flags & TF_STRICT) != 0) < 0) return 0;
    s[0] = s[2];
    return 1;
}
static int jit_h_define_elem(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {  // [obj, key, value] -> [obj]
    (void)f; (void)arg;
    if (!jv_is_obj(s[0])) { throw_type(J, "Cannot define a field on a non-object"); return 0; }
    pkey k = pkey_from_value(J, s[1]);
    if (!k) return 0;
    if (create_data_property_or_throw(J, jv_obj(s[0]), k, s[2]) < 0) return 0;
    return 1;                                          // the object stays at s[0]
}
static int jit_h_set_name_elem(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {  // [key, fn] -> [key, fn]: name a method from a computed key
    (void)f; (void)arg;
    if (jv_is_obj(s[1]) && set_fn_name(J, jv_obj(s[1]), s[0], 0) < 0) return 0;
    return 1;
}
static int jit_h_call_spread(ojs* J, struct ojs_frame* f, jv* s, uint32_t op) {     // [fn, this|nt, array] -> [result]
    (void)f;
    if (--J->interrupt_counter == 0 && interrupt_check(J) < 0) return 0;
    jv a = s[0], b = s[1], c = s[2];
    if (!jv_is_obj(c)) { throw_type(J, "Spread argument is not an object"); return 0; }   // the compiler only spreads array literals
    struct obj* arr = jv_obj(c);
    uint32_t n = arr->elen;
    for (uint32_t i = 0; i < n; i++) if (arr->elems[i] == JV_HOLE) arr->elems[i] = JV_UNDEFINED;
    if (op == OP_NEW_SPREAD) {
        if (!is_constructor(a)) { throw_not_callable(J, a, 1); return 0; }
        s[0] = vm_call(J, a, JV_UNDEFINED, (int)n, arr->elems, b);
    } else {
        if (!is_callable(a)) { throw_not_callable(J, a, 0); return 0; }
        s[0] = vm_call(J, a, b, (int)n, arr->elems, JV_UNDEFINED);
    }
    return s[0] == JV_EXC ? 0 : 1;
}
static int jit_h_instanceof(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {
    (void)f; (void)arg;
    int r = instance_of(J, s[0], s[1]);
    if (r < 0) return 0;
    s[0] = jv_bool(r);
    return 1;
}
static int jit_h_in(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {
    (void)f; (void)arg;
    if (!jv_is_obj(s[1])) { throw_type(J, "Cannot use 'in' operator to search for a key in a non-object"); return 0; }
    pkey k = pkey_from_value(J, s[0]);
    if (!k) return 0;
    int r = obj_has(J, jv_obj(s[1]), k);
    if (r < 0) return 0;
    s[0] = jv_bool(r);
    return 1;
}
static int jit_h_object(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {      // pushes into s[0]
    (void)f; (void)arg;
    struct obj* o = obj_new_plain(J);
    if (!o) return 0;
    s[0] = jv_from_obj(o);
    return 1;
}
static int jit_h_array(ojs* J, struct ojs_frame* f, jv* s, uint32_t n) {         // the n elements start at s
    (void)f;
    jv v = array_from_stack(J, s, (int)n);
    if (v == JV_EXC) return 0;
    s[0] = v;
    return 1;
}
static int jit_h_closure(ojs* J, struct ojs_frame* f, jv* s, uint32_t k) {       // pushes into s[0]
    struct ftempl* t = f->t;
    struct func* fn = closure_new(J, (struct ftempl*)JV_PTR(t->consts[k]), f, 0);
    if (!fn) return 0;
    if (fn->t->flags & (TF_ARROW | TF_METHOD | TF_FIELD_INIT | TF_STATIC_INIT)) {
        if (t->home_slot >= 0 && (fn->t->flags & TF_ARROW)) fn->home = f->locals[t->home_slot];
        else if (fn->t->flags & TF_ARROW) fn->home = f->fn ? f->fn->home : JV_UNDEFINED;
        if (fn->t->flags & TF_ARROW) fn->this_val = f->this_v;
    }
    s[0] = jv_from_obj(&fn->base);
    return 1;
}
static int jit_h_plus(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {
    (void)f; (void)arg;
    jv v = to_number(J, s[0]);
    if (v == JV_EXC) return 0;
    s[0] = v;
    return 1;
}
static int jit_h_getiter(ojs* J, struct ojs_frame* f, jv* s, uint32_t async) {
    (void)f;
    jv v = iter_get(J, s[0], (int)async);
    if (v == JV_EXC) return 0;
    s[0] = v;
    return 1;
}
static int jit_h_forinstart(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {
    (void)f; (void)arg;
    jv v = for_in_start(J, s[0]);
    if (v == JV_EXC) return 0;
    s[0] = v;
    return 1;
}
static int jit_h_arguments(ojs* J, struct ojs_frame* f, jv* s, uint32_t mapped) {   // pushes into s[0]
    jv v = make_arguments(J, f, (int)mapped);
    if (v == JV_EXC) return 0;
    s[0] = v;
    return 1;
}
// loops over iterators: 0 = exception, 1 = a value was pushed (s[1]), 2 = finished (jump)
static int jit_h_forofstep(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {
    (void)f; (void)arg;
    jv v = iter_step_value(J, (struct iterrec*)jv_obj(s[0]));
    if (v == JV_EXC) return 0;
    if (v == JV_HOLE) return 2;
    s[1] = v;
    return 1;
}
static int jit_h_itervalue(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {
    (void)f; (void)arg;
    jv v = iter_step_value(J, (struct iterrec*)jv_obj(s[0]));
    if (v == JV_EXC) return 0;
    s[1] = v == JV_HOLE ? JV_UNDEFINED : v;
    return 1;
}
static int jit_h_forinnext(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {
    (void)f; (void)arg;
    jv v = for_in_next(J, s[0]);
    if (v == JV_EXC) return 0;
    if (v == JV_HOLE) return 2;
    s[1] = v;
    return 1;
}
// typeof of an undeclared global must not throw
static int jit_h_typeofglobal(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {
    (void)arg;
    struct ftempl* t = f->t;
    const uint8_t* ip = f->pc - 7;
    jv nm = t->consts[rd32(ip + 1)], v;
    uint32_t ici = rd16(ip + 5);
    if (ic_global_get(J, t, ici, &v)) { s[0] = v; return 1; }
    v = global_get(J, jv_str(nm), 1);
    if (v == JV_EXC) return 0;
    s[0] = v;
    ic_fill_global(J, t, ici, atom_key(J, nm), 0);
    return 1;
}
// GET_FIELD / GET_FIELD_KEEP / PUT_FIELD when the inline check missed: the cache through C, then the generic lookup (and fill the cache)
static int jit_h_getfield(ojs* J, struct ojs_frame* f, jv* s, uint32_t keepflag) {
    struct ftempl* t = f->t;
    const uint8_t* ip = f->pc - 7;                                // opcode, u32 name, u16 cache index
    jv nm = t->consts[rd32(ip + 1)], a = s[0], v;
    uint32_t ici = rd16(ip + 5);
    if (jv_is_obj(a)) {
        int ich = ic_get(J, t, ici, jv_obj(a), &v);
        if (ich == 1) goto done;
        if (ich == 2) { v = ojs_call_v(J, v, a, 0, 0); if (v == JV_EXC) return 0; goto done; }
    } else if (jv_is_str(a) && ic_get_str(J, t, ici, &v)) goto done;
    {
        pkey k = atom_key(J, nm);
        v = get_prop(J, a, k);
        if (v == JV_EXC) return 0;
        if (jv_is_obj(a)) ic_fill_get(J, t, ici, jv_obj(a), k);
        else if (keepflag && jv_is_str(a)) ic_fill_get_str(J, t, ici, k);
    }
done:
    s[0] = v;
    if (keepflag) s[1] = a;
    return 1;
}
static int jit_h_putfield(ojs* J, struct ojs_frame* f, jv* s, uint32_t arg) {    // [obj, value] -> [value]
    (void)arg;
    struct ftempl* t = f->t;
    const uint8_t* ip = f->pc - 7;
    jv nm = t->consts[rd32(ip + 1)], a = s[0], b = s[1];
    uint32_t ici = rd16(ip + 5);
    if (jv_is_obj(a)) {
        jv stt;
        int icp = ic_put(J, t, ici, jv_obj(a), b, &stt);
        if (icp == 1) { s[0] = b; return 1; }
        if (icp == 2) { jv rr = ojs_call_v(J, stt, a, 1, &b); if (rr == JV_EXC) return 0; s[0] = b; return 1; }
    }
    pkey k = atom_key(J, nm);
    struct shape* before = jv_is_obj(a) ? jv_obj(a)->shape : 0;
    if (put_prop(J, a, k, b, (t->flags & TF_STRICT) != 0) < 0) return 0;
    s[0] = b;
    if (jv_is_obj(a)) ic_fill_put(J, t, ici, jv_obj(a), k, before);
    return 1;
}

// ---------------------------------------------------------------- analysis: stack depth of every instruction

struct fx {
    int8_t need;                // stack items the instruction reads or pops
    int dfall, djump;           // depth change on the fall-through / jump path (int8 wrapped
                                // 1-n for big array literals: -476 came back as +36)
    uint8_t kind;               // 0 sequential, 1 unconditional jump, 2 conditional jump, 3 ends the function or throws
    int32_t target;             // jumps: bytecode offset of the target
};

// 0, or -1 for an instruction compiled code cannot hold (with-scopes, eval, generators ...)
static int op_fx(const uint8_t* ip, uint32_t pc, struct fx* x) {
    int op = ip[0];
    x->kind = 0; x->target = -1; x->need = 0; x->dfall = x->djump = 0;
#define FX(n, d) do { x->need = (n); x->dfall = x->djump = (d); } while (0)
    switch (op) {
    case OP_NOP: case OP_DEBUGGER: case OP_NOP_END: case OP_LINE: break;
    case OP_UNDEF: case OP_NULL_: case OP_TRUE_: case OP_FALSE_: case OP_HOLE: case OP_INT8: case OP_INT32: case OP_CONST: case OP_CONST_W:
    case OP_GET_LOC: case OP_GET_LOC_CHK: case OP_GET_UPV: case OP_GET_UPV_CHK: case OP_GET_GLOBAL: case OP_TYPEOF_GLOBAL:
    case OP_OBJECT: case OP_CLOSURE: case OP_REGEXP: case OP_REST: case OP_ARGUMENTS: case OP_THIS_FUNC: case OP_FRAME_THIS:
    case OP_NEW_TARGET: case OP_HOME_OBJECT: case OP_PRIVATE_NAME: FX(0, 1); break;
    case OP_DUP: FX(1, 1); break;
    case OP_DUP2: FX(2, 2); break;
    case OP_PICK: FX(ip[1] + 1, 1); break;
    case OP_POP: FX(1, -1); break;
    case OP_NIP: FX(2, -1); break;
    case OP_SWAP: FX(2, 0); break;
    case OP_ROT3L: case OP_ROT3R: FX(3, 0); break;
    case OP_ROT4R: FX(4, 0); break;
    case OP_INSERT: FX(ip[1] + 1, 0); break;
    case OP_SET_LOC: case OP_INIT_LOC: case OP_PUT_LOC_CHK: case OP_SET_UPV: case OP_INIT_UPV: case OP_PUT_UPV_CHK:
    case OP_BIND_THIS_LOC: case OP_BIND_THIS_UPV: case OP_PUT_GLOBAL: case OP_PUT_GLOBAL_STRICT: FX(1, 0); break;
    case OP_HOLE_LOC: case OP_CLOSE: break;
    case OP_PUT_LOC: case OP_PUT_UPV: FX(1, -1); break;
    case OP_GET_FIELD: case OP_DELETE_FIELD: case OP_TO_PROPKEY: FX(1, 0); break;
    case OP_TO_PROPKEY_REF: FX(2, 0); break;
    case OP_GET_FIELD_KEEP: FX(1, 1); break;
    case OP_PUT_FIELD: case OP_GET_ELEM: case OP_DELETE_ELEM: case OP_GET_PRIVATE: case OP_PRIVATE_IN: FX(2, -1); break;
    case OP_GET_ELEM_KEEP: FX(2, 0); break;
    case OP_PUT_ELEM: case OP_GET_SUPER: case OP_PUT_PRIVATE: FX(3, -2); break;
    case OP_GET_SUPER_KEEP: FX(3, -1); break;
    case OP_PUT_SUPER: case OP_DEFINE_PRIVATE: case OP_ADD_PRIVATE_METHOD: FX(4, -3); break;
    case OP_SUPER_CTOR: FX(1, 0); break;
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD: case OP_POW: case OP_SHL: case OP_SAR: case OP_SHR:
    case OP_BAND: case OP_BOR: case OP_BXOR: case OP_EQ: case OP_NE: case OP_SEQ: case OP_SNE: case OP_LT: case OP_LE:
    case OP_GT: case OP_GE: case OP_IN: case OP_INSTANCEOF: FX(2, -1); break;
    case OP_NEG: case OP_PLUS: case OP_BITNOT: case OP_NOT: case OP_INC: case OP_DEC: case OP_TO_NUMERIC: case OP_TYPEOF:
    case OP_IS_UNDEF: case OP_IS_NULLISH: case OP_TO_STRING: case OP_TO_OBJECT: case OP_TO_PRIMITIVE: FX(1, 0); break;
    case OP_JMP: x->kind = 1; x->target = (int32_t)(pc + 5 + (int32_t)rd32(ip + 1)); break;
    case OP_JF: case OP_JT: case OP_JNULLISH: case OP_JUNDEF:
        x->kind = 2; FX(1, -1); x->target = (int32_t)(pc + 5 + (int32_t)rd32(ip + 1)); break;
    case OP_JF_KEEP: case OP_JT_KEEP: case OP_JNOTNULLISH_KEEP:
        x->kind = 2; FX(1, 0); x->target = (int32_t)(pc + 5 + (int32_t)rd32(ip + 1)); break;
    case OP_ITER_STEP: x->kind = 2; x->need = 2; x->dfall = 0; x->djump = -1; x->target = (int32_t)(pc + 5 + (int32_t)rd32(ip + 1)); break;
    case OP_FOR_OF_STEP: case OP_FOR_IN_NEXT:
        x->kind = 2; x->need = 1; x->dfall = 1; x->djump = 0; x->target = (int32_t)(pc + 5 + (int32_t)rd32(ip + 1)); break;
    case OP_CALL: case OP_CALL_METHOD: case OP_NEW: case OP_SUPER_CALL: { int argc = rd16(ip + 1); FX(argc + 2, -(argc + 1)); break; }
    case OP_CALL_SPREAD: case OP_CALL_METHOD_SPREAD: case OP_NEW_SPREAD: case OP_SUPER_CALL_SPREAD: FX(3, -2); break;
    case OP_RETURN: case OP_THROW: x->kind = 3; x->need = 1; break;
    case OP_RETURN_UNDEF: case OP_THROW_ERR: case OP_TDZ_ERROR: case OP_CONST_ERROR: case OP_CALL_IGNORED_REF_ERROR: x->kind = 3; break;
    case OP_ARRAY: { int n = rd16(ip + 1); FX(n, 1 - n); break; }
    case OP_APPEND_ONE: case OP_APPEND: case OP_DEFINE_FIELD: case OP_SET_PROTO_LIT: case OP_COPY_DATA_PROPS: case OP_REST_OBJ:
    case OP_SET_HOME: case OP_RUN_FIELDS: FX(2, -1); break;
    case OP_ITER_CLOSE: case OP_ITER_CLOSE_QUIET: FX(1, -1); break;
    case OP_APPEND_HOLE: case OP_SET_NAME: case OP_GET_ITER: case OP_GET_ASYNC_ITER: case OP_ASYNC_ITER_CLOSE: case OP_SPREAD_ARRAY: case OP_FOR_IN_START: FX(1, 0); break;
    case OP_DEFINE_ELEM: case OP_DEFINE_METHOD: case OP_DEFINE_METHOD_ELEM: FX(3, -2); break;
    case OP_SET_NAME_ELEM: case OP_ITER_CHECK_OBJ: FX(2, 0); break;
    case OP_CLASS: { int her = ip[5]; FX(her, her ? 1 : 2); break; }
    case OP_CLASS_FIELDS: FX(3, -1); break;
    case OP_ITER_CALL: case OP_ITER_VALUE: FX(1, 1); break;
    case OP_WITH_GET: case OP_WITH_TYPEOF: case OP_WITH_DELETE: case OP_WITH_REF:
        x->kind = 2; x->need = 1; x->dfall = -1; x->djump = 0;       // fall: the with obj is consumed; jump: [result]
        x->target = (int32_t)(pc + 9 + (int32_t)rd32(ip + 5)); break;
    case OP_WITH_CALL_THIS:
        x->kind = 2; x->need = 1; x->dfall = -1; x->djump = 1;       // jump: [value, this]
        x->target = (int32_t)(pc + 9 + (int32_t)rd32(ip + 5)); break;
    case OP_WITH_PUT:
        x->kind = 2; x->need = 2; x->dfall = -1; x->djump = -1;      // [v, obj] -> [v] either way (the obj is consumed)
        x->target = (int32_t)(pc + 9 + (int32_t)rd32(ip + 5)); break;
    case OP_WITH_LOAD:
        x->need = 1; x->dfall = x->djump = 1; break;                 // [obj] -> [obj, value]
    case OP_WITH_SET:
        x->need = 2; x->dfall = x->djump = -1; break;                // [obj, v] -> [v]
    default: return -1;
    }
#undef FX
    return 0;
}

struct jan {                    // the result of analysing one template
    uint32_t ni;                // instructions
    uint32_t* ord_pc;           // ni + 1 entries (the last = code_len)
    uint32_t* pc_ord;           // code_len + 1 entries: ordinal at an instruction start, ~0 elsewhere
    int32_t* depth;             // per ordinal: operand stack depth before it, -1 unreachable
    uint8_t* target;            // per ordinal: a jump or handler lands here
    int32_t maxdepth;           // the deepest depth any reachable instruction was seeded with
    uint32_t maxpc;             // where that depth was seeded (pc)
    uint32_t maxfrom;           // and the instruction that seeded it
    uint8_t maxkind;            // 1 fall, 2 jump, 3 handler
};

static void jan_free(struct jan* a) {
    ojs_dbg_free(a->ord_pc); ojs_dbg_free(a->pc_ord); ojs_dbg_free(a->depth); ojs_dbg_free(a->target);
    memset(a, 0, sizeof *a);
}

// TEMP-probe cleanup: the jan conflict is root-caused (struct fx's int8_t dfall wrapped the
// big-array 1-n deltas); the heavy dumps (janconf/janpath/janjmp/janwin2/janexc/janreg/janseed/
// janfx) are gone. Kept: the one-line conflict print, the refusal lines and the birth-time
// [jitstk] raise probe in jit_fix_stack.

#if !(defined(KERNEL) && KERNEL)
int ojs_host_jantrace;
static int host_janpf(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = vfprintf(stderr, fmt, ap);
    va_end(ap);
    return r;
}
#endif

static int jan_quiet;                        // birth-time analysis (jit_fix_stack) stays silent: refusals there are expected
static void jan_conflict_dbg(struct ftempl* t, struct jan* a, uint32_t pc, int dep, int have, uint32_t ford, int fdep, int kind) {
#if defined(KERNEL) && KERNEL
    if (jan_quiet) return;
    extern int serial_printf(const char* fmt, ...);
    serial_printf("[jitrefuse] jan why=conflict pc=%u op=%s dep=%d have=%d from pc=%u op=%s fdep=%d kind=%u\n",
                  pc, op_name(t->code[pc]), dep, have, a->ord_pc[ford], op_name(t->code[a->ord_pc[ford]]), fdep, kind);
#else
    extern int ojs_host_jantrace;
    if (!ojs_host_jantrace) return;
    host_janpf("[jitrefuse] jan why=conflict pc=%u op=%s dep=%d have=%d from pc=%u op=%s fdep=%d kind=%u\n",
               pc, op_name(t->code[pc]), dep, have, a->ord_pc[ford], op_name(t->code[a->ord_pc[ford]]), fdep, kind);
#endif
}
static void jan_refuse_dbg(struct ftempl* t, const char* why, uint32_t pc, int dep, int have, int maxd) {
#if defined(KERNEL) && KERNEL
    if (jan_quiet) return;
    extern int serial_printf(const char* fmt, ...);
    const char* op = pc < t->code_len ? op_name(t->code[pc]) : "?";
    serial_printf("[jitrefuse] jan why=%s pc=%u op=%s dep=%d have=%d maxd=%d\n", why, pc, op, dep, have, maxd);
#else
    (void)t; (void)why; (void)pc; (void)dep; (void)have; (void)maxd;
#endif
}

static int jan_run(struct ftempl* t, struct jan* a) {
#define JAN_REFUSE(n) { uint32_t rpc_ = 0; int rd_ = -1, rh_ = -1; \
    jan_free(a); a->ni = 0; jan_refuse_dbg(t, n, rpc_, rd_, rh_, t->stack_size); return -1; }
#define JAN_REFUSE2(n, o_, d_) { uint32_t rpc_ = a->ord_pc ? a->ord_pc[(o_)] : 0; int rd_ = (int)(d_), rh_ = -1; \
    if (t->code && rpc_ < t->code_len) rh_ = 0; \
    jan_free(a); a->ni = 0; jan_refuse_dbg(t, n, rpc_, rd_, rh_, t->stack_size); return -1; }
    memset(a, 0, sizeof *a);
    uint32_t len = t->code_len;
    const uint8_t* code = t->code;
    uint32_t ni = 0;
    for (uint32_t pc = 0; pc < len; ni++) {
        if (code[pc] >= OP__COUNT) JAN_REFUSE("badopt");
        pc += (uint32_t)op_size(code[pc]);
        if (pc > len) JAN_REFUSE("overrun");
    }
    a->ni = ni;
    a->ord_pc = (uint32_t*)ojs_dbg_malloc((ni + 1) * sizeof(uint32_t), "jan.ord_pc");
    a->pc_ord = (uint32_t*)ojs_dbg_malloc((len + 1) * sizeof(uint32_t), "jan.pc_ord");
    a->depth = (int32_t*)ojs_dbg_malloc((ni + 1) * sizeof(int32_t), "jan.depth");
    a->target = (uint8_t*)ojs_dbg_malloc(ni + 1, "jan.target");
    if (!a->ord_pc || !a->pc_ord || !a->depth || !a->target) JAN_REFUSE("oom");
    for (uint32_t i = 0; i <= len; i++) a->pc_ord[i] = ~0u;
    uint32_t o = 0;
    for (uint32_t pc = 0; pc < len; o++) {
        a->ord_pc[o] = pc;
        a->pc_ord[pc] = o;
        pc += (uint32_t)op_size(code[pc]);
    }
    a->ord_pc[ni] = len;
    a->pc_ord[len] = ni;
    for (uint32_t i = 0; i <= ni; i++) { a->depth[i] = -1; a->target[i] = 0; }
    if (ni == 0) JAN_REFUSE("empty");

    uint32_t* work = (uint32_t*)ojs_dbg_malloc((ni + t->nexc + 8) * sizeof(uint32_t) * 2, "jan.work");
    if (!work) JAN_REFUSE("oom2");
    uint32_t nw = 0;
    int maxd = 65531;           // stack_size is uint16: a deeper reach cannot be represented, refuse
    int32_t jmax = 0;           // the deepest seeded depth (instruction-boundary live set)
    uint32_t seed_from = 0; uint8_t seed_kind = 1;   // what the next SEED comes from (1 fall, 2 jump, 3 handler)
#define SEED(ord, dep) do { \
        int32_t dd_ = (dep); \
        if ((ord) > ni || dd_ < 0 || dd_ > maxd) JAN_REFUSE2("depth", (ord), dd_); \
        if (dd_ > jmax) { jmax = dd_; a->maxpc = a->ord_pc[(ord)]; a->maxfrom = a->ord_pc[seed_from]; a->maxkind = seed_kind; } \
        if (a->depth[(ord)] < 0) { a->depth[(ord)] = dd_; work[nw++] = (ord); } \
        else if (a->depth[(ord)] != dd_) { uint32_t co_ = (ord); int32_t cd_ = dd_, ch_ = a->depth[co_]; uint32_t cpc_ = a->ord_pc[co_]; \
            uint32_t cf_ = a->ord_pc[seed_from]; int32_t cd2_ = a->depth[seed_from]; uint8_t ck_ = seed_kind; \
            jan_conflict_dbg(t, a, cpc_, cd_, ch_, seed_from, cd2_, ck_); jan_free(a); a->ni = 0; return -1; } \
    } while (0)
    SEED(0, 0);
    for (uint32_t i = 0; i < t->nexc; i++) {
        uint32_t h = t->exc[i].handler;
        if (h >= len || a->pc_ord[h] == ~0u) JAN_REFUSE("handler");
        a->target[a->pc_ord[h]] = 1;
        seed_from = a->pc_ord[h]; seed_kind = 3;
        SEED(a->pc_ord[h], t->exc[i].sp + 1);
    }
    while (nw) {
        uint32_t o2 = work[--nw];
        uint32_t pc = a->ord_pc[o2];
        struct fx x;
        if (op_fx(code + pc, pc, &x) < 0) {
            ojs_dbg_free(work);
#if defined(KERNEL) && KERNEL
            if (!jan_quiet) {   // TEMP probe: which op refused the flow analysis
                extern int serial_printf(const char* fmt, ...);
                serial_printf("[jitrefuse] fx op=%s pc=%u\n", op_name(code[pc]), pc);
            }
#endif
            jan_free(a); return -1;
        }
        int32_t d = a->depth[o2];
        if (d < x.need) JAN_REFUSE("underrun");
        if (x.kind != 1 && x.kind != 3) {
            if (o2 + 1 >= ni) JAN_REFUSE("falloff");          // falls off the end
            seed_from = o2; seed_kind = 1;
            SEED(o2 + 1, d + x.dfall);
        }
        if (x.kind == 1 || x.kind == 2) {
            if (x.target < 0 || (uint32_t)x.target >= len || a->pc_ord[x.target] == ~0u) JAN_REFUSE("badtgt");
            a->target[a->pc_ord[x.target]] = 1;
            seed_from = o2; seed_kind = 2;
            SEED(a->pc_ord[x.target], d + x.djump);
        }
    }
#undef SEED
#undef JAN_REFUSE2
#undef JAN_REFUSE
    a->maxdepth = jmax;
#if !(defined(KERNEL) && KERNEL)
    {   // TEMP diagnostic (OJS_JAN_DEBUG=1 / OJS_JAN_TRACE=1)
        static const char* dbg = 0;
        if (!dbg) { dbg = getenv("OJS_JAN_DEBUG"); ojs_host_jantrace = dbg && *dbg; }
        if (dbg && *dbg && jmax + 4 > (int32_t)t->stack_size) {
            char nm[40]; uint32_t ln = t->name ? str_len(t->name) : 0, kn = 0;
            for (; kn < ln && kn < sizeof nm - 1; kn++) nm[kn] = (char)str_at(t->name, (int)kn);
            nm[kn] = 0;
            fprintf(stderr, "[jan] depth drift: name=%s code_len=%u stack=%u reach=%d deepest pc=%u op=%s from pc=%u op=%s kind=%u\n",
                    nm, t->code_len, t->stack_size, jmax, a->maxpc, op_name(code[a->maxpc]),
                    a->maxfrom, op_name(code[a->maxfrom]), a->maxkind);
        }
    }
#endif
    ojs_dbg_free(work);
    return 0;
}

// Birth-time stack fix (compile2.c finish_template calls it before the template goes live):
// the compiler's linear maxsp accounting can come out below the depth the CFG really
// reaches (clamped unreachable code, with-chain exits), so stack_size can be smaller than
// a reachable path needs — the interpreter only survives that through vstack chunk slack,
// and the JIT would write past its fixed frame block. The flow analysis is the authority:
// run it now and grow stack_size to the true reach. Only ever grows, and the template has
// no frames yet, so nothing live is affected. jit_compile_ re-checks and refuses rather
// than raising under live frames.
int jit_fix_stack(struct ftempl* t) {
    struct jan a;
    jan_quiet = 1;
    int r = jan_run(t, &a);
    jan_quiet = 0;
    if (r < 0) return -1;
    if (a.maxdepth + 4 > (int32_t)t->stack_size) {
#if defined(KERNEL) && KERNEL
        if (ojs_kernel_probe_on()) {   // TEMP probe: which templates the analysis grew
            extern int serial_printf(const char* fmt, ...);
            char nm[32]; uint32_t ln = t->name ? str_len(t->name) : 0, k = 0;
            for (; k < ln && k < sizeof nm - 1; k++) nm[k] = (char)str_at(t->name, (int)k);
            nm[k] = 0;
            serial_printf("[jitstk] raise name=%s code_len=%u stack %u -> %d at pc=%u op=%s from pc=%u op=%s kind=%u\n",
                          nm, t->code_len, t->stack_size, a.maxdepth + 4, a.maxpc, op_name(t->code[a.maxpc]),
                          a.maxfrom, op_name(t->code[a.maxfrom]), a.maxkind);
        }
#endif
        t->stack_size = (uint16_t)(a.maxdepth + 4);
    }
    jan_free(&a);
    return 0;
}

int jit_depth_at(struct ftempl* t, uint32_t pc_off) {
    struct jan a;
    if (jan_run(t, &a) < 0) return -2;
    int r = pc_off < t->code_len && a.pc_ord[pc_off] != ~0u ? a.depth[a.pc_ord[pc_off]] : -1;
    jan_free(&a);
    return r;
}

// ---------------------------------------------------------------- the assembler

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };
enum { CC_O, CC_NO, CC_B, CC_AE, CC_E, CC_NE, CC_BE, CC_A, CC_S, CC_NS, CC_P, CC_NP, CC_L, CC_GE, CC_LE, CC_G };
#define RJ R12          // J
#define RF R13          // f
#define RSCRATCH RSI    // an address constant between two uses (nothing passes through it)

struct label_ref { uint32_t pos; uint32_t lab; };

struct cg {
    ojs* J;
    struct ftempl* t;
    struct jan an;
    uint32_t nl;                    // locals (the operand stack starts at slot nl)
    uint8_t* b; uint32_t n, cap;
    int fail;
    uint32_t* lab; uint32_t nlab, caplab;                 // label positions (~0: not bound)
    struct label_ref* rel; uint32_t nrel, caprel;         // rel32 -> label
    uint32_t* stub;                                       // per ordinal: label of its stub (0 none)
    uint8_t* skind;                                       // and what the stub does first: 0 nothing, 1 the cached get, 2 the cached put
    uint32_t* stub_list; uint32_t nstub;
    uint32_t L_epi, L_fin, L_exc;
    uint32_t nnative, nstepped;
};

static void em8(struct cg* c, uint32_t v) {
    if (c->n + 1 > c->cap) {
        uint32_t nc = c->cap ? c->cap * 2 : 4096;
        uint8_t* nb = (uint8_t*)ojs_dbg_realloc(c->b, nc, "c.b");
        if (!nb) { c->fail = 1; return; }
        c->b = nb; c->cap = nc;
    }
    c->b[c->n++] = (uint8_t)v;
}
static void em32(struct cg* c, uint32_t v) { em8(c, v); em8(c, v >> 8); em8(c, v >> 16); em8(c, v >> 24); }
static void em64(struct cg* c, uint64_t v) { em32(c, (uint32_t)v); em32(c, (uint32_t)(v >> 32)); }

static uint32_t new_label(struct cg* c) {
    if (c->nlab == c->caplab) {
        uint32_t nc = c->caplab ? c->caplab * 2 : 256;
        uint32_t* nl = (uint32_t*)ojs_dbg_realloc(c->lab, nc * sizeof(uint32_t), "c.lab");
        if (!nl) { c->fail = 1; return 0; }
        c->lab = nl; c->caplab = nc;
    }
    c->lab[c->nlab] = ~0u;
    return c->nlab++;
}
static void bind(struct cg* c, uint32_t l) { c->lab[l] = c->n; }

static void rel32_to(struct cg* c, uint32_t lab) {
    if (c->nrel == c->caprel) {
        uint32_t nc = c->caprel ? c->caprel * 2 : 256;
        struct label_ref* nr = (struct label_ref*)ojs_dbg_realloc(c->rel, nc * sizeof(struct label_ref), "c.rel");
        if (!nr) { c->fail = 1; return; }
        c->rel = nr; c->caprel = nc;
    }
    c->rel[c->nrel++] = (struct label_ref){ c->n, lab };
    em32(c, 0);
}

// REX prefix: w = 64-bit operand, reg / index / base = the registers the instruction names (their high bit goes here)
static void rex(struct cg* c, int w, int reg, int index, int base) {
    int b = 0x40 | (w ? 8 : 0) | ((reg >> 3) << 2) | ((index >> 3) << 1) | (base >> 3);
    if (b != 0x40) em8(c, (uint32_t)b);
}

// ModRM for [base + disp]. rsp/r12 need a SIB byte, rbp/r13 cannot go without a displacement.
static void mrm(struct cg* c, int reg, int base, int32_t disp) {
    int mod = (disp == 0 && (base & 7) != RBP) ? 0 : (disp >= -128 && disp <= 127) ? 1 : 2;
    em8(c, (uint32_t)((mod << 6) | ((reg & 7) << 3) | ((base & 7) == RSP ? 4 : (base & 7))));
    if ((base & 7) == RSP) em8(c, 0x24);
    if (mod == 1) em8(c, (uint32_t)disp);
    else if (mod == 2) em32(c, (uint32_t)disp);
}
// [base + index*8 + disp]
static void mrm_idx8(struct cg* c, int reg, int base, int index, int32_t disp) {
    int mod = (disp == 0 && (base & 7) != RBP) ? 0 : (disp >= -128 && disp <= 127) ? 1 : 2;
    em8(c, (uint32_t)((mod << 6) | ((reg & 7) << 3) | 4));
    em8(c, (uint32_t)((3 << 6) | ((index & 7) << 3) | (base & 7)));
    if (mod == 1) em8(c, (uint32_t)disp); else if (mod == 2) em32(c, (uint32_t)disp);
}

// 32-bit operands
static void mov_rm(struct cg* c, int r, int base, int32_t d) { rex(c, 0, r, 0, base); em8(c, 0x8B); mrm(c, r, base, d); }      // mov r32, [m]
static void mov_mr(struct cg* c, int base, int32_t d, int r) { rex(c, 0, r, 0, base); em8(c, 0x89); mrm(c, r, base, d); }      // mov [m], r32
static void mov_ri(struct cg* c, int r, uint32_t imm) { rex(c, 0, 0, 0, r); em8(c, 0xB8 + (uint32_t)(r & 7)); em32(c, imm); }  // zero-extends
static void mov_mi(struct cg* c, int base, int32_t d, uint32_t imm) { rex(c, 0, 0, 0, base); em8(c, 0xC7); mrm(c, 0, base, d); em32(c, imm); }
// ALU r, [m]: 0x03 add, 0x0B or, 0x23 and, 0x2B sub, 0x33 xor, 0x3B cmp
static void alu_rm(struct cg* c, int opc, int r, int base, int32_t d) { rex(c, 0, r, 0, base); em8(c, (uint32_t)opc); mrm(c, r, base, d); }
// ALU with an immediate: n = 0 add, 1 or, 4 and, 5 sub, 6 xor, 7 cmp
static void alu_ri(struct cg* c, int n, int r, int32_t imm) {
    rex(c, 0, 0, 0, r);
    if (imm >= -128 && imm <= 127) { em8(c, 0x83); em8(c, (uint32_t)(0xC0 | (n << 3) | (r & 7))); em8(c, (uint32_t)imm); }
    else { em8(c, 0x81); em8(c, (uint32_t)(0xC0 | (n << 3) | (r & 7))); em32(c, (uint32_t)imm); }
}
static void alu_mi(struct cg* c, int n, int base, int32_t d, int32_t imm) {
    rex(c, 0, 0, 0, base);
    if (imm >= -128 && imm <= 127) { em8(c, 0x83); mrm(c, n, base, d); em8(c, (uint32_t)imm); }
    else { em8(c, 0x81); mrm(c, n, base, d); em32(c, (uint32_t)imm); }
}
static void test_rr(struct cg* c, int a, int b) { rex(c, 0, b, 0, a); em8(c, 0x85); em8(c, (uint32_t)(0xC0 | ((b & 7) << 3) | (a & 7))); }
static void setcc(struct cg* c, int cc, int r8) { em8(c, 0x0F); em8(c, 0x90 + (uint32_t)cc); em8(c, 0xC0 | (uint32_t)r8); }    // al, cl, dl, bl only
static void movzx8(struct cg* c, int dst, int src8) { em8(c, 0x0F); em8(c, 0xB6); em8(c, (uint32_t)(0xC0 | (dst << 3) | src8)); }
static void movzx16_rm(struct cg* c, int r, int base, int32_t d) { rex(c, 0, r, 0, base); em8(c, 0x0F); em8(c, 0xB7); mrm(c, r, base, d); }
static void shift_cl(struct cg* c, int n, int r) { em8(c, 0xD3); em8(c, (uint32_t)(0xC0 | (n << 3) | r)); }        // 4 shl, 5 shr, 7 sar
static void unary(struct cg* c, int n, int r) { em8(c, 0xF7); em8(c, (uint32_t)(0xC0 | (n << 3) | r)); }            // 2 not, 3 neg, 6 div, 7 idiv
static void imul_rm(struct cg* c, int r, int base, int32_t d) { rex(c, 0, r, 0, base); em8(c, 0x0F); em8(c, 0xAF); mrm(c, r, base, d); }
static void cmpw_mi(struct cg* c, int base, int32_t d, uint32_t imm) { em8(c, 0x66); rex(c, 0, 0, 0, base); em8(c, 0x81); mrm(c, 7, base, d); em8(c, imm); em8(c, imm >> 8); }
static void test_mi(struct cg* c, int base, int32_t d, uint32_t imm) { rex(c, 0, 0, 0, base); em8(c, 0xF7); mrm(c, 0, base, d); em32(c, imm); }
static void dec_m(struct cg* c, int base, int32_t d) { rex(c, 0, 0, 0, base); em8(c, 0xFF); mrm(c, 1, base, d); }

// 64-bit operands
static void mov64_rm(struct cg* c, int r, int base, int32_t d) { rex(c, 1, r, 0, base); em8(c, 0x8B); mrm(c, r, base, d); }
static void mov64_mr(struct cg* c, int base, int32_t d, int r) { rex(c, 1, r, 0, base); em8(c, 0x89); mrm(c, r, base, d); }
static void mov64_ri(struct cg* c, int r, uint64_t imm) { rex(c, 1, 0, 0, r); em8(c, 0xB8 + (uint32_t)(r & 7)); em64(c, imm); }
static void mov64_rr(struct cg* c, int dst, int src) { rex(c, 1, src, 0, dst); em8(c, 0x89); em8(c, (uint32_t)(0xC0 | ((src & 7) << 3) | (dst & 7))); }
static void sub64_ri(struct cg* c, int r, int32_t imm) {
    rex(c, 1, 0, 0, r);
    if (imm >= -128 && imm <= 127) { em8(c, 0x83); em8(c, (uint32_t)(0xE8 | (r & 7))); em8(c, (uint32_t)imm); }
    else { em8(c, 0x81); em8(c, (uint32_t)(0xE8 | (r & 7))); em32(c, (uint32_t)imm); }
}
static void cmp64_rm(struct cg* c, int r, int base, int32_t d) { rex(c, 1, r, 0, base); em8(c, 0x3B); mrm(c, r, base, d); }
static void cmp64_rr(struct cg* c, int a, int b) { rex(c, 1, b, 0, a); em8(c, 0x39); em8(c, (uint32_t)(0xC0 | ((b & 7) << 3) | (a & 7))); }
static void add64_rr(struct cg* c, int dst, int src) { rex(c, 1, src, 0, dst); em8(c, 0x01); em8(c, (uint32_t)(0xC0 | ((src & 7) << 3) | (dst & 7))); }   // add dst, src
static void or64_rr(struct cg* c, int a, int b) { rex(c, 1, b, 0, a); em8(c, 0x09); em8(c, (uint32_t)(0xC0 | ((b & 7) << 3) | (a & 7))); }
static void test64_rr(struct cg* c, int a, int b) { rex(c, 1, b, 0, a); em8(c, 0x85); em8(c, (uint32_t)(0xC0 | ((b & 7) << 3) | (a & 7))); }
static void lea(struct cg* c, int r, int base, int32_t d) { rex(c, 1, r, 0, base); em8(c, 0x8D); mrm(c, r, base, d); }
static void mov64_rx(struct cg* c, int r, int base, int index, int32_t d) { rex(c, 1, r, index, base); em8(c, 0x8B); mrm_idx8(c, r, base, index, d); }   // mov r, [base+index*8+d]
static void mov64_xr(struct cg* c, int base, int index, int32_t d, int r) { rex(c, 1, r, index, base); em8(c, 0x89); mrm_idx8(c, r, base, index, d); }
static void lea_x(struct cg* c, int r, int base, int index, int32_t d) { rex(c, 1, r, index, base); em8(c, 0x8D); mrm_idx8(c, r, base, index, d); }
static void shift64_i(struct cg* c, int n, int r, int count) { rex(c, 1, 0, 0, r); em8(c, 0xC1); em8(c, (uint32_t)(0xC0 | (n << 3) | (r & 7))); em8(c, (uint32_t)count); }   // 4 shl, 5 shr, 7 sar
static void lea_rip(struct cg* c, int r, uint32_t lab) { rex(c, 1, r, 0, 0); em8(c, 0x8D); em8(c, (uint32_t)(((r & 7) << 3) | 5)); rel32_to(c, lab); }

static void jcc(struct cg* c, int cc, uint32_t lab) { em8(c, 0x0F); em8(c, 0x80 + (uint32_t)cc); rel32_to(c, lab); }
static void jmp(struct cg* c, uint32_t lab) { em8(c, 0xE9); rel32_to(c, lab); }
static void jmp_r(struct cg* c, int r) { rex(c, 0, 0, 0, r); em8(c, 0xFF); em8(c, (uint32_t)(0xE0 | (r & 7))); }
static void ret(struct cg* c) { em8(c, 0xC3); }
// C functions may be further than a rel32 from the code pool: the kernel's heap and image are terabytes apart.
static void call_c(struct cg* c, const void* fn) { mov64_ri(c, RAX, (uint64_t)(uintptr_t)fn); em8(c, 0xFF); em8(c, 0xD0); }
static void push64(struct cg* c, int r) { rex(c, 0, 0, 0, r); em8(c, 0x50 + (uint32_t)(r & 7)); }
static void pop64(struct cg* c, int r) { rex(c, 0, 0, 0, r); em8(c, 0x58 + (uint32_t)(r & 7)); }

#define SLOT_LO(k) RBX, (int32_t)(8 * (c->nl + (k)))
#define SLOT_HI(k) RBX, (int32_t)(8 * (c->nl + (k)) + 4)
#define SLOT_OFF_LO(k) (int32_t)(8 * (c->nl + (k)))
#define SLOT_OFF_HI(k) (int32_t)(8 * (c->nl + (k)) + 4)
#define SLOT_TAG(k) RBX, (int32_t)(8 * (c->nl + (k)) + 6)
#define LOC_LO(i)  RBX, (int32_t)(8 * (i))
#define LOC_HI(i)  RBX, (int32_t)(8 * (i) + 4)
#define F_OFF(m) ((int32_t)offsetof(struct ojs_frame, m))
#define J_OFF(m) ((int32_t)offsetof(struct ojs, m))

// The upper dword of an int or a special value (their payload is 32 bits). A pointer's upper dword also holds address bits, so pointer tags
// are compared as 16 bits (SLOT_TAG).
#define V_INT     0xFFF90000u
#define V_SPECIAL 0xFFFA0000u
#define T_OBJ     TAG_OBJ
#define T_STR     TAG_STR
#define T_SYM     TAG_SYM

// copy a 64-bit slot: dst <- src (through rcx)
static void cpy(struct cg* c, int db, int32_t dd, int sb, int32_t sd) {
    mov64_rm(c, RCX, sb, sd); mov64_mr(c, db, dd, RCX);
}
#define CPY(dst, src) cpy(c, RBX, (int32_t)(8 * (dst)), RBX, (int32_t)(8 * (src)))   // slot indices (absolute in the block)
#define ST(k) (c->nl + (uint32_t)(k))                                                 // absolute slot index of stack entry k

static void load_slot(struct cg* c, int r, uint32_t slot) { mov64_rm(c, r, RBX, (int32_t)(8 * slot)); }
static void store_slot(struct cg* c, uint32_t slot, int r) { mov64_mr(c, RBX, (int32_t)(8 * slot), r); }
static void push_const(struct cg* c, uint32_t slot, uint32_t lo, uint32_t hi) {
    mov_mi(c, RBX, (int32_t)(8 * slot), lo); mov_mi(c, RBX, (int32_t)(8 * slot + 4), hi);
}
// the pointer in stack entry k: the low 48 bits, sign-extended (JV_PTR)
static void load_ptr(struct cg* c, int r, int k) {
    mov64_rm(c, r, SLOT_LO(k));
    shift64_i(c, 4, r, 16);
    shift64_i(c, 7, r, 16);
}
static void set_frame_pc(struct cg* c, const uint8_t* pc) {         // clobbers rax
    mov64_ri(c, RAX, (uint64_t)(uintptr_t)pc);
    mov64_mr(c, RF, F_OFF(pc), RAX);
}
static void set_frame_sp(struct cg* c, int d) {                     // clobbers rax
    lea(c, RAX, RBX, (int32_t)(8 * (c->nl + (uint32_t)d)));
    mov64_mr(c, RF, F_OFF(sp), RAX);
}


// the generational write barrier for compiled stores: RAX holds the GC container
// written into (a valarr's data or the container itself — adjusted by the caller),
// the stored value is frame slot V. Falls through when no record is needed.
static void wb_emit(struct cg* c, int V) {
    uint32_t done = new_label(c);
    movzx16_rm(c, RCX, SLOT_TAG(V));
    alu_ri(c, 7, RCX, (int32_t)TAG_OBJ); jcc(c, CC_B, done);          // not a pointer value
    test_mi(c, RAX, (int32_t)offsetof(struct gch, gcflags), GCF_OLD); jcc(c, CC_E, done);   // young container
    load_ptr(c, RCX, V);
    test_mi(c, RCX, (int32_t)offsetof(struct gch, gcflags), GCF_OLD | GCF_REM); jcc(c, CC_NE, done);   // old target or already recorded
    mov64_rr(c, RDI, RJ);
    mov64_rr(c, RSI, RAX);
    // BISECT: the call is skipped; the checks alone must be harmless
    bind(c, done);
}
// ---- the step call: run the instruction at `ord` in the interpreter and continue wherever it says
static void gen_step(struct cg* c, uint32_t ord, int d) {
    struct ftempl* t = c->t;
    set_frame_pc(c, t->code + c->an.ord_pc[ord]);
    set_frame_sp(c, d);
    mov64_rr(c, RDI, RJ);
    mov64_rr(c, RSI, RF);
    lea_rip(c, RDX, ord + 1);                                                       // resume: the next instruction
    mov64_ri(c, RCX, (uint64_t)(uintptr_t)(t->code + c->an.ord_pc[ord + 1]));       // its pc
    lea(c, R8, RSP, 0);                                                             // the result slot
    mov_ri(c, R9, 0);
    call_c(c, (const void*)jit_step);
    test64_rr(c, RAX, RAX);
    jcc(c, CC_E, c->L_fin);
    jmp_r(c, RAX);
}

// a label whose code runs instruction `ord` in the interpreter (emitted after the main body)
static uint32_t step_stub_k(struct cg* c, uint32_t ord, int kind) {
    if (!c->stub[ord]) {
        c->stub[ord] = new_label(c);
        c->skind[ord] = (uint8_t)kind;
        c->stub_list[c->nstub++] = ord;
    }
    return c->stub[ord];
}
static uint32_t step_stub(struct cg* c, uint32_t ord) { return step_stub_k(c, ord, 0); }

// call helper(J, t, ici, slot pointer) with the address of stack entry slot_k; the answer is in eax
static void call_ic_helper(struct cg* c, const void* fn, uint32_t ici, int slot_k) {
    mov64_rr(c, RDI, RJ);
    mov64_ri(c, RSI, (uint64_t)(uintptr_t)c->t);
    mov_ri(c, RDX, ici);
    lea(c, RCX, RBX, (int32_t)(8 * (c->nl + (uint32_t)slot_k)));
    call_c(c, fn);
}

// call one of the jit_h_* slow roads: f->pc = the next instruction, f->sp = the stack top before the instruction, `slot_k` = the lowest operand;
// an exception (answer 0) goes to the unwinder
static void call_op_helper(struct cg* c, uint32_t ord, int d, const void* fn, int slot_k, uint32_t arg) {
    set_frame_pc(c, c->t->code + c->an.ord_pc[ord + 1]);
    set_frame_sp(c, d);
    mov64_rr(c, RDI, RJ);
    mov64_rr(c, RSI, RF);
    lea(c, RDX, RBX, (int32_t)(8 * (c->nl + (uint32_t)slot_k)));
    mov_ri(c, RCX, arg);
    call_c(c, fn);
    test_rr(c, RAX, RAX); jcc(c, CC_E, c->L_exc);
}

static void guard_int(struct cg* c, int d_slot_k, uint32_t slow) {            // jump to `slow` unless stack entry k holds an int
    alu_mi(c, 7, SLOT_HI(d_slot_k), (int32_t)V_INT);
    jcc(c, CC_NE, slow);
}

// materialise a boolean in ecx (0/1 in cl already) into stack entry k
static void store_bool_cl(struct cg* c, int k) {
    movzx8(c, RCX, RCX);                       // cl -> ecx
    alu_ri(c, 0, RCX, 2);                      // JV_FALSE = 2, JV_TRUE = 3
    mov_mr(c, SLOT_LO(k), RCX);
    mov_mi(c, SLOT_HI(k), V_SPECIAL);
}

// rax = the upvalue cell of closure variable i
static void load_upv(struct cg* c, uint32_t i) {
    mov64_rm(c, RAX, RF, F_OFF(fn));
    mov64_rm(c, RAX, RAX, (int32_t)offsetof(struct func, upv));
    mov64_rm(c, RAX, RAX, (int32_t)(8 * i));
    mov64_rm(c, RAX, RAX, (int32_t)offsetof(struct upval, loc));
}

// the interrupt counter on a loop back-edge (the interpreter's own step takes the tick that reaches zero)
static void loop_tick(struct cg* c, uint32_t slow) {
    alu_mi(c, 7, RJ, J_OFF(interrupt_counter), 1); jcc(c, CC_E, slow);
    dec_m(c, RJ, J_OFF(interrupt_counter));
}

// rcx = the slot number of the own data property cached for the shape of the object in rax (two ways); a miss jumps to `miss`.
static void ic_lookup(struct cg* c, struct ic* ways, uint32_t miss) {
    uint32_t try1 = new_label(c), done = new_label(c);
    mov64_ri(c, RSCRATCH, (uint64_t)(uintptr_t)ways);
    mov64_rm(c, RDX, RAX, (int32_t)offsetof(struct obj, shape));
    cmp64_rm(c, RDX, RSCRATCH, (int32_t)offsetof(struct ic, fshape)); jcc(c, CC_NE, try1);
    mov_rm(c, RCX, RSCRATCH, (int32_t)offsetof(struct ic, fslot)); jmp(c, done);
    bind(c, try1);
    cmp64_rm(c, RDX, RSCRATCH, (int32_t)(sizeof(struct ic) + offsetof(struct ic, fshape))); jcc(c, CC_NE, miss);
    mov_rm(c, RCX, RSCRATCH, (int32_t)(sizeof(struct ic) + offsetof(struct ic, fslot)));
    bind(c, done);
}

// ---- one instruction. d = operand stack depth before it.
// A plain CALL whose callee is a compiled plain closure is taken inline here: interrupt counter,
// call depth, vstack bump and the callee frame are built in generated code, J->frame is linked,
// and the callee is entered with the normal entry ABI. Every bail-out reaches a helper with the
// caller arguments already set up (RDI = J, RSI = f, RDX = &args[0], RCX = argc; f->pc / f->sp set):
// class failures go to jit_call, plain-closure failures to jit_call_fast (which handles lazy,
// this-coercion, interrupt and chunk overflow in C, exactly as the old path did).
static void gen_call_fast(struct cg* c, uint32_t ord, int d, int argc, int base) {
    uint32_t slowc = new_label(c);    // not a plain closure at all: jit_call
    uint32_t slowd = new_label(c);    // plain closure, but the direct path cannot be taken: jit_call_fast
    uint32_t ltail = new_label(c);    // JV_EXC check + result store
    uint32_t larrow = new_label(c), lthisarg = new_label(c), lhavethis = new_label(c);
    uint32_t lcopy = new_label(c), lcopystart = new_label(c), lcopydone = new_label(c), lfill = new_label(c), lfilldone = new_label(c);
    uint32_t lskipthis = new_label(c), lskipnewt = new_label(c), lskiphome = new_label(c);
    uint32_t lnoclose = new_label(c);
    const uint32_t FBYTES = (uint32_t)((sizeof(struct ojs_frame) + 15u) & ~15u);
    // ---- plain compiled closure? (no side effects yet)
    cmpw_mi(c, SLOT_TAG(base), T_OBJ); jcc(c, CC_NE, slowc);
    load_ptr(c, R9, base);                                                   // fn
    cmpw_mi(c, R9, (int32_t)offsetof(struct gch, aux), OC_FUNCTION); jcc(c, CC_NE, slowc);
    mov64_rm(c, R8, R9, (int32_t)offsetof(struct func, t));                  // t
    test_mi(c, R8, (int32_t)offsetof(struct ftempl, flags), TF_NOT_PLAIN | TF_LAZY); jcc(c, CC_NE, slowc);
    mov64_rm(c, R10, R8, (int32_t)offsetof(struct ftempl, jit));
    test64_rr(c, R10, R10); jcc(c, CC_E, slowc);
    // ---- this: arrow uses fn->this_val; strict passes the call's this through; sloppy needs an object
    test_mi(c, R8, (int32_t)offsetof(struct ftempl, flags), TF_ARROW); jcc(c, CC_NE, larrow);
    test_mi(c, R8, (int32_t)offsetof(struct ftempl, flags), TF_STRICT); jcc(c, CC_NE, lthisarg);
    cmpw_mi(c, SLOT_TAG(base + 1), T_OBJ); jcc(c, CC_NE, slowd);
    bind(c, lthisarg); mov64_rm(c, R11, SLOT_LO(base + 1)); jmp(c, lhavethis);
    bind(c, larrow); mov64_rm(c, R11, R9, (int32_t)offsetof(struct func, this_val));
    bind(c, lhavethis);
    // ---- bail-outs before any mutation: call depth, interrupt counter, vstack chunk room
    mov_rm(c, RAX, RJ, J_OFF(call_depth)); alu_ri(c, 7, RAX, 14000); jcc(c, CC_GE, slowd);
    mov_rm(c, RAX, RJ, J_OFF(interrupt_counter)); alu_ri(c, 7, RAX, 1); jcc(c, CC_BE, slowd);
    movzx16_rm(c, RCX, R8, (int32_t)offsetof(struct ftempl, nlocals));        // nlocals (kept)
    movzx16_rm(c, RAX, R8, (int32_t)offsetof(struct ftempl, stack_size));
    mov64_rr(c, R14, RCX); add64_rr(c, R14, RAX);                            // n = nlocals + stack_size
    mov64_rm(c, RDX, RJ, J_OFF(vchunks)); test64_rr(c, RDX, RDX); jcc(c, CC_E, slowd);
    mov64_rm(c, RDI, RDX, (int32_t)offsetof(struct vstack_chunk, top));       // block
    mov64_rm(c, RSI, RDX, (int32_t)offsetof(struct vstack_chunk, end));
    lea_x(c, RAX, RDI, R14, 0);                                               // block + n * sizeof(jv): vstack_alloc's c->top + n
    cmp64_rr(c, RAX, RSI); jcc(c, CC_A, slowd);
    mov64_mr(c, RDX, (int32_t)offsetof(struct vstack_chunk, top), RAX);
    lea(c, RSI, RBX, (int32_t)(8 * (c->nl + (uint32_t)(d - argc))));          // argv
    // ---- commit: counters, vstack bumped, callee frame on the stack
    dec_m(c, RJ, J_OFF(interrupt_counter));
    alu_mi(c, 0, RJ, J_OFF(call_depth), 1);
    em8(c, 0x48); em8(c, 0x81); em8(c, 0xEC); em32(c, FBYTES);               // sub rsp, FBYTES
    mov_ri(c, RAX, 0);
    for (uint32_t off = 0; off < FBYTES; off += 8) mov64_mr(c, RSP, (int32_t)off, RAX);
    mov64_rm(c, RAX, RJ, J_OFF(frame)); mov64_mr(c, RSP, F_OFF(prev), RAX);
    mov64_mr(c, RSP, F_OFF(fn), R9); mov64_mr(c, RSP, F_OFF(t), R8);
    mov64_mr(c, RSP, F_OFF(block), RDI); mov_mr(c, RSP, F_OFF(block_n), R14);
    mov64_mr(c, RSP, F_OFF(locals), RDI);
    lea_x(c, RAX, RDI, RCX, 0); mov64_mr(c, RSP, F_OFF(stack), RAX); mov64_mr(c, RSP, F_OFF(sp), RAX);
    mov64_rm(c, RAX, R8, (int32_t)offsetof(struct ftempl, code)); mov64_mr(c, RSP, F_OFF(pc), RAX);
    mov64_mr(c, RSP, F_OFF(this_v), R11);
    mov64_ri(c, RAX, (uint64_t)JV_UNDEFINED);
    mov64_mr(c, RSP, F_OFF(new_target), RAX); mov64_mr(c, RSP, F_OFF(completion), RAX); mov64_mr(c, RSP, F_OFF(eval_vars), RAX);
    mov_mi(c, RSP, F_OFF(argc), (uint32_t)argc);
    mov64_mr(c, RSP, F_OFF(argv), RSI);
    // ---- copy params (np = min(nparams, argc)) then fill the rest with undefined
    movzx16_rm(c, RAX, R8, (int32_t)offsetof(struct ftempl, nparams));
    mov_ri(c, RDX, (uint32_t)argc); cmp64_rr(c, RDX, RAX); jcc(c, CC_BE, lcopy); mov64_rr(c, RDX, RAX);
    bind(c, lcopy); mov_ri(c, RCX, 0);
    bind(c, lcopystart);
    cmp64_rr(c, RCX, RDX); jcc(c, CC_AE, lcopydone);
    mov64_rx(c, RAX, RSI, RCX, 0); mov64_xr(c, RDI, RCX, 0, RAX); alu_ri(c, 0, RCX, 1); jmp(c, lcopystart);
    bind(c, lcopydone);
    movzx16_rm(c, RAX, R8, (int32_t)offsetof(struct ftempl, nlocals));
    mov64_ri(c, RDX, (uint64_t)JV_UNDEFINED);
    bind(c, lfill); cmp64_rr(c, RCX, RAX); jcc(c, CC_AE, lfilldone);
    mov64_xr(c, RDI, RCX, 0, RDX); alu_ri(c, 0, RCX, 1); jmp(c, lfill);
    bind(c, lfilldone);
    // ---- this_slot / newtarget_slot / home_slot
    movzx16_rm(c, RAX, R8, (int32_t)offsetof(struct ftempl, this_slot)); alu_ri(c, 7, RAX, 0x8000); jcc(c, CC_AE, lskipthis);
    mov64_xr(c, RDI, RAX, 0, R11); bind(c, lskipthis);
    movzx16_rm(c, RAX, R8, (int32_t)offsetof(struct ftempl, newtarget_slot)); alu_ri(c, 7, RAX, 0x8000); jcc(c, CC_AE, lskipnewt);
    mov64_xr(c, RDI, RAX, 0, RDX); bind(c, lskipnewt);
    movzx16_rm(c, RAX, R8, (int32_t)offsetof(struct ftempl, home_slot)); alu_ri(c, 7, RAX, 0x8000); jcc(c, CC_AE, lskiphome);
    mov64_rm(c, RDX, R9, (int32_t)offsetof(struct func, home)); mov64_xr(c, RDI, RAX, 0, RDX); bind(c, lskiphome);
    // ---- link the frame and enter the callee
    mov64_mr(c, RJ, J_OFF(frame), RSP);
    mov64_rr(c, RDI, RJ); mov64_rr(c, RSI, RSP);
    mov64_rm(c, RDX, R10, (int32_t)offsetof(struct jitcode, start));
    mov64_rm(c, RAX, R10, (int32_t)offsetof(struct jitcode, entry)); em8(c, 0xFF); em8(c, 0xD0);
    mov64_rr(c, R14, RAX);                                                    // the result: r14 survives the bookkeeping below
    // ---- return: close upvalues, restore J->frame, free the vstack block, add rsp back
    mov64_rm(c, RAX, RSP, F_OFF(open)); test64_rr(c, RAX, RAX); jcc(c, CC_E, lnoclose);
    mov64_rr(c, RDI, RJ); mov64_rr(c, RSI, RSP); mov64_rm(c, RDX, RSP, F_OFF(locals)); call_c(c, (const void*)close_upvals);
    bind(c, lnoclose);
    mov64_rm(c, RAX, RSP, F_OFF(prev)); mov64_mr(c, RJ, J_OFF(frame), RAX);
    // free the vstack block through the checked C road (dead-chunk + exact-LIFO probes): the
    // block and its size live in the frame the callee just returned from
    mov64_rm(c, RSI, RSP, F_OFF(block));
    mov_rm(c, RDX, RSP, F_OFF(block_n));                        // n
    mov64_rr(c, RDI, RJ);                                       // J
    call_c(c, (const void*)vstack_free);
    alu_mi(c, 5, RJ, J_OFF(call_depth), 1);
    em8(c, 0x48); em8(c, 0x81); em8(c, 0xC4); em32(c, FBYTES);               // add rsp, FBYTES
    jmp(c, ltail);
    // the slow roads need the helper arguments; the guard sequence above clobbers rdi/rsi/rdx/rcx
    // (they double as chunk/block temporaries), so re-materialize them at the call sites
#define SETUP_ARGS() do { \
        mov64_rr(c, RDI, RJ); mov64_rr(c, RSI, RF); \
        lea(c, RDX, RBX, (int32_t)(8 * (c->nl + (uint32_t)(d - argc)))); mov_ri(c, RCX, (uint32_t)argc); \
    } while (0)
    bind(c, slowc); SETUP_ARGS(); call_c(c, (const void*)jit_call); mov64_rr(c, R14, RAX); jmp(c, ltail);
    bind(c, slowd); SETUP_ARGS(); call_c(c, (const void*)jit_call_fast); mov64_rr(c, R14, RAX); jmp(c, ltail);
#undef SETUP_ARGS
    bind(c, ltail);
    mov64_rr(c, RAX, R14);
    mov64_ri(c, RCX, (uint64_t)JV_EXC); cmp64_rr(c, RAX, RCX); jcc(c, CC_E, c->L_exc);
    store_slot(c, ST(base), RAX); jmp(c, ord + 1);
}

static void gen_ins(struct cg* c, uint32_t ord, int d) {
    struct ftempl* t = c->t;
    ojs* J = c->J;
    (void)J;
    const uint8_t* ip = t->code + c->an.ord_pc[ord];
    int op = ip[0];
    uint32_t slow = 0, slowl = 0;       // slowl: a slow road of its own (a call into C) that replaces the interpreter step
#define SLOW() (slowl ? slowl : slow ? slow : (slow = step_stub(c, ord)))
#define NEXT_L (ord + 1)
    c->nnative++;
#if !(defined(KERNEL) && KERNEL)
    { static int nonative = -1; if (nonative < 0) nonative = getenv("OJS_JIT_NONATIVE") != 0; if (nonative && op != OP_RETURN && op != OP_RETURN_UNDEF) goto generic; }       // measuring: every instruction through vm_step
#endif
    switch (op) {
    case OP_NOP: case OP_DEBUGGER: case OP_NOP_END: case OP_LINE: break;
    case OP_UNDEF: push_const(c, ST(d), 0, V_SPECIAL); break;
    case OP_NULL_: push_const(c, ST(d), 1, V_SPECIAL); break;
    case OP_FALSE_: push_const(c, ST(d), 2, V_SPECIAL); break;
    case OP_TRUE_: push_const(c, ST(d), 3, V_SPECIAL); break;
    case OP_HOLE: push_const(c, ST(d), 4, V_SPECIAL); break;
    case OP_INT8: push_const(c, ST(d), (uint32_t)(int32_t)(int8_t)ip[1], V_INT); break;
    case OP_INT32: push_const(c, ST(d), rd32(ip + 1), V_INT); break;
    case OP_CONST: case OP_CONST_W: {
        uint32_t k = op == OP_CONST ? rd16(ip + 1) : rd32(ip + 1);
        mov64_ri(c, RAX, (uint64_t)(uintptr_t)&t->consts[k]);
        mov64_rm(c, RCX, RAX, 0);
        mov64_mr(c, SLOT_LO(d), RCX);
        break;
    }
    case OP_DUP: CPY(ST(d), ST(d - 1)); break;
    case OP_DUP2: CPY(ST(d), ST(d - 2)); CPY(ST(d + 1), ST(d - 1)); break;
    case OP_POP: break;
    case OP_PICK: CPY(ST(d), ST(d - 1 - ip[1])); break;
    case OP_NIP: CPY(ST(d - 2), ST(d - 1)); break;
    case OP_SWAP:
        load_slot(c, RAX, ST(d - 1)); CPY(ST(d - 1), ST(d - 2)); store_slot(c, ST(d - 2), RAX); break;
    case OP_ROT3L:      // [a b c] -> [b c a]
        load_slot(c, RAX, ST(d - 3)); CPY(ST(d - 3), ST(d - 2)); CPY(ST(d - 2), ST(d - 1)); store_slot(c, ST(d - 1), RAX); break;
    case OP_ROT3R:      // [a b c] -> [c a b]
        load_slot(c, RAX, ST(d - 1)); CPY(ST(d - 1), ST(d - 2)); CPY(ST(d - 2), ST(d - 3)); store_slot(c, ST(d - 3), RAX); break;
    case OP_ROT4R:
        load_slot(c, RAX, ST(d - 1)); CPY(ST(d - 1), ST(d - 2)); CPY(ST(d - 2), ST(d - 3)); CPY(ST(d - 3), ST(d - 4)); store_slot(c, ST(d - 4), RAX); break;
    case OP_INSERT: {   // move the top below n items
        int n = ip[1];
        load_slot(c, RAX, ST(d - 1));
        for (int i = 1; i <= n; i++) CPY(ST(d - i), ST(d - i - 1));
        store_slot(c, ST(d - 1 - n), RAX);
        break;
    }
    case OP_GET_LOC: CPY(ST(d), rd16(ip + 1)); break;
    case OP_SET_LOC: case OP_INIT_LOC: CPY(rd16(ip + 1), ST(d - 1)); break;
    case OP_PUT_LOC: CPY(rd16(ip + 1), ST(d - 1)); break;
    case OP_HOLE_LOC: { uint32_t s = rd16(ip + 1); mov_mi(c, LOC_LO(s), 4); mov_mi(c, LOC_HI(s), V_SPECIAL); break; }
    case OP_GET_LOC_CHK: case OP_PUT_LOC_CHK: {
        uint32_t s = rd16(ip + 1);
        uint32_t ok = new_label(c);
        alu_mi(c, 7, LOC_HI(s), (int32_t)V_SPECIAL); jcc(c, CC_NE, ok);
        alu_mi(c, 7, LOC_LO(s), 4); jcc(c, CC_E, SLOW());
        bind(c, ok);
        if (op == OP_GET_LOC_CHK) CPY(ST(d), s); else CPY(s, ST(d - 1));
        break;
    }
    case OP_GET_UPV: case OP_SET_UPV: case OP_PUT_UPV: case OP_INIT_UPV: {
        load_upv(c, rd16(ip + 1));
        if (op == OP_GET_UPV) {
            mov64_rm(c, RCX, RAX, 0); mov64_mr(c, SLOT_LO(d), RCX);
        } else {
            mov64_rm(c, RCX, SLOT_LO(d - 1)); mov64_mr(c, RAX, 0, RCX);
        }
        break;
    }
    case OP_JMP: {
        int32_t off = (int32_t)rd32(ip + 1);
        uint32_t tgt = c->an.pc_ord[c->an.ord_pc[ord] + 5 + off];
        if (off < 0) loop_tick(c, SLOW());
        jmp(c, tgt);
        break;
    }
    case OP_JF: case OP_JT: case OP_JF_KEEP: case OP_JT_KEEP: {
        int32_t off = (int32_t)rd32(ip + 1);
        uint32_t tgt = c->an.pc_ord[c->an.ord_pc[ord] + 5 + off];
        int jump_if_true = (op == OP_JT || op == OP_JT_KEEP);
        uint32_t istrue = new_label(c), isfalse = new_label(c);
        mov_rm(c, RAX, SLOT_HI(d - 1));
        alu_ri(c, 7, RAX, (int32_t)V_SPECIAL);
        uint32_t notspecial = new_label(c);
        jcc(c, CC_NE, notspecial);
        alu_mi(c, 7, SLOT_LO(d - 1), 3); jcc(c, CC_E, istrue); jmp(c, isfalse);        // only `true` is truthy among the specials
        bind(c, notspecial);
        uint32_t isint = new_label(c);
        alu_ri(c, 7, RAX, (int32_t)V_INT); jcc(c, CC_E, isint);
        lea(c, RDI, RBX, (int32_t)(8 * (c->nl + (uint32_t)(d - 1))));                  // anything else: to_boolean in C
        call_c(c, (const void*)jit_h_truthy);
        test_rr(c, RAX, RAX); jcc(c, CC_NE, istrue); jmp(c, isfalse);
        bind(c, isint);
        alu_mi(c, 7, SLOT_LO(d - 1), 0); jcc(c, CC_E, isfalse);
        bind(c, istrue);
        if (jump_if_true) {
            if (off < 0) loop_tick(c, SLOW());          // JT and JT_KEEP: the taken jump is the back edge
            jmp(c, tgt);
        } else jmp(c, NEXT_L);
        bind(c, isfalse);
        if (jump_if_true) jmp(c, NEXT_L);
        else {
            if (off < 0) loop_tick(c, SLOW());          // JF/JF_KEEP: `while (c)`'s back edge is this fall
            jmp(c, tgt);
        }
        break;
    }
    case OP_INC: case OP_DEC: {
        guard_int(c, d - 1, SLOW());
        mov_rm(c, RAX, SLOT_LO(d - 1));
        alu_ri(c, op == OP_INC ? 0 : 5, RAX, 1); jcc(c, CC_O, SLOW());
        mov_mr(c, SLOT_LO(d - 1), RAX);
        break;
    }
    case OP_NEG: {
        // int fast path; a double's IEEE bits sit raw in the slot, so negating one is just bit 63
        // (was: every double operand went to the slow road — 3.3M steps in the challenge's float loop)
        uint32_t dbl = new_label(c), done = new_label(c), nz = new_label(c), imin = new_label(c);
        cmpw_mi(c, SLOT_TAG(d - 1), TAG_INT); jcc(c, CC_NE, dbl);
        mov_rm(c, RAX, SLOT_LO(d - 1));
        test_rr(c, RAX, RAX); jcc(c, CC_E, nz);
        alu_ri(c, 7, RAX, (int32_t)0x80000000); jcc(c, CC_E, imin);   // INT_MIN: the exact result is a double
        unary(c, 3, RAX); jcc(c, CC_O, imin);                        // cannot fire after the compare, kept for safety
        mov_mr(c, SLOT_LO(d - 1), RAX); jmp(c, done);
        bind(c, nz); mov_mi(c, RBX, SLOT_OFF_HI(d - 1), 0x80000000); jmp(c, done);   // -0.0: lo is already 0
        bind(c, imin); mov_mi(c, RBX, SLOT_OFF_LO(d - 1), 0); mov_mi(c, RBX, SLOT_OFF_HI(d - 1), 0xC1E00000); jmp(c, done);  // -2147483648.0
        bind(c, dbl);
        cmpw_mi(c, SLOT_TAG(d - 1), TAG_INT); jcc(c, CC_AE, SLOW());  // big/ptr/str/sym/special: to the interpreter
        alu_mi(c, 6, SLOT_HI(d - 1), (int32_t)0x80000000);           // xor bit 63: flip the double's sign
        bind(c, done);
        break;
    }
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_BAND: case OP_BOR: case OP_BXOR: {
        uint32_t hl = new_label(c);
        slowl = hl;
        guard_int(c, d - 2, SLOW()); guard_int(c, d - 1, SLOW());
        mov_rm(c, RAX, SLOT_LO(d - 2));
        if (op == OP_MUL) {
            imul_rm(c, RAX, SLOT_LO(d - 1)); jcc(c, CC_O, SLOW());
            test_rr(c, RAX, RAX); jcc(c, CC_E, SLOW());               // 0 might be -0
        } else {
            static const uint8_t opc[] = { [OP_ADD] = 0x03, [OP_SUB] = 0x2B, [OP_BAND] = 0x23, [OP_BOR] = 0x0B, [OP_BXOR] = 0x33 };
            alu_rm(c, opc[op], RAX, SLOT_LO(d - 1));
            if (op == OP_ADD || op == OP_SUB) jcc(c, CC_O, SLOW());
        }
        mov_mr(c, SLOT_LO(d - 2), RAX);
        jmp(c, NEXT_L);
        bind(c, hl);
        call_op_helper(c, ord, d, (const void*)jit_h_arith, d - 2, (uint32_t)op);
        slowl = 0;
        break;
    }
    case OP_SHL: case OP_SAR: case OP_SHR: {
        uint32_t hl = new_label(c);
        slowl = hl;
        guard_int(c, d - 2, SLOW()); guard_int(c, d - 1, SLOW());
        mov_rm(c, RCX, SLOT_LO(d - 1));
        mov_rm(c, RAX, SLOT_LO(d - 2));
        shift_cl(c, op == OP_SHL ? 4 : op == OP_SAR ? 7 : 5, RAX);
        if (op == OP_SHR) { test_rr(c, RAX, RAX); jcc(c, CC_S, SLOW()); }      // above INT32_MAX: a double
        mov_mr(c, SLOT_LO(d - 2), RAX);
        jmp(c, NEXT_L);
        bind(c, hl);
        call_op_helper(c, ord, d, (const void*)jit_h_arith, d - 2, (uint32_t)op);
        slowl = 0;
        break;
    }
    case OP_DIV: {
        call_op_helper(c, ord, d, (const void*)jit_h_arith, d - 2, (uint32_t)op);
        break;
    }
    case OP_MOD: {
        uint32_t hl = new_label(c);
        slowl = hl;
        guard_int(c, d - 2, SLOW()); guard_int(c, d - 1, SLOW());
        mov_rm(c, RAX, SLOT_LO(d - 2)); test_rr(c, RAX, RAX); jcc(c, CC_S, SLOW());
        mov_rm(c, RCX, SLOT_LO(d - 1)); test_rr(c, RCX, RCX); jcc(c, CC_LE, SLOW());
        mov_ri(c, RDX, 0);
        unary(c, 6, RCX);                                                  // div ecx: edx = eax % ecx
        mov_mr(c, SLOT_LO(d - 2), RDX);
        jmp(c, NEXT_L);
        bind(c, hl);
        call_op_helper(c, ord, d, (const void*)jit_h_arith, d - 2, (uint32_t)op);
        slowl = 0;
        break;
    }
    case OP_LT: case OP_LE: case OP_GT: case OP_GE: case OP_EQ: case OP_NE: case OP_SEQ: case OP_SNE: {
        int eqop = (op == OP_EQ || op == OP_NE || op == OP_SEQ || op == OP_SNE);
        uint32_t hl = eqop ? new_label(c) : 0;      // equality: the C helper for anything that is not two ints
        if (eqop) {
        slowl = hl;
            guard_int(c, d - 2, SLOW()); guard_int(c, d - 1, SLOW());
        slowl = 0;
        } else {
            // relational with an undefined operand (NaN semantics) is always false — the obfuscated
            // challenge dispatch loops compare against undefined constantly and every one of those
            // used to fall through to the interpreter
            uint32_t sp1 = new_label(c), sp2 = new_label(c), sf = new_label(c);
            alu_mi(c, 7, SLOT_HI(d - 2), (int32_t)V_SPECIAL); jcc(c, CC_NE, sp1);
            alu_mi(c, 7, SLOT_LO(d - 2), 0); jcc(c, CC_NE, SLOW());          // special but not undefined: old road
            jmp(c, sf);
            bind(c, sp1);
            alu_mi(c, 7, SLOT_HI(d - 1), (int32_t)V_SPECIAL); jcc(c, CC_NE, sp2);
            alu_mi(c, 7, SLOT_LO(d - 1), 0); jcc(c, CC_NE, SLOW());
            bind(c, sf);
            mov_mi(c, SLOT_HI(d - 2), (int32_t)V_SPECIAL);
            mov_mi(c, SLOT_LO(d - 2), 2);                                   // JV_FALSE
            jmp(c, NEXT_L);
            bind(c, sp2);
            guard_int(c, d - 2, SLOW()); guard_int(c, d - 1, SLOW());
        }
        mov_rm(c, RAX, SLOT_LO(d - 2));
        alu_rm(c, 0x3B, RAX, SLOT_LO(d - 1));
        int cc = op == OP_LT ? CC_L : op == OP_LE ? CC_LE : op == OP_GT ? CC_G : op == OP_GE ? CC_GE : (op == OP_EQ || op == OP_SEQ) ? CC_E : CC_NE;
        setcc(c, cc, RCX);
        store_bool_cl(c, d - 2);
        if (hl) {
            jmp(c, NEXT_L);
            bind(c, hl);
            call_op_helper(c, ord, d, (op == OP_EQ || op == OP_NE) ? (const void*)jit_h_eq : (const void*)jit_h_seq, d - 2, (op == OP_NE || op == OP_SNE));
        }
        break;
    }
    case OP_NOT: {
        uint32_t notsp = new_label(c), gen = new_label(c);
        alu_mi(c, 7, SLOT_HI(d - 1), (int32_t)V_SPECIAL); jcc(c, CC_NE, notsp);
        alu_mi(c, 7, SLOT_LO(d - 1), 3); setcc(c, CC_NE, RCX);
        store_bool_cl(c, d - 1); jmp(c, NEXT_L);
        bind(c, notsp);
        alu_mi(c, 7, SLOT_HI(d - 1), (int32_t)V_INT); jcc(c, CC_NE, gen);
        alu_mi(c, 7, SLOT_LO(d - 1), 0); setcc(c, CC_E, RCX);
        store_bool_cl(c, d - 1); jmp(c, NEXT_L);
        bind(c, gen);
        call_op_helper(c, ord, d, (const void*)jit_h_not, d - 1, 0);
        break;
    }
    case OP_BITNOT: {                                   // was missing: every ~ stepped through the interpreter (hot in obfuscated dispatch loops)
        guard_int(c, d - 1, SLOW());
        mov_rm(c, RAX, SLOT_LO(d - 1));
        unary(c, 2, RAX);
        mov_mr(c, SLOT_LO(d - 1), RAX);
        break;
    }
    case OP_TO_PROPKEY_REF: {       // [obj, key] -> [obj, key]: a key that is already a string/symbol/int needs no work.
        // Was always stepped: the challenge VM's computed-element stores hit it once per loop iteration (364M interpreter steps).
        {
            uint32_t kok = new_label(c);
            alu_mi(c, 7, SLOT_HI(d - 2), (int32_t)V_SPECIAL); jcc(c, CC_NE, kok);
            mov_rm(c, RAX, SLOT_LO(d - 2));
            alu_ri(c, 7, RAX, 1); jcc(c, CC_A, kok);    // special but above null/undefined: not nullish
            SLOW();                                     // nullish base: the throw goes through the interpreter
            bind(c, kok);
        }
        cmpw_mi(c, SLOT_TAG(d - 1), TAG_INT); jcc(c, CC_E, NEXT_L);
        cmpw_mi(c, SLOT_TAG(d - 1), T_STR); jcc(c, CC_E, NEXT_L);
        cmpw_mi(c, SLOT_TAG(d - 1), T_SYM); jcc(c, CC_NE, SLOW());
        break;
    }
    case OP_DEFINE_ELEM: call_op_helper(c, ord, d, (const void*)jit_h_define_elem, d - 3, 0); break;
    case OP_SET_NAME_ELEM: call_op_helper(c, ord, d, (const void*)jit_h_set_name_elem, d - 2, 0); break;
    case OP_REST: call_op_helper(c, ord, d, (const void*)jit_h_rest, d, rd16(ip + 1)); break;
    case OP_APPEND_ONE: call_op_helper(c, ord, d, (const void*)jit_h_append, d - 2, 1); break;
    case OP_APPEND: call_op_helper(c, ord, d, (const void*)jit_h_append, d - 2, 0); break;
    case OP_CALL_SPREAD: case OP_CALL_METHOD_SPREAD: case OP_NEW_SPREAD:
        call_op_helper(c, ord, d, (const void*)jit_h_call_spread, d - 3, (uint32_t)op);
        break;
    case OP_CLOSE: {                                    // close_upvals(J, f, &locals[rd16]) — was always stepped (hot: the challenge VM's block exits)
        set_frame_pc(c, c->t->code + c->an.ord_pc[ord + 1]);
        set_frame_sp(c, d);
        mov64_rr(c, RDI, RJ);
        mov64_rr(c, RSI, RF);
        lea(c, RDX, RBX, (int32_t)(8 * rd16(ip + 1)));
        call_c(c, (const void*)close_upvals);
        break;
    }
    case OP_PLUS: call_op_helper(c, ord, d, (const void*)jit_h_plus, d - 1, 0); break;
    case OP_GET_ITER: call_op_helper(c, ord, d, (const void*)jit_h_getiter, d - 1, 0); break;
    case OP_FOR_IN_START: call_op_helper(c, ord, d, (const void*)jit_h_forinstart, d - 1, 0); break;
    case OP_ARGUMENTS: call_op_helper(c, ord, d, (const void*)jit_h_arguments, d, ip[1]); break;
    case OP_ITER_VALUE: call_op_helper(c, ord, d, (const void*)jit_h_itervalue, d - 1, 0); break;
    case OP_TYPEOF_GLOBAL: call_op_helper(c, ord, d, (const void*)jit_h_typeofglobal, d, 0); break;
    case OP_FOR_OF_STEP: case OP_FOR_IN_NEXT: {
        int32_t off = (int32_t)rd32(ip + 1);
        uint32_t tgt = c->an.pc_ord[c->an.ord_pc[ord] + 5 + off];
        call_op_helper(c, ord, d, op == OP_FOR_OF_STEP ? (const void*)jit_h_forofstep : (const void*)jit_h_forinnext, d - 1, 0);
        alu_ri(c, 7, RAX, 2); jcc(c, CC_E, tgt);
        break;
    }
    case OP_THIS_FUNC: {
        uint32_t some = new_label(c), done = new_label(c);
        mov64_rm(c, RAX, RF, F_OFF(fn));
        test64_rr(c, RAX, RAX); jcc(c, CC_NE, some);
        push_const(c, ST(d), 0, V_SPECIAL);     // no function: undefined
        jmp(c, done);
        bind(c, some);
        shift64_i(c, 4, RAX, 16);
        shift64_i(c, 5, RAX, 16);
        mov64_ri(c, RCX, (uint64_t)TAG_OBJ << 48);
        or64_rr(c, RAX, RCX);
        store_slot(c, ST(d), RAX);
        bind(c, done);
        break;
    }
    case OP_TYPEOF: call_op_helper(c, ord, d, (const void*)jit_h_typeof, d - 1, 0); break;
    case OP_INSTANCEOF: call_op_helper(c, ord, d, (const void*)jit_h_instanceof, d - 2, 0); break;
    case OP_IN: call_op_helper(c, ord, d, (const void*)jit_h_in, d - 2, 0); break;
    case OP_OBJECT: call_op_helper(c, ord, d, (const void*)jit_h_object, d, 0); break;
    case OP_ARRAY: { uint32_t n = rd16(ip + 1); call_op_helper(c, ord, d, (const void*)jit_h_array, d - (int)n, n); break; }
    case OP_CLOSURE: call_op_helper(c, ord, d, (const void*)jit_h_closure, d, rd32(ip + 1)); break;
    case OP_TO_PROPKEY: {
        alu_mi(c, 7, SLOT_HI(d - 1), (int32_t)V_INT); jcc(c, CC_E, NEXT_L);
        cmpw_mi(c, SLOT_TAG(d - 1), T_STR); jcc(c, CC_E, NEXT_L);
        cmpw_mi(c, SLOT_TAG(d - 1), T_SYM); jcc(c, CC_NE, SLOW());
        break;
    }
    case OP_GET_UPV_CHK: case OP_PUT_UPV_CHK: {         // u16 slot, u32 name: a hole is a binding in its temporal dead zone
        load_upv(c, rd16(ip + 1));
        uint32_t ok = new_label(c);
        alu_mi(c, 7, RAX, 4, (int32_t)V_SPECIAL); jcc(c, CC_NE, ok);
        alu_mi(c, 7, RAX, 0, 4); jcc(c, CC_E, SLOW());
        bind(c, ok);
        if (op == OP_GET_UPV_CHK) {
            mov64_rm(c, RCX, RAX, 0); mov64_mr(c, SLOT_LO(d), RCX);
        } else {
            mov64_rm(c, RCX, SLOT_LO(d - 1)); mov64_mr(c, RAX, 0, RCX);
        }
        break;
    }
    case OP_IS_UNDEF: {
        mov_rm(c, RAX, SLOT_HI(d - 1)); alu_ri(c, 6, RAX, (int32_t)V_SPECIAL);
        alu_rm(c, 0x0B, RAX, SLOT_LO(d - 1));
        setcc(c, CC_E, RCX);
        store_bool_cl(c, d - 1);
        break;
    }
    case OP_IS_NULLISH: {
        uint32_t no = new_label(c);
        mov_ri(c, RCX, 0);
        alu_mi(c, 7, SLOT_HI(d - 1), (int32_t)V_SPECIAL); jcc(c, CC_NE, no);
        alu_mi(c, 7, SLOT_LO(d - 1), 1); setcc(c, CC_BE, RCX);
        bind(c, no);
        store_bool_cl(c, d - 1);
        break;
    }
    case OP_TO_NUMERIC:
        alu_mi(c, 7, SLOT_HI(d - 1), (int32_t)V_SPECIAL); jcc(c, CC_AE, SLOW()); break;      // already a number: nothing to do
    case OP_TO_STRING:
        cmpw_mi(c, SLOT_TAG(d - 1), T_STR); jcc(c, CC_NE, SLOW()); break;
    case OP_TO_OBJECT:
        cmpw_mi(c, SLOT_TAG(d - 1), T_OBJ); jcc(c, CC_NE, SLOW()); break;
    case OP_GET_FIELD: case OP_GET_FIELD_KEEP: {
        uint32_t ici = rd16(ip + 5);
        if (!t->ic || ici >= t->nic) goto generic;
        int keep = op == OP_GET_FIELD_KEEP;
        int D = d - 1;
        uint32_t miss = step_stub_k(c, ord, 1);
        if (keep) CPY(ST(d), ST(D));
        if (!keep && atom_key(J, t->consts[rd32(ip + 1)]) == A(length)) {     // x.length
            uint32_t notstr = new_label(c), icpath = new_label(c);
            movzx16_rm(c, RDX, SLOT_TAG(D));
            alu_ri(c, 7, RDX, (int32_t)T_STR); jcc(c, CC_NE, notstr);
            load_ptr(c, RAX, D);
            mov_rm(c, RAX, RAX, (int32_t)offsetof(struct gch, aux32));
            mov_mr(c, SLOT_LO(D), RAX); mov_mi(c, SLOT_HI(D), V_INT);
            jmp(c, ord + 1);
            bind(c, notstr);
            alu_ri(c, 7, RDX, (int32_t)T_OBJ); jcc(c, CC_NE, miss);
            load_ptr(c, RAX, D);
            cmpw_mi(c, RAX, (int32_t)offsetof(struct gch, aux), OC_ARRAY); jcc(c, CC_NE, icpath);
            mov_rm(c, RCX, RAX, (int32_t)offsetof(struct obj, alen));
            test_rr(c, RCX, RCX); jcc(c, CC_S, miss);
            mov_mr(c, SLOT_LO(D), RCX); mov_mi(c, SLOT_HI(D), V_INT);
            jmp(c, ord + 1);
            bind(c, icpath);
        } else {
            cmpw_mi(c, SLOT_TAG(D), T_OBJ); jcc(c, CC_NE, miss);
            load_ptr(c, RAX, D);
        }
        test_mi(c, RAX, (int32_t)offsetof(struct obj, flags), OF_EXOTIC); jcc(c, CC_NE, miss);
        ic_lookup(c, &t->ic[(size_t)ici * IC_WAYS], miss);
        mov64_rm(c, RAX, RAX, (int32_t)offsetof(struct obj, slots));
        mov64_rx(c, RAX, RAX, RCX, 0);
        mov64_mr(c, SLOT_LO(D), RAX);
        break;
    }
    case OP_PUT_FIELD: {                // [obj, value] -> [value]
        uint32_t ici = rd16(ip + 5);
        if (!t->ic || ici >= t->nic) goto generic;
        int O = d - 2, V = d - 1;
        uint32_t miss = step_stub_k(c, ord, 2);
        cmpw_mi(c, SLOT_TAG(O), T_OBJ); jcc(c, CC_NE, miss);
        load_ptr(c, RAX, O);
        test_mi(c, RAX, (int32_t)offsetof(struct obj, flags), OF_EXOTIC); jcc(c, CC_NE, miss);
        ic_lookup(c, &t->ic[(size_t)ici * IC_WAYS], miss);
        mov64_rm(c, RAX, RAX, (int32_t)offsetof(struct obj, slots));
        mov64_rm(c, RDX, SLOT_LO(V)); mov64_xr(c, RAX, RCX, 0, RDX);
        sub64_ri(c, RAX, (int32_t)offsetof(struct valarr, v));     // o->slots (data) -> the valarr header
        wb_emit(c, V);                       // generational barrier
        CPY(ST(O), ST(V));
        break;
    }
    case OP_GET_ELEM_KEEP: call_op_helper(c, ord, d, (const void*)jit_h_getelem, d - 2, 1); break;
    case OP_GET_ELEM: {                 // [obj, key] -> [value]: an element of a dense array
        int O = d - 2, K = d - 1;
        uint32_t hl = new_label(c);
        slowl = hl;
        guard_int(c, K, SLOW());
        cmpw_mi(c, SLOT_TAG(O), T_OBJ); jcc(c, CC_NE, SLOW());
        load_ptr(c, RAX, O);
        mov_rm(c, RCX, SLOT_LO(K));
        mov_rm(c, RDX, RAX, (int32_t)offsetof(struct obj, flags));
        alu_ri(c, 4, RDX, OF_ARRAY_FAST | OF_EXOTIC); alu_ri(c, 7, RDX, OF_ARRAY_FAST); jcc(c, CC_NE, SLOW());
        alu_rm(c, 0x3B, RCX, RAX, (int32_t)offsetof(struct obj, elen)); jcc(c, CC_AE, SLOW());
        mov64_rm(c, RAX, RAX, (int32_t)offsetof(struct obj, elems));
        mov64_rx(c, RAX, RAX, RCX, 0);
        mov64_ri(c, RDX, JV_HOLE);
        cmp64_rr(c, RAX, RDX); jcc(c, CC_E, SLOW());                     // a hole: the prototype chain may have the element
        mov64_mr(c, SLOT_LO(O), RAX);
        jmp(c, NEXT_L);
        bind(c, hl);
        call_op_helper(c, ord, d, (const void*)jit_h_getelem, d - 2, 0);
        slowl = 0;
        break;
    }
    case OP_PUT_ELEM: {                 // [obj, key, value] -> [value]: overwriting an element of a dense array
        int O = d - 3, K = d - 2, V = d - 1;
        uint32_t hl = new_label(c);
        slowl = hl;
        guard_int(c, K, SLOW());
        cmpw_mi(c, SLOT_TAG(O), T_OBJ); jcc(c, CC_NE, SLOW());
        load_ptr(c, RAX, O);
        mov_rm(c, RCX, SLOT_LO(K));
        mov_rm(c, RDX, RAX, (int32_t)offsetof(struct obj, flags));
        alu_ri(c, 4, RDX, OF_ARRAY_FAST | OF_EXOTIC | OF_FROZEN_ELEMS | OF_SEALED_ELEMS); alu_ri(c, 7, RDX, OF_ARRAY_FAST); jcc(c, CC_NE, SLOW());
        alu_rm(c, 0x3B, RCX, RAX, (int32_t)offsetof(struct obj, elen)); jcc(c, CC_AE, SLOW());
        mov64_rm(c, RAX, RAX, (int32_t)offsetof(struct obj, elems));
        lea_x(c, RAX, RAX, RCX, 0);                                      // &elems[i]
        mov64_ri(c, RDX, JV_HOLE);
        cmp64_rm(c, RDX, RAX, 0); jcc(c, CC_E, SLOW());                  // a hole
        mov64_rm(c, RCX, SLOT_LO(V)); mov64_mr(c, RAX, 0, RCX);
        // bisect: PUT_ELEM barrier off
        // sub64_ri(c, RAX, (int32_t)offsetof(struct valarr, v));
        // wb_emit(c, V);
        CPY(ST(O), ST(V));
        jmp(c, NEXT_L);
        bind(c, hl);
        call_op_helper(c, ord, d, (const void*)jit_h_putelem, d - 3, 0);
        slowl = 0;
        break;
    }
    case OP_DEFINE_FIELD: {             // [obj, v] -> [obj]
        uint32_t ici = rd16(ip + 5);
        if (!t->ic || ici >= t->nic) goto generic;
        call_ic_helper(c, (const void*)jit_ic_define, ici, d - 2);
        test_rr(c, RAX, RAX); jcc(c, CC_E, SLOW());
        break;
    }
    case OP_GET_GLOBAL: {
        uint32_t ici = rd16(ip + 5);
        { extern unsigned gl_site[3];   // TEMP probe
          if (!t->ic || ici >= t->nic) gl_site[0]++;
          else { struct ic* ww = t->ic + (size_t)ici * IC_WAYS; if (!ww->holder || !ww->shape) gl_site[1]++; else gl_site[2]++; } }
        if (!t->ic || ici >= t->nic) goto generic;
        // inline the IC hit (same logic as ic_global_get): the helper runs only on a miss —
        // the challenge code loads globals in every loop iteration. Unfilled sites inline too:
        // the miss path fills the entry, so the guards hit from the second execution on.
        struct ic* w = t->ic + (size_t)ici * IC_WAYS;
        uint32_t slow = SLOW();
        uint32_t gm[7];                                                     // per-guard miss blocks
        for (int gi = 0; gi < 7; gi++) gm[gi] = new_label(c);
        uint32_t lexl = new_label(c), hdone = new_label(c), store_l = new_label(c), gfill = new_label(c);
        mov64_ri(c, RAX, (uint64_t)(uintptr_t)w);
        mov64_rm(c, RCX, RAX, offsetof(struct ic, holder));                 // RCX = h
        test_rr(c, RCX, RCX); jcc(c, CC_E, gm[0]);
        mov64_rm(c, RDX, RCX, offsetof(struct obj, shape));                 // h->shape
        cmp64_rm(c, RDX, RAX, offsetof(struct ic, shape)); jcc(c, CC_NE, gm[1]);
        mov64_rm(c, RDX, RJ, J_OFF(global_lex));
        shift64_i(c, 4, RDX, 16); shift64_i(c, 7, RDX, 16);                 // L = jv_obj(global_lex)
        cmp64_rr(c, RCX, RDX); jcc(c, CC_E, lexl);
        // h = the global object: the lexical binding count must still match e->aux
        mov64_rm(c, R8, RDX, offsetof(struct obj, shape));                  // L->shape
        mov_rm(c, R9, R8, offsetof(struct shape, nprops));
        alu_rm(c, 0x3B, R9, RAX, offsetof(struct ic, aux)); jcc(c, CC_NE, gm[3]);
        mov64_rm(c, RDX, RCX, offsetof(struct obj, shape));                 // s = h->shape
        mov_rm(c, R10, RAX, offsetof(struct ic, slot));
        alu_rm(c, 0x3B, R10, RDX, offsetof(struct shape, nprops)); jcc(c, CC_AE, gm[4]);
        shift64_i(c, 4, R10, 1);                                            // slot * 2 (lea_x scales by 8 -> slot * sizeof(struct prop))
        mov64_rm(c, R8, RDX, offsetof(struct shape, props));
        lea_x(c, R8, R8, R10, 0);                                           // &props[slot]
        mov64_rm(c, R11, R8, 0);
        cmp64_rm(c, R11, RAX, offsetof(struct ic, key)); jcc(c, CC_NE, gm[5]);
        test_mi(c, R8, (int32_t)offsetof(struct prop, attrs), PA_ACCESSOR); jcc(c, CC_NE, gm[6]);
        mov64_rm(c, R11, RCX, offsetof(struct obj, slots));                 // h->slots (jv*)
        shift64_i(c, 5, R10, 1);                                            // slot (lea_x scales by 8 -> slot * sizeof(jv))
        lea_x(c, R11, R11, R10, 0);
        mov64_rm(c, R9, R11, 0);                                            // v
        jmp(c, store_l);
        // h = the lexical environment: no attrs check, hole check instead
        bind(c, lexl);
        mov64_rm(c, R8, RDX, offsetof(struct obj, shape));                  // s = L->shape (RDX = L)
        mov_rm(c, R10, RAX, offsetof(struct ic, slot));
        alu_rm(c, 0x3B, R10, R8, offsetof(struct shape, nprops)); jcc(c, CC_AE, gm[4]);
        shift64_i(c, 4, R10, 1);
        mov64_rm(c, R11, R8, offsetof(struct shape, props));
        lea_x(c, R11, R11, R10, 0);
        mov64_rm(c, R9, R11, 0);
        cmp64_rm(c, R9, RAX, offsetof(struct ic, key)); jcc(c, CC_NE, gm[5]);
        mov64_rm(c, R11, RDX, offsetof(struct obj, slots));                 // L->slots
        shift64_i(c, 5, R10, 1);
        lea_x(c, R11, R11, R10, 0);
        mov64_rm(c, R9, R11, 0);                                            // v
        mov64_ri(c, R8, (uint64_t)JV_HOLE);
        cmp64_rr(c, R9, R8); jcc(c, CC_E, gm[2]);
        bind(c, store_l);
        { extern unsigned long long gl_rip_hits;                            // TEMP probe: inline-hit counter
          mov64_ri(c, RSI, (uint64_t)(uintptr_t)&gl_rip_hits);
          alu_mi(c, 0, RSI, 0, 1); }
        mov64_mr(c, RBX, (int32_t)(8 * (c->nl + (uint32_t)d)), R9);
        jmp(c, hdone);
        {   // miss: bump the counter, then the fill+load helper (the value lands in the slot; the
            // guards hit from the next execution on); it returns 0 only where vm_step must run
            extern unsigned long long gl_gmiss[8];
            for (int gi = 0; gi < 7; gi++) {
                bind(c, gm[gi]);
                mov64_ri(c, RSI, (uint64_t)(uintptr_t)&gl_gmiss[gi]);
                alu_mi(c, 0, RSI, 0, 1);
                jmp(c, gfill);
            }
            bind(c, gfill);
            mov64_rr(c, RDI, RJ);
            mov64_ri(c, RSI, (uint64_t)(uintptr_t)t);
            mov_ri(c, RDX, ici);
            mov_ri(c, RCX, rd32(ip + 1));                                   // the name's const index
            lea(c, R8, RBX, (int32_t)(8 * (c->nl + (uint32_t)d)));          // the result slot
            call_c(c, (const void*)jit_gl_get_fill);
            test_rr(c, RAX, RAX); jcc(c, CC_E, slow);
            jmp(c, NEXT_L);
        }
        bind(c, hdone);
        break;
    }
    case OP_PUT_GLOBAL: case OP_PUT_GLOBAL_STRICT: {
        uint32_t ici = rd16(ip + 5);
        if (!t->ic || ici >= t->nic) goto generic;
        mov64_rr(c, RDI, RJ);
        mov64_ri(c, RSI, (uint64_t)(uintptr_t)t);
        mov_ri(c, RDX, ici);
        mov_ri(c, RCX, rd32(ip + 1));                                       // the name's const index
        lea(c, R8, RBX, (int32_t)(8 * (c->nl + (uint32_t)(d - 1))));        // the value slot
        call_c(c, (const void*)jit_gl_put_fill);
        test_rr(c, RAX, RAX); jcc(c, CC_E, SLOW());
        break;
    }
    case OP_CALL: case OP_CALL_METHOD: case OP_NEW: {
        int argc = rd16(ip + 1);
        int base = d - argc - 2;                                         // the callee's slot: [fn, this, args...] -> [result]
        set_frame_pc(c, t->code + c->an.ord_pc[ord] + 3);
        set_frame_sp(c, d);
        mov64_rr(c, RDI, RJ);
        mov64_rr(c, RSI, RF);
        lea(c, RDX, RBX, (int32_t)(8 * (c->nl + (uint32_t)(d - argc))));
        mov_ri(c, RCX, (uint32_t)argc);
        if (op != OP_NEW) {
#if !(defined(KERNEL) && KERNEL)
            { static int nodir = -1; if (nodir < 0) nodir = getenv("OJS_NO_DIRECT") != 0; if (nodir >= 0) ojs_jit_direct = !nodir; }   // host-only OJS_NO_DIRECT A/B road (read once, before the first direct emission)
#endif
            if (ojs_jit_direct) { gen_call_fast(c, ord, d, argc, base); break; }
            call_c(c, (const void*)jit_call);                             // the C roads (nojitdirect / OJS_NO_DIRECT)
        } else {
            call_c(c, (const void*)jit_new);
        }
        mov64_ri(c, RCX, JV_EXC);
        cmp64_rr(c, RAX, RCX); jcc(c, CC_E, c->L_exc);
        store_slot(c, ST(base), RAX);
        break;
    }
    case OP_FRAME_THIS: case OP_NEW_TARGET: {
        int32_t off = op == OP_FRAME_THIS ? F_OFF(this_v) : F_OFF(new_target);
        mov64_rm(c, RCX, RF, off); mov64_mr(c, SLOT_LO(d), RCX);
        break;
    }
    case OP_RETURN:
        load_slot(c, RAX, ST(d - 1));
        jmp(c, c->L_epi);
        break;
    case OP_RETURN_UNDEF:
        mov64_ri(c, RAX, JV_UNDEFINED);
        jmp(c, c->L_epi);
        break;
    case OP_WITH_GET: case OP_WITH_TYPEOF: case OP_WITH_CALL_THIS: case OP_WITH_DELETE:
    case OP_WITH_PUT: case OP_WITH_REF: case OP_WITH_LOAD: case OP_WITH_SET: {
        // with-chain lookup: the walk decides at run time whether to take the AW jump; run exactly this
        // one instruction in the interpreter (vm_step) and continue wherever it says (a jump target has
        // its own native entry — the analysis seeded every reachable instruction)
        set_frame_pc(c, t->code + c->an.ord_pc[ord]);
        set_frame_sp(c, d);
        mov64_rr(c, RDI, RJ);
        mov64_rr(c, RSI, RF);
        lea_rip(c, RDX, ord + 1);
        mov64_ri(c, RCX, (uint64_t)(uintptr_t)(t->code + c->an.ord_pc[ord + 1]));
        lea(c, R8, RSP, 0);
        mov_ri(c, R9, 0);
        call_c(c, (const void*)jit_step);
        test64_rr(c, RAX, RAX);
        jcc(c, CC_E, c->L_exc);
        jmp_r(c, RAX);
        break;
    }
    default: generic:
#ifndef KERNEL
        { static int first = 1;
          if (first) { first = 0; fprintf(stderr, "[jitdbg] stepped op %s\n", op_name(op)); }
          else if (op == OP_LT || op == OP_BITNOT || op == OP_GE || op == OP_LE || op == OP_GT) fprintf(stderr, "[jitdbg] stepped op %s\n", op_name(op)); }
#endif
        c->nnative--; c->nstepped++;
        gen_step(c, ord, d);
        break;
    }
    if (c->fail) return;
#undef SLOW
#undef NEXT_L
}


static int jit_compile_(ojs* J, struct ftempl* t);
int jit_compile(ojs* J, struct ftempl* t) {
#if !defined(__x86_64__)
    (void)J; (void)t; return -1;        // the emitter is x86-64 only (the 32-bit Windows port runs the interpreter)
#endif
#if !(defined(KERNEL) && KERNEL)
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int r = jit_compile_(J, t);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    jit_ms += (t1.tv_sec - t0.tv_sec) * 1000.0 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
    return r;
#else
    return jit_compile_(J, t);
#endif
}
static int jit_compile_(ojs* J, struct ftempl* t) {
    if (t->jit) return 0;
    if (t->flags & TF_LAZY) return -1;   // stubs fill on first call before any code runs
    if (t->flags & (TF_GENERATOR | TF_ASYNC | TF_SCRIPT | TF_MODULE | TF_EVAL | TF_DEFAULT_CTOR)) return -1;
    struct cg c;
    memset(&c, 0, sizeof c);
    c.J = J;
    c.t = t;
    c.nl = t->nlocals;
    if (!t->ic && t->nic) ic_entry(J, t, 0);        // the compiled code addresses the cache entries directly
    if (jan_run(t, &c.an) < 0) {
        ojs_jit_stats.rejected++;
#if defined(KERNEL) && KERNEL
        if (ojs_kernel_probe_on()) {   // TEMP probe: name the refusal (the challenge's 2 MB script has functions the JIT won't take)
            extern int serial_printf(const char* fmt, ...);
            char nm[32]; uint32_t ln = t->name ? str_len(t->name) : 0, k = 0;
            for (; k < ln && k < sizeof nm - 1; k++) nm[k] = (char)str_at(t->name, (int)k);
            nm[k] = 0;
            serial_printf("[jitrefuse] jan name=%s code_len=%u nlocals=%u nparams=%u flags=%x hot=%u nupvals=%u nexc=%u nic=%u\n",
                          nm, t->code_len, t->nlocals, t->nparams, t->flags, t->hot, t->nupvals, t->nexc, t->nic);
        }
#endif
        return -1;
    }
    if (c.an.maxdepth + 4 > (int32_t)t->stack_size) {
        // jit_fix_stack (birth) already grew stack_size to the analysis reach; landing here means the
        // birth analysis was skipped or failed (transient oom), so growing it now would under-size
        // frames that are already live (jit_osr / the vm_run native entry reuse the frame's block).
        jan_free(&c.an); c.an.ni = 0;
        ojs_jit_stats.rejected++;
#if defined(KERNEL) && KERNEL
        if (ojs_kernel_probe_on()) {   // TEMP probe: name the refusal (the challenge's 2 MB script has functions the JIT won't take)
            extern int serial_printf(const char* fmt, ...);
            char nm[32]; uint32_t ln = t->name ? str_len(t->name) : 0, k = 0;
            for (; k < ln && k < sizeof nm - 1; k++) nm[k] = (char)str_at(t->name, (int)k);
            nm[k] = 0;
            serial_printf("[jitrefuse] jan why=late-depth name=%s code_len=%u reach=%d stack=%u at pc=%u op=%s from pc=%u op=%s kind=%u\n",
                          nm, t->code_len, c.an.maxdepth, t->stack_size, c.an.maxpc, op_name(t->code[c.an.maxpc]),
                          c.an.maxfrom, op_name(t->code[c.an.maxfrom]), c.an.maxkind);
        }
#endif
        return -1;
    }
    uint32_t ni = c.an.ni;
    int ok = 0;
    // labels 0..ni = instruction starts (ni = end of code), then auxiliary ones
    for (uint32_t i = 0; i <= ni + 3; i++) new_label(&c);
    c.L_epi = ni + 1;
    c.L_fin = ni + 2;
    c.L_exc = ni + 3;
    c.skind = (uint8_t*)ojs_dbg_malloc(ni + 1, "c.skind");
    c.stub = (uint32_t*)ojs_dbg_malloc((ni + 1) * sizeof(uint32_t), "c.stub");
    c.stub_list = (uint32_t*)ojs_dbg_malloc((ni + 1) * sizeof(uint32_t), "c.stub_list");
    if (c.fail || !c.stub || !c.stub_list || !c.skind) goto out;
    memset(c.stub, 0, (ni + 1) * sizeof(uint32_t));
    memset(c.skind, 0, ni + 1);

    // prologue, entered as jv entry(J = rdi, f = rsi, target = rdx): saves what the compiled code keeps in callee-saved registers. On entry
    // rsp = 8 mod 16; five pushes and 32 bytes make it 0. R14 is saved because gen_call_fast keeps
    // the call result in it (and returns without restoring): the C callers keep live pointers in R14
    // across a compiled call - not saving it was the root of the wild-write family (block pointers
    // arrived as jv values, blocks were freed through them, registry nodes were overwritten).
    push64(&c, RBP); mov64_rr(&c, RBP, RSP);
    push64(&c, RBX); push64(&c, R12); push64(&c, R13); push64(&c, R14);
    { em8(&c, 0x48); em8(&c, 0x81); em8(&c, 0xEC); em32(&c, 32); }       // sub rsp, 32
#if defined(KERNEL) && KERNEL
    {   // TEMP probe: one line per boot proves the fixed prologue is what actually runs
        static int jpro_once;
        if (!jpro_once) { jpro_once = 1; extern int serial_printf(const char* fmt, ...); serial_printf("[jpro] prologue saves r14\n"); }
    }
#endif
    mov64_rr(&c, RJ, RDI);
    mov64_rr(&c, RF, RSI);
    mov64_rm(&c, RBX, RF, F_OFF(locals));
    jmp_r(&c, RDX);

    for (uint32_t o = 0; o < ni; o++) {
        bind(&c, o);
        if (c.an.depth[o] < 0) { em8(&c, 0x0F); em8(&c, 0x0B); continue; }          // ud2: never reached
        gen_ins(&c, o, c.an.depth[o]);
        if (c.fail) goto out;
    }
    bind(&c, ni);
    em8(&c, 0x0F); em8(&c, 0x0B);       // falling off the end cannot happen (the analysis checked)

    // the step stubs
    for (uint32_t i = 0; i < c.nstub; i++) {
        uint32_t o = c.stub_list[i];
        int dd = c.an.depth[o];
        bind(&c, c.stub[o]);
        if (c.skind[o] == 1) {          // GET_FIELD: the cache through C, then the generic lookup
            call_op_helper(&c, o, dd, (const void*)jit_h_getfield, dd - 1, t->code[c.an.ord_pc[o]] == OP_GET_FIELD_KEEP);
            jmp(&c, o + 1);
            continue;
        } else if (c.skind[o] == 2) {   // PUT_FIELD
            call_op_helper(&c, o, dd, (const void*)jit_h_putfield, dd - 2, 0);
            jmp(&c, o + 1);
            continue;
        }
        gen_step(&c, o, dd);
    }
    // a callee threw: unwind from f->pc (set by the call)
    bind(&c, c.L_exc);
    mov64_rr(&c, RDI, RJ);
    mov64_rr(&c, RSI, RF);
    mov_ri(&c, RDX, 0);
    mov_ri(&c, RCX, 0);
    lea(&c, R8, RSP, 0);
    mov_ri(&c, R9, 1);
    call_c(&c, (const void*)jit_step);
    test64_rr(&c, RAX, RAX);
    jcc(&c, CC_E, c.L_fin);
    jmp_r(&c, RAX);
    // function exit: the result of a step is at [rsp]
    bind(&c, c.L_fin);
    mov64_rm(&c, RAX, RSP, 0);
    bind(&c, c.L_epi);
    { em8(&c, 0x48); em8(&c, 0x81); em8(&c, 0xC4); em32(&c, 32); }       // add rsp, 32
    pop64(&c, R14); pop64(&c, R13); pop64(&c, R12); pop64(&c, RBX); pop64(&c, RBP);
    ret(&c);
    if (c.fail) goto out;

    // place it
    {
        size_t size = c.n;
        struct jpool* pool = 0;
        uint8_t* mem = (uint8_t*)code_alloc(size, &pool);
        if (!mem) goto out;
        memcpy(mem, c.b, size);
        for (uint32_t i = 0; i < c.nrel; i++) {
            uint32_t tgt = c.lab[c.rel[i].lab];
            if (tgt == ~0u) { code_release(pool); goto out; }
            uint32_t v = tgt - (c.rel[i].pos + 4);
            memcpy(mem + c.rel[i].pos, &v, 4);
        }
        struct jitcode* jc = (struct jitcode*)ojs_sys_malloc(sizeof *jc);
        uint32_t nmap = 0;
        for (uint32_t o = 0; o < ni; o++) if (c.an.depth[o] >= 0) nmap++;
        uint32_t* pcs = (uint32_t*)ojs_sys_malloc((nmap + 1) * sizeof(uint32_t));
        void** addr = (void**)ojs_sys_malloc((nmap + 1) * sizeof(void*));
        if (!jc || !pcs || !addr) { ojs_sys_free(jc); ojs_sys_free(pcs); ojs_sys_free(addr); code_release(pool); goto out; }
        uint32_t k = 0;
        for (uint32_t o = 0; o < ni; o++) if (c.an.depth[o] >= 0) { pcs[k] = c.an.ord_pc[o]; addr[k] = mem + c.lab[o]; k++; }
        jc->mem = mem; jc->pool = pool; jc->size = size; jc->entry = mem; jc->start = mem + c.lab[0];
        jc->n = nmap; jc->pcs = pcs; jc->addr = addr;
        t->jit = jc;
#if defined(KERNEL) && KERNEL
        if (ojs_kernel_probe_on()) {   // TEMP probe: the only t->jit write site (a second assignment for one t = the old jitcode leaked; two t's on one jc = double free later)
            extern int serial_printf(const char* fmt, ...);
            serial_printf("[jitset] t=%p c=%p pool=%p\n", (void*)t, (void*)jc, (void*)pool);
        }
#endif
        t->h.gcflags |= GCF_FINAL;
        jit_reg_add(jc, t, J);   // TEMP probe: stall-sampler registry
        ojs_jit_stats.compiled++;
        ojs_jit_stats.code_bytes += size;
        ojs_jit_stats.instructions += ni;
        ojs_jit_stats.native += c.nnative;
        ojs_jit_stats.stepped += c.nstepped;
#if !(defined(KERNEL) && KERNEL)
        { const char* dump = getenv("OJS_JIT_DUMP");
          if (dump && *dump) { FILE* fp = fopen(dump, "ab"); if (fp) { fwrite(mem, 1, size, fp); fclose(fp); } } }
#endif
        ok = 1;
    }
out:
    ojs_dbg_free(c.b); ojs_dbg_free(c.lab); ojs_dbg_free(c.rel);
    ojs_dbg_free(c.stub); ojs_dbg_free(c.stub_list); ojs_dbg_free(c.skind);
    jan_free(&c.an);
    if (!ok) {
        ojs_jit_stats.rejected++;
#if defined(KERNEL) && KERNEL
        if (ojs_kernel_probe_on()) {   // TEMP probe: emission failure (c.fail carries no reason; the shape narrows it)
            extern int serial_printf(const char* fmt, ...);
            char nm[32]; uint32_t ln = t->name ? str_len(t->name) : 0, k = 0;
            for (; k < ln && k < sizeof nm - 1; k++) nm[k] = (char)str_at(t->name, (int)k);
            nm[k] = 0;
            serial_printf("[jitrefuse] emit name=%s code_len=%u nlocals=%u ops=%u\n", nm, t->code_len, t->nlocals, ni);
        }
#endif
        return -1;
    }
    return 0;
}

// ---------------------------------------------------------------- run time

static int jit_hot(ojs* J, struct ftempl* t) {
    if (t->jit_bad) return 0;
    if (ojs_jit_mode < 2 && ++t->hot < ojs_jit_threshold) return 0;
    if (jit_compile(J, t) < 0) { t->jit_bad = 1; return 0; }
    return t->jit != 0;
}

// a loop back-edge in the interpreter: compile the function once it is hot and carry on in native code from the loop head. 1: the function ran
// to its end there (*res is its result)
static int jit_osr(ojs* J, struct ojs_frame* f, struct ftempl* t, uint8_t* pc, jv* res) {
    if (!t->jit) {
        if (f->resume_mode || (t->flags & (TF_GENERATOR | TF_ASYNC))) return 0;
        if (ojs_jit_mode < 2 && ++t->hot < ojs_jit_threshold) return 0;
        if (jit_compile(J, t) < 0) { t->jit_bad = 1; return 0; }
    }
    void* a = jit_native_at(t->jit, (uint32_t)(pc - t->code));
    if (!a) return 0;
    *res = jit_exec(J, f, a);
    return 1;
}

static jv jit_exec(ojs* J, struct ojs_frame* f, void* target) {
    return ((jv (*)(ojs*, struct ojs_frame*, void*))f->t->jit->entry)(J, f, target);
}

// a whole activation of a compiled function (what vm_run does around the loop)
static jv jit_run_frame(ojs* J, struct ojs_frame* f) {
    struct ojs_frame* saved = J->frame;
    f->prev = saved;
    J->frame = f;
    jv r = jit_exec(J, f, f->t->jit->start);
    if (f->open) close_upvals(J, f, f->locals);
    J->frame = saved;
    return r;
}

// Compiled code asks for one instruction to be run by the interpreter (mode 1: unwind an exception first). Returns the native address to
// continue at, or 0 when the function is over (*res = its result, JV_EXC for an exception nobody catches).
unsigned long long step_count[256];          // dynamic count of interpreter-stepped instructions (kernel: reported via the 30 s [jit30s] line)
unsigned long long jit_thrown;               // TEMP probe: JIT->interpreter exception unwinds (mode 1)
#if !(defined(KERNEL) && KERNEL)
static unsigned long long tagdbg_n;
#endif
void* jit_step(ojs* J, struct ojs_frame* f, void* resume, const uint8_t* resume_pc, jv* res, int mode) {
    if (!mode) step_count[*f->pc]++; else { step_count[0]++; jit_thrown++; }
#if !(defined(KERNEL) && KERNEL)
    {   // TEMP probe: sample which templates step and at what opcode
        static unsigned long long stepdbg_n;
        static const struct ftempl* last_t; static const char* last_nm = 0; static unsigned opx_last;
        if (f->t != last_t || opx_last != (unsigned)*f->pc) {
            last_t = f->t; opx_last = (unsigned)*f->pc;
            char nm[64]; size_t k = 0;
            while (last_t->name && k < str_len(last_t->name) && k < sizeof nm - 1) nm[k] = (char)str_at(last_t->name, k++);
            nm[k] = 0; last_nm = ojs_sys_malloc(k + 1); if (last_nm) strcpy(last_nm, nm);   // leak, probe only
        }
        if (++stepdbg_n % 1000000 == 0)
            fprintf(stderr, "[stepdbg] n=%llu t=%p %s op=%s\n", stepdbg_n, (const void*)last_t, last_nm ? last_nm : "?", op_name(opx_last));
    }
#endif
#if !(defined(KERNEL) && KERNEL)
    { unsigned opx = *f->pc;
      int is_un = (opx == OP_BITNOT || opx == OP_NEG || opx == OP_NOT || opx == OP_TO_NUMERIC || opx == OP_PLUS);
      if (opx == OP_LT || opx == OP_LE || opx == OP_GE || opx == OP_GT || opx == OP_EQ || opx == OP_NE || opx == OP_GET_ELEM || is_un) {
          if (tagdbg_n++ % 200000 == 0) {
              jv a = f->sp[-2], b = f->sp[-1];
              fprintf(stderr, "[jitstep] op=%s a=%016llx b=%016llx\n", op_name(opx), (unsigned long long)a, (unsigned long long)b);
          }
      }
    }
#endif
    int r = vm_step(J, f, res, mode);
    if (r) return 0;
    if (f->pc == resume_pc) return resume;
    void* a = jit_native_at(f->t->jit, (uint32_t)(f->pc - f->t->code));
    if (a) return a;
    throw_error(J, NE_TYPE, "internal: no compiled code at pc %d", (int)(f->pc - f->t->code));
    *res = JV_EXC;
    return 0;
}

#if !(defined(KERNEL) && KERNEL)
void jit_reg_dump(void) {                       // TEMP probe: which functions are compiled
    for (struct jreg* r = jit_reg_head; r; r = r->next) fprintf(stderr, "[jitreg] %s code=%u\n", r->name, (unsigned)r->c->n);
}
__attribute__((destructor)) static void jit_stats_dump(void) {
    if (!getenv("OJS_JIT_STATS")) return;
    { unsigned long long tot = 0; for (int i = 0; i < 256; i++) tot += step_count[i];
      fprintf(stderr, "[jit] %llu steps through the interpreter\n", tot);
      for (int r = 0; r < 25; r++) { int b = -1; for (int i = 0; i < 256; i++) if (step_count[i] && (b < 0 || step_count[i] > step_count[b])) b = i;
        if (b < 0) break; fprintf(stderr, "[jit]   %-18s %llu\n", b == 0 ? "(call exception)" : op_name(b), step_count[b]); step_count[b] = 0; } }
    { extern unsigned gl_miss[6];   // TEMP probe (vm_helpers.c)
      extern unsigned gl_site[3];
      jit_reg_dump();
      fprintf(stderr, "[jit] glmiss noic=%u noshape=%u lexkey=%u hole=%u auxchg=%u keyacc=%u | sites noic=%u nofill=%u inlined=%u rip=%llu\n",
              gl_miss[0], gl_miss[1], gl_miss[2], gl_miss[3], gl_miss[4], gl_miss[5], gl_site[0], gl_site[1], gl_site[2], gl_rip_hits);
      { extern unsigned long long gl_gmiss[8]; fprintf(stderr, "[jit] ggmiss holder=%lu shape=%lu lex=%lu aux=%lu range=%lu key=%lu acc=%lu x=%lu\n", gl_gmiss[0], gl_gmiss[1], gl_gmiss[2], gl_gmiss[3], gl_gmiss[4], gl_gmiss[5], gl_gmiss[6], gl_gmiss[7]); } }
    fprintf(stderr, "[jit] compiled %u in %.0f ms, rejected %u, %llu bytes of code, %llu instructions (%llu native, %llu via the interpreter)\n",
            ojs_jit_stats.compiled, jit_ms, ojs_jit_stats.rejected, (unsigned long long)ojs_jit_stats.code_bytes,
            (unsigned long long)ojs_jit_stats.instructions, (unsigned long long)ojs_jit_stats.native, (unsigned long long)ojs_jit_stats.stepped);
}
#endif

#ifdef OJS_JIT_CHECK
// test builds: every instruction the interpreter executes is compared with the statically computed stack depth of the analysis
static struct { struct ftempl* t; struct jan an; int ok; } chk_cache[8192];
static unsigned chk_n;
static void jit_check_depth(struct ftempl* t, uint32_t pc_off, int depth) {
    static unsigned last;
    unsigned i = last;
    if (i >= chk_n || chk_cache[i].t != t) for (i = 0; i < chk_n; i++) if (chk_cache[i].t == t) break;
    last = i;
    if (i == chk_n) {
        if (chk_n == sizeof chk_cache / sizeof chk_cache[0]) return;
        chk_cache[i].t = t;
        chk_cache[i].ok = jan_run(t, &chk_cache[i].an) == 0;
        chk_n++;
    }
    if (!chk_cache[i].ok) return;
    struct jan* a = &chk_cache[i].an;
    uint32_t o = pc_off <= a->ord_pc[a->ni] ? a->pc_ord[pc_off] : ~0u;      // (the length of the code when it was analysed)
    if (o == ~0u || a->depth[o] != depth) {           // (a collected template's address may have been reused: analyse again before believing it)
        jan_free(a);
        chk_cache[i].ok = jan_run(t, a) == 0;
        if (!chk_cache[i].ok) return;
        o = a->pc_ord[pc_off];
    }
    if (o == ~0u) { fprintf(stderr, "[jit-check] pc %u is not an instruction start\n", pc_off); abort(); }
    if (a->depth[o] != depth) {
        fprintf(stderr, "[jit-check] %s at pc %u: interpreter depth %d, analysis %d\n", op_name(t->code[pc_off]), pc_off, depth, a->depth[o]);
        abort();
    }
}
#endif

// shell command `jit`: the mode and what has been compiled
void ojs_jit_set_mode(int m) { ojs_jit_mode = m; }
extern unsigned long long step_count[256];
void ojs_jit_report(char* buf, int cap) {
    int rc = 0;
    for (struct jreg* r = jit_reg_head; r; r = r->next) rc++;   // TEMP probe: live registry entries
    ojs_snprintf(buf, cap, "JIT %s: %u functions compiled (%u refused), %u KB of code, %u instructions, %u translated, %u run by the interpreter; threshold %u; reg=%d",
                 ojs_jit_mode == 0 ? "off" : ojs_jit_mode == 1 ? "on" : "eager", ojs_jit_stats.compiled, ojs_jit_stats.rejected,
                 (unsigned)(ojs_jit_stats.code_bytes >> 10), (unsigned)ojs_jit_stats.instructions, (unsigned)ojs_jit_stats.native,
                 (unsigned)ojs_jit_stats.stepped, ojs_jit_threshold, rc);
}
void ojs_jit_top_stepped(char* buf, int cap) {          // TEMP kernel probe: the opcodes that burn interpreter time
    unsigned long long tot = 0;
    int b = -1, b2 = -1, b3 = -1;
    for (int i = 0; i < 256; i++) {
        tot += step_count[i];
        if (!step_count[i]) continue;
        if (b < 0 || step_count[i] > step_count[b]) { b3 = b2; b2 = b; b = i; }
        else if (b2 < 0 || step_count[i] > step_count[b2]) { b3 = b2; b2 = i; }
        else if (b3 < 0 || step_count[i] > step_count[b3]) b3 = i;
    }
    const char* names[3]; unsigned long long vals[3];
    const char* nm[3] = { b < 0 ? "-" : (b == 0 ? "(exc)" : op_name(b)), b2 < 0 ? "-" : (b2 == 0 ? "(exc)" : op_name(b2)), b3 < 0 ? "-" : (b3 == 0 ? "(exc)" : op_name(b3)) };
    {   // TEMP probe: JIT exception-unwind count since the last report
        extern unsigned long long jit_thrown;
        ojs_snprintf(buf + strlen(buf), cap - strlen(buf), " | jitThrows %llu", jit_thrown);
        jit_thrown = 0;
    }
    unsigned long long vl[3] = { b < 0 ? 0 : step_count[b], b2 < 0 ? 0 : step_count[b2], b3 < 0 ? 0 : step_count[b3] };
    ojs_snprintf(buf, cap, "steps %llu: %s %llu, %s %llu, %s %llu", tot, nm[0], vl[0], nm[1], vl[1], nm[2], vl[2]);
}
void ojs_jit_set_threshold(uint32_t n) { ojs_jit_threshold = n; }
