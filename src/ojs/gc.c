// gc.c — ojs heap: size-class pages + large objects, non-moving
// mark-sweep with a conservative C-stack scan.
//
// Small objects (<= 4096 bytes) live in 16 KB pages of one size class
// each; pages are carved from 1 MB chunks so they can be page aligned.
// A hash set of page numbers says which page addresses are ours, so the
// conservative scan can map any word to "the object containing it" in O(1). Large objects are sys-malloc'd and
// kept in an address-sorted table (binary search).
//
// Marking: roots (intrinsics, registered slots, VM stack, jobs, modules),
// then every word of the C stack between the current stack pointer and
// the entry's stack top (callee-saved registers are spilled first).
// Objects are traced precisely by type. Weak structures (atom table,
// WeakMap ephemerons, WeakRef targets, FinalizationRegistry cells) are
// processed after marking, then unmarked objects are swept onto per-class
// free lists (objects with GCF_FINAL get obj_finalize first).

#include "ojs_int.h"
#include "gc_int.h"
#include "vm.h"
#if !defined(KERNEL) || !KERNEL
#include <stdio.h>
#include <stdlib.h>
#endif

// the debug/opt-in knobs are env vars on the host; in the kernel they are off
// (the embedder flips the engine-level switches instead)
#if defined(KERNEL) && KERNEL
// TEMP probes (gcprobe boot flag): kernel-side gc_env_on answers 1 for every probe name once
// the boot flag is armed, except the known-broken opt-in switches.
static int kernel_gc_probe_on;
static inline int gc_env_on(const char* name) {
    // the kernel has no env: a one-time boot switch for a named probe (set by the
    // shell/desktop via ojs_kernel_gc_probe(1)) or a compiled-in default.
    // The generational nursery and the barrier/aging kill-switches stay EXCLUDED:
    // "minors alone corrupt plain churn workloads" (gc_alloc) - the probe flag must
    // not arm a path with a known unfixed interaction bug.
    if (kernel_gc_probe_on) {
        const char* n = name;
        if (n[0] == 'O' && n[1] == 'J' && n[2] == 'S' && n[3] == '_' && n[4] == 'G' && n[5] == 'C' && n[6] == '_') {
            const char* t = n + 7;
            if (t[0] == 'G' && t[1] == 'E' && t[2] == 'N' && !t[3]) return 0;       // OJS_GC_GEN
            if (t[0] == 'N' && t[1] == 'O') return 0;                              // NOBARRIER / NOAGE
        }
        return 1;
    }
    (void)name;
    return 0;
}
void ojs_kernel_gc_probe(int on) { kernel_gc_probe_on = on; }   // TEMP: arm the [gc] ftempl-sweep probe
int ojs_kernel_probe_on(void) { return kernel_gc_probe_on; }    // TEMP: jit.c logs and the SWEEPVERIFY gate on this
#else
static inline int gc_env_on(const char* name) { const char* g = getenv(name); return g && *g == '1'; }
#endif

#define PAGE_SHIFT 14   // 16 KB pages: a realm starts with one page per size class in use
#define PAGE_SIZE  (1u << PAGE_SHIFT)
#define CHUNK_PAGES 64   // 1 MB chunks
#define LARGE_MIN  4097u

static const uint16_t SIZE_CLASSES[] = {
    16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512,
    640, 768, 1024, 1280, 1536, 2048, 2560, 3072, 4096
};
#define NCLASSES ((int)(sizeof SIZE_CLASSES / sizeof SIZE_CLASSES[0]))

struct page {
    uint32_t objsize;
    uint32_t nobj;
    uint32_t nfree;
    uint16_t cls;
    uint16_t in_young;          // the page is in the heap's young list (holds at least one young object)
    struct page* next;          // all pages of this class
    struct page* anext;         // pages of this class with free objects (the allocation stack)
    struct page* ynext;         // pages of this class holding young objects (the minor GC walks these)
    struct gch* free;           // free list (linked through the object body)
    uint8_t* data;              // first object
};

struct chunk { struct chunk* next; void* raw; uintptr_t base; int nspare; };

struct large {
    uint8_t* p;                 // object start (the struct gch)
    size_t size;
    void* raw;
};

// The embedder may offer worker threads for marking (ojs_set_parallel); without it, or with one CPU, the collector marks alone.
static int (*par_ncpu_fn)(void);
void (*ojs_gc_report)(int parallel, double total_ms, double mark_ms, size_t live, size_t heap);   // optional: called after every collection
void (*ojs_par_run)(void (*fn)(void* ctx, int item, int is_main), void* ctx, int n);
void ojs_set_parallel(int (*ncpu)(void), void (*run)(void (*fn)(void*, int, int), void*, int)) { par_ncpu_fn = ncpu; ojs_par_run = run; }
static int ojs_par_ncpu(void) { return par_ncpu_fn ? par_ncpu_fn() : 1; }
static size_t par_min_heap = 24u << 20;   // below this a collection is too short to be worth waking the other CPUs
void ojs_set_parallel_min(size_t bytes) { par_min_heap = bytes; }
#define PAR_MIN_HEAP par_min_heap

void* (*gc_alt_stack_sp)(void);   // embedder hook: SP of a suspended engine stack (0 = none)
void* (*gc_alt_stack_top)(void);  // embedder hook: ceiling of that stack (0 = J->stack_top)
void* (*gc_cur_stack_top)(void);  // embedder hook: ceiling of the collector's own stack (0 = J->stack_top)
static uintptr_t g_scan_lo, g_scan_hi, g_scan_alt_lo, g_scan_alt_hi;   // TEMP kernel probe: the ranges mark_stack scanned

// A mark stack. The collector has one for the calling thread; parallel marking gives every worker its own (see par_worker).
struct marker {
    void** stack;
    int sp, cap;
    void* cur;                  // the object being traced (the GC verifier reports it as the holder of a bad mark)
    int overflow;               // a push failed (out of memory): the heap is rescanned for marked objects after the phase
    int par;                    // marking in parallel: mark bits are set atomically
    unsigned traced;            // objects traced (statistics)
    uint8_t pad[96];            // 128 bytes in all: workers update their own sp on every object, neighbours must not share its cache line
};


struct gc_heap {
    uintptr_t* owned;                    // open-addressing set of owned page numbers (0 = empty, 1 = deleted)
    uint32_t ownedsize, ownedused;       // table size (power of two); slots not empty, deleted ones included
    uintptr_t ownedlo, ownedhi;          // address range of every page ever owned: most stack words fail this test at once
    struct page* pages[NCLASSES];        // class -> page list
    struct page* avail[NCLASSES];        // class -> stack of pages with free objects (linked by anext)
    struct page* young[NCLASSES];        // class -> pages holding young objects (linked by ynext)
    struct chunk* chunks;
    struct page* spare;                  // carved, unused pages
    struct large* large;
    int nlarge, caplarge;
    struct gch** remset;                 // remembered old objects (generational: written since the last minor GC)
    int nrem, caprem;
    uint32_t minor_count;                // statistics
    struct marker m0;                    // the calling thread's mark stack
    int mark_overflow;
    size_t live_after_gc;
    size_t live_by_type[GT_COUNT];
    uint8_t size_to_class[(4096 / 8) + 1];
};

#define REMSET_MAX 65536   // beyond this a minor GC costs more than a major one: force the major instead

// ---------------------------------------------------------------- pages

static inline uint32_t page_hash(uintptr_t pn) { return (uint32_t)(((uint64_t)pn * 0x9E3779B97F4A7C15ull) >> 32); }

static inline int page_owned(struct gc_heap* H, uintptr_t addr) {
    if (addr < H->ownedlo || addr >= H->ownedhi) return 0;
    uintptr_t pn = addr >> PAGE_SHIFT;
    uint32_t mask = H->ownedsize - 1;
    for (uint32_t i = page_hash(pn) & mask;; i = (i + 1) & mask) {
        uintptr_t e = H->owned[i];
        if (e == pn) return 1;
        if (!e) return 0;
    }
}

static int page_table_grow(struct gc_heap* H) {
    uint32_t nsize = H->ownedsize ? H->ownedsize * 2 : 256;
    uintptr_t* t = (uintptr_t*)ojs_sys_malloc((size_t)nsize * sizeof(uintptr_t));
    if (!t) return -1;
    memset(t, 0, (size_t)nsize * sizeof(uintptr_t));
    uint32_t used = 0;
    for (uint32_t k = 0; k < H->ownedsize; k++) {
        uintptr_t e = H->owned[k];
        if (e < 2) continue;
        uint32_t i = page_hash(e) & (nsize - 1);
        while (t[i]) i = (i + 1) & (nsize - 1);
        t[i] = e;
        used++;
    }
    ojs_sys_free(H->owned);
    H->owned = t;
    H->ownedsize = nsize;
    H->ownedused = used;
    return 0;
}

// 0 on success. Page numbers are never 0 or 1: those would be the first 32 KB of the address space.
static int page_set_owned(struct gc_heap* H, uintptr_t addr, int on) {
    uintptr_t pn = addr >> PAGE_SHIFT;
    if (on) {
        if ((H->ownedused + 1) * 4 >= H->ownedsize * 3 && page_table_grow(H) < 0) return -1;
        uint32_t mask = H->ownedsize - 1;
        uint32_t i = page_hash(pn) & mask;
        while (H->owned[i] >= 2) i = (i + 1) & mask;
        if (!H->owned[i]) H->ownedused++;
        H->owned[i] = pn;
        if (!H->ownedlo || addr < H->ownedlo) H->ownedlo = addr;
        if (addr + PAGE_SIZE > H->ownedhi) H->ownedhi = addr + PAGE_SIZE;
        return 0;
    }
    if (!H->ownedsize) return 0;
    uint32_t mask = H->ownedsize - 1;
    for (uint32_t i = page_hash(pn) & mask;; i = (i + 1) & mask) {
        if (H->owned[i] == pn) { H->owned[i] = 1; return 0; }
        if (!H->owned[i]) return 0;
    }
}

#define CHUNK_BYTES ((size_t)CHUNK_PAGES * PAGE_SIZE + PAGE_SIZE)

void gc_collect(ojs* J);
void gc_collect_minor(ojs* J);

// the realm's memory limit applies to what is taken from the system: free slots
// and spare pages are always reusable
static int over_limit(ojs* J, size_t bytes) {
    if (J->mem_limit && J->heap_bytes + J->ext_bytes + bytes > J->mem_limit) return 1;
    return J->mem_guard && !J->mem_guard(bytes, J->mem_guard_ud);
}

static struct page* page_new(ojs* J, int cls) {
    struct gc_heap* H = J->heap;
    if (!H->spare) {
        size_t bytes = CHUNK_BYTES;
        if (over_limit(J, bytes)) return 0;
        void* raw = ojs_sys_malloc(bytes);
        if (!raw) return 0;
        struct chunk* c = (struct chunk*)ojs_sys_malloc(sizeof *c);
        if (!c) { ojs_sys_free(raw); return 0; }
        c->raw = raw;
        c->next = H->chunks;
        H->chunks = c;
        uintptr_t a = ((uintptr_t)raw + PAGE_SIZE - 1) & ~(uintptr_t)(PAGE_SIZE - 1);
        c->base = a;
        for (int i = 0; i < CHUNK_PAGES; i++) {
            struct page* p = (struct page*)(a + (uintptr_t)i * PAGE_SIZE);
            p->next = H->spare;
            H->spare = p;
        }
        J->heap_bytes += bytes;
    }
    struct page* p = H->spare;
    H->spare = p->next;
    uint32_t os = SIZE_CLASSES[cls];
    uintptr_t data = ((uintptr_t)p + sizeof(struct page) + 15) & ~(uintptr_t)15;
    p->objsize = os;
    p->data = (uint8_t*)data;
    p->nobj = (uint32_t)(((uintptr_t)p + PAGE_SIZE - data) / os);
    p->nfree = p->nobj;
    p->cls = (uint16_t)cls;
    // a fresh page must join the young list NOW: the minor sweep only visits pages in
    // H->young[cls], and a page that missed a sweep keeps its objects' mark bits - the next
    // minor GC then early-returns in gc_mark_ptr (already marked) and never traces them,
    // so their young children are swept while still referenced (seen as SWEEPVERIFY fires:
    // a marked valarr whose str child was unmarked)
    p->in_young = 1;
    p->ynext = H->young[cls];
    H->young[cls] = p;
    p->free = 0;
    // free list in address order (low addresses first: better locality)
    for (int i = (int)p->nobj - 1; i >= 0; i--) {
        struct gch* g = (struct gch*)(p->data + (size_t)i * os);
        g->type = GT_FREE;
        g->gcflags = 0;
        *(struct gch**)(g + 1) = p->free;
        p->free = g;
    }
    p->next = H->pages[cls];
    H->pages[cls] = p;
    p->anext = H->avail[cls];
    H->avail[cls] = p;
    if (page_set_owned(H, (uintptr_t)p, 1) < 0) {      // no room in the table: the stack scan could not find this page, so it must not be used
        H->pages[cls] = p->next;
        H->avail[cls] = p->anext;
        p->next = H->spare;
        H->spare = p;
        return 0;
    }
    return p;
}

// O(1): the class keeps a stack of the pages that still have free objects (rebuilt by the sweep). Scanning
// the page list for one made every allocation O(pages) once the older pages were full.
static void* alloc_small(ojs* J, int cls) {
    struct gc_heap* H = J->heap;
    struct page* p = H->avail[cls];
    if (!p) {
        p = page_new(J, cls);
        if (!p) return 0;
    }
    struct gch* g = p->free;
    p->free = *(struct gch**)(g + 1);
    p->nfree--;
    if (!p->free) H->avail[cls] = p->anext;      // exhausted: pop
    if (!p->in_young) {                          // the page now holds a young object: the minor GC must see it
        p->in_young = 1;
        p->ynext = H->young[cls];
        H->young[cls] = p;
    }
    return g;
}

// ---------------------------------------------------------------- large objects

static int large_find(struct gc_heap* H, uintptr_t addr) {   // index of block containing addr, -1
    int lo = 0, hi = H->nlarge - 1;
    while (lo <= hi) {
        int m = (lo + hi) >> 1;
        struct large* L = &H->large[m];
        if (addr < (uintptr_t)L->p) hi = m - 1;
        else if (addr > (uintptr_t)L->p + L->size) lo = m + 1;   // one-past-end counts as inside
        else return m;
    }
    return -1;
}

static void* alloc_large(ojs* J, size_t size) {
    struct gc_heap* H = J->heap;
    if (H->nlarge >= H->caplarge) {
        int nc = H->caplarge ? H->caplarge * 2 : 64;
        struct large* t = (struct large*)ojs_sys_realloc(H->large, (size_t)nc * sizeof *t);
        if (!t) return 0;
        H->large = t;
        H->caplarge = nc;
    }
    if (over_limit(J, size + 16)) return 0;
    void* raw = ojs_sys_malloc(size + 16);
    if (!raw) return 0;
    uint8_t* p = (uint8_t*)(((uintptr_t)raw + 15) & ~(uintptr_t)15);
    // insert sorted
    int lo = 0, hi = H->nlarge;
    while (lo < hi) { int m = (lo + hi) >> 1; if ((uintptr_t)H->large[m].p < (uintptr_t)p) lo = m + 1; else hi = m; }
    memmove(&H->large[lo + 1], &H->large[lo], (size_t)(H->nlarge - lo) * sizeof(struct large));
    H->large[lo].p = p;
    H->large[lo].size = size;
    H->large[lo].raw = raw;
    H->nlarge++;
    J->heap_bytes += size + 16;
    return p;
}

// ---------------------------------------------------------------- allocation

void gc_init(ojs* J) {
    struct gc_heap* H = (struct gc_heap*)ojs_sys_malloc(sizeof *H);
    if (!H) return;
    memset(H, 0, sizeof *H);
    int c = 0;
    for (int s = 0; s <= 4096 / 8; s++) {
        while (SIZE_CLASSES[c] < s * 8) c++;
        H->size_to_class[s] = (uint8_t)c;
    }
    J->heap = H;
    J->gc_threshold = 8u << 20;
    J->mk = &H->m0;
}

size_t gc_size(const void* p) {
    // only used for objects we allocated: small objects know their page
    uintptr_t a = (uintptr_t)p;
    struct page* pg = (struct page*)(a & ~(uintptr_t)(PAGE_SIZE - 1));
    return pg->objsize;   // callers never ask this of large objects (see gc_size_of)
}

size_t gc_size_of(ojs* J, const void* p) {
    struct gc_heap* H = J->heap;
    if (page_owned(H, (uintptr_t)p)) return gc_size(p);
    int i = large_find(H, (uintptr_t)p);
    return i >= 0 ? H->large[i].size : 0;
}

// ArrayBuffer storage lives outside the GC heap but counts against the limit,
// and drives collections like any allocation (dead buffers are only freed by one)
void* gc_ext_alloc(ojs* J, size_t n) {
    if (!n) n = 1;
    J->bytes_since_gc += n;
    for (int tries = 0;; tries++) {
        if (!over_limit(J, n)) {
            void* p = ojs_sys_malloc(n);
            if (p) { J->ext_bytes += n; memset(p, 0, n); return p; }
        }
        if (tries || J->gc_disabled || J->in_gc || !J->stack_top) return 0;
        gc_collect(J);
    }
}

void gc_ext_free(ojs* J, void* p, size_t n) {
    if (!p) return;
    if (!n) n = 1;
    ojs_sys_free(p);
    J->ext_bytes = J->ext_bytes >= n ? J->ext_bytes - n : 0;
}

void* gc_alloc(ojs* J, int type, size_t size) {
    struct gc_heap* H = J->heap;
    if (size < sizeof(struct gch) + sizeof(void*)) size = sizeof(struct gch) + sizeof(void*);
    if (!J->gc_disabled && !J->in_gc && J->stack_top) {
        if (J->gc_stress && ++J->gc_stress_n >= J->gc_stress) {
            J->gc_stress_n = 0;
            // stress alternates: three minor collections, then a major one
            static int gen_on = -1;
            if (gen_on < 0) gen_on = gc_env_on("OJS_GC_GEN");
            if (++J->gc_stress_rounds % 4 == 0 || !gen_on) gc_collect(J);
            else gc_collect_minor(J);
        } else if (J->force_major || J->bytes_since_gc + size > J->gc_threshold) {
            gc_collect(J);
        } else {
            // the nursery: a quarter of the major threshold (floor 1 MB); the
            // minor collection reclaims it so a full mark does not run on every burst.
            // The generational path is opt-in (OJS_GC_GEN=1) until its remaining
            // interaction bug is found: minors alone corrupt plain churn workloads.
            static int gen_on = -1;
            if (gen_on < 0) gen_on = gc_env_on("OJS_GC_GEN");
            if (gen_on) {
                size_t minor_budget = J->gc_threshold / 4;
                if (minor_budget < (1u << 20)) minor_budget = 1u << 20;
                if (J->bytes_since_minor + size > minor_budget) gc_collect_minor(J);
            }
        }
    }
    void* p;
    for (int tries = 0;; tries++) {
        if (size < LARGE_MIN) p = alloc_small(J, H->size_to_class[(size + 7) >> 3]);
        else p = alloc_large(J, size);
        // at the limit (or out of system memory): collect once and retry
        if (p || tries || J->gc_disabled || J->in_gc || !J->stack_top) break;
        gc_collect(J);
    }
    if (!p) { throw_oom(J); return 0; }
    size_t real = size < LARGE_MIN ? SIZE_CLASSES[H->size_to_class[(size + 7) >> 3]] : size;
    memset(p, 0, real);
    ((struct gch*)p)->type = (uint8_t)type;
    J->bytes_since_gc += real;
    J->bytes_since_minor += real;
    J->total_alloc += real;
    return p;
}

// ---------------------------------------------------------------- marking

// GC verify (OJS_GCVERIFY=1, host debug): every mark must name a real, currently-allocated heap
// object header. A mark of anything else means a live object (the "holder") holds a pointer into
// swept/reused memory — a missed trace field or an unregistered embedder pointer. Report the holder
// and stop instead of dereferencing garbage (whose far-away symptom is a crash inside a tracer).
#if !defined(KERNEL) || !KERNEL
static int gcv_state = -1;
static int gcv_on(void) {
    if (gcv_state < 0) gcv_state = getenv("OJS_GCVERIFY") ? 1 : 0;
    return gcv_state;
}

// p must be the header of a live object of the current heap: an exact slot boundary whose type byte
// is plausible for its page class (a recycled page shows up as an interior pointer or a type that
// cannot fit the class), or the exact header of a large block.
static int gcv_valid(ojs* J, void* p) {
    struct gc_heap* H = J->heap;
    uintptr_t w = (uintptr_t)p;
    if (w < 4096) return 0;
    if (page_owned(H, w)) {
        struct page* pg = (struct page*)(w & ~(uintptr_t)(PAGE_SIZE - 1));
        if (w < (uintptr_t)pg->data) return 0;
        uint32_t idx = (uint32_t)((w - (uintptr_t)pg->data) / pg->objsize);
        if (idx >= pg->nobj) return 0;
        struct gch* g = (struct gch*)(pg->data + (size_t)idx * pg->objsize);
        if (g != (struct gch*)p) return 0;
        if (g->type == GT_FREE || g->type >= GT_COUNT) return 0;
        static const uint16_t mins[GT_COUNT] = {
            [GT_OBJ] = sizeof(struct obj), [GT_SHAPE] = sizeof(struct shape),
            [GT_FTEMPL] = sizeof(struct ftempl), [GT_UPVAL] = sizeof(struct upval),
            [GT_VALARR] = sizeof(struct valarr), [GT_ROPE] = sizeof(struct rope),
        };
        if (mins[g->type] && pg->objsize < mins[g->type]) return 0;
        return 1;
    }
    if (H->nlarge && w >= (uintptr_t)H->large[0].p) {
        int i = large_find(H, w);
        if (i >= 0) {
            struct gch* g = (struct gch*)H->large[i].p;
            return g == (struct gch*)p && g->type != GT_FREE && g->type < GT_COUNT;
        }
    }
    return 0;
}

static void gcv_dump(const char* tag, const void* p, int n) {
    const unsigned char* b = (const unsigned char*)p;
    fprintf(stderr, "[gc-verify] %s:", tag);
    for (int i = 0; i < n; i++) fprintf(stderr, "%s%02x", (i % 16) ? " " : "\n[gc-verify]   ", b[i]);
    fprintf(stderr, "\n");
}

static void gcv_fail(ojs* J, void* p) {
    struct marker* mk = J->mk;
    struct gch* h = (struct gch*)mk->cur;
    fprintf(stderr, "[gc-verify] BAD MARK p=%p  holder=%p (gc #%u, heap %u MB)\n",
            p, (void*)mk->cur, J->gc_count, (unsigned)(J->heap_bytes >> 20));
    if (mk->cur && (uintptr_t)mk->cur > 4096) {
        fprintf(stderr, "[gc-verify] holder type=%u gcflags=%u aux=%u aux32=%u\n", h->type, h->gcflags, h->aux, h->aux32);
        // locate the exact field/slot holding the bad pointer (NaN-box aware 8-byte scan of the holder body)
        const uintptr_t* b = (const uintptr_t*)h;
        for (int i = 2; i < 4096 / 8; i++) {
            uintptr_t w = b[i];
            uintptr_t lo = (uintptr_t)(((int64_t)(w << 16) >> 16) & 0xFFFFFFFFFFFFull);
            if (lo == (uintptr_t)p || w == (uintptr_t)p) {
                fprintf(stderr, "[gc-verify] bad pointer sits at holder+%#x, raw word %#zx (tag %#x)\n",
                        i * 8, (size_t)w, (unsigned)(w >> 48));
                break;
            }
        }
        gcv_dump("holder raw", h, 128);
    }
    struct gc_heap* H = J->heap;
    uintptr_t w = (uintptr_t)p;
    if (page_owned(H, w & ~(uintptr_t)(PAGE_SIZE - 1))) {
        struct page* pg = (struct page*)(w & ~(uintptr_t)(PAGE_SIZE - 1));
        fprintf(stderr, "[gc-verify] target page IS gc-owned: objsize=%u nobj=%u cls=%u nfree=%u (offset in page %#x)\n",
                pg->objsize, pg->nobj, pg->cls, pg->nfree, (unsigned)(w - (uintptr_t)pg->data));
    } else {
        fprintf(stderr, "[gc-verify] target page NOT gc-owned (malloc'd, spare, or freed)\n");
    }
    if (w >= H->ownedlo && w < H->ownedhi) gcv_dump("target raw", p, 64);
    fflush(stderr);
    abort();
}
#else
static inline int gcv_on(void) { return 0; }    // the verifier is a host debug tool
#endif

static void mpush(struct marker* mk, void* p) {
    if (mk->sp >= mk->cap) {
        int nc = mk->cap ? mk->cap * 2 : 4096;
        void** t = (void**)ojs_sys_realloc(mk->stack, (size_t)nc * sizeof(void*));
        if (!t) { mk->overflow = 1; return; }   // rescan later
        mk->stack = t;
        mk->cap = nc;
    }
    mk->stack[mk->sp++] = p;
}

static struct gch* find_object(ojs* J, uintptr_t w);   // pages + large blocks (below)

#if defined(KERNEL) && KERNEL
struct vstack_chunk { struct vstack_chunk* prev; jv* base; jv* top; jv* end; };   // layout: api.c

// TEMP probe (gcprobe boot flag): marking is complete here — every word of a live object, a value-
// stack chunk or the captured stack windows that names an UNMARKED heap object is a reference the
// sweep is about to free (a trace hole, or a word the conservative scan skipped). Dump and die
// before the sweep destroys the evidence. Freed targets are skipped: a stale word naming a slot
// that died in an earlier collection is harmless (find_object returns 0 for them).
static int minor_verify_dying(struct gch* g);
static void trace1(ojs* J, struct gch* g, int thru_old);
static void mark_roots(ojs* J);
static void drain(ojs* J);
__attribute__((no_sanitize_address)) static void sweep_verify_range(ojs* J, const void* lo, const void* hi, struct gch* from, const char* kind, int minor) {
    extern int serial_printf(const char* fmt, ...);
    extern void kpanic(const char* fmt, ...);
    const uintptr_t sz = sizeof(uintptr_t);
    uintptr_t a = ((uintptr_t)lo + sz - 1) & ~(uintptr_t)(sz - 1);
    for (; a + sz <= (uintptr_t)hi; a += sz) {
        uintptr_t w = *(const uintptr_t*)a;
        uintptr_t w2 = 0;
        uint32_t tag = (uint32_t)(w >> 48);
        if (tag >= 0xFFFBu) w2 = (uintptr_t)((int64_t)((uint64_t)w << 16) >> 16);       // jv pointer (OBJ/STR/SYM/BIG/PTR)
        else if (((w >> 47) & 0x1ffff) == 0x1ffff) w2 = w;                             // raw kernel pointer
        if (w2 < 4096) continue;
        struct gch* g = find_object(J, w2);
        if (!g) continue;
        int dying = minor ? minor_verify_dying(g) : !(g->gcflags & (GCF_MARK | GCF_PINNED));
        if (!dying) continue;
        serial_printf("[gc] SWEEPVERIFY %s word@%p = %016llx names DYING obj %p type=%u\n",
                      kind, (void*)a, (unsigned long long)w, (void*)g, g->type);
        if (from) {
            const uint64_t* fw = (const uint64_t*)from;
            serial_printf("[gc] SWEEPVERIFY referrer %p type=%u words:", (void*)from, from->type);
            for (int i = 0; i < 8; i++) serial_printf(" %016llx", (unsigned long long)fw[i]);
            serial_printf("\n");
            // retrace the referrer now: if the target becomes marked, the marker held the
            // referrer's mark but never traced it (queue loss); if not, trace1 itself has a hole
            trace1(J, from, 1);
            serial_printf("[gc] SWEEPVERIFY retrace: target marked=%d referrer flags=%x\n",
                          (g->gcflags & GCF_MARK) != 0, from->gcflags);
            // full re-mark from the roots: is the referrer (and through it the target) reachable
            // AT ALL? An unreachable referrer with a stale mark is a sweep leak, not a live edge.
            struct marker* mk = J->mk;
            mk->sp = 0;
            for (int c2 = 0; c2 < NCLASSES; c2++)
                for (struct page* p2 = J->heap->pages[c2]; p2; p2 = p2->next)
                    for (uint32_t i2 = 0; i2 < p2->nobj; i2++)
                        ((struct gch*)(p2->data + (size_t)i2 * p2->objsize))->gcflags &= (uint8_t)~GCF_MARK;
            for (int i2 = 0; i2 < J->heap->nlarge; i2++) ((struct gch*)J->heap->large[i2].p)->gcflags &= (uint8_t)~GCF_MARK;
            mark_roots(J);
            drain(J);
            serial_printf("[gc] SWEEPVERIFY remark: referrer marked=%d target marked=%d\n",
                          (from->gcflags & GCF_MARK) != 0, (g->gcflags & GCF_MARK) != 0);
        }
        kpanic("[gc] sweep would free a referenced object");
    }
}
static void sweep_verify_live(ojs* J) {
    struct gc_heap* H = J->heap;
    for (int c2 = 0; c2 < NCLASSES; c2++)
        for (struct page* p2 = H->pages[c2]; p2; p2 = p2->next)
            for (uint32_t i2 = 0; i2 < p2->nobj; i2++) {
                struct gch* g2 = (struct gch*)(p2->data + (size_t)i2 * p2->objsize);
                if (g2->type == GT_FREE || !(g2->gcflags & (GCF_MARK | GCF_PINNED))) continue;
                sweep_verify_range(J, (struct gch*)g2 + 1, (const char*)g2 + p2->objsize, g2, "obj", 0);
            }
    for (int i2 = 0; i2 < H->nlarge; i2++) {
        struct gch* g2 = (struct gch*)H->large[i2].p;
        if (g2->type == GT_FREE || !(g2->gcflags & (GCF_MARK | GCF_PINNED))) continue;
        sweep_verify_range(J, (struct gch*)g2 + 1, (const char*)g2 + H->large[i2].size, g2, "large", 0);
    }
    for (struct vstack_chunk* c3 = J->vchunks; c3; c3 = c3->prev)
        sweep_verify_range(J, c3->base, c3->top, 0, "vstack", 0);
    if (g_scan_lo < g_scan_hi) sweep_verify_range(J, (const void*)g_scan_lo, (const void*)g_scan_hi, 0, "stack", 0);
    if (g_scan_alt_lo < g_scan_alt_hi) sweep_verify_range(J, (const void*)g_scan_alt_lo, (const void*)g_scan_alt_hi, 0, "altstack", 0);
}

// minor-collection variant: an unmarked, unpromoted young object named by ANY live word is about
// to be freed while still referenced — a missing write barrier (an old holder not in the
// remembered set) or a word the conservative scan missed. The stack/vstack windows are cheap
// enough to check every minor GC; the old-object payload pass runs every 8th collection.
static int minor_verify_dying(struct gch* g);
static int minor_verify_dying(struct gch* g) {
    if (g->type == GT_FREE) return 0;
    if (g->gcflags & (GCF_MARK | GCF_PINNED | GCF_OLD)) return 0;
    if (g->type == GT_STR && (((struct str*)g)->h.aux & SF_ATOM)) return 0;   // kept until the full sweep
    return 1;
}
static void minor_verify_live(ojs* J) {
    struct gc_heap* H = J->heap;
    for (struct vstack_chunk* c3 = J->vchunks; c3; c3 = c3->prev)
        sweep_verify_range(J, c3->base, c3->top, 0, "vstack", 1);
    if (g_scan_lo < g_scan_hi) sweep_verify_range(J, (const void*)g_scan_lo, (const void*)g_scan_hi, 0, "stack", 1);
    if (g_scan_alt_lo < g_scan_alt_hi) sweep_verify_range(J, (const void*)g_scan_alt_lo, (const void*)g_scan_alt_hi, 0, "altstack", 1);
    if ((J->gc_count & 7) == 0)
        for (int c2 = 0; c2 < NCLASSES; c2++)
            for (struct page* p2 = H->pages[c2]; p2; p2 = p2->next)
                for (uint32_t i2 = 0; i2 < p2->nobj; i2++) {
                    struct gch* g2 = (struct gch*)(p2->data + (size_t)i2 * p2->objsize);
                    // only SURVIVING holders count: a dying object's stale payload naming another
                    // dying object is garbage-to-garbage (both are freed - no dangling reference)
                    if (g2->type == GT_FREE || !(g2->gcflags & (GCF_MARK | GCF_PINNED | GCF_OLD))) continue;
                    sweep_verify_range(J, (struct gch*)g2 + 1, (const char*)g2 + p2->objsize, g2, "obj", 1);
                }
}
#endif

void gc_mark_ptr(ojs* J, void* p) {
    if (!p) return;
    if ((uintptr_t)p < 4096) return;   // no heap object lives below 4096: a smaller value is corrupted data
#if !defined(KERNEL) || !KERNEL
    if (gcv_on() && !gcv_valid(J, p)) gcv_fail(J, p);
#endif
    // The collector also traces freed memory (a stale conservative word may name it, and the mark
    // bit on a freed object is harmless), whose fields hold freelist links or another object's
    // data. Marking one of those fields must not fault on a garbage pointer, so only addresses the
    // heap can name back (an owned page's slot or a registered large block) are marked: everything
    // else is a stale or wild word. A REAL object always marks; freed slots resolve to GT_FREE and
    // are skipped, which only shrinks the garbage the trace can reach.
    if (!find_object(J, (uintptr_t)p)) return;
    struct gch* g = (struct gch*)p;
    if (g->gcflags & GCF_MARK) return;
    struct marker* mk = J->mk;
    g->gcflags |= GCF_MARK;      // (parallel marking: two workers may both see it unmarked and both trace it - harmless, marking is idempotent, and no other flag changes during a collection)
    mpush(mk, p);
}

void gc_mark_value(ojs* J, jv v) {
    uint32_t t = JV_TAG(v);
    if (t >= TAG_OBJ) gc_mark_ptr(J, JV_PTR(v));
}

void gc_mark_pkey(ojs* J, pkey k) {
    if (!PK_IS_INDEX(k) && k) gc_mark_ptr(J, (void*)(uintptr_t)k);
}

static void mark_values(ojs* J, const jv* v, size_t n) {
    for (size_t i = 0; i < n; i++) gc_mark_value(J, v[i]);
}

// the object containing address w (conservative), or NULL
static struct gch* find_object(ojs* J, uintptr_t w) {
    struct gc_heap* H = J->heap;
    if (page_owned(H, w)) {
        struct page* pg = (struct page*)(w & ~(uintptr_t)(PAGE_SIZE - 1));
        if (w < (uintptr_t)pg->data) return 0;
        uint32_t idx = (uint32_t)((w - (uintptr_t)pg->data) / pg->objsize);
        if (idx >= pg->nobj) return 0;
        struct gch* g = (struct gch*)(pg->data + (size_t)idx * pg->objsize);
        return g->type == GT_FREE ? 0 : g;
    }
    if (H->nlarge && w >= (uintptr_t)H->large[0].p) {
        int i = large_find(H, w);
        if (i >= 0) return (struct gch*)H->large[i].p;
    }
    return 0;
}

void gc_scan_conservative(ojs* J, const void* lo, const void* hi);
static void scan_conservative(ojs* J, const void* lo, const void* hi) { gc_scan_conservative(J, lo, hi); }

// reads raw stack words: AddressSanitizer's redzones between locals would be reported otherwise
__attribute__((no_sanitize_address)) void gc_scan_conservative(ojs* J, const void* lo, const void* hi) {
    // Words are pointer-sized and aligned. A word may be a NaN-boxed value: its low 48 bits sign-extended give the pointer back, and a plain
    // pointer is unchanged by that.
    const uintptr_t sz = sizeof(uintptr_t);
    uintptr_t a = ((uintptr_t)lo + sz - 1) & ~(sz - 1);
    for (; a + sz <= (uintptr_t)hi; a += sz) {
        uintptr_t w = *(const uintptr_t*)a;
#if UINTPTR_MAX > 0xFFFFFFFFu
        w = (uintptr_t)((int64_t)((uint64_t)w << 16) >> 16);
#endif
        if (w < 4096) continue;
        struct gch* g = find_object(J, w);
        if (!g && w) g = find_object(J, w - 1);     // one-past-the-end pointers
        if (g) gc_mark_ptr(J, g);
    }
}

// trace one object. thru_old: the caller is the minor GC's remembered-set drain
// (old objects are normally skipped: their young children come from the remset).
static void trace1(ojs* J, struct gch* g, int thru_old) {
    if (!thru_old && (g->gcflags & GCF_OLD)) return;   // minor marking: old objects are only marked, not traced
    J->mk->cur = g;                    // the verifier reports this as the holder of any bad mark below
    switch (g->type) {
    case GT_STR: case GT_BIGINT: case GT_BYTES: break;
    case GT_ROPE: {
        struct rope* r = (struct rope*)g;
        gc_mark_value(J, r->left);
        gc_mark_value(J, r->right);
        gc_mark_ptr(J, r->flat);
        break;
    }
    case GT_SYM: gc_mark_value(J, ((struct sym*)g)->desc); break;
    case GT_SHAPE: shape_trace(J, (struct shape*)g); break;
    case GT_OBJ: obj_trace(J, (struct obj*)g); break;
    case GT_FTEMPL: ftempl_trace(J, g); break;
    case GT_UPVAL: upval_trace(J, g); break;
    case GT_VALARR: {
        struct valarr* a = (struct valarr*)g;
        mark_values(J, a->v, a->cap);
        break;
    }
    case GT_PTRARR: {
        struct ptrarr* a = (struct ptrarr*)g;
        for (uint32_t i = 0; i < a->n; i++) gc_mark_ptr(J, a->p[i]);
        break;
    }
    case GT_MAPTAB: maptab_trace(J, g); break;
    case GT_MODULE: module_trace(J, g); break;
    case GT_FRAME: frame_trace(J, g); break;
    default: break;
    }
}

static void trace(ojs* J, struct gch* g) { trace1(J, g, 0); }

static void drain(ojs* J) {
    struct gc_heap* H = J->heap;
    struct marker* mk = J->mk;
    uint32_t traced = 0;
    for (;;) {
        while (mk->sp > 0) {
            trace(J, (struct gch*)mk->stack[--mk->sp]);
            // marking a heap of 100+ MB takes 100-300 ms: let the host keep its sound card and video going (its answer is ignored:
            // a script past its deadline is stopped by the next check of the interpreter)
            if (!(++traced & 8191) && J->interrupt) (void)J->interrupt(J, J->interrupt_op);
        }
        if (mk->overflow) { mk->overflow = 0; H->mark_overflow = 1; }
        if (!H->mark_overflow) break;
        // the mark stack overflowed: rescan the heap for marked objects
        // and retrace them (their children may have been dropped)
        H->mark_overflow = 0;
        for (int c = 0; c < NCLASSES; c++)
            for (struct page* p = H->pages[c]; p; p = p->next)
                for (uint32_t i = 0; i < p->nobj; i++) {
                    struct gch* g = (struct gch*)(p->data + (size_t)i * p->objsize);
                    if (g->type != GT_FREE && (g->gcflags & GCF_MARK)) trace(J, g);
                }
        for (int i = 0; i < H->nlarge; i++) {
            struct gch* g = (struct gch*)H->large[i].p;
            if (g->gcflags & GCF_MARK) trace(J, g);
        }
    }
}


// ---------------------------------------------------------------- parallel marking
//
// Marking is 80% of a collection and bound by memory latency, so it scales with the number of CPUs that chase pointers at the same time.
// The embedder supplies the executor (ojs_set_parallel): n workers run concurrently, one of them on the calling thread. Each worker has a
// private mark stack and marks through a private copy of the runtime struct (only J->mk differs), so gc_mark_ptr needs no thread-local
// storage. Mark bits are set with an atomic OR (only for objects that looked unmarked). Idle workers take chunks of pointers from a shared
// pool; busy workers put chunks there when somebody is idle. The trace functions are pure (they only read objects and call gc_mark_*), the
// roots, the conservative stack scan, ephemerons, finalization registries and the sweep stay on the calling thread.

#define PAR_CHUNK 256
#define PAR_MAXW 8

struct gc_par {
    volatile int lock;
    void** buf;                     // pool storage: cap chunks of PAR_CHUNK pointers
    int* nbuf;                      // entries in each chunk
    int np, cap;
    volatile int nstarted, nidle, done, overflow;
    ojs* J;
    struct marker mk[PAR_MAXW];
};

static inline void par_lock(volatile int* l) {
    while (__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE)) while (*l) __asm__ volatile("pause");
}
static inline void par_unlock(volatile int* l) { __atomic_store_n(l, 0, __ATOMIC_RELEASE); }

// room for n more entries on the marker's stack
static int mk_reserve(struct marker* mk, int n) {
    if (mk->sp + n <= mk->cap) return 1;
    int nc = mk->cap ? mk->cap : 4096;
    while (nc < mk->sp + n) nc *= 2;
    void** t = (void**)ojs_sys_realloc(mk->stack, (size_t)nc * sizeof(void*));
    if (!t) return 0;
    mk->stack = t;
    mk->cap = nc;
    return 1;
}

// give half of a long stack (its oldest entries: the biggest subtrees) to the pool
static void par_share(struct gc_par* P, struct marker* mk) {
    par_lock(&P->lock);
    if (P->np < P->cap && mk->sp > 2 * PAR_CHUNK) {
        void** dst = P->buf + (size_t)P->np * PAR_CHUNK;
        memcpy(dst, mk->stack, PAR_CHUNK * sizeof(void*));
        memmove(mk->stack, mk->stack + PAR_CHUNK, (size_t)(mk->sp - PAR_CHUNK) * sizeof(void*));
        mk->sp -= PAR_CHUNK;
        P->nbuf[P->np++] = PAR_CHUNK;
    }
    par_unlock(&P->lock);
}

// (P->lock held, P->np > 0) move the newest chunk to the marker's stack
static int par_take(struct gc_par* P, struct marker* mk) {
    int n = P->nbuf[P->np - 1];
    if (!mk_reserve(mk, n)) { mk->overflow = 1; P->np--; return 0; }       // dropped: the serial rescan after the phase picks it up
    memcpy(mk->stack + mk->sp, P->buf + (size_t)(P->np - 1) * PAR_CHUNK, (size_t)n * sizeof(void*));
    mk->sp += n;
    P->np--;
    return 1;
}

static void par_worker(void* ctx, int item, int is_main) {
    struct gc_par* P = (struct gc_par*)ctx;
    if (item < 0 || item >= PAR_MAXW) return;
    struct marker* mk = &P->mk[item];
    ojs Jw = *P->J;                                   // this worker's view of the runtime: same everything, its own marker
    Jw.mk = mk;
    mk->par = 1;
    par_lock(&P->lock);
    P->nstarted++;
    par_unlock(&P->lock);
    uint32_t traced = 0;
    for (;;) {
        while (mk->sp > 0) {
            struct gch* g = (struct gch*)mk->stack[--mk->sp];
            trace(&Jw, g);
            mk->traced++;
            if (mk->sp > 2 * PAR_CHUNK && P->np == 0 && P->nidle > 0) par_share(P, mk);   // only when somebody waits and nothing is waiting for them
            // the calling thread keeps the host's pointer, sound card and video going, like the serial marker does
            if (is_main && !(++traced & 8191) && P->J->interrupt) (void)P->J->interrupt(P->J, P->J->interrupt_op);
        }
        par_lock(&P->lock);
        if (P->np > 0) { par_take(P, mk); par_unlock(&P->lock); continue; }
        P->nidle++;
        if (P->nidle == P->nstarted) P->done = 1;      // everybody who ever started is idle and nothing is waiting: finished
        par_unlock(&P->lock);
        int again = 0;
        while (!P->done) {
            if (P->np > 0) {
                par_lock(&P->lock);
                if (P->np > 0) { P->nidle--; par_take(P, mk); again = 1; }
                par_unlock(&P->lock);
                if (again) break;
            }
            __asm__ volatile("pause");
            if (is_main && P->J->interrupt && !(++traced & 4095)) (void)P->J->interrupt(P->J, P->J->interrupt_op);
        }
        if (!again) break;
    }
    if (mk->overflow) P->overflow = 1;
    mk->par = 0;
}

// Drain the main marker's stack with all CPUs. Returns 1 if it ran in parallel.
static int par_drain(ojs* J) {
    struct gc_heap* H = J->heap;
    int nw = ojs_par_ncpu();
    if (nw < 2 || !ojs_par_run || J->mk->sp < 1) return 0;
    if (gcv_on()) return 0;            // the verifier's holder shadow (mk->cur) needs single-threaded marking
    if (nw > PAR_MAXW) nw = PAR_MAXW;
    struct marker* m0 = J->mk;
    int chunks = (m0->sp + PAR_CHUNK - 1) / PAR_CHUNK + 64;
    struct gc_par* P = (struct gc_par*)ojs_sys_malloc(sizeof *P);
    if (!P) return 0;
    memset(P, 0, sizeof *P);
    P->buf = (void**)ojs_sys_malloc((size_t)chunks * PAR_CHUNK * sizeof(void*));
    P->nbuf = (int*)ojs_sys_malloc((size_t)chunks * sizeof(int));
    if (!P->buf || !P->nbuf) { ojs_sys_free(P->buf); ojs_sys_free(P->nbuf); ojs_sys_free(P); return 0; }
    P->cap = chunks;
    P->J = J;
    while (m0->sp > 0) {                               // the roots become chunks for whoever starts first
        int n = m0->sp < PAR_CHUNK ? m0->sp : PAR_CHUNK;
        memcpy(P->buf + (size_t)P->np * PAR_CHUNK, m0->stack + (m0->sp - n), (size_t)n * sizeof(void*));
        P->nbuf[P->np++] = n;
        m0->sp -= n;
    }
    ojs_par_run(par_worker, P, nw);
#if !defined(KERNEL) || !KERNEL
    if (getenv("OJS_GCPAR_TRACE")) { fprintf(stderr, "[gc]   workers traced:"); for (int i = 0; i < PAR_MAXW; i++) fprintf(stderr, " %u", P->mk[i].traced); fprintf(stderr, "  started %d\n", P->nstarted); }
#endif
    if (P->overflow) H->mark_overflow = 1;
    for (int i = 0; i < PAR_MAXW; i++) ojs_sys_free(P->mk[i].stack);
    ojs_sys_free(P->buf);
    ojs_sys_free(P->nbuf);
    ojs_sys_free(P);
    return 1;
}


#if !defined(KERNEL) || !KERNEL
// Debug check of the parallel marker (OJS_GCPAR_VERIFY=1): trace every marked object again, serially; any child that is still unmarked was
// missed by the workers. Aborts with a report.
static void par_verify(ojs* J) {
    struct gc_heap* H = J->heap;
    struct marker* mk = &H->m0;
    int missed = 0;
    for (int c = 0; c < NCLASSES; c++)
        for (struct page* p = H->pages[c]; p; p = p->next)
            for (uint32_t i = 0; i < p->nobj; i++) {
                struct gch* g = (struct gch*)(p->data + (size_t)i * p->objsize);
                if (g->type != GT_FREE && (g->gcflags & GCF_MARK)) { trace(J, g); missed += mk->sp; while (mk->sp > 0) { struct gch* m = (struct gch*)mk->stack[--mk->sp]; (void)m; } }
            }
    for (int i = 0; i < H->nlarge; i++) {
        struct gch* g = (struct gch*)H->large[i].p;
        if (g->gcflags & GCF_MARK) { trace(J, g); missed += mk->sp; mk->sp = 0; }
    }
    if (missed) { fprintf(stderr, "[gc] PARALLEL MARK MISSED %d objects\n", missed); abort(); }
}
#endif

static void __attribute__((noinline)) mark_stack(ojs* J) {
    // spill callee-saved registers into this frame, then scan from here
#if defined(__x86_64__)
    volatile uint64_t regs[6];
    __asm__ volatile("movq %%rbx, 0(%0)\n\tmovq %%rbp, 8(%0)\n\tmovq %%r12, 16(%0)\n\tmovq %%r13, 24(%0)\n\tmovq %%r14, 32(%0)\n\tmovq %%r15, 40(%0)"
                     :: "r"(regs) : "memory");
#else
    volatile uint32_t regs[4];
    __asm__ volatile("movl %%ebx, 0(%0)\n\tmovl %%esi, 4(%0)\n\tmovl %%edi, 8(%0)\n\tmovl %%ebp, 12(%0)"
                     :: "r"(regs) : "memory");
#endif
    void* sp = (void*)regs;
    // The stack we are on: the embedder gives the ceiling when it knows the stack geometry (the
    // kernel's pump runs page JS on the main stack while J->stack_top may still name the engine
    // stack — check_stack's rebase moves it); otherwise J->stack_top (the engine's entry frame).
    // A task may ALSO be suspended on another stack (the engine stack, while the pump runs page
    // JS here): scan its live frames as a SECOND, separate range — never one range spanning both
    // stacks (the gap between them is not stack memory: scanning it once corrupted the heap).
    void* top = gc_cur_stack_top ? gc_cur_stack_top() : 0;
    if (!top) {
        // No embedder geometry: fall back to J->stack_top ONLY when it is plausibly above us
        // on this stack. check_stack's cross-stack rebase sets stack_top to the probe frame
        // +4096 — far below the task's live caller frames — so a GC that trusted it would
        // miss them and sweep live objects (seen as GP faults in put_prop/shape_find after
        // the frame-slot click delivery). A generous bound is safe: the conservative scan
        // validates every word through find_object, garbage words are just skipped.
        uintptr_t st = (uintptr_t)J->stack_top;
        if (st > (uintptr_t)sp && st - (uintptr_t)sp <= 16u * 1024 * 1024) top = J->stack_top;
        else top = (void*)((uintptr_t)sp + (1u << 20));
    }
    g_scan_lo = g_scan_hi = g_scan_alt_lo = g_scan_alt_hi = 0;
    if (top && (uintptr_t)sp < (uintptr_t)top && (uintptr_t)top - (uintptr_t)sp < ((size_t)1 << 30)) {
        g_scan_lo = (uintptr_t)sp; g_scan_hi = (uintptr_t)top;
        scan_conservative(J, sp, top);                 // the stack the collector is on
    }
    if (gc_alt_stack_sp) {
        void* alt = gc_alt_stack_sp();
        void* alttop = gc_alt_stack_top ? gc_alt_stack_top() : 0;
        if (!alttop) alttop = J->stack_top;
        if (alt && alttop && (uintptr_t)alt < (uintptr_t)alttop &&
            (uintptr_t)alttop - (uintptr_t)alt < ((size_t)1 << 30)) {
            g_scan_alt_lo = (uintptr_t)alt; g_scan_alt_hi = (uintptr_t)alttop;
            scan_conservative(J, alt, alttop);         // the suspended task's stack
        }
    }
}

static void mark_roots(ojs* J) {
    void** ip = (void**)&J->I;
    for (size_t i = 0; i < sizeof(struct intrinsics) / sizeof(void*); i++) gc_mark_ptr(J, ip[i]);
    for (int i = 0; i < WK_COUNT; i++) gc_mark_ptr(J, J->wk[i]);
    atoms_mark_common(J);
    if (J->has_exc) gc_mark_value(J, J->exc);
    gc_mark_value(J, J->sym_registry);
    gc_mark_value(J, J->template_cache);
    gc_mark_value(J, J->global_lex);
    for (struct root_range* r = J->roots; r; r = r->next) mark_values(J, r->base, (size_t)r->n);
    for (int i = 0; i < J->nroot_ptrs; i++) gc_mark_value(J, *J->root_ptrs[i]);
    for (struct job* jb = J->jobs_head; jb; jb = jb->next) {
        gc_mark_value(J, jb->fn);
        mark_values(J, jb->argv, (size_t)jb->argc);
    }
    vm_mark_roots(J);
    module_mark_roots(J);
    mark_stack(J);
}

// ---------------------------------------------------------------- sweep

static size_t sweep(ojs* J) {
    struct gc_heap* H = J->heap;
    size_t live = 0;
    static int poison_on = -1;
    if (poison_on < 0) poison_on = gc_env_on("OJS_GC_POISON");   // TEMP probe
    for (int i = 0; i < GT_COUNT; i++) H->live_by_type[i] = 0;
    for (int c = 0; c < NCLASSES; c++) {
        struct page** pp = &H->pages[c];
        struct page** atail = &H->avail[c];
        H->avail[c] = 0;
        while (*pp) {
            struct page* p = *pp;
            p->free = 0;
            p->nfree = 0;
            int has_young = 0;
            for (int i = (int)p->nobj - 1; i >= 0; i--) {
                struct gch* g = (struct gch*)(p->data + (size_t)i * p->objsize);
                if (g->type != GT_FREE) {
                    if (g->gcflags & (GCF_MARK | GCF_PINNED)) {
                        // a full collection demotes every survivor: the young/old
                        // split rebuilds from here, so the remembered-set invariant
                        // ("old objects with young refs are recorded") holds vacuously
                        g->gcflags &= (uint8_t)~(GCF_MARK | GCF_OLD | GCF_AGE | GCF_REM);
                        live += p->objsize;
                        if (g->type < GT_COUNT) H->live_by_type[g->type] += p->objsize;
                        has_young = 1;
                        continue;
                    }
                    if (g->gcflags & GCF_FINAL) gc_finalize(J, g);
                    g->type = GT_FREE;
                    g->gcflags = 0;
                }
                if (poison_on) {   // TEMP probe (OJS_GC_POISON): fill dead payload words so a use-after-free reads a distinctive pattern
                    uint64_t* pw = (uint64_t*)((char*)g + sizeof(struct gch) + 8);   // (g+1) is the freelist link: skipped on purpose
                    uint64_t* pe = (uint64_t*)((char*)g + p->objsize);
                    for (; pw + 1 <= pe; pw++) *pw = 0xC0DEBA5EBAADC0DEull;
                }
                *(struct gch**)(g + 1) = p->free;
                p->free = g;
                p->nfree++;
            }
            if (p->nfree == p->nobj) {
                // empty page: back to the spare pool
                *pp = p->next;
                page_set_owned(H, (uintptr_t)p, 0);
                p->next = H->spare;
                H->spare = p;
                continue;
            }
            if (has_young && !p->in_young) {
                p->in_young = 1;
                p->ynext = H->young[c];
                H->young[c] = p;
            } else if (!has_young && p->in_young) {
                p->in_young = 0;
                // remove from the young list: walk it (the full sweep is rare)
                struct page** yp = &H->young[c];
                while (*yp && *yp != p) yp = &(*yp)->ynext;
                if (*yp) *yp = p->ynext;
            }
            if (p->free) { *atail = p; atail = &p->anext; p->anext = 0; }
            pp = &p->next;
        }
    }
    int w = 0;
    for (int i = 0; i < H->nlarge; i++) {
        struct large* L = &H->large[i];
        struct gch* g = (struct gch*)L->p;
        if (g->gcflags & (GCF_MARK | GCF_PINNED)) {
            g->gcflags &= (uint8_t)~(GCF_MARK | GCF_OLD | GCF_AGE | GCF_REM);
            live += L->size;
            if (g->type < GT_COUNT) H->live_by_type[g->type] += L->size;
            H->large[w++] = *L;
            continue;
        }
        if (g->gcflags & GCF_FINAL) gc_finalize(J, g);
        J->heap_bytes -= L->size + 16;
        ojs_sys_free(L->raw);
    }
    H->nlarge = w;
    H->nrem = 0;   // the survivors are all young again
#if defined(KERNEL) && KERNEL
    if (ojs_kernel_probe_on()) {   // TEMP probe: sweep-time jitcode checksum (log-only; a [jitcrc] CORRUPT line = something wrote into jitcode after compile)
        extern int jit_verify_all(void);
        int bad = jit_verify_all();
        if (bad) { extern int serial_printf(const char* fmt, ...); serial_printf("[jitcrc] sweep found %d corrupt jitcode(s)\n", bad); }
    }
#endif
    return live;
}

static void release_chunks(ojs* J) {
    struct gc_heap* H = J->heap;
    int nchunks = 0;
    for (struct chunk* c = H->chunks; c; c = c->next) { c->nspare = 0; nchunks++; }
    if (nchunks <= 1) return;
    for (struct page* p = H->spare; p; p = p->next)
        for (struct chunk* c = H->chunks; c; c = c->next)
            if ((uintptr_t)p >= c->base && (uintptr_t)p < c->base + (uintptr_t)CHUNK_PAGES * PAGE_SIZE) { c->nspare++; break; }
    int kept_free = 0, released = 0;
    for (struct chunk* c = H->chunks; c; c = c->next) {
        if (c->nspare != CHUNK_PAGES) continue;
        if (!kept_free) { kept_free = 1; continue; }   // one empty chunk stays for the next burst
        c->nspare = -1;                                 // to release
        released++;
    }
    if (!released) return;
    struct page** pp = &H->spare;
    while (*pp) {
        struct page* p = *pp;
        int drop = 0;
        for (struct chunk* c = H->chunks; c; c = c->next)
            if (c->nspare < 0 && (uintptr_t)p >= c->base && (uintptr_t)p < c->base + (uintptr_t)CHUNK_PAGES * PAGE_SIZE) { drop = 1; break; }
        if (drop) *pp = p->next; else pp = &p->next;
    }
    struct chunk** cp = &H->chunks;
    while (*cp) {
        struct chunk* c = *cp;
        if (c->nspare < 0) {
            *cp = c->next;
            ojs_sys_free(c->raw);
            ojs_sys_free(c);
            J->heap_bytes -= CHUNK_BYTES;
        } else cp = &c->next;
    }
}

double ojs_sys_time_ms(void);

void gc_collect(ojs* J) {
    struct gc_heap* H = J->heap;
    if (J->in_gc || !H) return;
    J->in_gc = 1;
    J->force_major = 0;
    J->bytes_since_minor = 0;
    double t0 = ojs_sys_time_ms();
    H->m0.sp = 0;
    H->m0.cur = 0;
    H->m0.overflow = 0;
    H->m0.par = 0;
    H->mark_overflow = 0;
    J->mk = &H->m0;
    mark_roots(J);
    double tp0 = ojs_sys_time_ms();
    int was_par = 0;
    if (J->heap_bytes >= PAR_MIN_HEAP) was_par = par_drain(J);       // the big part of the work, on every CPU the embedder offers
    double tp1 = ojs_sys_time_ms();
#if !defined(KERNEL) || !KERNEL
    if (was_par && getenv("OJS_GCPAR_VERIFY")) par_verify(J);
#endif
    drain(J);
    // weak structures: ephemerons may mark more (loop until stable)
    for (;;) {
        int more = weak_process_ephemerons(J);
        drain(J);
        if (!more) break;
    }
    finreg_process(J);      // may mark held values of dead targets (callbacks queued)
    drain(J);
    weak_clear_dead(J);     // WeakMap entries / WeakRef targets that died
#if defined(KERNEL) && KERNEL
    if (gc_env_on("OJS_GC_SWEEPVERIFY")) sweep_verify_live(J);   // TEMP probe
#endif
    J->gc_mark_ms += ojs_sys_time_ms() - t0;
    double tm1 = ojs_sys_time_ms();
    atoms_sweep(J);
    size_t live = sweep(J);
    release_chunks(J);
    H->live_after_gc = live;
    J->bytes_since_gc = 0;
    // next collection after 1.5x the live size is allocated: a mark costs about the live
    // size, so this bounds GC work per allocated byte; the realm limit caps the peak
    // (an allocation that would pass it collects first)
    size_t th = live + live / 2;
    if (th < (8u << 20)) th = 8u << 20;
    J->gc_threshold = th;
    J->gc_count++;
    J->gc_ms += ojs_sys_time_ms() - t0;
    if (ojs_gc_report) ojs_gc_report(was_par, ojs_sys_time_ms() - t0, tm1 - t0, live, J->heap_bytes);
#if defined(KERNEL) && KERNEL || !defined(KERNEL)
    {   // TEMP probe: where the conservative scans went, and how much chunk memory is scanned
        static unsigned scan_gc_n;
        if ((++scan_gc_n & 15) == 0 || g_scan_alt_hi || g_scan_lo) {
        extern void vm_chunk_stats(ojs* J, unsigned* nch, size_t* slots);
        extern int serial_printf(const char* fmt, ...);
        unsigned nch; size_t slots;
        vm_chunk_stats(J, &nch, &slots);
        serial_printf("[gcscan] chunks=%u slots=%uk cur=[%08lx,%08lx) alt=[%08lx,%08lx)\n",
                      nch, (unsigned)(slots >> 10), (unsigned long)(g_scan_lo & 0xFFFFFFFF), (unsigned long)(g_scan_hi & 0xFFFFFFFF),
                      (unsigned long)(g_scan_alt_lo & 0xFFFFFFFF), (unsigned long)(g_scan_alt_hi & 0xFFFFFFFF));
        }
    }
#endif
    J->in_gc = 0;
}

size_t gc_live_bytes(ojs* J) { return J->heap->live_after_gc; }
size_t gc_live_of_type(ojs* J, int type) { return type > 0 && type < GT_COUNT ? J->heap->live_by_type[type] : 0; }

int gc_is_marked(const void* p) { return p && (((const struct gch*)p)->gcflags & (GCF_MARK | GCF_PINNED)) != 0; }

void gc_free_all(ojs* J) {
    struct gc_heap* H = J->heap;
    if (!H) return;
    // finalize everything that asked for it
    for (int c = 0; c < NCLASSES; c++)
        for (struct page* p = H->pages[c]; p; p = p->next)
            for (uint32_t i = 0; i < p->nobj; i++) {
                struct gch* g = (struct gch*)(p->data + (size_t)i * p->objsize);
                if (g->type != GT_FREE && (g->gcflags & GCF_FINAL)) gc_finalize(J, g);
            }
    for (int i = 0; i < H->nlarge; i++) {
        struct gch* g = (struct gch*)H->large[i].p;
        if (g->gcflags & GCF_FINAL) gc_finalize(J, g);
        ojs_sys_free(H->large[i].raw);
    }
    for (struct chunk* c = H->chunks; c;) {
        struct chunk* n = c->next;
        ojs_sys_free(c->raw);
        ojs_sys_free(c);
        c = n;
    }
    ojs_sys_free(H->large);
    ojs_sys_free(H->m0.stack);
    ojs_sys_free(H->owned);
    ojs_sys_free(H->remset);
    ojs_sys_free(H);
    J->heap = 0;
}

// ---------------------------------------------------------------- generational

// record an old object whose fields were written (it may now point at young
// objects); the next minor GC traces it. GCF_REM deduplicates.
void gc_remember(ojs* J, void* holder) {
    if (gc_env_on("OJS_GC_NOBARRIER")) return;
    struct gc_heap* H = J->heap;
    if (!H) return;
    // a caller that passes a non-object as the holder (e.g. valarr_of() on a non-valarr
    // element array) makes this OR a stray byte into live data and queue a bogus pointer:
    // reject anything that is not an exact heap object boundary
    uintptr_t w = (uintptr_t)holder;
    struct gch* g = NULL;
    if (w >= 4096 && page_owned(H, w)) {
        struct page* pg = (struct page*)(w & ~(uintptr_t)(PAGE_SIZE - 1));
        if (w >= (uintptr_t)pg->data) {
            uint32_t idx = (uint32_t)((w - (uintptr_t)pg->data) / pg->objsize);
            if (idx < pg->nobj) {
                struct gch* cand = (struct gch*)(pg->data + (size_t)idx * pg->objsize);
                if (cand == (struct gch*)w && cand->type != GT_FREE && cand->type < GT_COUNT) g = cand;
            }
        }
    }
    if (!g) return;
    if (H->nrem >= REMSET_MAX) { J->force_major = 1; return; }
    if (H->nrem >= H->caprem) {
        int nc = H->caprem ? H->caprem * 2 : 256;
        struct gch** t = (struct gch**)ojs_sys_realloc(H->remset, (size_t)nc * sizeof(struct gch*));
        if (!t) { J->force_major = 1; return; }
        H->remset = t;
        H->caprem = nc;
    }
    g->gcflags |= GCF_REM;
    H->remset[H->nrem++] = g;
}

// age a surviving young object; promote it once it has seen GCF_AGE_MAX minor
// collections. A promoted object joins the remembered set once: its young
// children (written while it was young, when no barrier fired) must be found.
static void minor_survive(ojs* J, struct gch* g) {
    if (gc_env_on("OJS_GC_NOAGE")) return;
    uint32_t age = (g->gcflags & GCF_AGE) >> 5;
    if (g->gcflags & GCF_PINNED || age >= GCF_AGE_MAX) {
        g->gcflags &= (uint8_t)~GCF_AGE;
        g->gcflags |= GCF_OLD;
        gc_remember(J, g);
        return;
    }
    g->gcflags = (uint8_t)((g->gcflags & ~GCF_AGE) | ((age + 1) << 5));
}

// a minor collection: mark from the roots but trace only young objects, drain
// the remembered set, sweep young objects only. Old objects keep their mark
// bits (the next full sweep clears them) and are never freed here.
void gc_collect_minor(ojs* J) {
    struct gc_heap* H = J->heap;
    if (J->in_gc || !H) return;
    if (J->force_major) { gc_collect(J); return; }
    J->in_gc = 1;
    double t0 = ojs_sys_time_ms();
    H->m0.sp = 0;
    H->m0.cur = 0;
    H->m0.overflow = 0;
    H->m0.par = 0;
    H->mark_overflow = 0;
    J->mk = &H->m0;
    mark_roots(J);
    drain(J);
    // the remembered set: old objects written since the last minor GC (their
    // young children are reachable only through them)
    for (int i = 0; i < H->nrem; i++) {
        struct gch* g = H->remset[i];
        g->gcflags &= (uint8_t)~GCF_REM;
        trace1(J, g, 1);
    }
    H->nrem = 0;
    drain(J);
    // weak structures (a young WeakMap key may die here; targets are cleared)
    for (;;) {
        int more = weak_process_ephemerons(J);
        drain(J);
        if (!more) break;
    }
    finreg_process(J);
    drain(J);
    weak_clear_dead(J);
#if defined(KERNEL) && KERNEL
    if (gc_env_on("OJS_GC_SWEEPVERIFY")) minor_verify_live(J);   // TEMP probe
#endif
#if !defined(KERNEL) || !KERNEL
    // OJS_GC_VERIFY: re-trace everything marked, ignoring generations; any young
    // object that becomes marked now would have been swept while still reachable
    // (a missing write barrier). Names the holder chain by type counts.
    if (gc_env_on("OJS_GC_VERIFY")) {
        int fixed = 0;
        for (;;) {
            int before = 0;
            struct marker* mk = J->mk;
            for (int c = 0; c < NCLASSES; c++)
                for (struct page* p = H->pages[c]; p; p = p->next)
                    for (uint32_t i = 0; i < p->nobj; i++) {
                        struct gch* g = (struct gch*)(p->data + (size_t)i * p->objsize);
                        if (g->type != GT_FREE && (g->gcflags & GCF_MARK)) { before += mk->sp; trace1(J, g, 1); fixed += mk->sp; while (mk->sp > 0) mk->sp--; }
                    }
            for (int i = 0; i < H->nlarge; i++) {
                struct gch* g = (struct gch*)H->large[i].p;
                if (g->gcflags & GCF_MARK) { trace1(J, g, 1); fixed += mk->sp; while (mk->sp > 0) mk->sp--; }
            }
            if (!fixed) break;   // stable: nothing new became marked
            fprintf(stderr, "[gc] VERIFY: minor marking missed objects (traced %d more this round)\n", fixed);
            (void)before;
            fixed = 0;
            // keep going: the loop ends when a full pass marks nothing new
        }
        fprintf(stderr, "[gc] VERIFY: stable\n");
    }
#endif
    J->gc_mark_ms += ojs_sys_time_ms() - t0;
    // sweep of the young generation. Pages already in avail[cls] are left
    // untouched (their free lists keep working exactly as the allocator left
    // them); slots freed here on other pages are collected onto those pages
    // own free lists and the pages re-enter allocation if they had been
    // exhausted. Nothing is returned to the spare pool and no avail entry is
    // removed: a fully dead page simply waits for the full sweep, which owns
    // every one of those lists. This keeps the allocators invariants trivially
    // true while the minor GC still reclaims the common case (fresh pages of
    // short-lived objects).
    size_t live = 0;
    for (int c = 0; c < NCLASSES; c++) {
        struct page** yp = &H->young[c];
        while (*yp) {
            struct page* p = *yp;
            int had_free = p->nfree > 0;   // in avail[c] (the alloc invariant)
            int has_young = 0;
            if (!had_free) {
                // an exhausted page: reclaim its dead young objects
                p->free = 0;
                p->nfree = 0;
                for (int i = (int)p->nobj - 1; i >= 0; i--) {
                    struct gch* g = (struct gch*)(p->data + (size_t)i * p->objsize);
                    if (g->type == GT_FREE) {
                        *(struct gch**)(g + 1) = p->free;
                        p->free = g;
                        p->nfree++;
                        continue;
                    }
                    if (g->gcflags & GCF_OLD) continue;
                    if (g->gcflags & (GCF_MARK | GCF_PINNED)) {
                        g->gcflags &= (uint8_t)~GCF_MARK;
                        live += p->objsize;
                        minor_survive(J, g);
                        if (!(g->gcflags & GCF_OLD)) has_young = 1;
                        continue;
                    }
                    // young atom strings stay until the full sweep: the atom table
                    // (swept only by full collections) would hold dangling pointers
                    if (g->type == GT_STR && (((struct str*)g)->h.aux & SF_ATOM)) { has_young = 1; continue; }
#if defined(KERNEL) && KERNEL
                    // TEMP probe (OJS_GCPAR_VERIFY=1): log compiled ftempl deaths in a minor
                    // sweep. A dead ftempl's jitcode is finalized properly by the sweep itself;
                    // a LIVE one swept is a missed mark, caught by the SWEEPVERIFY checks.
                    if (g->type == GT_FTEMPL && ((struct ftempl*)g)->jit && gc_env_on("OJS_GCPAR_VERIFY")) {
                        static int nftdead;
                        if (nftdead++ < 8) {
                            extern int serial_printf(const char* fmt, ...);
                            serial_printf("[gc] minor sweep frees a COMPILED FTEMPL t=%p jit=%p (n=%d)\n", (void*)g, (void*)((struct ftempl*)g)->jit, nftdead);
                        }
                    }
#endif
#if !defined(KERNEL) || !KERNEL
                    // verify: no marked object may still point at a young object we are about to free
                    if (gc_env_on("OJS_GC_VERIFY")) {
                        int refd = 0;
                        for (int c2 = 0; c2 < NCLASSES && !refd; c2++)
                            for (struct page* p2 = H->pages[c2]; p2 && !refd; p2 = p2->next)
                                for (uint32_t i2 = 0; i2 < p2->nobj && !refd; i2++) {
                                    struct gch* g2 = (struct gch*)(p2->data + (size_t)i2 * p2->objsize);
                                    if (g2 == g || g2->type == GT_FREE || !(g2->gcflags & (GCF_MARK | GCF_PINNED))) continue;
                                    // crude: scan the raw body for the pointer (catches every container kind)
                                    uint64_t* w = (uint64_t*)((struct gch*)g2 + 1);
                                    size_t nw = (p2->objsize - sizeof(struct gch)) / 8;
                                    for (size_t k2 = 0; k2 < nw; k2++) {
                                        uintptr_t word = w[k2];
                                        uintptr_t ptr = (uintptr_t)((int64_t)(word << 16) >> 16);   // jv pointer or raw pointer
                                        if (ptr == (uintptr_t)g) { refd = 1; fprintf(stderr, "[gc] FREE of referenced object (type %d) from marked (type %d)\n", g->type, g2->type); break; }
                                    }
                                }
                        for (int i2 = 0; i2 < H->nlarge && !refd; i2++) {
                            struct gch* g2 = (struct gch*)H->large[i2].p;
                            if (g2 == g || !(g2->gcflags & (GCF_MARK | GCF_PINNED))) continue;
                            uint64_t* w = (uint64_t*)((struct gch*)g2 + 1);
                            size_t nw = (H->large[i2].size - sizeof(struct gch)) / 8;
                            for (size_t k2 = 0; k2 < nw; k2++) {
                                uintptr_t word = w[k2];
                                uintptr_t ptr = (uintptr_t)((int64_t)(word << 16) >> 16);
                                if (ptr == (uintptr_t)g) { refd = 1; fprintf(stderr, "[gc] FREE of referenced object from marked large\n"); break; }
                            }
                        }
                        if (refd) { fprintf(stderr, "[gc] ABORT: freeing a referenced young object\n"); abort(); }
                    }
#endif
                    if (g->gcflags & GCF_FINAL) gc_finalize(J, g);
#if !defined(KERNEL) || !KERNEL
                    if (gc_env_on("OJS_GC_POISON") && p->objsize <= 64) memset((uint8_t*)g + 2, 0xCC, p->objsize - 2 > 40 ? 40 : p->objsize - 2);
#endif
                    g->type = GT_FREE;
                    g->gcflags = 0;
                    J->minor_freed += p->objsize;
                    *(struct gch**)(g + 1) = p->free;
                    p->free = g;
                    p->nfree++;
                }
                if (p->nfree > 0) {              // back into allocation
                    p->anext = H->avail[c];
                    H->avail[c] = p;
                }
            } else {
                // in avail: survivors age, garbage waits for the full sweep
                for (int i = 0; i < (int)p->nobj; i++) {
                    struct gch* g = (struct gch*)(p->data + (size_t)i * p->objsize);
                    if (g->type == GT_FREE || (g->gcflags & GCF_OLD)) continue;
                    if (g->gcflags & (GCF_MARK | GCF_PINNED)) {
                        g->gcflags &= (uint8_t)~GCF_MARK;
                        live += p->objsize;
                        minor_survive(J, g);
                        if (!(g->gcflags & GCF_OLD)) has_young = 1;
                    } else if (g->type == GT_STR && (((struct str*)g)->h.aux & SF_ATOM)) {
                        has_young = 1;           // the atom table (major-only sweep) still points here
                    } else {
                        has_young = 1;           // dead but not reclaimable here: keep the page young-listed
                        if (g->gcflags & GCF_FINAL) gc_finalize(J, g);   // hmm: it dies at the full sweep instead
                    }
                }
                // (dead objects of in-avail pages are finalized by the full sweep)
            }
            if (has_young) yp = &p->ynext;         // kept in the young list (*yp is already p)
            else {
                struct page* done = *yp;
                *yp = done->ynext;
                done->in_young = 0;
                done->ynext = 0;
            }
        }
    }
    int w = 0;
    for (int i = 0; i < H->nlarge; i++) {
        struct gch* g = (struct gch*)H->large[i].p;
        if (g->gcflags & GCF_OLD) { H->large[w++] = H->large[i]; continue; }
        if (g->gcflags & (GCF_MARK | GCF_PINNED)) {
            g->gcflags &= (uint8_t)~GCF_MARK;
            live += H->large[i].size;
            minor_survive(J, g);
            H->large[w++] = H->large[i];     // keep the table address-sorted
            continue;
        }
        if (g->gcflags & GCF_FINAL) gc_finalize(J, g);
        J->heap_bytes -= H->large[i].size + 16;
        ojs_sys_free(H->large[i].raw);
        // dropped: the table stays sorted
    }
    H->nlarge = w;
    J->bytes_since_minor = 0;
    J->minor_count++;   // statistics (ojs.h)
    J->gc_ms += ojs_sys_time_ms() - t0;
    J->in_gc = 0;
}

// ---------------------------------------------------------------- value arrays

jv* valarr_new(ojs* J, uint32_t cap) {
    struct valarr* a = (struct valarr*)gc_alloc(J, GT_VALARR, sizeof(struct valarr) + (size_t)cap * sizeof(jv));
    if (!a) return 0;
    a->cap = cap;
    for (uint32_t i = 0; i < cap; i++) a->v[i] = JV_UNDEFINED;
    return a->v;
}

jv* valarr_grow(ojs* J, jv* old, uint32_t oldcap, uint32_t newcap, jv fill) {
    struct valarr* a = (struct valarr*)gc_alloc(J, GT_VALARR, sizeof(struct valarr) + (size_t)newcap * sizeof(jv));
    if (!a) return 0;
    a->cap = newcap;
    uint32_t keep = oldcap < newcap ? oldcap : newcap;
    if (old && keep) memcpy(a->v, old, (size_t)keep * sizeof(jv));
    for (uint32_t i = keep; i < newcap; i++) a->v[i] = fill;
    return a->v;
}

// ---------------------------------------------------------------- TEMP wild-write canary net

// A 64-byte 0xC5 tail after every guarded buffer; verified when the buffer is freed.
// A smashed tail = something wrote past the buffer's end: the report names the buffer
// and dumps the tail (the overflow's byte shape identifies the writer).
#define DBG_CAN 64
struct dbg_buf { void* p; size_t n; const char* what; };
static struct dbg_buf dbg_bufs[96];
static unsigned dbg_bufn;

static void dbg_report(const char* what, const uint8_t* tail, size_t n) {
#if defined(KERNEL) && KERNEL
    extern int serial_printf(const char* fmt, ...);
    serial_printf("[dbgcan] OVERFLOW buffer=%s size=%lu - the 64-byte canary tail:\n", what, (unsigned long)n);
    for (int r = 0; r < 4; r++) {
        serial_printf("[dbgcan]   +%02d:", r * 16);
        for (int q = 0; q < 16; q++) serial_printf(" %02x", tail[r * 16 + q]);
        serial_printf("\n");
    }
    extern void kpanic(const char* fmt, ...);
    kpanic("[dbgcan] buffer overflowed (%s)", what);
#else
    fprintf(stderr, "[dbgcan] OVERFLOW buffer=%s size=%lu - canary tail:", what, (unsigned long)n);
    for (int i = 0; i < DBG_CAN; i++) fprintf(stderr, " %02x", tail[i]);
    fprintf(stderr, "\n");
    abort();
#endif
}

static void dbg_check(struct dbg_buf* b) {
    const uint8_t* tail = (const uint8_t*)b->p + b->n;
    for (int i = 0; i < DBG_CAN; i++)
        if (tail[i] != 0xC5) { dbg_report(b->what, tail, b->n); return; }
}

void* ojs_dbg_malloc(size_t n, const char* what) {
    uint8_t* p = (uint8_t*)ojs_sys_malloc(n + DBG_CAN);
    if (!p) return 0;
    memset(p + n, 0xC5, DBG_CAN);
    if (dbg_bufn < sizeof dbg_bufs / sizeof dbg_bufs[0])
        dbg_bufs[dbg_bufn++] = (struct dbg_buf){ p, n, what };
    return p;
}

void* ojs_dbg_realloc(void* old, size_t n, const char* what) {
    uint8_t* p = (uint8_t*)ojs_sys_realloc(old, n + DBG_CAN);
    if (!p) return 0;
    for (unsigned i = 0; i < dbg_bufn; i++)
        if (dbg_bufs[i].p == old) { dbg_bufs[i].p = p; dbg_bufs[i].n = n; }
    memset(p + n, 0xC5, DBG_CAN);
    return p;
}

void ojs_dbg_free(void* p) {
    for (unsigned i = 0; i < dbg_bufn; i++)
        if (dbg_bufs[i].p == p) {
            dbg_check(&dbg_bufs[i]);
            dbg_bufs[i] = dbg_bufs[--dbg_bufn];
            ojs_sys_free(p);
            return;
        }
    ojs_sys_free(p);
}

void ojs_vstack_chunk_free(void* p) { ojs_dbg_free(p); }

void* bytes_new(ojs* J, size_t n) {
    struct gbytes* b = (struct gbytes*)gc_alloc(J, GT_BYTES, sizeof(struct gbytes) + n);
    if (!b) return 0;
    b->n = (uint32_t)n;
    return b->d;
}

struct ptrarr* ptrarr_new(ojs* J, uint32_t n) {
    struct ptrarr* a = (struct ptrarr*)gc_alloc(J, GT_PTRARR, sizeof(struct ptrarr) + (size_t)n * sizeof(void*));
    if (a) a->n = n;
    return a;
}
