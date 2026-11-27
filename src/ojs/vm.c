// vm.c — calls, frames and the bytecode interpreter.

#include "vm.h"
#include "gc_int.h"
#include "atoms.h"
#include "builtins.h"
#include "jit.h"

#define JV_GENRET JV_MAKE(TAG_SPECIAL, 6)     // internal: generator return in progress

jv op_binary(ojs* J, int op, jv a, jv b);
jv op_unary(ojs* J, int op, jv a);
int op_relational(ojs* J, int op, jv a, jv b);
int instance_of(ojs* J, jv o, jv c);

// ---------------------------------------------------------------- opcode table

#define FMT_N 0
#define FMT_B 1
#define FMT_W 4
#define FMT_A 4
#define FMT_C 2
#define FMT_H 2
#define FMT_HH 4
#define FMT_AH 6
#define FMT_HB 3
#define FMT_HA 6
#define FMT_AB 5
#define FMT_AA 8
#define FMT_AW 8

static const uint8_t OP_SIZES[OP__COUNT] = {
#define OP_SZ(name, fmt) 1 + FMT_##fmt,
    OPS(OP_SZ)
#undef OP_SZ
};

static const char* const OP_NAMES[OP__COUNT] = {
#define OP_NM(name, fmt) #name,
    OPS(OP_NM)
#undef OP_NM
};

int op_size(int op) { return op >= 0 && op < OP__COUNT ? OP_SIZES[op] : 1; }
const char* op_name(int op) { return op >= 0 && op < OP__COUNT ? OP_NAMES[op] : "?"; }

// bytecode listing (debugging: OJS_DUMP=1 in the host runner)
#ifndef KERNEL
#include <stdio.h>
void ftempl_dump(ojs* J, struct ftempl* t) {
    printf("== %.*s: locals %u stack %u params %u upvals %u\n", (int)str_len(t->name), str_wide(t->name) ? "?" : (const char*)t->name->u.c8,
           t->nlocals, t->stack_size, t->nparams, t->nupvals);
    for (uint32_t i = 0; i < t->nexc; i++)
        printf("   exc [%u,%u) -> %u sp %u kind %u\n", t->exc[i].start, t->exc[i].end, t->exc[i].handler, t->exc[i].sp, t->exc[i].kind);
    for (uint32_t pc = 0; pc < t->code_len;) {
        int op = t->code[pc];
        int n = op_size(op);
        printf("  %5u %-22s", pc, op_name(op));
        for (int k = 1; k < n; k++) printf(" %02x", t->code[pc + k]);
        printf("\n");
        pc += (uint32_t)n;
    }
    for (uint32_t i = 0; i < t->nconsts; i++) {
        jv v = t->consts[i];
        if (JV_TAG(v) == TAG_PTR && ((struct gch*)JV_PTR(v))->type == GT_FTEMPL) ftempl_dump(J, (struct ftempl*)JV_PTR(v));
    }
}
#endif

// ---------------------------------------------------------------- VM value stack

struct vstack_chunk {
    struct vstack_chunk* prev;
    jv* base;
    jv* top;        // first free
    jv* end;
};

#define CHUNK_VALUES (64 * 1024)

#if defined(KERNEL) && KERNEL || !defined(KERNEL)
unsigned long long vstk_alloc_n, vstk_alloc_slots, vstk_free_n, vstk_free_slots, vstk_skip_n;   // TEMP probe
#endif

#if defined(KERNEL) && KERNEL
// TEMP wild-write probe: a vstack_chunk header (prev/base/top/end) that has been smashed by a
// wild write makes every later vstack_alloc hand out frames INSIDE the kernel heap (the frames
// then overwrite whatever lives there - the jreg nodes were the observed victims). Check the
// invariant on every alloc and free so the cascade is caught at the FIRST step after the smash.
static void vchunk_bad(struct vstack_chunk* c, const char* where) {
    extern int serial_printf(const char* fmt, ...);
    serial_printf("[vchunk] SMASHED header at %s: prev=%p base=%p top=%p end=%p\n",
                  where, (void*)c->prev, (void*)c->base, (void*)c->top, (void*)c->end);
    extern void kpanic(const char* fmt, ...);
    kpanic("[vchunk] vstack chunk header corrupted (%s)", where);
}
static void vchunk_check(struct vstack_chunk* c, const char* where) {
    if (!c) return;
    if ((uintptr_t)c->base > (uintptr_t)c->top || (uintptr_t)c->top > (uintptr_t)c->end) vchunk_bad(c, where);
    if (c->prev && ((uintptr_t)c->prev < 0x1000 || ((uintptr_t)c->prev & 7))) vchunk_bad(c, where);
}
#else
static inline void vchunk_check(struct vstack_chunk* c, const char* where) { (void)c; (void)where; }
#endif

static inline jv* vstack_alloc(ojs* J, uint32_t n) {
    struct vstack_chunk* c = J->vchunks;
    vchunk_check(c, "alloc");
    if (!c || c->top + n > c->end) {
        uint32_t cap = n > CHUNK_VALUES ? n : CHUNK_VALUES;
        struct vstack_chunk* nc = (struct vstack_chunk*)ojs_dbg_malloc(sizeof *nc + (size_t)cap * sizeof(jv), "vchunk");
        if (!nc) { throw_oom(J); return 0; }
#if defined(KERNEL) && KERNEL || !defined(KERNEL)
        {   // TEMP probe: chunk churn — a growing top-base gap here means a call path never rewinds
            static unsigned vstk_n;
            if ((++vstk_n & 15) == 0 && c) {
                extern int serial_printf(const char* fmt, ...);
                serial_printf("[vstk] chunk#%u n=%u prev_used=%uk net=[%llu:%llu - %llu:%llu] skip=%llu\n", vstk_n, n,
                              (unsigned)((size_t)(c->top - c->base) >> 10),
                              vstk_alloc_n, vstk_alloc_slots, vstk_free_n, vstk_free_slots, vstk_skip_n);
            }
        }
#endif
        nc->base = (jv*)(nc + 1);
        nc->top = nc->base;
        nc->end = nc->base + cap;
        nc->prev = c;
        J->vchunks = nc;
        c = nc;
    }
    jv* p = c->top;
    c->top += n;
#if defined(KERNEL) && KERNEL || !defined(KERNEL)
    vstk_alloc_n++; vstk_alloc_slots += n;   // TEMP probe
#endif
    return p;
}

static inline void vstack_free(ojs* J, jv* p, uint32_t n) {
    struct vstack_chunk* c = J->vchunks;
    if (!c) return;
    vchunk_check(c, "free");
    if (p >= c->base && p <= c->end) {
#if defined(KERNEL) && KERNEL
        if ((uintptr_t)(p + n) != (uintptr_t)c->top) {   // TEMP probe: the freed block must end
            // exactly at top: every vstack block is allocated and freed strictly LIFO (the calls
            // nest). Anything else rewinds top PAST live frames - the chunk then empties and
            // drops while those frames still run in it (the observed wild-write root).
            extern int serial_printf(const char* fmt, ...);
            serial_printf("[vstk] OUT-OF-ORDER free p=%p n=%u top=%p base=%p ra0=%p ra1=%p\n",
                          (void*)p, n, (void*)c->top, (void*)c->base,
                          __builtin_return_address(0), __builtin_return_address(1));
            extern void kpanic(const char* fmt, ...);
            kpanic("[vstk] out-of-order vstack free");
        }
#endif
#if defined(KERNEL) && KERNEL || !defined(KERNEL)
        vstk_free_n++; vstk_free_slots += n;   // TEMP probe
#endif
        c->top = p;
    }
#if defined(KERNEL) && KERNEL || !defined(KERNEL)
    else {
        vstk_skip_n++;                                       // TEMP probe: rewind's bounds check failed
        {   // the first skip is fatal: the crash record's resolved trace names the caller that
            // freed a block from a dead chunk (the out-of-order rewind that dropped it precedes)
            extern int serial_printf(const char* fmt, ...);
            unsigned depth = 0;
            for (struct vstack_chunk* k = J->vchunks; k; k = k->prev) depth++;
            serial_printf("[vskip] p=%p n=%u base=%p end=%p top=%p depth=%u ra0=%p ra1=%p\n",
                          (void*)p, n, (void*)c->base, (void*)c->end, (void*)c->top, depth,
                          __builtin_return_address(0), __builtin_return_address(1));
#if defined(KERNEL) && KERNEL
            extern void kpanic(const char* fmt, ...);
            kpanic("[vskip] vstack free from a dead chunk");
#endif
        }
    }
#endif
    // drop an empty chunk (keep the first)
    if (c->top == c->base && c->prev) {
        J->vchunks = c->prev;
        ojs_dbg_free(c);
    }
}

void vm_chunk_stats(ojs* J, unsigned* nch, size_t* slots) {
    unsigned n = 0; size_t s = 0;
    for (struct vstack_chunk* c = J->vchunks; c; c = c->prev) { n++; s += (size_t)(c->top - c->base); }
    *nch = n;
    *slots = s;
}

void vm_mark_roots(ojs* J) {
    // frame blocks: scanned like the C stack, so operand slots need no clearing on call
    // (a stale word naming a freed object is ignored, a reused one just stays alive)
    for (struct vstack_chunk* c = J->vchunks; c; c = c->prev) gc_scan_conservative(J, c->base, c->top);
    for (struct ojs_frame* f = J->frame; f; f = f->prev) {
        gc_mark_ptr(J, f->fn);
        gc_mark_value(J, f->this_v);
        gc_mark_value(J, f->new_target);
        gc_mark_value(J, f->completion);
        gc_mark_value(J, f->resume_value);   // run_frame() stores the await/yield resume value here before vm_run reads and clears it
        gc_mark_value(J, f->eval_vars);
        gc_mark_ptr(J, f->gen);
        for (struct upval* u = f->open; u; u = u->next_open) gc_mark_ptr(J, u);
    }
}

// ---------------------------------------------------------------- tracing hooks

void ftempl_trace(ojs* J, struct gch* g) {
    struct ftempl* t = (struct ftempl*)g;
#if defined(KERNEL) && KERNEL
    {   // TEMP probe: a NaN-boxed tag over a str* field means a jv was written over a live
        // function template. Dump the realm state before the mark walks the garbage.
        extern int serial_printf(const char* fmt, ...);
        if ((t->name && ((uintptr_t)t->name >> 48) != 0xffff) ||
            (t->filename && ((uintptr_t)t->filename >> 48) != 0xffff) ||
            (t->source && ((uintptr_t)t->source >> 48) != 0xffff)) {
            serial_printf("[ftcorrupt] t=%p flags=%x nlocals=%u nparams=%u jit=%p\n", g, t->flags, t->nlocals, t->nparams, t->jit);
            serial_printf("[ftcorrupt] name=%016llx file=%016llx src=%016llx code=%p consts=%p nic=%u\n",
                (unsigned long long)(uintptr_t)t->name, (unsigned long long)(uintptr_t)t->filename,
                (unsigned long long)(uintptr_t)t->source, (void*)t->code, (void*)t->consts, t->nic);
            {   // header + the first words of the object: a wrong type byte means the template was
                // swept and its memory reused (a missed mark); right type + junk fields means a wild write
                const uint64_t* w = (const uint64_t*)g;
                serial_printf("[ftcorrupt] hdr type=%u flags=%u aux=%u words:", w[0] & 0xff, (w[0] >> 8) & 0xff, (w[0] >> 16) & 0xffff);
                for (int i = 0; i < 12; i++) serial_printf(" %016llx", (unsigned long long)w[i]);
                serial_printf("\n");
            }
            serial_printf("[ftcorrupt] chunks:");
            for (struct vstack_chunk* c = J->vchunks; c; c = c->prev)
                serial_printf(" [%p,%p)", (void*)c->base, (void*)c->top);
            serial_printf("\n");
            {   // TEMP probe: a jv PTR written over t->jit looks like a valid kernel pointer -
                // only the jit registry can tell it from a live jitcode
                extern int jit_pool_has(struct jitcode* c);
                if (t->jit && !jit_pool_has(t->jit))
                    serial_printf("[ftcorrupt] jit=%p NOT REGISTERED (freed or overwritten)\n", (void*)t->jit);
            }
            int n = 0;
            for (struct ojs_frame* f = J->frame; f && n < 24; f = f->prev, n++)
                serial_printf("[ftcorrupt] f%d fn=%p t=%p block=%p pc=%d open=%p\n", n,
                              (void*)f->fn, (void*)f->t, (void*)f->block,
                              f->pc && f->t && f->t->code ? (int)(f->pc - f->t->code) : -1, (void*)f->open);
            extern void kpanic(const char* fmt, ...);
            kpanic("ftempl fields hold jv values");
        }
    }
#endif
    gc_mark_bytes(J, t->code);
    gc_mark_valarr(J, t->consts);
    gc_mark_bytes(J, t->upvals);
    gc_mark_bytes(J, t->exc);
    gc_mark_bytes(J, t->lines);
    gc_mark_ptr(J, t->name);
    gc_mark_ptr(J, t->filename);
    gc_mark_ptr(J, t->source);
    gc_mark_bytes(J, t->param_map);
    gc_mark_bytes(J, t->srct);
    if (t->flags & TF_LAZY) {   // the stub's free-name map keeps what it names alive
        gc_mark_bytes(J, t->upv_names);
        gc_mark_bytes(J, t->upv_flags);
        gc_mark_bytes(J, t->glob_names);
        for (uint16_t i = 0; i < t->nupvals; i++)
            if (t->upv_names && t->upv_names[i]) gc_mark_ptr(J, t->upv_names[i]);
        for (uint16_t i = 0; i < t->nglob; i++)
            if (t->glob_names && t->glob_names[i]) gc_mark_ptr(J, t->glob_names[i]);
    }
    J->ic_stat[0] += t->nic * IC_WAYS;
    if (t->ic) {   // the caches keep what they name alive (so they survive collections)
        gc_mark_bytes(J, t->ic);
        struct ic* e = t->ic;
        for (uint32_t i = 0; i < t->nic * IC_WAYS; i++, e++) {
            if (!e->shape) continue;                       // an empty way: nothing to keep
            J->ic_stat[1]++;
            if ((uintptr_t)e->shape > 4096) gc_mark_ptr(J, e->shape);
            gc_mark_ptr(J, e->holder);
            gc_mark_ptr(J, e->hshape);
            gc_mark_ptr(J, e->proto);
            if (e->key) gc_mark_pkey(J, e->key);
        }
    }
}

void upval_trace(ojs* J, struct gch* g) {
    struct upval* u = (struct upval*)g;
    if (u->loc == &u->closed) gc_mark_value(J, u->closed);
}

void frame_trace(ojs* J, struct gch* g) {
    struct heapframe* h = (struct heapframe*)g;
    struct ojs_frame* f = &h->f;
    // live part of the heap frame: locals + operand stack up to sp while suspended; a
    // running frame syncs sp only at calls, so all of it (unused slots hold old values)
    jv* end = (f->sp && (f->flags & FRF_SUSPENDED)) ? f->sp : h->v + h->n;
    for (jv* v = h->v; v < end && v < h->v + h->n; v++) gc_mark_value(J, *v);
    gc_mark_ptr(J, f->fn);
    gc_mark_value(J, f->this_v);
    gc_mark_value(J, f->new_target);
    gc_mark_value(J, f->completion);
    gc_mark_value(J, f->resume_value);   // same: the resume value lives in this field between run_frame() and vm_run's entry read
    gc_mark_value(J, f->eval_vars);
    gc_mark_ptr(J, f->gen);
    for (struct upval* u = f->open; u; u = u->next_open) gc_mark_ptr(J, u);
    for (int i = 0; i < f->argc; i++) gc_mark_value(J, f->argv[i]);
}

// ---------------------------------------------------------------- upvalues

// A frame that captures many of its variables (the wrapper function of a bundle has thousands) would walk its whole open list for every capture:
// past UIDX_MIN open upvalues the frame gets a slot -> upvalue table, so a lookup is one load and a new upvalue is linked after the
// nearest open one above it (the list stays ordered by address, close_upvals pops a prefix).
#define UIDX_MIN 24
static struct upval* find_upval(ojs* J, struct ojs_frame* f, jv* slot) {
    if (f->uidx) {
        size_t i = (size_t)(slot - f->locals);
        if (i < f->uidx_n) {
            struct upval* u = f->uidx[i];
            if (u) return u;
            struct upval* hi = 0;
            for (size_t k = i + 1; k < f->uidx_n; k++) if (f->uidx[k]) { hi = f->uidx[k]; break; }
            u = (struct upval*)gc_alloc(J, GT_UPVAL, sizeof(struct upval));
            if (!u) return 0;
            u->loc = slot;
            if (hi) { u->next_open = hi->next_open; hi->next_open = u; }
            else { u->next_open = f->open; f->open = u; }
            f->uidx[i] = u;
            return u;
        }
    }
    struct upval** pp = &f->open;
    uint32_t steps = 0;
    while (*pp && (*pp)->loc > slot) { pp = &(*pp)->next_open; steps++; }
    if (*pp && (*pp)->loc == slot) return *pp;
    struct upval* u = (struct upval*)gc_alloc(J, GT_UPVAL, sizeof(struct upval));
    if (!u) return 0;
    u->loc = slot;
    u->next_open = *pp;
    *pp = u;
    if (steps >= UIDX_MIN && !f->uidx && !(f->flags & FRF_HEAP) && f->t && f->t->nlocals > UIDX_MIN) {
        struct upval** tab = (struct upval**)ojs_sys_malloc(sizeof(struct upval*) * f->t->nlocals);
        if (tab) {
            memset(tab, 0, sizeof(struct upval*) * f->t->nlocals);
            for (struct upval* o = f->open; o; o = o->next_open) {
                size_t i = (size_t)(o->loc - f->locals);
                if (i < f->t->nlocals) tab[i] = o;
            }
            f->uidx = tab;
            f->uidx_n = f->t->nlocals;
        }
    }
    return u;
}

struct upval* frame_upval(ojs* J, struct ojs_frame* f, int slot) { return find_upval(J, f, &f->locals[slot]); }

void close_upvals(ojs* J, struct ojs_frame* f, jv* from) {
    (void)J;
    while (f->open && f->open->loc >= from) {
        struct upval* u = f->open;
        if (f->uidx) { size_t i = (size_t)(u->loc - f->locals); if (i < f->uidx_n) f->uidx[i] = 0; }
        u->closed = *u->loc;
        gc_wb(J, u, u->closed);
        u->loc = &u->closed;
        f->open = u->next_open;
        u->next_open = 0;
    }
    if (f->uidx && !f->open) { ojs_sys_free(f->uidx); f->uidx = 0; f->uidx_n = 0; }
}

// ---------------------------------------------------------------- function objects

void func_trace(ojs* J, struct obj* o) {
    struct func* f = (struct func*)o;
    gc_mark_ptr(J, f->t);
    if (f->upv) {
        gc_mark_ptr(J, (char*)f->upv - offsetof(struct ptrarr, p));
        for (uint32_t i = 0; i < f->t->nupvals; i++) gc_mark_ptr(J, f->upv[i]);
    }
    gc_mark_value(J, f->home);
    gc_mark_value(J, f->fields);
    gc_mark_value(J, f->this_val);
    gc_mark_value(J, f->module);
}

void nfunc_trace(ojs* J, struct obj* o) {
    struct nfunc* f = (struct nfunc*)o;
    gc_mark_value(J, f->data);
    gc_mark_value(J, f->data2);
}

static struct obj* func_proto_for(ojs* J, struct ftempl* t) {
    if ((t->flags & TF_GENERATOR) && (t->flags & TF_ASYNC)) return J->I.async_gen_fn_proto;
    if (t->flags & TF_GENERATOR) return J->I.generator_fn_proto;
    if (t->flags & TF_ASYNC) return J->I.async_fn_proto;
    return J->I.function_proto;
}

int set_fn_length(ojs* J, struct obj* f, double len) {
    return obj_define_value(J, f, A(length), jv_number(len), PA_CONFIGURABLE);
}

// SetFunctionName: name (string or symbol) with an optional "get " / "set " prefix
int set_fn_name(ojs* J, struct obj* f, jv name, const char* prefix) {
    jv s;
    if (jv_is_sym(name)) {
        struct sym* y = jv_sym(name);
        if (jv_is_undef(y->desc)) s = jv_from_str(J->A->empty);
        else {
            struct sbuf b;
            sb_init(J, &b);
            sb_putc(&b, '[');
            sb_put_str(&b, str_flat(J, y->desc));
            sb_putc(&b, ']');
            s = sb_done(&b);
        }
    } else s = name;
    if (s == JV_EXC) return -1;
    if (prefix) {
        struct sbuf b;
        sb_init(J, &b);
        sb_puts(&b, prefix);
        sb_put_str(&b, str_flat(J, s));
        s = sb_done(&b);
        if (s == JV_EXC) return -1;
    }
    return obj_define_value(J, f, A(name), s, PA_CONFIGURABLE);
}

struct func* closure_new(ojs* J, struct ftempl* t, struct ojs_frame* parent, struct obj* proto) {
    if (!proto) proto = func_proto_for(J, t);
    struct func* f = (struct func*)obj_new(J, proto, OC_FUNCTION, sizeof(struct func));
    if (!f) return 0;
    f->base.flags |= OF_CALLABLE;
    if (t->flags & TF_CONSTRUCTOR) f->base.flags |= OF_CONSTRUCTOR;
    if (t->flags & TF_CLASS_CTOR) f->base.flags |= OF_CLASS_CTOR;
    f->t = t;
    f->home = JV_UNDEFINED;
    f->fields = JV_UNDEFINED;
    f->this_val = JV_UNDEFINED;
    f->module = parent && parent->fn ? parent->fn->module : JV_UNDEFINED;
    f->realm = JV_UNDEFINED;
    if (t->nupvals) {
        struct ptrarr* a = ptrarr_new(J, t->nupvals);
        if (!a) return 0;
        f->upv = (struct upval**)a->p;
        for (uint32_t i = 0; i < t->nupvals; i++) {
            const struct upval_desc* d = &t->upvals[i];
            struct upval* u;
            if (d->from_local) u = find_upval(J, parent, &parent->locals[d->index]);
            else u = parent && parent->fn && parent->fn->upv ? parent->fn->upv[d->index] : 0;
            if (!u) {
                // unreachable binding (e.g. eval environment slot absent): a fresh cell
                u = (struct upval*)gc_alloc(J, GT_UPVAL, sizeof(struct upval));
                if (!u) return 0;
                u->closed = JV_UNDEFINED;
                u->loc = &u->closed;
            }
            f->upv[i] = u;
        }
    }
    // length, name (prototype for constructors)
    if (set_fn_length(J, &f->base, t->length) < 0) return 0;
    if (!(t->flags & TF_CLASS_CTOR) || 1) {
        if (obj_define_value(J, &f->base, A(name), jv_from_str(t->name), PA_CONFIGURABLE) < 0) return 0;
    }
    if (t->flags & TF_GENERATOR) {
        struct obj* p = obj_new(J, (t->flags & TF_ASYNC) ? J->I.async_gen_proto : J->I.generator_proto, OC_OBJECT, 0);
        if (!p || obj_define_value(J, &f->base, A(prototype), jv_from_obj(p), PA_WRITABLE) < 0) return 0;
    } else if ((t->flags & TF_CONSTRUCTOR) && !(t->flags & TF_CLASS_CTOR)) {
        struct obj* p = obj_new_plain(J);
        if (!p) return 0;
        if (obj_define_value(J, p, A(constructor), jv_from_obj(&f->base), PA_HIDDEN) < 0) return 0;
        if (obj_define_value(J, &f->base, A(prototype), jv_from_obj(p), PA_WRITABLE) < 0) return 0;
    }
    return f;
}

struct obj* new_native(ojs* J, native_fn fn, const char* name, int length, int magic) {
    struct nfunc* f = (struct nfunc*)obj_new(J, J->I.function_proto, OC_NATIVE, sizeof(struct nfunc));
    if (!f) return 0;
    f->base.flags |= OF_CALLABLE;
    f->fn = fn;
    f->magic = magic;
    f->data = f->data2 = JV_UNDEFINED;
    if (set_fn_length(J, &f->base, length) < 0) return 0;
    struct str* nm = name ? atom_cstr(J, name) : J->A->empty;
    if (!nm || obj_define_value(J, &f->base, A(name), jv_from_str(nm), PA_CONFIGURABLE) < 0) return 0;
    return &f->base;
}

struct obj* new_native_ctor(ojs* J, native_fn fn, const char* name, int length, int magic, struct obj* proto) {
    struct obj* f = new_native(J, fn, name, length, magic);
    if (!f) return 0;
    f->flags |= OF_CONSTRUCTOR;
    ((struct nfunc*)f)->ctor_kind = 1;
    if (proto) {
        if (obj_define_value(J, f, A(prototype), jv_from_obj(proto), 0) < 0) return 0;
        if (obj_define_value(J, proto, A(constructor), jv_from_obj(f), PA_HIDDEN) < 0) return 0;
    }
    return f;
}

// ---------------------------------------------------------------- calls

static jv call_closure(ojs* J, struct func* fn, jv this_v, int argc, jv* argv, jv new_target);

jv vm_call(ojs* J, jv fv, jv this_v, int argc, jv* argv, jv new_target) {
    if (!jv_is_obj(fv)) return throw_type(J, "%S is not a function", jv_is_str(typeof_value(J, fv)) ? jv_str(typeof_value(J, fv)) : 0);
    struct obj* o = jv_obj(fv);
    if (!(o->flags & OF_CALLABLE)) return throw_type(J, "object is not a function");
    if (!jv_is_undef(new_target) && !(o->flags & OF_CONSTRUCTOR)) return throw_type(J, "object is not a constructor");
    if (++J->call_depth > 14000) { J->call_depth--; return throw_stack_overflow(J); }
    if (check_stack(J)) { J->call_depth--; return JV_EXC; }
    jv r;
    switch (obj_class(o)) {
    case OC_FUNCTION:
        r = call_closure(J, (struct func*)o, this_v, argc, argv, new_target);
        break;
    case OC_NATIVE: {
        struct nfunc* nf = (struct nfunc*)o;
        jv saved = J->native_new_target;
        struct obj* saved_callee = J->native_callee;
        J->native_new_target = new_target;
        J->native_callee = o;
        // natives get a padded argument vector: argv[i] for i < arity is always valid
        jv pad[8];
        jv* av = argv;
        if (argc < 8) {
            for (int i = 0; i < 8; i++) pad[i] = i < argc ? argv[i] : JV_UNDEFINED;
            av = pad;
        }
        r = nf->fn(J, this_v, argc, av, nf->magic);
        J->native_new_target = saved;
        J->native_callee = saved_callee;
        break;
    }
    case OC_BOUND: r = bound_call(J, o, this_v, argc, argv, new_target); break;
    case OC_PROXY: r = proxy_call(J, o, this_v, argc, argv, new_target); break;
    default: r = throw_type(J, "object is not a function"); break;
    }
    J->call_depth--;
    return r;
}

jv ojs_call_v(ojs* J, jv fn, jv this_v, int argc, jv* argv) { return vm_call(J, fn, this_v, argc, argv, JV_UNDEFINED); }

// Synthetic native frames: when a builtin (Array.map, JSON.stringify, ...) invokes a page
// callback, V8's stack shows the builtin between the callback frame and its caller
// ("at Array.map (<anonymous>)" — no source, so no line:col). Natives push one around the
// callback call; err_capture_stack walks the chain like any other frame. The templates are
// real heap ftempls rooted through the J->natf[] root range (a captured errobj keeps them
// alive through its frames valarr too). The template body is the lazy-stub shape: one
// OP_RETURN_UNDEF, no source.
static struct ftempl* nat_ftempl(ojs* J, const char* name) {
    for (int i = 0; i < J->nnatf; i++)
        if (!strcmp(J->natf_name[i], name)) return (struct ftempl*)JV_PTR(J->natf[i]);
    if (J->nnatf >= 12) return 0;
    int slot = J->nnatf;
    struct ftempl* t = (struct ftempl*)gc_alloc(J, GT_FTEMPL, sizeof(struct ftempl));
    if (!t) return 0;
    J->natf_name[slot] = name;          // root it BEFORE anything below can collect
    J->natf[slot] = jv_from_ptr(t);
    J->nnatf++;
    t->code = (uint8_t*)bytes_new(J, 1);
    t->consts = valarr_new(J, 1);
    if (!t->code || !t->consts) return t;
    t->code[0] = OP_RETURN_UNDEF;
    t->code_len = 1;
    t->name = atom_cstr(J, name);
    return t;
}

void ojs_nat_frame_push(ojs* J, const char* name) {
    if (J->nnatf_frames >= 12) return;
    struct ftempl* t = nat_ftempl(J, name);
    if (!t) return;
    struct ojs_frame* f = &J->natf_frames[J->nnatf_frames++];
    memset(f, 0, sizeof *f);            // no garbage pointers for the conservative scan
    f->prev = J->frame;
    f->t = t;
    f->pc = t->code;
    f->this_v = JV_UNDEFINED;
    J->frame = f;
}

void ojs_nat_frame_pop(ojs* J) {
    if (!J->nnatf_frames) return;
    J->frame = J->natf_frames[--J->nnatf_frames].prev;
}

jv ojs_construct_v(ojs* J, jv fn, int argc, jv* argv, jv new_target) {
    if (!is_constructor(fn)) return throw_type(J, "not a constructor");
    if (jv_is_undef(new_target)) new_target = fn;
    return vm_call(J, fn, JV_UNDEFINED, argc, argv, new_target);
}

jv invoke(ojs* J, jv v, pkey method, int argc, jv* argv) {
    jv f = obj_get_v(J, v, method);
    if (f == JV_EXC) return JV_EXC;
    return ojs_call_v(J, f, v, argc, argv);
}

// the this value for a non-strict function
static jv coerce_this(ojs* J, jv t) {
    if (jv_is_nullish(t)) return jv_from_obj(J->I.global);
    if (!jv_is_obj(t)) return to_object(J, t);
    return t;
}

static void frame_init(ojs* J, struct ojs_frame* f, struct func* fn, jv* block, uint32_t n, jv this_v, int argc, jv* argv, jv new_target) {
    struct ftempl* t = fn->t;
    memset(f, 0, sizeof *f);
    f->fn = fn;
    f->t = t;
    f->block = block;
    f->block_n = n;
    f->locals = block;
    f->stack = block + t->nlocals;
    f->sp = f->stack;
    f->pc = t->code;
    f->this_v = this_v;
    f->new_target = new_target;
    f->argc = argc;
    f->argv = argv;
    f->completion = JV_UNDEFINED;
    f->eval_vars = JV_UNDEFINED;
    // locals start undefined; operand slots are left as they are (see vm_mark_roots)
    (void)n;
    int np = t->nparams < argc ? t->nparams : argc;
    for (int i = 0; i < np; i++) block[i] = argv[i];
    for (uint32_t i = (uint32_t)np; i < t->nlocals; i++) block[i] = JV_UNDEFINED;
    if (t->this_slot >= 0) block[t->this_slot] = (t->flags & TF_DERIVED) ? JV_HOLE : this_v;
    if (t->newtarget_slot >= 0) block[t->newtarget_slot] = new_target;
    if (t->home_slot >= 0) block[t->home_slot] = fn->home;
    (void)J;
}

jv gen_create(ojs* J, struct func* fn, jv this_v, int argc, jv* argv, jv new_target);   // generator.c
jv async_start(ojs* J, struct func* fn, jv this_v, int argc, jv* argv, jv new_target);  // generator.c
jv default_ctor_call(ojs* J, struct func* fn, int argc, jv* argv, jv new_target);

static jv call_closure(ojs* J, struct func* fn, jv this_v, int argc, jv* argv, jv new_target) {
    struct ftempl* t = fn->t;
    if (t->flags & TF_LAZY && !lazy_compile_body(J, t)) return JV_EXC;
    if ((t->flags & TF_CLASS_CTOR) && jv_is_undef(new_target))
        return throw_type(J, "Class constructor %S cannot be invoked without 'new'", t->name);
    if (t->flags & TF_DEFAULT_CTOR) return default_ctor_call(J, fn, argc, argv, new_target);
    if (t->flags & TF_ARROW) this_v = fn->this_val;   // the call's this is ignored
    else if (!(t->flags & TF_STRICT)) {
        this_v = coerce_this(J, this_v);
        if (this_v == JV_EXC) return JV_EXC;
    }
    int is_ctor = !jv_is_undef(new_target);
    if (is_ctor && !(t->flags & TF_DERIVED)) {
        // [[Construct]] of a base constructor: OrdinaryCreateFromConstructor
        jv o = ordinary_create_from_ctor(J, new_target, J->I.object_proto, OC_OBJECT, 0);
        if (o == JV_EXC) return JV_EXC;
        this_v = o;
    }
    if (t->flags & (TF_GENERATOR | TF_ASYNC)) {
        if (t->flags & TF_GENERATOR) return gen_create(J, fn, this_v, argc, argv, new_target);
        return async_start(J, fn, this_v, argc, argv, new_target);
    }
    uint32_t n = (uint32_t)t->nlocals + t->stack_size;
    jv* block = vstack_alloc(J, n);
    if (!block) return JV_EXC;
    struct ojs_frame f;
    frame_init(J, &f, fn, block, n, this_v, argc, argv, new_target);
    if (is_ctor) f.flags |= FRF_CTOR;
    jv r = vm_run(J, &f);
    // the this binding may have been set by super() (possibly from an arrow)
    jv tv = t->this_slot >= 0 ? block[t->this_slot] : f.this_v;
    vstack_free(J, block, n);
    if (r == JV_EXC || !is_ctor) return r;
    // [[Construct]] result
    if (jv_is_obj(r)) return r;
    if (!(t->flags & TF_DERIVED)) return this_v;
    if (!jv_is_undef(r)) return throw_type(J, "Derived constructors may only return object or undefined");
    if (tv == JV_HOLE) return throw_ref(J, "Must call super constructor in derived class before accessing 'this' or returning from derived constructor");
    return tv;
}

// run a prepared top-level closure (eval code with environment upvalues)
jv vm_run_func(ojs* J, struct func* fn, jv this_v, jv new_target) {
    struct ftempl* t = fn->t;
    if (t->flags & TF_LAZY && !lazy_compile_body(J, t)) return JV_EXC;
    uint32_t n = (uint32_t)t->nlocals + t->stack_size;
    jv* block = vstack_alloc(J, n);
    if (!block) return JV_EXC;
    struct ojs_frame f;
    frame_init(J, &f, fn, block, n, this_v, 0, 0, new_target);
    jv r = vm_run(J, &f);
    vstack_free(J, block, n);
    return r;
}

// run a script / eval / module top-level function
jv vm_run_script(ojs* J, struct ftempl* t, jv this_v) {
    struct func* fn = closure_new(J, t, 0, 0);
    if (!fn) return JV_EXC;
    uint32_t n = (uint32_t)t->nlocals + t->stack_size;
    jv* block = vstack_alloc(J, n);
    if (!block) return JV_EXC;
    struct ojs_frame f;
    frame_init(J, &f, fn, block, n, this_v, 0, 0, JV_UNDEFINED);
    jv r = vm_run(J, &f);
    vstack_free(J, block, n);
    return r;
}

jv vm_run(ojs* J, struct ojs_frame* f);
static jv jit_run_frame(ojs* J, struct ojs_frame* f);

// the common call: a plain JS function (not a class constructor, generator or async
// function) called without new - vm_call + call_closure without their dispatch
#define TF_NOT_PLAIN (TF_CLASS_CTOR | TF_DEFAULT_CTOR | TF_GENERATOR | TF_ASYNC)
static inline jv call_plain(ojs* J, struct func* fn, jv this_v, int argc, jv* argv) {
    struct ftempl* t = fn->t;
    if (t->flags & TF_LAZY && !lazy_compile_body(J, t)) return JV_EXC;
    if (++J->call_depth > 14000 || check_stack(J)) {
        J->call_depth--;
        return throw_stack_overflow(J);
    }
    if (t->flags & TF_ARROW) this_v = fn->this_val;
    else if (!(t->flags & TF_STRICT) && !jv_is_obj(this_v)) {
        this_v = coerce_this(J, this_v);
        if (this_v == JV_EXC) { J->call_depth--; return JV_EXC; }
    }
    uint32_t n = (uint32_t)t->nlocals + t->stack_size;
    jv* block = vstack_alloc(J, n);
    if (!block) { J->call_depth--; return JV_EXC; }
    struct ojs_frame f;
    frame_init(J, &f, fn, block, n, this_v, argc, argv, JV_UNDEFINED);
    jv r = (t->jit && ojs_jit_mode) ? jit_run_frame(J, &f) : vm_run(J, &f);
#if defined(KERNEL) && KERNEL
    if (f.locals != block || f.block != block) {   // TEMP probe: see jit_call_fast's [frmc] guard
        extern int serial_printf(const char* fmt, ...);
        serial_printf("[frmc] call_plain frame clobbered: block=%p locals=%p blockf=%p\n",
                      (void*)block, (void*)f.locals, (void*)f.block);
        const uint64_t* w = (const uint64_t*)&f;
        for (size_t i = 0; i < sizeof f / 8; i++)
            serial_printf("[frmc]  +%d %p\n", (int)(i * 8), (void*)w[i]);
        extern void kpanic(const char* fmt, ...);
        kpanic("[frmc] call_plain frame fields overwritten");
    }
#endif
    vstack_free(J, block, n);
    J->call_depth--;
    return r;
}

static int jit_hot(ojs* J, struct ftempl* t);
#ifdef OJS_JIT_CHECK
static void jit_check_depth(struct ftempl* t, uint32_t pc_off, int depth);
#endif
static int jit_osr(ojs* J, struct ojs_frame* f, struct ftempl* t, uint8_t* pc, jv* res);
static jv jit_exec(ojs* J, struct ojs_frame* f, void* target);
#include "vm_run.c"
#include "jit.c"
