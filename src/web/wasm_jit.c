// WebAssembly baseline JIT (src/web/wasm_jit.c).
//
// Compiles the internal opcode stream (struct wasm_code, produced by compile_function in
// wasm.c) of a wasm function into native x86-64 code. The interpreter (exec) keeps running
// for every function that cannot be compiled: the JIT refuses functions that use anything
// outside its supported set, so a gap in support falls back instead of breaking semantics.
//
// Frame layout: identical to the interpreter's. opbase points at the locals (params first,
// then locals, zeroed by exec before entry); the operand stack grows above opbase in 8-byte
// slots; a v128 occupies two consecutive slots (low half first).
//
// Register convention inside generated code:
//   r15 = opbase, r13 = operand-stack byte offset above opbase (next free slot),
//   r12 = struct wjit_ctx* (fuel counter + poll callback). rbx, rbp, r12-r15 are pushed at
//   entry and popped at exit, so the generated function can be called from C without
//   disturbing caller-saved state.
//
// v128 ops use SSE2/SSSE3/SSE4.1 (paddd/paddw/pmullw/pmulld/addps/mulps/divps/pshufb and
// friends). The kernel's interrupt handlers are compiled -mno-sse and never touch XMM, and
// the wasm job runs in thread context only, so no special XMM saving is needed.
//
// Interrupts: every backward branch decrements a fuel counter and, on zero, calls a helper
// that resets it and runs the embedder's poll callback (the time budget); a nonzero return
// becomes a trap, exactly like the interpreter's POLL().
//
// Not supported (function refused, interpreter used): calls, memory/table ops, globals,
// select, drop, clz/ctz/popcnt, div/rem, scalar float min/max/rounding/comparisons.

#include "wasm.h"
#include "wcommon.h"
#include <string.h>

#if !(defined(KERNEL) && KERNEL)
#include <sys/mman.h>
#include <stdlib.h>
#endif

int wjit_run(uint8_t* code, wval* opbase, struct wjit_ctx* ctx);

// fix markers that do not name a stream word
#define WJF_EXIT_ZERO 0xFFFFFFFEu    // patch rel32 to the xor-eax/exit epilogue
#define WJF_TRAP_EXIT 0xFFFFFFFFu    // patch rel32 to the bare epilogue (rax = trap)

// ---------------------------------------------------------------------------
// emitter
// ---------------------------------------------------------------------------

struct wjfix { uint32_t word; uint32_t pos; };          // patch rel32 at pos, target = label for `word`

struct wj {
    uint8_t* c;
    uint32_t n, cap;
    struct wjfix fix[192]; uint32_t nfix;               // branch targets (stream word offsets or markers)
    struct wjfix lbl[1024]; uint32_t nlbl;              // stream word offset -> machine offset of that word's op
    int32_t loff;                                       // locals base: fp = opbase - (nparams+nlocals)*8
    int failed;
};

static void wje(struct wj* w, const void* b, uint32_t n) {
    if (w->failed) return;
    if (w->n + n > w->cap) {
        uint32_t nc = w->cap * 2;
        if (nc < w->n + n) nc = w->n + n;
        uint8_t* nb = (uint8_t*)w_realloc(w->c, nc);
        if (!nb) { w->failed = 1; return; }
        w->c = nb; w->cap = nc;
    }
    memcpy(w->c + w->n, b, n);
    w->n += n;
}
static void wj1(struct wj* w, uint8_t b) { wje(w, &b, 1); }
static void wj4(struct wj* w, uint32_t v) { wje(w, &v, 4); }
static void wj8(struct wj* w, uint64_t v) { wje(w, &v, 8); }

static void wj_note(struct wj* w, uint32_t word) {      // record machine offset of a stream word (op start)
    if (w->failed) return;
    if (w->nlbl >= (uint32_t)(sizeof w->lbl / sizeof w->lbl[0])) { w->failed = 1; return; }
    w->lbl[w->nlbl].word = word;
    w->lbl[w->nlbl].pos = w->n;
    w->nlbl++;
}
static int wj_find_label(struct wj* w, uint32_t word) {
    for (uint32_t i = 0; i < w->nlbl; i++) if (w->lbl[i].word == word) return (int)w->lbl[i].pos;
    return -1;
}
static void wj_addfix(struct wj* w, uint32_t word) {    // rel32 placeholder for a target word
    if (w->failed) return;
    if (w->nfix >= (uint32_t)(sizeof w->fix / sizeof w->fix[0])) { w->failed = 1; return; }
    w->fix[w->nfix].word = word;
    w->fix[w->nfix].pos = w->n;
    w->nfix++;
    wj4(w, 0);
}

static uint8_t wj_mr(int mod, int reg, int rm) { return (uint8_t)((mod << 6) | (reg << 3) | rm); }
static uint8_t wj_sib_top(void) { return 0x2F; }   // [r15 + r13*1 + disp8]: scale 0, index field 5 (REX.X -> r13), base field 7 (REX.B -> r15)   // [r15 + r13*1 + disp8]

enum { WJ_AX = 0, WJ_CX = 1, WJ_DX = 2 };

static void wj_st_imm32_top2(struct wj* w, uint32_t v, int extra);
static void* wj_exec_alloc(size_t n);
static void wj_exec_free(void* p, size_t n);

static void wj_ld_slot(struct wj* w, int reg, int i) {          // mov r64, [r15+r13-8*(i+1)]
    uint8_t b[] = { 0x4B, 0x8B, wj_mr(1, reg, 4), wj_sib_top(), (uint8_t)(int8_t)(-8 * (i + 1)) };
    wje(w, b, 5);
}
static void wj_st_slot(struct wj* w, int reg, int i) {
    uint8_t b[] = { 0x4B, 0x89, wj_mr(1, reg, 4), wj_sib_top(), (uint8_t)(int8_t)(-8 * (i + 1)) };
    wje(w, b, 5);
}
static void wj_ld_slot32(struct wj* w, int reg, int i) {
    uint8_t b[] = { 0x43, 0x8B, wj_mr(1, reg, 4), wj_sib_top(), (uint8_t)(int8_t)(-8 * (i + 1)) };
    wje(w, b, 5);
}

static void wj_ld_local(struct wj* w, int reg, uint32_t slot) { // mov r64, [r15 + slot*8 + loff]
    uint8_t b[] = { 0x49, 0x8B, wj_mr(2, reg, 7), 0, 0, 0, 0 };
    int32_t off = (int32_t)slot * 8 + w->loff;
    b[3] = (uint8_t)off; b[4] = (uint8_t)((uint32_t)off >> 8); b[5] = (uint8_t)((uint32_t)off >> 16); b[6] = (uint8_t)((uint32_t)off >> 24);
    wje(w, b, 7);
}
static void wj_st_local(struct wj* w, int reg, uint32_t slot) {
    uint8_t b[] = { 0x49, 0x89, wj_mr(2, reg, 7), 0, 0, 0, 0 };
    int32_t off = (int32_t)slot * 8 + w->loff;
    b[3] = (uint8_t)off; b[4] = (uint8_t)((uint32_t)off >> 8); b[5] = (uint8_t)((uint32_t)off >> 16); b[6] = (uint8_t)((uint32_t)off >> 24);
    wje(w, b, 7);
}

static void wj_ld_vslot(struct wj* w, int xr, int i) {          // movdqu xmm, [r15+r13-8*(i+1)]
    uint8_t b[] = { 0x66, 0xF3, 0x43, 0x0F, 0x6F, wj_mr(1, xr, 4), wj_sib_top(), (uint8_t)(int8_t)(-8 * (i + 1)) };
    wje(w, b, 8);
}
static void wj_st_vslot(struct wj* w, int xr, int i) {
    uint8_t b[] = { 0x66, 0xF3, 0x43, 0x0F, 0x7F, wj_mr(1, xr, 4), wj_sib_top(), (uint8_t)(int8_t)(-8 * (i + 1)) };
    wje(w, b, 8);
}
static void wj_ld_vlocal(struct wj* w, int xr, uint32_t slot) { // movdqu xmm, [r15 + slot*8 + loff]
    uint8_t b[] = { 0x66, 0xF3, 0x41, 0x0F, 0x6F, wj_mr(2, xr, 7), 0, 0, 0, 0 };
    int32_t off = (int32_t)slot * 8 + w->loff;
    b[6] = (uint8_t)off; b[7] = (uint8_t)((uint32_t)off >> 8); b[8] = (uint8_t)((uint32_t)off >> 16); b[9] = (uint8_t)((uint32_t)off >> 24);
    wje(w, b, 10);
}
static void wj_st_vlocal(struct wj* w, int xr, uint32_t slot) {
    uint8_t b[] = { 0x66, 0xF3, 0x41, 0x0F, 0x7F, wj_mr(2, xr, 7), 0, 0, 0, 0 };
    int32_t off = (int32_t)slot * 8 + w->loff;
    b[6] = (uint8_t)off; b[7] = (uint8_t)((uint32_t)off >> 8); b[8] = (uint8_t)((uint32_t)off >> 16); b[9] = (uint8_t)((uint32_t)off >> 24);
    wje(w, b, 10);
}
static void wj_ld_fslot(struct wj* w, int xr, int i, int f64) { // movss/movsd xmm, [slot]
    uint8_t b[] = { (uint8_t)(f64 ? 0xF2 : 0xF3), 0x43, 0x0F, 0x10, wj_mr(1, xr, 4), wj_sib_top(), (uint8_t)(int8_t)(-8 * (i + 1)) };
    wje(w, b, 7);
}
static void wj_st_fslot(struct wj* w, int xr, int i, int f64) {
    uint8_t b[] = { (uint8_t)(f64 ? 0xF2 : 0xF3), 0x43, 0x0F, 0x11, wj_mr(1, xr, 4), wj_sib_top(), (uint8_t)(int8_t)(-8 * (i + 1)) };
    wje(w, b, 7);
}

static void wj_push_r(struct wj* w) {                           // mov [r15+r13], rax; add r13, 8
    uint8_t b[] = { 0x4B, 0x89, wj_mr(1, 0, 4), wj_sib_top(), 0x00 };
    wje(w, b, 5);
    uint8_t a[] = { 0x49, 0x83, 0xC5, 0x08 };
    wje(w, a, 4);
}
static void wj_adj_sp(struct wj* w, int delta_slots) {
    if (delta_slots == 0) return;
    if (delta_slots > 0) { uint8_t b[] = { 0x49, 0x83, 0xC5, (uint8_t)(delta_slots * 8) }; wje(w, b, 4); }
    else { uint8_t b[] = { 0x49, 0x83, 0xED, (uint8_t)(-delta_slots * 8) }; wje(w, b, 4); }
}
static void wj_set_sp(struct wj* w, uint32_t slots) {           // mov r13d, slots*8
    uint8_t b[] = { 0x41, 0xBD, 0, 0, 0, 0 };
    uint32_t v = slots * 8;
    b[2] = (uint8_t)v; b[3] = (uint8_t)(v >> 8); b[4] = (uint8_t)(v >> 16); b[5] = (uint8_t)(v >> 24);
    wje(w, b, 6);
}

static void wj_mov_rax_imm64(struct wj* w, uint64_t v) {
    wj1(w, 0x48); wj1(w, 0xB8); wj8(w, v);
}
static void wj_push_i32(struct wj* w, uint32_t v) {             // mov eax, imm32; push rax
    wj1(w, 0xB8); wj4(w, v);
    wj_push_r(w);
}

// poll sequence at backward branch sites: fuel-- ; jnz ok ; ctx->poll(ctx); jnz trap-exit
static void wj_poll(struct wj* w) {
    static const uint8_t seq[] = {
        0x41, 0xFF, 0x04, 0x24,                  // dec dword [r12]  (modrm rm=100 -> SIB, base r12)
        0x0F, 0x85, 18, 0, 0, 0,                // jne .ok  (.ok is 18 bytes past the end of the rel32)
        0x4C, 0x89, 0xE7,                       // mov rdi, r12
        0x49, 0x8B, 0x44, 0x24, 0x08,           // mov rax, [r12+8]   (ctx->poll)
        0xFF, 0xD0,                             // call rax
        0x85, 0xC0,                             // test eax, eax
    };
    wje(w, seq, (uint32_t)sizeof seq);
    wj1(w, 0x0F); wj1(w, 0x85);                 // jne trap-exit (rax already holds the code)
    wj_addfix(w, WJF_TRAP_EXIT);
}

// carry the top `arity` slots to opbase+height, set sp, jump
static void wj_carry(struct wj* w, uint32_t height, uint32_t arity) {
    for (uint32_t k = 0; k < arity; k++) {
        wj_ld_slot(w, 0, (int)(arity - 1 - k));
        wj_st_local(w, 0, height + k);
    }
    wj_set_sp(w, height + arity);
}

static void wj_jmp_to(struct wj* w, uint32_t target, uint32_t wo_now) {
    if (target <= wo_now) {                             // backward (or self): poll first, like the interpreter
        wj_poll(w);
    }
    wj1(w, 0xE9);
    wj_addfix(w, target);
}

// ---------------------------------------------------------------------------
// per-op emitters
// ---------------------------------------------------------------------------

// binary i32: a at sp[-2], b at sp[-1]; result replaces a (upper 32 bits zeroed)
static void wj_bin_i32(struct wj* w, const uint8_t* rm_op, int opn, int b_in_ecx) {
    wj_ld_slot32(w, WJ_AX, 1);                          // mov eax, [slot1]
    wj_ld_slot32(w, b_in_ecx ? WJ_CX : WJ_DX, 0);
    wj_adj_sp(w, -1);
    wje(w, rm_op, (uint32_t)opn);                       // op eax, ecx/edx
    wj_st_slot(w, WJ_AX, 0);                            // mov [slot0(now a)], rax
}

static void wj_bin_i64(struct wj* w, const uint8_t* rm_op, int opn, int b_in_ecx) {
    wj_ld_slot(w, WJ_AX, 1);
    wj_ld_slot(w, b_in_ecx ? WJ_CX : WJ_DX, 0);
    wj_adj_sp(w, -1);
    wje(w, rm_op, (uint32_t)opn);
    wj_st_slot(w, WJ_AX, 0);
}

// cmp32: result 0/1 zero-extended in a 64-bit slot
static void wj_cmp32(struct wj* w, uint8_t setcc) {
    wj_ld_slot32(w, WJ_AX, 1);
    wj_ld_slot32(w, WJ_DX, 0);
    wj_adj_sp(w, -1);
    uint8_t cmp[] = { 0x39, wj_mr(3, WJ_DX, WJ_AX) };   // cmp eax, edx
    wje(w, cmp, 2);
    uint8_t set[] = { 0x0F, setcc, 0xC0 };// setcc al
    wje(w, set, 3);
    uint8_t mz[] = { 0x0F, 0xB6, 0xC0 };  // movzx eax, al
    wje(w, mz, 3);
    wj_st_slot(w, WJ_AX, 0);
}

static void wj_eqz32(struct wj* w) {
    wj_ld_slot32(w, WJ_AX, 0);
    uint8_t t[] = { 0x85, wj_mr(3, WJ_AX, WJ_AX) };     // test eax, eax
    wje(w, t, 2);
    uint8_t set[] = { 0x0F, 0x94, 0xC0 }; // sete al
    wje(w, set, 3);
    uint8_t mz[] = { 0x0F, 0xB6, 0xC0 };
    wje(w, mz, 3);
    wj_st_slot(w, WJ_AX, 0);
}

// binary SIMD: a = sp[-4..-3], b = sp[-2..-1]; xmm0 = a op xmm1; result to a's slots
static void wj_bin_simd(struct wj* w, const uint8_t* op, int opn) {
    wj_ld_vslot(w, 0, 3);
    wj_ld_vslot(w, 1, 1);
    wje(w, op, (uint32_t)opn);
    wj_st_vslot(w, 0, 3);
    wj_adj_sp(w, -2);
}

// splat: scalar at top; build in xmm0 via movd (+widening); push 2 slots
static void wj_splat(struct wj* w, int kind /*0=i8,1=i16,2=i32/f32*/) {
    wj_ld_slot32(w, WJ_AX, 0);
    wj_adj_sp(w, -1);
    uint8_t movd[] = { 0x66, 0x0F, 0x6E, 0xC0 };  // movd xmm0, eax
    wje(w, movd, 4);
    if (kind == 0) {
        static const uint8_t bw[] = { 0x66, 0x0F, 0x60, 0xC0 }; // punpcklbw xmm0, xmm0
        wje(w, bw, 4);
    }
    if (kind <= 1) {
        static const uint8_t wd[] = { 0x66, 0x0F, 0x61, 0xC0 }; // punpcklwd xmm0, xmm0
        wje(w, wd, 4);
    }
    static const uint8_t sh[] = { 0x66, 0x0F, 0x70, 0xC0, 0x00 }; // pshufd xmm0, xmm0, 0
    wje(w, sh, 5);
    wj_st_vslot(w, 0, -1);                              // movdqu [r15+r13], xmm0 (i = -1 => disp 0)
    wj_adj_sp(w, 2);
}

// extract lane from the top v128 into a 64-bit (zero-upper) slot
static void wj_extract(struct wj* w, uint32_t lane, int kind /*0=i16s,1=i32/f32*/) {
    wj_ld_vslot(w, 0, 1);                               // movdqu xmm0, [r13-16]
    wj_adj_sp(w, -2);
    if (kind == 0) {
        uint8_t ex[] = { 0x66, 0x0F, 0xC5, 0xC0, (uint8_t)lane };  // pextrw eax, xmm0, lane
        wje(w, ex, 5);
        uint8_t sx[] = { 0x0F, 0xBF, 0xC0 };                       // movsx eax, ax
        wje(w, sx, 3);
    } else {
        uint8_t ex[] = { 0x66, 0x0F, 0x3A, 0x16, 0xC0, (uint8_t)lane }; // pextrd eax, xmm0, lane
        wje(w, ex, 6);
    }
    wj_st_slot(w, WJ_AX, -1);                           // mov [r15+r13], rax  (i = -1 => disp 0)
    wj_adj_sp(w, 1);
}

// replace lane: v128 at sp[-3..-2], scalar at sp[-1]
static void wj_replace(struct wj* w, uint32_t lane, int kind /*0=i16,1=i32/f32*/) {
    wj_ld_vslot(w, 0, 2);                               // movdqu xmm0, [r13-24]
    wj_ld_slot32(w, WJ_AX, 0);                          // mov eax, [r13-8]
    if (kind == 0) {
        uint8_t in[] = { 0x66, 0x0F, 0xC4, 0xC0, (uint8_t)lane };  // pinsrw xmm0, eax, lane
        wje(w, in, 5);
    } else {
        uint8_t in[] = { 0x66, 0x0F, 0x3A, 0x22, 0xC0, (uint8_t)lane }; // pinsrd
        wje(w, in, 6);
    }
    wj_st_vslot(w, 0, 2);
    wj_adj_sp(w, -1);
}

// scalar float binary (f32 or f64); slots hold the raw bits
static void wj_bin_float(struct wj* w, int f64, uint8_t op) {
    wj_ld_fslot(w, 0, 1, f64);
    wj_ld_fslot(w, 1, 0, f64);
    wj_adj_sp(w, -1);
    uint8_t o[] = { (uint8_t)(f64 ? 0xF2 : 0xF3), 0x0F, op, 0xC1 };
    wje(w, o, 4);
    if (!f64) {                                         // zero the upper dword of the result slot
        wj_st_imm32_top2(w, 0, -4);
    }
    wj_st_fslot(w, 0, 0, f64);
}

// store imm32 into the dword at r15+r13-8*(i+1)+extra (for f32 upper-half zeroing)
static void wj_st_imm32_top2(struct wj* w, uint32_t v, int extra) {
    uint8_t b[] = { 0x43, 0xC7, wj_mr(1, 0, 4), wj_sib_top(), (uint8_t)(int8_t)extra };
    wje(w, b, 5);
    wj4(w, v);
}

// ---------------------------------------------------------------------------
// executable memory
// ---------------------------------------------------------------------------

static void* wj_exec_alloc(size_t n) {
#if defined(KERNEL) && KERNEL
    return kmalloc(n);      // the kernel's pages are all executable (same model as the ojs JIT)
#else
    void* p = mmap(0, n, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? 0 : p;
#endif
}
static void wj_exec_free(void* p, size_t n) {
#if defined(KERNEL) && KERNEL
    (void)n;
    kfree(p);
#else
    munmap(p, n);
#endif
}

// ---------------------------------------------------------------------------
// compile one function
// ---------------------------------------------------------------------------

static void wj_prologue(struct wj* w) {
    static const uint8_t p[] = {
        0x55,                                           // push rbp
        0x53,                                           // push rbx
        0x41, 0x54,                                     // push r12
        0x41, 0x55,                                     // push r13
        0x41, 0x56,                                     // push r14
        0x41, 0x57,                                     // push r15
        0x48, 0x83, 0xEC, 0x08,                         // sub rsp, 8 (align for helper calls)
        0x49, 0x89, 0xFF,                               // mov r15, rdi (opbase)
        0x41, 0xBD, 0, 0, 0, 0,                         // mov r13d, 0
        0x49, 0x89, 0xF4,                               // mov r12, rsi (ctx)
    };
    wje(w, p, (uint32_t)sizeof p);
}
static void wj_epilogue(struct wj* w) {
    static const uint8_t p[] = {
        0x48, 0x83, 0xC4, 0x08,                         // add rsp, 8
        0x41, 0x5F,                                     // pop r15
        0x41, 0x5E,                                     // pop r14
        0x41, 0x5D,                                     // pop r13
        0x41, 0x5C,                                     // pop r12
        0x5B,                                           // pop rbx
        0x5D,                                           // pop rbp
        0xC3,                                           // ret
    };
    wje(w, p, (uint32_t)sizeof p);
}

// entry: generated code receives opbase in rdi, ctx in rsi; returns the trap code in rax.
// The generated function saves/restores every callee-saved register itself.
int wjit_run(uint8_t* code, wval* opbase, struct wjit_ctx* ctx) {
    int trap;
    __asm__ volatile (
        "call *%2\n\t"
        : "=a"(trap)
        : "D"(opbase), "r"(code), "S"(ctx)
        : "cc", "memory",
          "rcx", "rdx", "r8", "r9", "r10", "r11",
          "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
          "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15"
    );
    return trap;
}

int wasm_jit_compile(struct wasm_code* code) {
    if (!code->ncode) return -1;
    struct wj wbuf;
    memset(&wbuf, 0, sizeof wbuf);
    struct wj* w = &wbuf;
    w->loff = -(int32_t)(code->nparams + code->nlocals) * 8;    // locals live below opbase
    w->cap = 16384;
    w->c = (uint8_t*)w_malloc(w->cap);
    if (!w->c) return -1;

    wj_prologue(w);

    uint32_t wo = 0;
    while (wo < code->ncode && !w->failed) {
        wj_note(w, wo);
        uint32_t op = code->code[wo]; wo++;
        switch (op) {
        case 0x00: {                                    // unreachable
            wj1(w, 0xB8); wj4(w, WTRAP_UNREACHABLE);
            wj1(w, 0xE9); wj_addfix(w, WJF_TRAP_EXIT);
            break;
        }
        case 0x01: break;                               // nop
        case 0x04: {                                    // if [target] (always forward)
            uint32_t t = code->code[wo]; wo++;
            wj_ld_slot32(w, WJ_AX, 0);
            wj_adj_sp(w, -1);
            uint8_t t_[] = { 0x85, wj_mr(3, WJ_AX, WJ_AX) };
            wje(w, t_, 2);
            wj1(w, 0x0F); wj1(w, 0x84); wj_addfix(w, t);
            break;
        }
        case 0x0C: {                                    // br [t,h,a]
            uint32_t t = code->code[wo], h = code->code[wo + 1], a = code->code[wo + 2]; wo += 3;
            wj_carry(w, h, a);
            wj_jmp_to(w, t, wo);
            break;
        }
        case 0x0D: {                                    // br_if [t,h,a]
            uint32_t t = code->code[wo], h = code->code[wo + 1], a = code->code[wo + 2]; wo += 3;
            wj_ld_slot32(w, WJ_AX, 0);
            wj_adj_sp(w, -1);
            uint8_t t_[] = { 0x85, wj_mr(3, WJ_AX, WJ_AX) };
            wje(w, t_, 2);
            wj1(w, 0x0F); wj1(w, 0x84); wj_addfix(w, WJF_TRAP_EXIT); // placeholder; patched below
            uint32_t jpos = w->fix[w->nfix - 1].pos;
            w->nfix--;
            if (t <= wo) wj_poll(w);
            wj_carry(w, h, a);
            wj1(w, 0xE9); wj_addfix(w, t);
            int32_t rel = (int32_t)w->n - (int32_t)(jpos + 4);
            w->c[jpos] = (uint8_t)rel;
            w->c[jpos + 1] = (uint8_t)((uint32_t)rel >> 8);
            w->c[jpos + 2] = (uint8_t)((uint32_t)rel >> 16);
            w->c[jpos + 3] = (uint8_t)((uint32_t)rel >> 24);
            break;
        }
        case 0x0F: {                                    // return: top-nr -> fp[0..nr-1]
            uint32_t nr = code->nresults;
            for (uint32_t k = 0; k < nr; k++) {
                wj_ld_slot(w, WJ_AX, (int)(nr - 1 - k));
                wj_st_local(w, WJ_AX, k);
            }
            wj_set_sp(w, nr);
            wj1(w, 0xE9); wj_addfix(w, WJF_EXIT_ZERO);
            break;
        }
        case 0x20: {                                    // local.get [k]
            uint32_t k = code->code[wo]; wo++;
            wj_ld_local(w, WJ_AX, k);
            wj_push_r(w);
            break;
        }
        case 0x21: {                                    // local.set [k]
            uint32_t k = code->code[wo]; wo++;
            wj_ld_slot(w, WJ_AX, 0);
            wj_st_local(w, WJ_AX, k);
            wj_adj_sp(w, -1);
            break;
        }
        case 0x22: {                                    // local.tee [k]
            uint32_t k = code->code[wo]; wo++;
            wj_ld_slot(w, WJ_AX, 0);
            wj_st_local(w, WJ_AX, k);
            break;
        }
        case 0x41: {                                    // i32.const [w] (slot = zero-extended)
            uint32_t v = code->code[wo]; wo++;
            wj_push_i32(w, v);
            break;
        }
        case 0x42: {                                    // i64.const [lo,hi]
            uint64_t lo = code->code[wo], hi = code->code[wo + 1]; wo += 2;
            wj_mov_rax_imm64(w, (hi << 32) | lo);
            wj_push_r(w);
            break;
        }
        case 0x43: {                                    // f32.const [w] (u64 = 0, u32 = bits)
            uint32_t v = code->code[wo]; wo++;
            wj_push_i32(w, v);
            break;
        }
        case 0x44: {                                    // f64.const [lo,hi]
            uint64_t lo = code->code[wo], hi = code->code[wo + 1]; wo += 2;
            wj_mov_rax_imm64(w, (hi << 32) | lo);
            wj_push_r(w);
            break;
        }
        case 0x45: wj_eqz32(w); break;
        // i32 comparisons
        case 0x46: wj_cmp32(w, 0x94); break;            // eq
        case 0x47: wj_cmp32(w, 0x95); break;            // ne
        case 0x48: wj_cmp32(w, 0x9C); break;            // lt_s
        case 0x49: wj_cmp32(w, 0x92); break;            // lt_u
        case 0x4A: wj_cmp32(w, 0x9F); break;            // gt_s
        case 0x4B: wj_cmp32(w, 0x97); break;            // gt_u
        case 0x4C: wj_cmp32(w, 0x9E); break;            // le_s
        case 0x4D: wj_cmp32(w, 0x96); break;            // le_u
        case 0x4E: wj_cmp32(w, 0x9D); break;            // ge_s
        case 0x4F: wj_cmp32(w, 0x93); break;            // ge_u
        // i32 arithmetic
        case 0x6A: { static const uint8_t o[] = { 0x01, 0xC8 }; wj_bin_i32(w, o, 2, 1); break; }  // add
        case 0x6B: { static const uint8_t o[] = { 0x29, 0xC8 }; wj_bin_i32(w, o, 2, 1); break; }  // sub
        case 0x6C: { static const uint8_t o[] = { 0x0F, 0xAF, 0xC1 }; wj_bin_i32(w, o, 3, 1); break; }  // imul eax, ecx
        case 0x71: { static const uint8_t o[] = { 0x21, 0xC8 }; wj_bin_i32(w, o, 2, 1); break; }  // and
        case 0x72: { static const uint8_t o[] = { 0x09, 0xC8 }; wj_bin_i32(w, o, 2, 1); break; }  // or
        case 0x73: { static const uint8_t o[] = { 0x31, 0xC8 }; wj_bin_i32(w, o, 2, 1); break; }  // xor
        case 0x74: { static const uint8_t o[] = { 0xD3, 0xE0 }; wj_bin_i32(w, o, 2, 1); break; }      // shl eax, cl
        case 0x75: { static const uint8_t o[] = { 0xD3, 0xF8 }; wj_bin_i32(w, o, 2, 1); break; }      // sar
        case 0x76: { static const uint8_t o[] = { 0xD3, 0xE8 }; wj_bin_i32(w, o, 2, 1); break; }      // shr
        case 0x77: { static const uint8_t o[] = { 0xD3, 0xC0 }; wj_bin_i32(w, o, 2, 1); break; }      // rol
        case 0x78: { static const uint8_t o[] = { 0xD3, 0xC8 }; wj_bin_i32(w, o, 2, 1); break; }      // ror
        // i64 arithmetic
        case 0x7C: { static const uint8_t o[] = { 0x48, 0x01, 0xC8 }; wj_bin_i64(w, o, 3, 1); break; }
        case 0x7D: { static const uint8_t o[] = { 0x48, 0x29, 0xC8 }; wj_bin_i64(w, o, 3, 1); break; }
        case 0x7E: { static const uint8_t o[] = { 0x48, 0x0F, 0xAF, 0xC1 }; wj_bin_i64(w, o, 4, 1); break; }
        case 0x83: { static const uint8_t o[] = { 0x48, 0x21, 0xC8 }; wj_bin_i64(w, o, 3, 1); break; }
        case 0x84: { static const uint8_t o[] = { 0x48, 0x09, 0xC8 }; wj_bin_i64(w, o, 3, 1); break; }
        case 0x85: { static const uint8_t o[] = { 0x48, 0x31, 0xC8 }; wj_bin_i64(w, o, 3, 1); break; }
        case 0x86: { static const uint8_t o[] = { 0x48, 0xD3, 0xE0 }; wj_bin_i64(w, o, 3, 1); break; }
        case 0x87: { static const uint8_t o[] = { 0x48, 0xD3, 0xF8 }; wj_bin_i64(w, o, 3, 1); break; }
        case 0x88: { static const uint8_t o[] = { 0x48, 0xD3, 0xE8 }; wj_bin_i64(w, o, 3, 1); break; }
        case 0x89: { static const uint8_t o[] = { 0x48, 0xD3, 0xC0 }; wj_bin_i64(w, o, 3, 1); break; }
        case 0x8A: { static const uint8_t o[] = { 0x48, 0xD3, 0xC8 }; wj_bin_i64(w, o, 3, 1); break; }
        // f32/f64 arithmetic (bits on the stack)
        case 0x92: wj_bin_float(w, 0, 0x58); break;     // f32.add
        case 0x93: wj_bin_float(w, 0, 0x5C); break;     // f32.sub
        case 0x94: wj_bin_float(w, 0, 0x59); break;     // f32.mul
        case 0x95: wj_bin_float(w, 0, 0x5E); break;     // f32.div
        case 0x8B: {                                    // f32.abs: and dword [slot], 0x7FFFFFFF
            static const uint8_t o[] = { 0x43, 0x81, 0, 0x2F, (uint8_t)(int8_t)-8 };
            uint8_t b[sizeof o]; memcpy(b, o, sizeof o); b[2] = wj_mr(1, 4, 4);
            wje(w, b, 5); wj4(w, 0x7FFFFFFFu);
            break;
        }
        case 0x8C: {                                    // f32.neg: xor dword [slot], 0x80000000
            static const uint8_t o[] = { 0x43, 0x81, 0, 0x2F, (uint8_t)(int8_t)-8 };
            uint8_t b[sizeof o]; memcpy(b, o, sizeof o); b[2] = wj_mr(1, 6, 4);
            wje(w, b, 5); wj4(w, 0x80000000u);
            break;
        }
        case 0xA0: wj_bin_float(w, 1, 0x58); break;     // f64.add
        case 0xA1: wj_bin_float(w, 1, 0x5C); break;
        case 0xA2: wj_bin_float(w, 1, 0x59); break;
        case 0xA3: wj_bin_float(w, 1, 0x5E); break;
        case 0x99: {                                    // f64.abs: and qword [slot], imm64
            wj_mov_rax_imm64(w, 0x7FFFFFFFFFFFFFFFull);
            uint8_t b[] = { 0x4B, 0x21, wj_mr(1, 0, 4), 0x2F, (uint8_t)(int8_t)-8 };
            wje(w, b, 5);
            break;
        }
        case 0x9A: {                                    // f64.neg: xor qword [slot], imm64
            wj_mov_rax_imm64(w, 0x8000000000000000ull);
            uint8_t b[] = { 0x4B, 0x31, wj_mr(1, 0, 4), 0x2F, (uint8_t)(int8_t)-8 };
            wje(w, b, 5);
            break;
        }
        // conversions
        case 0xA7:                                      // i32.wrap_i64
        case 0xBC: {                                    // i32.reinterpret_f32
            wj_ld_slot32(w, WJ_AX, 0);
            wj_st_slot(w, WJ_AX, 0);
            break;
        }
        case 0xAC: {                                    // i64.extend_i32_s
            uint8_t b[] = { 0x4B, 0x63, wj_mr(1, 0, 4), 0x2F, (uint8_t)(int8_t)-8 }; // movsxd rax, dword [slot]
            wje(w, b, 5);
            wj_st_slot(w, WJ_AX, 0);
            break;
        }
        case 0xAD: {                                    // i64.extend_i32_u
            wj_ld_slot32(w, WJ_AX, 0);
            wj_st_slot(w, WJ_AX, 0);
            break;
        }
        case 0xB2: {                                    // i32 -> f32 (signed): cvtsi2ss xmm, eax
            wj_ld_slot32(w, WJ_AX, 0);
            uint8_t cv[] = { 0xF3, 0x0F, 0x2A, 0xC0 };
            wje(w, cv, 4);
            wj_st_imm32_top2(w, 0, -4);                 // zero upper dword of the slot
            wj_st_fslot(w, 0, 0, 0);
            break;
        }
        case 0xB3: {                                    // i32 -> f32 (unsigned, via 64-bit)
            wj_ld_slot32(w, WJ_AX, 0);                  // zero-extends into rax
            uint8_t cv[] = { 0xF3, 0x48, 0x0F, 0x2A, 0xC0 };  // cvtsi2ss xmm, rax
            wje(w, cv, 5);
            wj_st_imm32_top2(w, 0, -4);
            wj_st_fslot(w, 0, 0, 0);
            break;
        }
        case 0xB7: {                                    // i32 -> f64 (signed)
            wj_ld_slot32(w, WJ_AX, 0);
            uint8_t cv[] = { 0xF2, 0x0F, 0x2A, 0xC0 };
            wje(w, cv, 4);
            wj_st_fslot(w, 0, 0, 1);
            break;
        }
        case 0xB8: {                                    // i32 -> f64 (unsigned, via 64-bit)
            wj_ld_slot32(w, WJ_AX, 0);
            uint8_t cv[] = { 0xF2, 0x48, 0x0F, 0x2A, 0xC0 };
            wje(w, cv, 5);
            wj_st_fslot(w, 0, 0, 1);
            break;
        }
        case 0xBB: {                                    // f32 -> f64
            wj_ld_fslot(w, 0, 0, 0);
            uint8_t cv[] = { 0xF3, 0x0F, 0x5A, wj_mr(3, 0, 0) };  // cvtss2sd xmm0, xmm0
            wje(w, cv, 4);
            wj_st_fslot(w, 0, 0, 1);
            break;
        }
        case 0xBD: break;                               // f64.reinterpret_i64: no-op
        // v128 local ops (slot index k; the v128 occupies slots k and k+1)
        case 0x120: {                                   // local.get (v128)
            uint32_t k = code->code[wo]; wo++;
            wj_ld_vlocal(w, 0, k);
            wj_st_vslot(w, 0, -1);                      // movdqu [r15+r13], xmm0
            wj_adj_sp(w, 2);
            break;
        }
        case 0x121: {                                   // local.set (v128)
            uint32_t k = code->code[wo]; wo++;
            wj_ld_vslot(w, 0, 1);
            wj_st_vlocal(w, 0, k);
            wj_adj_sp(w, -2);
            break;
        }
        case 0x122: {                                   // local.tee (v128)
            uint32_t k = code->code[wo]; wo++;
            wj_ld_vslot(w, 0, 1);
            wj_st_vlocal(w, 0, k);
            break;
        }
        default: {
            if (op >= 0x140 && op <= 0x23F) {
                uint32_t sub = op - 0x140;
                switch (sub) {
                case 12: {                              // v128.const [w0..w3]
                    uint32_t w0 = code->code[wo], w1 = code->code[wo + 1], w2 = code->code[wo + 2], w3 = code->code[wo + 3]; wo += 4;
                    wj_mov_rax_imm64(w, (uint64_t)w1 << 32 | w0);
                    uint8_t b[] = { 0x4B, 0x89, wj_mr(1, 0, 4), 0x2F, 0x00 };
                    wje(w, b, 5);                       // mov [r15+r13], rax
                    wj_mov_rax_imm64(w, (uint64_t)w3 << 32 | w2);
                    uint8_t b2[] = { 0x4B, 0x89, wj_mr(1, 0, 4), 0x2F, 0x08 };
                    wje(w, b2, 5);                      // mov [r15+r13+8], rax
                    wj_adj_sp(w, 2);
                    break;
                }
                case 13: {                              // i8x16.shuffle [16 bytes as 4 words]
                    wj_ld_vslot(w, 0, 3);
                    wj_ld_vslot(w, 1, 1);
                    wj_adj_sp(w, -2);
                    // the 16 mask bytes live in 4 little-endian words: word0 = bytes 0..3, etc.
                    uint64_t m0 = (uint64_t)code->code[wo] | ((uint64_t)code->code[wo + 1] << 32);
                    uint64_t m1 = (uint64_t)code->code[wo + 2] | ((uint64_t)code->code[wo + 3] << 32);
                    wo += 4;                            // 4 stream words = 16 mask bytes
                    wj_mov_rax_imm64(w, m0);
                    uint8_t mq[] = { 0x66, 0x48, 0x0F, 0x6E, wj_mr(3, 2, WJ_AX) };  // movq xmm2, rax
                    wje(w, mq, 5);
                    wj_mov_rax_imm64(w, m1);
                    uint8_t pi[] = { 0x66, 0x48, 0x0F, 0x3A, 0x22, wj_mr(3, 2, WJ_AX), 0x01 }; // pinsrq xmm2, rax, 1
                    wje(w, pi, 7);
                    uint8_t ps[] = { 0x66, 0x0F, 0x38, 0x00, wj_mr(3, 0, 2) };                  // pshufb xmm0, xmm2
                    wje(w, ps, 5);
                    wj_st_vslot(w, 0, 1);               // result to a's slots (now at sp[-2..-1])
                    break;
                }
                case 15: wj_splat(w, 0); break;         // i8x16.splat
                case 16: wj_splat(w, 1); break;         // i16x8.splat
                case 17: case 19: wj_splat(w, 2); break; // i32x4/f32x4.splat
                case 24: case 25: {                     // i16x8.extract_lane_s/u
                    uint32_t l = code->code[wo]; wo++;
                    wj_extract(w, l, 0);
                    break;
                }
                case 27: case 31: {                     // i32x4/f32x4.extract_lane
                    uint32_t l = code->code[wo]; wo++;
                    wj_extract(w, l, 1);
                    break;
                }
                case 26: {                              // i16x8.replace_lane
                    uint32_t l = code->code[wo]; wo++;
                    wj_replace(w, l, 0);
                    break;
                }
                case 28: case 32: {                     // i32x4/f32x4.replace_lane
                    uint32_t l = code->code[wo]; wo++;
                    wj_replace(w, l, 1);
                    break;
                }
                case 142: { static const uint8_t o[] = { 0x66, 0x0F, 0xFD, 0xC1 }; wj_bin_simd(w, o, 4); break; }  // i16x8.add
                case 149: { static const uint8_t o[] = { 0x66, 0x0F, 0xD5, 0xC1 }; wj_bin_simd(w, o, 4); break; }  // i16x8.mul
                case 174: { static const uint8_t o[] = { 0x66, 0x0F, 0xFE, 0xC1 }; wj_bin_simd(w, o, 4); break; }  // i32x4.add
                case 181: { static const uint8_t o[] = { 0x66, 0x0F, 0x38, 0x40, 0xC1 }; wj_bin_simd(w, o, 5); break; } // i32x4.mul
                case 228: { static const uint8_t o[] = { 0x0F, 0x58, 0xC1 }; wj_bin_simd(w, o, 3); break; }        // f32x4.add
                case 230: { static const uint8_t o[] = { 0x0F, 0x59, 0xC1 }; wj_bin_simd(w, o, 3); break; }        // f32x4.mul
                case 231: { static const uint8_t o[] = { 0x0F, 0x5E, 0xC1 }; wj_bin_simd(w, o, 3); break; }        // f32x4.div
                default: w->failed = 1; break;
                }
                break;
            }
            w->failed = 1;                              // unsupported op -> interpreter
            break;
        }
        }
    }

    if (w->failed) { w_free(w->c); return -1; }

    // exit-zero epilogue (fix marker WJF_EXIT_ZERO) and the bare trap epilogue
    uint32_t exit_zero = w->n;
    uint8_t xz[] = { 0x31, 0xC0 };                      // xor eax, eax
    wje(w, xz, 2);
    uint32_t trap_exit = w->n;
    wj_epilogue(w);

    // patch everything
    for (uint32_t i = 0; i < w->nfix; i++) {
        uint32_t target;
        if (w->fix[i].word == WJF_EXIT_ZERO) target = exit_zero;
        else if (w->fix[i].word == WJF_TRAP_EXIT) target = trap_exit;
        else {
            int m = wj_find_label(w, w->fix[i].word);
            if (m < 0) { w_free(w->c); return -1; }
            target = (uint32_t)m;
        }
        int32_t rel = (int32_t)target - (int32_t)(w->fix[i].pos + 4);
        w->c[w->fix[i].pos] = (uint8_t)rel;
        w->c[w->fix[i].pos + 1] = (uint8_t)((uint32_t)rel >> 8);
        w->c[w->fix[i].pos + 2] = (uint8_t)((uint32_t)rel >> 16);
        w->c[w->fix[i].pos + 3] = (uint8_t)((uint32_t)rel >> 24);
    }

    // move into the final buffer
#if !(defined(KERNEL) && KERNEL)
    if (getenv("WASM_JIT_DUMP")) {
        static int dump_i;
        char nm[64];
        snprintf(nm, sizeof nm, "/tmp/wjit%d.bin", dump_i);
        FILE* f = fopen(nm, "wb");
        if (f) { fwrite(w->c, 1, w->n, f); fclose(f); }
        snprintf(nm, sizeof nm, "/tmp/wjit%d.txt", dump_i);
        f = fopen(nm, "w");
        if (f) {
            for (uint32_t i = 0; i < code->ncode; i++) fprintf(f, "%u ", code->code[i]);
            fprintf(f, "\n");
            fclose(f);
        }
        fprintf(stderr, "[wjdump] %d ncode=%u size=%u\n", dump_i, code->ncode, w->n);
        dump_i++;
    }
#endif
    uint8_t* out = (uint8_t*)wj_exec_alloc(w->n);
    if (!out) { w_free(w->c); return -1; }
    memcpy(out, w->c, w->n);
    w_free(w->c);
    code->jit = out;
    code->jit_n = w->n;
    return 0;
}

void wasm_jit_free(struct wasm_code* code) {
    if (code->jit) {
        wj_exec_free(code->jit, code->jit_n);
        code->jit = 0;
        code->jit_n = 0;
    }
}
