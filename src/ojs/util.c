// util.c — formatting, exception helpers, stack depth checks.

#include "ojs_int.h"
#include "atoms.h"
#include "vm.h"

#ifndef KERNEL
// host builds (wbrowse/test harnesses) have no serial line: route to stderr
#include <stdarg.h>
#include <stdio.h>
void serial_printf(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}
#endif

// ---------------------------------------------------------------- formatting

static int put(char* out, int cap, int n, char c) {
    if (n < cap - 1) out[n] = c;
    return n + 1;
}

int ojs_vsnprintf(char* out, int cap, const char* fmt, va_list ap) {
    int n = 0;
    for (const char* f = fmt; *f; f++) {
        if (*f != '%') { n = put(out, cap, n, *f); continue; }
        f++;
        int lng = 0;
        while (*f == 'l') { lng++; f++; }
        switch (*f) {
        case '%': n = put(out, cap, n, '%'); break;
        case 'c': n = put(out, cap, n, (char)va_arg(ap, int)); break;
        case 's': {
            const char* s = va_arg(ap, const char*);
            if (!s) s = "(null)";
            while (*s) n = put(out, cap, n, *s++);
            break;
        }
        case 'S': {   // struct str* (may be NULL)
            const struct str* s = va_arg(ap, const struct str*);
            if (!s) { const char* t = "?"; while (*t) n = put(out, cap, n, *t++); break; }
            char tmp[4];
            for (uint32_t i = 0; i < str_len(s) && n < 4000; i++) {
                uint32_t c = str_at(s, i);
                if (c < 0x80) n = put(out, cap, n, (char)c);
                else {
                    // UTF-8 (surrogates as-is: messages only)
                    int k;
                    if (c < 0x800) { tmp[0] = (char)(0xC0 | (c >> 6)); tmp[1] = (char)(0x80 | (c & 0x3F)); k = 2; }
                    else { tmp[0] = (char)(0xE0 | (c >> 12)); tmp[1] = (char)(0x80 | ((c >> 6) & 0x3F)); tmp[2] = (char)(0x80 | (c & 0x3F)); k = 3; }
                    for (int j = 0; j < k; j++) n = put(out, cap, n, tmp[j]);
                }
            }
            break;
        }
        case 'd': case 'u': case 'x': {
            uint64_t v;
            int neg = 0;
            if (*f == 'd') {
                int64_t x = lng >= 2 ? va_arg(ap, int64_t) : (int64_t)va_arg(ap, int);
                if (x < 0) { neg = 1; v = (uint64_t)(-(x + 1)) + 1; } else v = (uint64_t)x;
            } else v = lng >= 2 ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned);
            char d[24];
            int dl = 0, base = *f == 'x' ? 16 : 10;
            do { d[dl++] = "0123456789abcdef"[v % (unsigned)base]; v /= (unsigned)base; } while (v);
            if (neg) n = put(out, cap, n, '-');
            while (dl) n = put(out, cap, n, d[--dl]);
            break;
        }
        case 'g': {   // double, ECMAScript Number::toString form
            char b[40];
            num_to_cstr(va_arg(ap, double), b);
            for (char* p = b; *p; p++) n = put(out, cap, n, *p);
            break;
        }
        default: n = put(out, cap, n, '%'); if (*f) n = put(out, cap, n, *f); else f--; break;
        }
    }
    if (cap > 0) out[n < cap ? n : cap - 1] = 0;
    return n;
}

int ojs_snprintf(char* out, int cap, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = ojs_vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n;
}

// ---------------------------------------------------------------- exceptions

jv err_new(ojs* J, int ne, jv message);     // b_error.c (ne < 0: plain Error)

// Debug tracers, host AND kernel. Host: OJS_TRACE_THROW=1|2 and OJS_TRACE_MISS=1|2 environment
// variables (stderr). Kernel: the shell commands `jstrace on|2|off` and `jsmiss on|2|off` set the
// globals and point ojs_trace_sink at the serial writer (desktop.c).
#if !defined(KERNEL) || !KERNEL
#include <stdlib.h>
#include <stdio.h>
#endif
void (*ojs_trace_sink)(const char* s) = 0;      // set by the shell host; NULL = host stderr
int ojs_trace_throw_on = -1;                    // -1: unset (host getenv); 0 off; 1|2 on
int ojs_trace_miss_on = -1;                     // same protocol (see ojs_trace_miss)
static void trace_out(const char* fmt, ...) {
    char buf[600];
    va_list ap;
    va_start(ap, fmt);
    int n = ojs_vsnprintf(buf, sizeof buf - 1, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    buf[n] = '\n';
    buf[n + 1] = 0;
    if (ojs_trace_sink) ojs_trace_sink(buf);
#if !defined(KERNEL) || !KERNEL
    else fprintf(stderr, "%s", buf);
#endif
}
static void trace_throw(ojs* J, jv v) {
    int mode = ojs_trace_throw_on;
    static int busy;
#if !defined(KERNEL) || !KERNEL
    if (mode < 0) { const char* e = getenv("OJS_TRACE_THROW"); mode = e ? atoi(e) : 0; }
#endif
    if (mode <= 0 || busy) return;
    busy = 1;
    jv saved = J->exc; int had = J->has_exc;
    // describe and the property reads below allocate (a GC can run) while v may live only
    // in registers — the conservative scan sees the C stack, not registers. Root it.
    jv vv = v;
    int rooted = ojs_add_root(J, &vv) == 0;
    char* d = ojs_describe(J, vv);
    J->exc = saved; J->has_exc = had;
    if (d) {
        int lines = 0;
        for (char* p = d; *p; p++) if (*p == '\n' && ++lines == (mode > 2 ? 10 : mode > 1 ? 4 : 1)) { *p = 0; break; }
        trace_out("THROW %s", d);
        if (mode > 1 && d[0] == '<') {
            trace_out("      raw value %016llx", (unsigned long long)(uintptr_t)v);
            jv m = ojs_get(J, vv, "message");
            if (!ojs_is_exception(m)) { char* ms = ojs_to_cstring(J, m, 0); if (ms) { trace_out("      message: %s", ms); ojs_free_cstring(J, ms); } }
            else J->has_exc = 0;
            jv nm = ojs_get(J, vv, "name");
            if (!ojs_is_exception(nm)) { char* ms = ojs_to_cstring(J, nm, 0); if (ms) { trace_out("      name: %s", ms); ojs_free_cstring(J, ms); } }
            else J->has_exc = 0;
        }
        ojs_free_cstring(J, d);
    }
    if (rooted) ojs_remove_root(J, &vv);
    busy = 0;
}

// OJS_TRACE_MISS=1 prints every distinct failed property lookup ("get") and failed `in` test
// ("has") with the receiver's constructor name - which browser features a page probes for and
// does not find. `typeof chrome` / `chrome` on the global object arrive with the receiver
// "window". Lines: "MISS get Navigator.userAgentData". =2: from the start, =1: after the
// page's own marker (the host tracer sets it with `window.__traceReady = 1`).
#define MISS_SLOTS 262144
void ojs_trace_miss(ojs* J, struct obj* o, pkey k, const char* what) {
    static int busy, armed;
    static char* tab;                                   // hash set of the distinct lines already printed
    static int count;
    static int getenv_done;
    if (!getenv_done) {
        getenv_done = 1;
#if !defined(KERNEL) || !KERNEL
        if (ojs_trace_miss_on < 0) { const char* e = getenv("OJS_TRACE_MISS"); ojs_trace_miss_on = e ? 1 : 0; armed = e && e[0] == '2'; }
#endif
        if (ojs_trace_miss_on < 0) ojs_trace_miss_on = 0;
    }
    if (ojs_trace_miss_on <= 0 || busy || PK_IS_INDEX(k) || count >= MISS_SLOTS / 2) return;
    busy = 1;
    jv saved = J->exc; int had = J->has_exc;
    // everything below is held across allocating calls (a GC can run) and may live only in
    // registers — root the jvs and keep the receiver reachable for the same reason
    jv ov = jv_from_obj(o), ks = JV_UNDEFINED, cv = JV_UNDEFINED, nv = JV_UNDEFINED;
    int nr = ojs_add_root(J, &ov) == 0 && ojs_add_root(J, &ks) == 0 &&
             ojs_add_root(J, &cv) == 0 && ojs_add_root(J, &nv) == 0;
    ks = pkey_to_string(J, k);
    char* kn = jv_is_str(ks) ? ojs_to_cstring(J, ks, 0) : 0;
    if (kn) {
        if (!armed) { if (ojs_trace_miss_on > 1 || !strcmp(kn, "__traceReady")) armed = 1; }   // mode 2: from the start; mode 1: after the marker
        else {
            const char* cn = "?";
            char* cs = 0;
            if (o == J->I.global) cn = "window";
            else {
                cv = ord_get(J, o, A(constructor), jv_from_obj(o));
                if (cv != JV_EXC && jv_is_obj(cv)) {
                    nv = ord_get(J, jv_obj(cv), A(name), cv);
                    if (nv != JV_EXC && jv_is_str(nv)) { cs = ojs_to_cstring(J, nv, 0); if (cs) cn = cs; }
                }
            }
            char line[160];
            ojs_snprintf(line, (int)sizeof line, "%s %s.%s", what, cn, kn);
            if (cs) ojs_free_cstring(J, cs);
            if (!tab) {
                tab = (char*)ojs_sys_malloc(MISS_SLOTS);
                if (tab) memset(tab, 0, MISS_SLOTS);
            }
            if (tab) {
                unsigned h = 2166136261u;
                for (const char* p = line; *p; p++) h = (h ^ (unsigned char)*p) * 16777619u;
                unsigned slot = h & (MISS_SLOTS - 1);
                while (tab[slot] && tab[slot] != (char)(h >> 24 | 1)) slot = (slot + 1) & (MISS_SLOTS - 1);
                if (!tab[slot]) { tab[slot] = (char)(h >> 24 | 1); count++; trace_out("MISS %s", line); }
            }
        }
        ojs_free_cstring(J, kn);
    }
    if (nr) { ojs_remove_root(J, &ov); ojs_remove_root(J, &ks); ojs_remove_root(J, &cv); ojs_remove_root(J, &nv); }
    J->exc = saved; J->has_exc = had;
    busy = 0;
}

jv ojs_throw(ojs* J, jv v) {
    trace_throw(J, v);
    J->exc = v;
    J->has_exc = 1;
    return JV_EXC;
}

static jv throw_fmt(ojs* J, int ne, const char* fmt, va_list ap) {
    char buf[512];
    int n = ojs_vsnprintf(buf, sizeof buf, fmt, ap);
    if (n > (int)sizeof buf - 1) n = (int)sizeof buf - 1;
    struct str* s = str_from_utf8(J, buf, (size_t)n);
    if (!s) return JV_EXC;   // OOM already thrown
    jv e = err_new(J, ne, jv_from_str(s));
    if (e == JV_EXC) return JV_EXC;
    return ojs_throw(J, e);
}

jv throw_error(ojs* J, int ne, const char* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    jv r = throw_fmt(J, ne, fmt, ap);
    va_end(ap);
    return r;
}
#define THROW_FN(name, ne) \
    jv name(ojs* J, const char* fmt, ...) { va_list ap; va_start(ap, fmt); jv r = throw_fmt(J, ne, fmt, ap); va_end(ap); return r; }
THROW_FN(throw_type, NE_TYPE)
THROW_FN(throw_range, NE_RANGE)
THROW_FN(throw_ref, NE_REFERENCE)
THROW_FN(throw_syntax, NE_SYNTAX)

jv throw_oom(ojs* J) {
    // never allocate here: the exception is a preallocated value when
    // available, else a plain string-free marker the API reports as OOM
    J->exc = J->A ? jv_from_str(J->A->out_of_memory) : JV_NULL;
    J->has_exc = 1;
    J->oom = 1;
    return JV_EXC;
}

jv throw_stack_overflow(ojs* J) {
#if defined(KERNEL) && KERNEL
    // TEMP probe: one-shot dump of the VM frame chain at overflow — names the recursion
    // (t->name; pc offset locates the opcode). Fires for the first 4 overflows per boot.
    static int dumps;
    if (dumps < 4 && J->frame) {
        dumps++;
        extern void serial_printf(const char* fmt, ...);
        serial_printf("[ovf] depth=%d sttop=%016llx limit=%d edepth=%d\n",
            J->call_depth, (unsigned long long)(uintptr_t)J->stack_top, (int)J->stack_limit, J->entry_depth);
        int n = 0;
        for (struct ojs_frame* f = J->frame; f && n < 48; f = f->prev, n++) {
            struct ftempl* t = f->t;
            if (!t) { serial_printf("[ovf] f%d anon-templ\n", n); continue; }
            uint32_t ln = t->name ? str_len(t->name) : 0;
            serial_printf("[ovf] f%d name=", n);
            if (ln) { for (uint32_t i = 0; i < ln && i < 60; i++) { uint32_t c = str_at(t->name, i); serial_printf("%c", c < 128 && c >= 32 ? (char)c : '?'); } }
            else serial_printf("(anon)");
            serial_printf(" pc=%d\n", f->pc && t->code ? (int)(f->pc - t->code) : -1);
        }
    }
#endif
    return throw_range(J, "Maximum call stack size exceeded");
}

jv take_exc(ojs* J) {
    jv e = J->exc;
    J->exc = JV_UNDEFINED;
    J->has_exc = 0;
    J->oom = 0;
    return e;
}

int check_stack(ojs* J) {
    char probe;
    if (!J->stack_top || !J->stack_limit) return 0;
    uint64_t gap = (uint64_t)(uintptr_t)J->stack_top - (uint64_t)(uintptr_t)&probe;
    if (gap > 16u * 1024 * 1024) {
        // stack_top belongs to a DIFFERENT C stack (a leaked entry left it pinned to a dead
        // job stack while JS now runs on the main stack, or parallel realms/worker entries):
        // the unsigned gap is then garbage (gigabytes). Rebase onto the current stack once
        // and keep checking within it — a stale cross-stack pointer must not fake an overflow.
#if defined(KERNEL) && KERNEL
        {
            extern void serial_printf(const char* fmt, ...);
            static int logged;
            if (logged < 4) { logged++; serial_printf("[chk] rebase sttop=%016llx probe=%016llx edepth=%d\n",
                (unsigned long long)(uintptr_t)J->stack_top, (unsigned long long)(uintptr_t)&probe, J->entry_depth); }
        }
#endif
        J->stack_top = (char*)&probe + 4096;   // slack for this frame; usage measured from here
        return 0;
    }
    if (gap > J->stack_limit) {
#if defined(KERNEL) && KERNEL
        {
            extern void serial_printf(const char* fmt, ...);
            static int once;
            if (once < 2) { once++; serial_printf("[chk] over=%d sttop=%016llx probe=%016llx\n",
                (int)(gap - J->stack_limit), (unsigned long long)(uintptr_t)J->stack_top,
                (unsigned long long)(uintptr_t)&probe); }
        }
#endif
        throw_stack_overflow(J);
        return -1;
    }
    return 0;
}
