// Page scripting: one ojs realm (src/ojs, our own engine) per document.
//
//  * The Web API lives in JS (wjs_prelude.js, embedded) on top of the C
//    natives here and in wjs_dom.c.
//  * Script scheduling follows the HTML spec's shape on a pre-parsed tree:
//    parser-inserted classic scripts run in document order (fetching
//    external ones first), then defer scripts and module scripts in order,
//    then DOMContentLoaded; async/dynamic scripts run as they arrive; the
//    load event fires once scripts, stylesheets and images have settled.
//  * Module graphs are fetched ahead of evaluation (static imports are
//    found by compiling each fetched module) because loading is synchronous.
//  * Every entry from the shell sets a time budget (interrupt handler),
//    the x87 control word (53-bit doubles) and the collector's stack top
//    (ojs_enter in the entry function itself, so its locals are scanned).

#include "wjs_int.h"
#include "wurl.h"
#include "css.h"
#include "wcookie.h"
#include "wua.h"
#include "ojs/ojs_sys.h"
#include "ojs/ojs_int.h"      // base64 works on string code units (Latin-1), not UTF-8

#if !(defined(KERNEL) && KERNEL)
#include <time.h>
#include <stdlib.h>
#include <stdio.h>
#endif

extern const char wjs_prelude_src[];
extern const uint32_t wjs_prelude_len;
void wjs_selq_forget(struct wdom* d);

#define BUDGET_SCALE     (wjs_host.budget_scale > 1 ? wjs_host.budget_scale : 1)
#define SCRIPT_BUDGET_MS (300000 * BUDGET_SCALE)   // one script evaluation: heavy obfuscated challenge JS (Turnstile's api.js + page boot) is legitimate, a runaway loop is not — the challenge's own overrun timer must be able to fire
#define TASK_BUDGET_MS   (120000 * BUDGET_SCALE)   // one timer / event / callback / promise job: Turnstile's env-VM compute task takes ~10 s in Chrome but 60-90 s here (the JIT is ~6x slower on the dispatch loop), and the api.js force-fails the widget with error 300031 after ~86 s — the budget must sit above the compute and below a true runaway; the widget's own timers are blocked behind the task anyway
#define REALM_STACK_MAX  (9000u << 10)
#define MAX_SCRIPTS      256
#define MAX_MODULES      512

struct wjs_host wjs_host;
void (*w_progress_hook)(void);
uint32_t w_progress_n;

// ---- host services ----------------------------------------------------------------

int wjs_now(void) {
    if (wjs_host.now_ms) return wjs_host.now_ms();
#if !(defined(KERNEL) && KERNEL)
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
#else
    return 0;
#endif
}

// The clock the prelude hooks get: performance.now()'s clock when the host has one (the
// site's rAF/timer code measures against performance.now()), else the tick clock. Passing
// mixed clocks made rAF chains compute negative elapsed times and loop forever at 0.
static ojsv wjs_now_arg(struct wjs* js) {
    if (wjs_host.now_f) return ojs_number(wjs_host.now_f() - js->t0_f);
    return ojs_int(wjs_now() - js->t0);
}

static void fallback_random(uint8_t* out, int n) {
    static uint32_t x = 0x9E3779B9u;
    x ^= (uint32_t)wjs_now() * 2654435761u;
    for (int i = 0; i < n; i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        out[i] = (uint8_t)(x >> 11);
    }
}

void wjs_logf(struct wjs* js, int level, const char* s, int len) {
    if (js && level == 4) {              // engine trace lines (the prelude's [media]/[net] notes): their own budget
        if (js->ndbg++ >= WJS_DBG_MAX) return;
        level = 1;
    } else if (js) {
        if (js->nlog == WJS_LOG_MAX) {
            if (wjs_host.log) wjs_host.log("[js] (further console output suppressed)\n");
            else w_log("[js] (further console output suppressed)\n");
        }
        if (js->nlog++ >= WJS_LOG_MAX) return;
    }
    static const char* const tag[4] = { "[js] ", "[js] ", "[js] warn: ", "[js] error: " };
    char buf[600];
    const char* t = tag[level < 0 ? 0 : level > 3 ? 3 : level];
    int n = 0;
    while (*t && n < 40) buf[n++] = *t++;
    for (int i = 0; i < len && n < (int)sizeof buf - 2; i++) {
        unsigned char c = (unsigned char)s[i];
        buf[n++] = (c == '\n' && i + 1 < len) ? '\n' : (c < 32 && c != '\n') ? ' ' : (char)c;
    }
    if (len > (int)sizeof buf - 50) { buf[n - 3] = '.'; buf[n - 2] = '.'; buf[n - 1] = '.'; }
    buf[n++] = '\n';
    buf[n] = 0;
    if (wjs_host.log) wjs_host.log(buf);
    else w_log("%s", buf);
}

// ---- realm entry guard ------------------------------------------------------------------

static int enter_ok(struct wjs* js) {
    if (!js || js->dead || !js->J) return 0;
#if defined(__i386__)
    uint16_t cw = 0x027F;   // x87: 53-bit precision (IEEE doubles), exceptions masked
    __asm__ volatile("fldcw %0" :: "m"(cw));
#endif
    return 1;
}

// GUARD / UNGUARD bracket every entry from the shell: ojs_enter must expand
// in the entry function so the collector scans that function's locals
#define GUARD(js, ret)                       \
    do {                                     \
        if (!enter_ok(js)) return ret;       \
        ojs_enter((js)->J);                  \
    } while (0)
#define UNGUARD(js) ojs_leave((js)->J)

// JS function sampling profiler: samples the running function at every interrupt
// check (every few thousand loop iterations / calls).
// Host: OJS_JSPROF=1, dumps the hottest at exit. Kernel: shell `jsprof on`,
// dumps the hottest every few thousand samples as [profjs] lines.
#if defined(KERNEL) && KERNEL
#define PROF_N 512
#else
#define PROF_N 4096
#endif
static struct { char where[120]; unsigned n; } prof[PROF_N];
static unsigned prof_total;
#if !(defined(KERNEL) && KERNEL)
static void prof_dump(void) {
    for (int r = 0; r < 30; r++) {
        int best = -1;
        for (int i = 0; i < PROF_N; i++) if (prof[i].n && (best < 0 || prof[i].n > prof[best].n)) best = i;
        if (best < 0) break;
        fprintf(stderr, "[prof] %5.1f%% %s\n", 100.0 * prof[best].n / (prof_total ? prof_total : 1), prof[best].where);
        prof[best].n = 0;
    }
}
#endif
static void prof_sample(ojs* J) {
    char w[120];
    if (!ojs_where(J, w, sizeof w)) return;
    prof_total++;
    unsigned h = 5381;
    for (char* p = w; *p; p++) h = h * 33 + (unsigned char)*p;
    for (unsigned k = 0; k < PROF_N; k++) {
        unsigned i = (h + k) % PROF_N;
        if (!prof[i].n) { memcpy(prof[i].where, w, strlen(w) + 1); prof[i].n = 1; break; }
        if (!strcmp(prof[i].where, w)) { prof[i].n++; break; }
    }
#if defined(KERNEL) && KERNEL
    // periodic dump: top 6 every 2048 samples (the kernel runs forever; log early and often)
    if ((prof_total & 2047) == 2047) {
        char line[160];
        for (int r = 0; r < 6; r++) {
            int best = -1;
            for (int i = 0; i < PROF_N; i++) if (prof[i].n && (best < 0 || prof[i].n > prof[best].n)) best = i;
            if (best < 0) break;
            ojs_snprintf(line, (int)sizeof line, "[profjs] %u/1000 %s", (unsigned)(prof[best].n * 1000u / (prof_total ? prof_total : 1)), prof[best].where);
            if (wjs_host.log) wjs_host.log(line);
            prof[best].n = 0;
        }
    }
#endif
#if !(defined(KERNEL) && KERNEL)
    // OJS_JSPROF_SRC=file: dump the source of every distinct running function once
    {
        static const char* dump;
        if (!dump) dump = getenv("OJS_JSPROF_SRC");
        if (dump) {
            void* tk = 0;
            char src[24000];
            int n = ojs_where_src(J, &tk, src, (int)sizeof src);
            if (n > 0) {
                static void* seen[256];
                static int nseen;
                for (int i = 0; i < nseen; i++) if (seen[i] == tk) { n = 0; break; }
                if (n > 0 && nseen < 256) {
                    seen[nseen++] = tk;
                    FILE* f = fopen(dump, "a");
                    if (f) {
                        fprintf(f, "\n/* ===== where=%s tkey=%p ===== */\n", w, tk);
                        fwrite(src, 1, (size_t)n, f);
                        fputc('\n', f);
                        fclose(f);
                    }
                }
            }
        }
    }
    if (prof_total == 1) atexit(prof_dump);
#endif
}
static int interrupt_cb(ojs* J, void* op) {
    (void)J;
    struct wjs* js = (struct wjs*)op;
#if defined(KERNEL) && KERNEL
    if (wjs_host.jsprof) prof_sample(J);
#else
    static int prof_on = -1;
    if (prof_on < 0) prof_on = getenv("OJS_JSPROF") != 0;
    if (prof_on) prof_sample(J);
    static int nobudget = -1;   // host diagnostics: OJS_NOBUDGET=1 lets scripts run to completion
    if (nobudget < 0) nobudget = getenv("OJS_NOBUDGET") != 0;
    if (nobudget) return 0;
#endif
    int now = wjs_now();
#if defined(KERNEL) && KERNEL
    {   // TEMP probe: the long-task pc trajectory — the challenge's env-VM compute runs
        // 120+ s; the dump every 5 s shows whether its dispatch advances or spins on one pc
        static int ntr;
        static int last_tr;
        // long-running work only: page-load noise (short budgeted tasks) must not consume the dump budget
        if (ntr < 3000 && now - last_tr >= 5000 && (!js->deadline || js->deadline - now > 60000)) {
            last_tr = now; ntr++;
            char w[120];
            ojs_where_raw(J, w, (int)sizeof w);
            extern void serial_printf(const char* fmt, ...);
            // an un-budgeted task (deadline 0) that still sits on the SAME pc 15 s later is a
            // live spin: arm a budget so the interrupt hook can kill it (the frame-slot/message
            // paths and native-invoked accessors run page JS with no deadline set)
            if (!js->deadline) {
                static char last_spin[120];
                static int spin_n;
                // a task with NO deadline that is still running 15 s after its first sample has
                // no budget at all (drain with armed==0, a native-invoked accessor, the frame-slot
                // paths): arm one so the interrupt hook can end it. A same-pc repeat (a spin) arms
                // after the second repeat; any no-deadline run arms after three samples.
                if (spin_n) {
                    int same = 1;
                    for (int i = 0; i < 120; i++) if (last_spin[i] != w[i]) { same = 0; break; }
                    spin_n++;   // consecutive no-deadline SAMPLES: a progressing run counts too
                    if (!same) {
                        for (int i = 0; i < 119 && w[i]; i++) last_spin[i] = w[i];
                        last_spin[119] = 0;
                    }
                    if (spin_n >= 3) {
                        js->deadline = now + TASK_BUDGET_MS;
                        serial_printf("[jstrace] armed budget (spin=%d same=%d) %s\n", spin_n, same, w);
                        spin_n = 0;
                        last_spin[0] = 0;
                    }
                } else {
                    for (int i = 0; i < 119 && w[i]; i++) last_spin[i] = w[i];
                    last_spin[119] = 0;
                    spin_n = 1;
                }
            }
            serial_printf("[jstrace] dl=%d %s\n", js->deadline ? (int)(js->deadline - now) : 0, w);
                // which C natives does the compute call? top-8 by TIME (tsc cycles) delta
                extern unsigned long long ojs_native_count[];
                extern unsigned long long ojs_native_time[];
                extern char ojs_native_names[][24];
                extern int ojs_native_name_n;
                extern int ojs_native_prof_on;
                ojs_native_prof_on = 1;
                if (ojs_native_name_n > 0) {
                    static unsigned long long lastc[8];
                    static unsigned long long lastt[8];
                    int order[8] = { -1,-1,-1,-1,-1,-1,-1,-1 };
                    for (int i = 0; i < ojs_native_name_n && i < 512; i++) {
                        if (!ojs_native_time[i]) continue;
                        for (int j = 0; j < 8; j++) {
                            if (order[j] < 0 || ojs_native_time[i] > ojs_native_time[order[j]]) {
                                for (int k = 7; k > j; k--) order[k] = order[k - 1];
                                order[j] = i;
                                break;
                            }
                        }
                    }
                    char buf[240];
                    int off = 0;
                    buf[0] = 0;
                    for (int j = 0; j < 8 && order[j] >= 0; j++) {
                        const char* nm = ojs_native_names[order[j]][0] ? ojs_native_names[order[j]] : "?";
                        if ((int)sizeof buf - off < 56) break;   // 23-byte name + ~30 chars: never exceed the buffer
                        if (j) { buf[off++] = ' '; }
                        off += ojs_snprintf(buf + off, sizeof buf - off, "%s+%llukc+%llumt",
                            nm, (ojs_native_count[order[j]] - lastc[j]) / 1000ull,
                            (ojs_native_time[order[j]] - lastt[j]) / 1000000ull);
                        lastc[j] = ojs_native_count[order[j]];
                        lastt[j] = ojs_native_time[order[j]];
                    }
                    buf[off < (int)sizeof buf ? off : (int)sizeof buf - 1] = 0;   // NUL-terminate: serial_printf reads a C string
                    serial_printf("[natprof] %s\n", buf);
                }
        }
    }
#endif
    if (js->deadline && now > js->deadline) { js->interrupted = 1; return 1; }
    if (wjs_host.yield && !js->J->in_gc && !js->in_eval) {   // NEVER pump mid-GC, and NEVER pump while a top-level
        static int last_yield;               // script/module eval is on the C stack: ojs is not reentrant, so a pumped
                                             // task (a fetch/XHR callback, event) running page JS over the suspended
                                             // eval corrupts it (DDG: globals like locale_data/DDG left undefined, the
                                             // page half-initialises). Awaited async chains run as callbacks (in_eval 0)
                                             // and are still pumped — that is what the pump exists for.
        if (now - last_yield >= 10 || now < last_yield) {   // (unmarked) objects and mutate heap objects
            last_yield = now;                // mid-marking - the sweep then frees them while referenced
            wjs_media_tick(js);
#ifdef KERNEL
            extern void okai_engine_suspend(void);   // capture the deepest suspended SP BEFORE the pump switches away:
            okai_engine_suspend();                   // the GC must scan [this frame, stack top] or it misses the
                                                     // suspended task's live C locals (that once corrupted the heap)
#endif
            wjs_host.yield();
        }
    }
    return 0;
}

int wjs_interrupt_poll(struct wjs* js) { return js && js->J ? interrupt_cb(js->J, js) : 0; }
int wjs_in_run(struct wjs* js) { return js ? js->in_run : 0; }
uint32_t wjs_pending_flags(struct wjs* js) { return js ? js->flags : 0; }

static void flush_rejections(struct wjs* js);
// Every promise job gets its own time budget (a framework's initial render is thousands of chained jobs: one
// budget for the whole checkpoint killed the page's state half-way). A checkpoint that runs longer than
// DRAIN_BUDGET_MS yields to the shell with jobs still queued; wjs_next_due() reports "now" until they are done.
#define DRAIN_BUDGET_MS (60000 * BUDGET_SCALE)
void wjs_drain_jobs(struct wjs* js) {
    int armed = js->deadline != 0;
    int start = wjs_now();
    int yielded = 0;
    for (int i = 0; i < 1000000; i++) {
        int t0 = wjs_now();
        if (armed) js->deadline = t0 + TASK_BUDGET_MS;
        int r = ojs_run_job(js->J);
        if (wjs_now() - t0 > 250) {
            static int nslow;
            if (nslow++ < 30) w_log("[js] slow promise job: %dms\n", wjs_now() - t0);
        }
        if (r == 0) break;
        if (r < 0) wjs_report_exception(js, "promise job");
        if (js->interrupted) break;
        if (armed && wjs_now() - start > DRAIN_BUDGET_MS) { yielded = 1; break; }
    }
    if (yielded) {
        static int nlogged;
        if (nlogged++ < 20) w_log("[js] microtask checkpoint yielded after %dms\n", wjs_now() - start);
    }
    if (js->nrej && !js->interrupted && !yielded) flush_rejections(js);
}

void wjs_report_exception(struct wjs* js, const char* where) {
    ojs* ctx = js->J;
    ojsv e = ojs_take_exception(ctx);
    js->nerrors++;
    // reporting must survive an expired task deadline: with the deadline in the past every
    // allocation inside report()/String(e)/stack-formatting throws again and the report
    // degrades to "<unprintable value>" (a burst of these = the unwinder reporting each
    // handler/rejection with the interrupt still armed). Grant a fresh slice for reporting.
    js->deadline = wjs_now() + 2000;
    if (js->interrupted) {
        char m[160];
        int n = 0;
        const char* a = "script interrupted: time budget exceeded in ";
        while (*a) m[n++] = *a++;
        for (const char* b = where; *b && n < 150; b++) m[n++] = *b;
        wjs_logf(js, 3, m, n);
        js->interrupted = 0;
        // where it was stopped (the error's stack: the busy loop is in the first frames)
        if (ojs_is_object(e)) {
            ojsv st = ojs_get(ctx, e, "stack");
            char* s = ojs_is_string(st) ? ojs_to_cstring(ctx, st, 0) : 0;
            if (s) {
                int sl = (int)strlen(s);
                wjs_logf(js, 3, s, sl > 600 ? 600 : sl);
                ojs_free_cstring(ctx, s);
            } else ojs_take_exception(ctx);
        }
        return;
    }
    ojsv args[2] = { e, ojs_string(ctx, where) };
    ojsv r = ojs_is_undefined(js->h_report) ? OJS_EXCEPTION : ojs_call(ctx, js->h_report, OJS_UNDEFINED, 2, args);
    if (ojs_is_exception(r)) {
        ojsv inner = ojs_take_exception(ctx);   // TEMP probe: WHY did the report hook throw?
        char* si = ojs_describe(ctx, inner);
        if (si && strcmp(si, "<unprintable value>")) {
            wjs_logf(js, 3, si, (int)strlen(si));   // shows the throw that happened inside report()
            ojs_free_cstring(ctx, si);
        } else if (si) ojs_free_cstring(ctx, si);
        char* s = ojs_describe(ctx, e);
        if (s) { wjs_logf(js, 3, s, (int)strlen(s)); ojs_free_cstring(ctx, s); }
    }
}

static void report_rejection(struct wjs* js, ojs* ctx, ojsv reason);
static uint32_t obs_signature(struct wjs* js);

// A rejected promise is reported only if it still has no handler once the microtask queue has drained (the
// HTML "unhandled rejection" rule): `p.then(ok, err)` right after Promise.reject(e) is handled.
static void rejection_cb(ojs* ctx, ojsv promise, ojsv reason, int handled, void* op) {
    struct wjs* js = (struct wjs*)op;
    if (handled) {
        for (int i = 0; i < js->nrej; i++)
            if (js->rej[2 * i] == promise) {
                js->nrej--;
                js->rej[2 * i] = js->rej[2 * js->nrej];
                js->rej[2 * i + 1] = js->rej[2 * js->nrej + 1];
                js->rej[2 * js->nrej] = js->rej[2 * js->nrej + 1] = OJS_UNDEFINED;
                break;
            }
        return;
    }
    if (js->nrej < WJS_REJ_MAX) {
        js->rej[2 * js->nrej] = promise;
        js->rej[2 * js->nrej + 1] = reason;
        js->nrej++;
        return;
    }
    report_rejection(js, ctx, reason);
}

static void flush_rejections(struct wjs* js) {
    ojsv rs[WJS_REJ_MAX];
    int n = js->nrej;
    for (int i = 0; i < n; i++) { rs[i] = js->rej[2 * i + 1]; js->rej[2 * i] = js->rej[2 * i + 1] = OJS_UNDEFINED; }
    js->nrej = 0;
    for (int i = 0; i < n; i++) report_rejection(js, js->J, rs[i]);   // rs[] is on the C stack: scanned conservatively
}

static void report_rejection(struct wjs* js, ojs* ctx, ojsv reason) {
    char m[500];
    int n = 0;
    // reporting must survive an expired task deadline: with the deadline in the past every
    // allocation inside String(e)/describe/stack-formatting throws again, and the report
    // degrades to "<unprintable value>" (a burst of these = the unwinder reporting each
    // rejection with the interrupt still armed). Grant a fresh slice just for reporting.
    js->deadline = wjs_now() + 2000;
    const char* a = "Uncaught (in promise) ";
    while (*a) m[n++] = *a++;
    static char tagged[64];   // TEMP probe buffer: type tag for undescribable rejections (skips the free)
    char* s = ojs_describe(ctx, reason);   // errors: "Name: message" + stack
    if (!s || !*s || !strcmp(s, "<unprintable value>")) {   // TEMP probe: undescribable rejections - read name/message properties only
        if (s) { ojs_free_cstring(ctx, s); s = 0; }
        // NOTE: no ojs_call here (JSON.stringify with a hostile toJSON would run page JS inside the
        // rejection flush — that nested call once let the pump run challenge timers mid-flush)
        if (ojs_is_string(reason)) s = ojs_to_cstring(ctx, reason, 0);
        else if (ojs_is_object(reason)) {
            static const char* const props[] = { "message", "name", "code", "status", "data", "reason", "type", "detail" };
            for (unsigned pi = 0; pi < sizeof props / sizeof props[0] && !s; pi++) {
                ojsv v = ojs_get(ctx, reason, props[pi]);
                if (ojs_is_string(v)) { char* t = ojs_to_cstring(ctx, v, 0); if (t && *t) s = t; else if (t) ojs_free_cstring(ctx, t); }
            }
        }
        if (!s) {   // TEMP probe: tag undescribable rejections with the ojs type so the challenge's failure is visible
            const char* tn = ojs_is_null(reason) ? "null" : ojs_is_undefined(reason) ? "undefined" : ojs_is_bool(reason) ? "bool" :
                             ojs_is_number(reason) ? "number" : ojs_is_object(reason) ? "object(no msg/name/code)" : "other";
            { int k = 0; const char* b = "type:"; while (*b) tagged[k++] = *b++; for (const char* c = tn; *c && k < 60; c++) tagged[k++] = *c; tagged[k] = 0; }
            s = tagged;
        }
    }
    if (s && s != (char*)tagged) { for (const char* b = s; *b && n < 498; b++) m[n++] = *b; ojs_free_cstring(ctx, s); }
    else if (s) { for (const char* b = s; *b && n < 498; b++) m[n++] = *b; }
    else { const char* f = "(undescribable)"; for (const char* b = f; *b && n < 498; b++) m[n++] = *b; }
    js->nerrors++;
    wjs_logf(js, 3, m, n);
}

// call a hook with the guard already held
static ojsv call_hook(struct wjs* js, ojsv fn, int argc, ojsv* argv, int budget) {
    if (budget) js->deadline = wjs_now() + budget;
    uint32_t ht0 = wjs_now();
    ojsv r = ojs_call(js->J, fn, OJS_UNDEFINED, argc, argv);
    uint32_t htook = wjs_now() - ht0;
    if (htook > 3000) {   // TEMP probe: a single callback running this long blocks the whole engine (deliveries wait for it)
        char hb[128]; int hn = 0;
        const char* a = "[js] hook took ";
        while (*a) hb[hn++] = *a++;
        { uint32_t v = htook; char t[12]; int k = 0; do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v); while (k) hb[hn++] = t[--k]; }
        const char* b = "ms budget=";
        while (*b) hb[hn++] = *b++;
        { uint32_t v = (uint32_t)budget; char t[12]; int k = 0; do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v); while (k) hb[hn++] = t[--k]; }
        hb[hn++] = '\n'; hb[hn] = 0;
        if (wjs_host.log) wjs_host.log(hb); else w_log("%s", hb);
    }
    if (ojs_is_exception(r)) wjs_report_exception(js, "callback");
    wjs_drain_jobs(js);
    js->deadline = 0;
    return r;
}

// ---- natives: environment ------------------------------------------------------------

#define JSX(ctx) ((struct wjs*)ojs_get_opaque(ctx))
#define NATIVE(name) static ojsv name(ojs* ctx, ojsv this_val, int argc, ojsv* argv)

NATIVE(n_log) {
    (void)this_val;
    struct wjs* js = JSX(ctx);
    int32_t lvl = 1;
    if (argc > 0) ojs_to_int32(ctx, &lvl, argv[0]);
    size_t l;
    const char* s = ojs_to_cstring(ctx, argc > 1 ? argv[1] : OJS_UNDEFINED, &l);
    if (!s) return OJS_EXCEPTION;
    if (lvl == 3) js->nerrors++;
    wjs_logf(js, lvl, s, (int)l);
    ojs_free_cstring(ctx, (char*)s);
    return OJS_UNDEFINED;
}
NATIVE(n_fetch_cancel) {        // the page aborted request `id`: stop the transfer, deliver nothing more
    (void)this_val;
    struct wjs* js = JSX(ctx);
    int32_t id = -1;
    if (argc > 0) ojs_to_int32(ctx, &id, argv[0]);
    return ojs_int(wdoc_res_cancel(js->doc, id));
}
NATIVE(n_now) {
    (void)this_val; (void)argc; (void)argv;
    struct wjs* js = JSX(ctx);
    // performance.now(): sub-millisecond monotonic — an integer ms clock with 10 ms quanta
    // fails timer-fidelity probes (the Turnstile challenge measures consecutive-call deltas
    // and expects them well under a microsecond: 0.0005 passed its gate, 0.005 did not).
    if (wjs_host.now_f) {
        double v = wjs_host.now_f() - js->t0_f;
        if (v < 0) v = 0;
        return ojs_number(v);
    }
    return ojs_int(wjs_now() - js->t0);
}
NATIVE(n_slow) {                // how many times slower than a fast desktop the CPU is (1 = fast; media autoplay policy)
    (void)this_val; (void)argc; (void)argv; (void)ctx;
    return ojs_int(BUDGET_SCALE);
}
NATIVE(n_worker) { (void)this_val; (void)argc; (void)argv; (void)ctx; return ojs_int(wjs_media_worker()); }
// workerBudget(ms): worker code runs in this realm (the prelude's Worker shim), but a worker is background
// computation — in a browser it is another thread — so it must not be killed by the page's per-task budget.
// reCAPTCHA's worker needs ~10 s on a slow CPU and the 3 s task slice interrupted it mid-run, which made the
// widget time out and fall back to an image challenge.
NATIVE(n_worker_budget) {
    (void)this_val;
    struct wjs* js = JSX(ctx);
    int32_t ms = 30000;
    if (argc > 0) ojs_to_int32(ctx, &ms, argv[0]);
    if (js && ms > 0) js->deadline = wjs_now() + ms;
    return OJS_UNDEFINED;
}
NATIVE(n_resolve) {
    (void)this_val;
    struct wjs* js = JSX(ctx);
    size_t l;
    const char* s = ojs_to_cstring(ctx, argc > 0 ? argv[0] : OJS_UNDEFINED, &l);
    if (!s) return OJS_EXCEPTION;
    const char* base = wdoc_base(js->doc);
    const char* b2 = 0;
    if (argc > 1 && !ojs_is_null(argv[1]) && !ojs_is_undefined(argv[1])) {
        b2 = ojs_to_cstring(ctx, argv[1], 0);
        if (!b2) { ojs_free_cstring(ctx, (char*)s); return OJS_EXCEPTION; }
        base = b2;
    }
    char out[4096];
    // trim ASCII whitespace like the URL parser
    const char* p = s;
    int pl = (int)l;
    while (pl > 0 && (unsigned char)p[0] <= 32) { p++; pl--; }
    while (pl > 0 && (unsigned char)p[pl - 1] <= 32) pl--;
    ojsv r = OJS_NULL;
    if (w_ieq_prefix(p, pl, "data:") || w_ieq_prefix(p, pl, "blob:") || w_ieq_prefix(p, pl, "javascript:") ||
        w_ieq_prefix(p, pl, "about:") || w_ieq_prefix(p, pl, "mailto:") || w_ieq_prefix(p, pl, "tel:"))
        r = ojs_string_len(ctx, p, pl);
    else if (wurl_resolve(base, p, pl, out, sizeof out) > 0)
        r = ojs_string(ctx, out);
    if (b2) ojs_free_cstring(ctx, (char*)b2);
    ojs_free_cstring(ctx, (char*)s);
    return r;
}
NATIVE(n_user_agent) { (void)this_val; (void)argc; (void)argv; return ojs_string(ctx, OKAI_USER_AGENT); }
NATIVE(n_doc_url) { (void)this_val; (void)argc; (void)argv; return ojs_string(ctx, wdoc_url(JSX(ctx)->doc)); }
NATIVE(n_base_url) { (void)this_val; (void)argc; (void)argv; return ojs_string(ctx, wdoc_base(JSX(ctx)->doc)); }
NATIVE(n_referrer) { (void)this_val; (void)argc; (void)argv; return ojs_string(ctx, ""); }
NATIVE(n_navigate) {
    (void)this_val;
    struct wjs* js = JSX(ctx);
    const char* s = ojs_to_cstring(ctx, argc > 0 ? argv[0] : OJS_UNDEFINED, 0);
    if (!s) return OJS_EXCEPTION;
    w_free(js->nav_url);
    int n = (int)strlen(s);
    js->nav_url = (char*)w_malloc(n + 1);
    if (js->nav_url) memcpy(js->nav_url, s, n + 1);
    js->nav_replace = argc > 1 && ojs_to_bool(ctx, argv[1]);
    js->nav_frame = 0;
    js->flags |= WJS_NAV;
    ojs_free_cstring(ctx, (char*)s);
    return OJS_UNDEFINED;
}
// frameNavigate(url, replace, which): a same-origin frame navigates its parent (1) or top (2)
// window through the shell, exactly like window.location.href = url in that window. The shell
// re-checks the origin and the target slot before it loads anything.
NATIVE(n_frame_nav) {
    (void)this_val;
    struct wjs* js = JSX(ctx);
    int32_t which = 0;
    if (argc < 3 || ojs_to_int32(ctx, &which, argv[2]) < 0 || (which != 1 && which != 2)) return OJS_FALSE;
    const char* s = ojs_to_cstring(ctx, argc > 0 ? argv[0] : OJS_UNDEFINED, 0);
    if (!s) return OJS_EXCEPTION;
    w_free(js->nav_url);
    int n = (int)strlen(s);
    js->nav_url = (char*)w_malloc(n + 1);
    if (js->nav_url) memcpy(js->nav_url, s, n + 1);
    js->nav_replace = argc > 1 && ojs_to_bool(ctx, argv[1]);
    js->nav_frame = (int)which;
    if (js->nav_url) js->flags |= WJS_NAV;
    ojs_free_cstring(ctx, (char*)s);
    return js->nav_url ? OJS_TRUE : OJS_FALSE;
}
NATIVE(n_push_url) {
    (void)this_val;
    struct wjs* js = JSX(ctx);
    const char* s = ojs_to_cstring(ctx, argc > 0 ? argv[0] : OJS_UNDEFINED, 0);
    if (!s) return OJS_EXCEPTION;
    wdoc_set_url(js->doc, s);
    js->flags |= WJS_URL;
    ojs_free_cstring(ctx, (char*)s);
    return OJS_UNDEFINED;
}
NATIVE(n_history_go) {
    (void)this_val;
    struct wjs* js = JSX(ctx);
    int32_t n = 0;
    if (argc > 0) ojs_to_int32(ctx, &n, argv[0]);
    js->hist_delta = n;
    js->flags |= WJS_NAV;
    return OJS_UNDEFINED;
}
NATIVE(n_fetch) {
    (void)this_val;
    struct wjs* js = JSX(ctx);
    const char* url = ojs_to_cstring(ctx, argc > 0 ? argv[0] : OJS_UNDEFINED, 0);
    const char* method = ojs_to_cstring(ctx, argc > 1 ? argv[1] : OJS_UNDEFINED, 0);
    const char* headers = ojs_to_cstring(ctx, argc > 2 ? argv[2] : OJS_UNDEFINED, 0);
    size_t bl = 0;
    const char* body = 0;
    int raw = 0;                // body bytes of an ArrayBuffer / view (binary), not a string
    if (argc > 3 && !ojs_is_null(argv[3]) && !ojs_is_undefined(argv[3])) {
        uint8_t* p = ojs_bytes(ctx, argv[3], &bl);
        if (p) { body = (const char*)p; raw = 1; }
        else body = ojs_to_cstring(ctx, argv[3], &bl);
    }
    int id = -1;
    if (url && method && headers) id = wdoc_res_request(js->doc, url, method, headers, body, (int)bl);
    if (id >= 0) js->flags |= WJS_FETCH;
    if (id >= 0 && argc > 4 && ojs_to_bool(ctx, argv[4])) wdoc_res_request_stream(js->doc, id);
    if (id >= 0 && argc > 5 && ojs_to_bool(ctx, argv[5])) wdoc_res_request_nocors(js->doc, id);
    if (url) ojs_free_cstring(ctx, (char*)url);
    if (method) ojs_free_cstring(ctx, (char*)method);
    if (headers) ojs_free_cstring(ctx, (char*)headers);
    if (body && !raw) ojs_free_cstring(ctx, (char*)body);
    return ojs_int(id);
}
NATIVE(n_store) {
    (void)this_val;
    struct wjs* js = JSX(ctx);
    int32_t area = 0, op = 0;
    if (argc > 0) ojs_to_int32(ctx, &area, argv[0]);
    if (argc > 1) ojs_to_int32(ctx, &op, argv[1]);
    return wjs_store_op(js, area, op, argv + 2, argc > 2 ? argc - 2 : 0);
}
NATIVE(n_cookie) {
    (void)this_val;
    return wjs_cookie_op(JSX(ctx), argc > 0 ? argv[0] : OJS_UNDEFINED, argc > 0);
}
NATIVE(n_random) {
    (void)this_val;
    if (argc < 1) return OJS_UNDEFINED;
    size_t len;
    uint8_t* p = ojs_bytes(ctx, argv[0], &len);
    if (p) {
        if (len > 65536) len = 65536;
        if (wjs_host.random) wjs_host.random(p, (int)len);
        else fallback_random(p, (int)len);
    }
    return OJS_UNDEFINED;
}
NATIVE(n_utf8enc) {
    (void)this_val;
    size_t l;
    char* s = ojs_to_cstring(ctx, argc > 0 ? argv[0] : OJS_UNDEFINED, &l);
    if (!s) return OJS_EXCEPTION;
    ojsv u8 = ojs_uint8array_copy(ctx, s, l);
    ojs_free_cstring(ctx, s);
    return u8;
}
NATIVE(n_utf8dec) {
    (void)this_val;
    if (argc < 1) return ojs_string(ctx, "");
    size_t len;
    const char* s = (const char*)ojs_bytes(ctx, argv[0], &len);
    if (!s) return ojs_string(ctx, "");
    if (len >= 3 && (uint8_t)s[0] == 0xEF && (uint8_t)s[1] == 0xBB && (uint8_t)s[2] == 0xBF) { s += 3; len -= 3; }
    return ojs_string_len(ctx, s, len);
}

// postFrameMsg(kind, node, data, targetOrigin): queue a message for the shell to route to another frame
NATIVE(n_post_frame) {
    (void)this_val;
    struct wjs* js = JSX(ctx);
    int32_t kind = 0, node = -1;
    if (argc < 4 || ojs_to_int32(ctx, &kind, argv[0]) < 0) return OJS_FALSE;
    if (ojs_is_object(argv[1])) node = wjs_node_of(js, argv[1]);
    else if (ojs_to_int32(ctx, &node, argv[1]) < 0) return OJS_FALSE;
    if (js->nmq >= WJS_MQ_MAX) return OJS_FALSE;
    size_t dl = 0, ol = 0;
    const char* d = ojs_to_cstring(ctx, argv[2], &dl);
    if (!d) return OJS_EXCEPTION;
    const char* o = ojs_to_cstring(ctx, argv[3], &ol);
    if (!o) { ojs_free_cstring(ctx, (char*)d); return OJS_EXCEPTION; }
    int ok = 0;
    if (dl < (4u << 20) && ol < 512) {
        char* dm = (char*)w_malloc(dl + 1);
        char* om = (char*)w_malloc(ol + 1);
        if (dm && om) {
            memcpy(dm, d, dl); dm[dl] = 0;
            memcpy(om, o, ol); om[ol] = 0;
            int i = js->nmq++;
            js->mq[i].kind = kind; js->mq[i].node = node; js->mq[i].data = dm; js->mq[i].len = (int)dl; js->mq[i].origin = om;
            ok = 1;
        } else { w_free(dm); w_free(om); }
    }
    ojs_free_cstring(ctx, (char*)d);
    ojs_free_cstring(ctx, (char*)o);
    return ok ? OJS_TRUE : OJS_FALSE;
}
// ---- base64 (what Chrome does natively) ----------------------------------------------
// The challenge VM decodes megabytes of base64 while it runs; a JS-loop decoder costs
// seconds there and starved its own watchdog. Same algorithm, C speed.
// Errors come back as the string "\x01<message>" and the prelude wrapper throws the
// DOMException, so the exception object is the page's own InvalidCharacterError.
static const char B64C[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static int8_t B64V[256];
static int b64_init;
static void b64_tab(void) {
    if (b64_init) return;
    for (int i = 0; i < 256; i++) B64V[i] = -1;
    for (int i = 0; i < 64; i++) B64V[(uint8_t)B64C[i]] = (int8_t)i;
    b64_init = 1;
}
static ojsv b64_err(void) { return OJS_UNDEFINED; }   // the prelude throws the DOMException
NATIVE(n_atob) {
    (void)this_val;
    struct str* s = to_str(ctx, argv[0]);      // flat string; base64 works on its code units
    if (!s) return OJS_EXCEPTION;
    b64_tab();
    uint32_t n = str_len(s);
    // HTML: drop ASCII whitespace, then trailing '=' when the length divides by 4,
    // then reject a length that leaves remainder 1 or any non-alphabet code point.
    uint8_t* t = (uint8_t*)w_malloc(n + 1);
    if (!t) return OJS_EXCEPTION;
    uint32_t L = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t c = str_at(s, i);
        if (c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r') continue;
        t[L++] = (uint8_t)(c > 255 ? 0x80 : c);    // 0x80 = "not in the alphabet"
    }
    if ((L & 3) == 0) {
        if (L && t[L - 1] == '=') L--;
        if (L && t[L - 1] == '=') L--;
    }
    if ((L & 3) == 1) { w_free(t); return b64_err(); }
    for (uint32_t i = 0; i < L; i++) if (B64V[t[i]] < 0) { w_free(t); return b64_err(); }
    uint8_t* out = (uint8_t*)w_malloc((size_t)(L / 4) * 3 + 3);
    if (!out) { w_free(t); return OJS_EXCEPTION; }
    uint32_t m = 0; uint32_t buf = 0, bits = 0;
    for (uint32_t i = 0; i < L; i++) {
        buf = (buf << 6) | (uint32_t)B64V[t[i]];
        bits += 6;
        if (bits >= 8) { bits -= 8; out[m++] = (uint8_t)((buf >> bits) & 0xFF); }
    }
    w_free(t);
    struct str* r = str_new8(ctx, out, m);
    w_free(out);
    if (!r) return OJS_EXCEPTION;
    return jv_from_str(r);
}
NATIVE(n_btoa) {
    (void)this_val;
    struct str* s = to_str(ctx, argv[0]);
    if (!s) return OJS_EXCEPTION;
    uint32_t n = str_len(s);
    uint8_t* out = (uint8_t*)w_malloc((size_t)((n + 2) / 3) * 4 + 1);
    if (!out) return OJS_EXCEPTION;
    uint32_t o = 0;
    for (uint32_t i = 0; i < n; i += 3) {
        uint32_t a = str_at(s, i), b = i + 1 < n ? str_at(s, i + 1) : 0, c = i + 2 < n ? str_at(s, i + 2) : 0;
        if (a > 0xFF || b > 0xFF || c > 0xFF) {   // not Latin-1: InvalidCharacterError
            w_free(out);
            return b64_err();
        }
        out[o++] = (uint8_t)B64C[a >> 2];
        out[o++] = (uint8_t)B64C[((a & 3) << 4) | (b >> 4)];
        out[o++] = i + 1 < n ? (uint8_t)B64C[((b & 15) << 2) | (c >> 6)] : '=';
        out[o++] = i + 2 < n ? (uint8_t)B64C[c & 63] : '=';
    }
    struct str* r = str_new8(ctx, out, o);
    w_free(out);
    if (!r) return OJS_EXCEPTION;
    return jv_from_str(r);
}

NATIVE(n_frame_depth) { (void)this_val; (void)argc; (void)argv; struct wjs* js = JSX(ctx); return ojs_int(js && js->doc ? wdoc_frame_depth(js->doc) : 0); }
NATIVE(n_frame_name) { (void)this_val; (void)argc; (void)argv; struct wjs* js = JSX(ctx); return ojs_string(ctx, js && js->doc ? wdoc_frame_name(js->doc) : ""); }

void wjs_set_siblings(struct wjs* js, int which, const struct wjs_sib* s, int n) {
    if (!js || which < 0 || which > 2) return;
    if (n < 0) n = 0;
    if (n > WJS_SIB_MAX) n = WJS_SIB_MAX;
    if (n) memcpy(js->sib[which], s, (size_t)n * sizeof(js->sib[which][0]));
    js->nsib[which] = n;
}

void wjs_set_ancestors(struct wjs* js, const struct wjs_anc* a, int n) {
    if (!js) return;
    if (n < 0) n = 0;
    if (n > 2) n = 2;
    if (n) memcpy(js->anc, a, (size_t)n * sizeof(js->anc[0]));
    js->nanc = n;
}

// frameSiblings(which): the children of the window `which` (0 = my parent's children — for a
// top-level document its own children —, 1 = my top's children) as JSON for the prelude's
// parent.frames / top.frames proxies. Built by hand: no snprintf in the kernel.
static int sib_put(char* b, int cap, int n, const char* s) {
    while (*s && n < cap - 1) b[n++] = *s++;
    return n;
}
static int sib_put_str(char* b, int cap, int n, const char* s) {
    static const char hx[] = "0123456789abcdef";
    if (n >= cap - 1) return n;
    b[n++] = '"';
    for (; *s && n < cap - 8; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { b[n++] = '\\'; b[n++] = (char)c; }
        else if (c < 0x20) { b[n++] = '\\'; b[n++] = 'u'; b[n++] = '0'; b[n++] = '0'; b[n++] = hx[c >> 4]; b[n++] = hx[c & 15]; }
        else b[n++] = (char)c;
    }
    if (n < cap - 1) b[n++] = '"';
    return n;
}
static int sib_put_int(char* b, int cap, int n, int v) {
    char d[12]; int dl = 0;
    if (n >= cap - 1) return n;
    if (!v) d[dl++] = '0';
    while (v > 0 && dl < 11) { d[dl++] = (char)('0' + v % 10); v /= 10; }
    while (dl && n < cap - 1) b[n++] = d[--dl];
    return n;
}
// frameAncestors(): this realm's ancestor documents as JSON ([{origin, epoch}, ...], 0 = parent,
// 1 = top) for the prelude's parent.document / top.document bridge.
NATIVE(n_frame_ancs) {
    (void)this_val;
    (void)argc;
    (void)argv;
    struct wjs* js = JSX(ctx);
    char buf[2048];
    int n = 0, cap = (int)sizeof buf;
    n = sib_put(buf, cap, n, "[");
    for (int i = 0; js && i < js->nanc; i++) {
        if (i) n = sib_put(buf, cap, n, ",");
        n = sib_put(buf, cap, n, "{\"origin\":");
        n = sib_put_str(buf, cap, n, js->anc[i].origin);
        n = sib_put(buf, cap, n, ",\"url\":");
        n = sib_put_str(buf, cap, n, js->anc[i].url);
        n = sib_put(buf, cap, n, ",\"epoch\":");
        n = sib_put_int(buf, cap, n, js->anc[i].epoch);
        n = sib_put(buf, cap, n, "}");
    }
    n = sib_put(buf, cap, n, "]");
    buf[n] = 0;
    return ojs_string_len(ctx, buf, (size_t)n);
}

// frameSync(): ask the shell to sync this realm's frame slots and sibling tables right now
// (a widget bootstrap inserted an <iframe> and reads its contentWindow in the same task; the
// pump-side WJS_FRAMES sync would run one task too late)
NATIVE(n_frame_sync) {
    (void)this_val;
    (void)argc;
    (void)argv;
    struct wjs* js = JSX(ctx);
    if (js && wjs_host.frame_sync) wjs_host.frame_sync(js);
    return OJS_TRUE;
}

NATIVE(n_frame_sibs) {
    (void)this_val;
    struct wjs* js = JSX(ctx);
    int32_t which = 0;
    if (argc > 0) ojs_to_int32(ctx, &which, argv[0]);
    if (!js || which < 0 || which > 2) which = 0;
    char buf[WJS_SIB_MAX * 320 + 16];
    int n = 0, cap = (int)sizeof buf;
    n = sib_put(buf, cap, n, "[");
    for (int i = 0; i < js->nsib[which]; i++) {
        const struct wjs_sib* e = &js->sib[which][i];
        if (i) n = sib_put(buf, cap, n, ",");
        n = sib_put(buf, cap, n, "{\"name\":");
        n = sib_put_str(buf, cap, n, e->name);
        n = sib_put(buf, cap, n, ",\"node\":");
        n = sib_put_int(buf, cap, n, e->node);
        n = sib_put(buf, cap, n, ",\"epoch\":");
        n = sib_put_int(buf, cap, n, e->epoch);
        n = sib_put(buf, cap, n, ",\"origin\":");
        n = sib_put_str(buf, cap, n, e->origin);
        n = sib_put(buf, cap, n, "}");
    }
    n = sib_put(buf, cap, n, "]");
    buf[n] = 0;
    return ojs_string_len(ctx, buf, (size_t)n);
}

static const struct ojs_func_entry env_funcs[] = {
    { "log", n_log, 2 },
    { "now", n_now, 0 },
    { "slow", n_slow, 0 },
    { "worker", n_worker, 0 },
    { "workerBudget", n_worker_budget, 1 },
    { "resolve", n_resolve, 2 },
    { "docURL", n_doc_url, 0 },
    { "baseURL", n_base_url, 0 },
    { "referrer", n_referrer, 0 },
    { "navigate", n_navigate, 2 },
    { "frameNavigate", n_frame_nav, 3 },
    { "userAgent", n_user_agent, 0 },
    { "pushURL", n_push_url, 2 },
    { "historyGo", n_history_go, 1 },
    { "fetch", n_fetch, 6 },
    { "fetchCancel", n_fetch_cancel, 1 },
    { "store", n_store, 4 },
    { "cookie", n_cookie, 1 },
    { "random", n_random, 1 },
    { "postFrameMsg", n_post_frame, 4 },
    { "frameDepth", n_frame_depth, 0 },
    { "frameName", n_frame_name, 0 },
    { "frameSiblings", n_frame_sibs, 1 },
    { "frameSync", n_frame_sync, 0 },
    { "frameAncestors", n_frame_ancs, 0 },
    { "utf8enc", n_utf8enc, 1 },
    { "utf8dec", n_utf8dec, 1 },
    { "atob", n_atob, 1 },
    { "btoa", n_btoa, 1 },
};

// ---- storage (per origin, shared by every tab of the session) ---------------------------

struct kv { char* origin; char* key; char* val; uint8_t area; };
static struct kv* kv_tab;
static int kv_n, kv_cap;
static int kv_bytes;
#define KV_MAX_BYTES (4 << 20)

static void origin_of(struct wjs* js, char* out, int cap) {
    const char* u = wdoc_url(js->doc);
    int i = 0, slashes = 0;
    for (; u[i] && i < cap - 1; i++) {
        if (u[i] == '/' && ++slashes == 3) break;
        out[i] = u[i];
    }
    out[i] = 0;
}

static char* dupn(const char* s, int n) {
    char* p = (char*)w_malloc(n + 1);
    if (p) { memcpy(p, s, n); p[n] = 0; }
    return p;
}

static int kv_find(const char* origin, int area, const char* key) {
    for (int i = 0; i < kv_n; i++)
        if (kv_tab[i].area == area && !strcmp(kv_tab[i].origin, origin) && !strcmp(kv_tab[i].key, key)) return i;
    return -1;
}

static void kv_del(int i) {
    kv_bytes -= (int)(strlen(kv_tab[i].key) + strlen(kv_tab[i].val));
    w_free(kv_tab[i].origin); w_free(kv_tab[i].key); w_free(kv_tab[i].val);
    kv_tab[i] = kv_tab[--kv_n];
}

ojsv wjs_store_op(struct wjs* js, int area, int op, ojsv* argv, int argc) {
    ojs* ctx = js->J;
    char origin[256];
    origin_of(js, origin, sizeof origin);
    if (op == 5 || op == 4) {   // length / key(i)
        int count = 0;
        int32_t want = -1;
        if (op == 4 && argc > 0) ojs_to_int32(ctx, &want, argv[0]);
        for (int i = 0; i < kv_n; i++)
            if (kv_tab[i].area == area && !strcmp(kv_tab[i].origin, origin)) {
                if (op == 4 && count == want) return ojs_string(ctx, kv_tab[i].key);
                count++;
            }
        return op == 5 ? ojs_int(count) : OJS_NULL;
    }
    if (op == 3) {   // clear
        for (int i = kv_n - 1; i >= 0; i--)
            if (kv_tab[i].area == area && !strcmp(kv_tab[i].origin, origin)) kv_del(i);
        return OJS_UNDEFINED;
    }
    const char* key = ojs_to_cstring(ctx, argc > 0 ? argv[0] : OJS_UNDEFINED, 0);
    if (!key) return OJS_EXCEPTION;
    int i = kv_find(origin, area, key);
    ojsv r = OJS_UNDEFINED;
    if (op == 0) r = i >= 0 ? ojs_string(ctx, kv_tab[i].val) : OJS_NULL;
    else if (op == 2) { if (i >= 0) kv_del(i); }
    else if (op == 1) {
        size_t vl;
        const char* v = ojs_to_cstring(ctx, argc > 1 ? argv[1] : OJS_UNDEFINED, &vl);
        if (!v) { ojs_free_cstring(ctx, (char*)key); return OJS_EXCEPTION; }
        int kl = (int)strlen(key);
        int grow = (int)vl + (i >= 0 ? -(int)strlen(kv_tab[i].val) : kl);
        if (kv_bytes + grow > KV_MAX_BYTES) {
            ojs_free_cstring(ctx, (char*)v);
            ojs_free_cstring(ctx, (char*)key);
            return ojs_throw_type_error(ctx, "QuotaExceededError: storage is full");
        }
        if (i >= 0) {
            char* nv = dupn(v, (int)vl);
            if (nv) { kv_bytes += grow; w_free(kv_tab[i].val); kv_tab[i].val = nv; }
        } else {
            if (kv_n >= kv_cap) {
                int nc = kv_cap ? kv_cap * 2 : 64;
                struct kv* t = (struct kv*)w_realloc(kv_tab, nc * sizeof(struct kv));
                if (t) { kv_tab = t; kv_cap = nc; }
            }
            if (kv_n < kv_cap) {
                struct kv* e = &kv_tab[kv_n];
                e->origin = dupn(origin, (int)strlen(origin));
                e->key = dupn(key, kl);
                e->val = dupn(v, (int)vl);
                e->area = (uint8_t)area;
                if (e->origin && e->key && e->val) { kv_n++; kv_bytes += grow; }
                else { w_free(e->origin); w_free(e->key); w_free(e->val); }
            }
        }
        ojs_free_cstring(ctx, (char*)v);
    }
    ojs_free_cstring(ctx, (char*)key);
    return r;
}

// document.cookie: the shared jar (src/web/wcookie.c) the HTTP fetcher
// also uses, so script-set cookies reach the server and vice versa.
ojsv wjs_cookie_op(struct wjs* js, ojsv setv, int set) {
    ojs* ctx = js->J;
    if (!set) {
        static char buf[8192];
        int n = wcookie_doc(wdoc_url(js->doc), buf, sizeof buf);
        return ojs_string_len(ctx, buf, n);
    }
    size_t l;
    const char* s = ojs_to_cstring(ctx, setv, &l);
    if (!s) return OJS_EXCEPTION;
    wcookie_set_doc(wdoc_url(js->doc), s, (int)l);
    ojs_free_cstring(ctx, (char*)s);
    return OJS_UNDEFINED;
}

// ---- modules -----------------------------------------------------------------------------

static int mod_find(struct wjs* js, const char* url) {
    for (int i = 0; i < js->nmod; i++) if (!strcmp(js->mods[i].url, url)) return i;
    return -1;
}

static int mod_add(struct wjs* js, const char* url, int dynamic_only) {
    int i = mod_find(js, url);
    if (i >= 0) {
        if (!dynamic_only && js->mods[i].scanned == 2) js->mods[i].scanned = 0;   // now a static dep
        return i;
    }
    if (js->nmod >= MAX_MODULES) return -1;
    if (js->nmod >= js->capmod) {
        int nc = js->capmod ? js->capmod * 2 : 16;
        struct wjs_mod* m = (struct wjs_mod*)w_realloc(js->mods, nc * sizeof(struct wjs_mod));
        if (!m) return -1;
        js->mods = m;
        js->capmod = nc;
    }
    struct wjs_mod* m = &js->mods[js->nmod];
    memset(m, 0, sizeof *m);
    m->url = dupn(url, (int)strlen(url));
    if (!m->url) return -1;
    m->state = SS_FETCH;
    m->scanned = dynamic_only ? 2 : 0;   // 2 = only reachable through import()
    m->res = wdoc_res_script(js->doc, url);
    if (m->res < 0) m->state = SS_FAILED;
    else js->flags |= WJS_FETCH;
    return js->nmod++;
}

// import map lookup ("imports": exact keys, then the longest "prefix/" key)
static int importmap_resolve(struct wjs* js, const char* spec, char* out, int cap) {
    if (!js->importmap || !js->J) return 0;
    ojs* ctx = js->J;
    ojsv m = ojs_parse_json(ctx, js->importmap, strlen(js->importmap));
    if (ojs_is_exception(m)) { ojs_take_exception(ctx); return 0; }
    if (!ojs_is_object(m)) return 0;
    ojsv imports = ojs_get(ctx, m, "imports");
    if (ojs_is_exception(imports)) { ojs_take_exception(ctx); return 0; }
    int ok = 0;
    if (ojs_is_object(imports)) {
        ojsv v = ojs_get(ctx, imports, spec);
        if (ojs_is_exception(v)) { ojs_take_exception(ctx); return 0; }
        if (ojs_is_string(v)) {
            char* t = ojs_to_cstring(ctx, v, 0);
            if (t) { ok = wurl_resolve(wdoc_base(js->doc), t, (int)strlen(t), out, cap) > 0; ojs_free_cstring(ctx, t); }
        } else {
            ojsv keys = ojs_own_keys(ctx, imports);
            int best = 0;
            ojsv nk = ojs_is_exception(keys) ? OJS_EXCEPTION : ojs_get(ctx, keys, "length");
            int32_t np = 0;
            if (!ojs_is_exception(nk)) ojs_to_int32(ctx, &np, nk);
            for (int32_t k = 0; k < np; k++) {
                ojsv kv = ojs_get_index(ctx, keys, (uint32_t)k);
                char* key = ojs_is_exception(kv) ? 0 : ojs_to_cstring(ctx, kv, 0);
                int kl = key ? (int)strlen(key) : 0;
                if (key && kl > best && key[kl - 1] == '/' && !strncmp(spec, key, kl)) {
                    ojsv pv = ojs_get(ctx, imports, key);
                    char* t = ojs_is_exception(pv) ? 0 : ojs_to_cstring(ctx, pv, 0);
                    if (t) {
                        char tmp[2048];
                        int tl = (int)strlen(t);
                        int rest = (int)strlen(spec) - kl;
                        if (tl + rest < (int)sizeof tmp) {
                            memcpy(tmp, t, tl);
                            memcpy(tmp + tl, spec + kl, rest);
                            tmp[tl + rest] = 0;
                            if (wurl_resolve(wdoc_base(js->doc), tmp, tl + rest, out, cap) > 0) { ok = 1; best = kl; }
                        }
                        ojs_free_cstring(ctx, t);
                    }
                }
                if (key) ojs_free_cstring(ctx, key);
            }
            if (ojs_has_exception(ctx)) ojs_take_exception(ctx);
        }
    }
    return ok;
}

static int resolve_spec(struct wjs* js, const char* base, const char* spec, int sl, char* out, int cap) {
    char tmp[2048];
    if (sl <= 0 || sl >= (int)sizeof tmp) return 0;
    memcpy(tmp, spec, sl);
    tmp[sl] = 0;
    if (importmap_resolve(js, tmp, out, cap)) return 1;
    int rel = tmp[0] == '/' || (tmp[0] == '.' && (tmp[1] == '/' || (tmp[1] == '.' && tmp[2] == '/')));
    int abs = w_ieq_prefix(tmp, sl, "http:") || w_ieq_prefix(tmp, sl, "https:");
    if (!rel && !abs) return 0;   // bare specifier without an import map entry
    return wurl_resolve(base, tmp, sl, out, cap) > 0;
}

// Light JS scanner: static `import ... from "x"`, `import "x"`,
// `export ... from "x"` and literal `import("x")`. Skips comments, strings,
// templates and (heuristically) regex literals.
typedef void (*import_cb)(struct wjs* js, const char* base, const char* spec, int len, int dynamic);

static int skip_ws_comments(const char* s, int n, int i) {
    for (;;) {
        while (i < n && (w_isspace((unsigned char)s[i]) || s[i] == '\v')) i++;
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '/') { while (i < n && s[i] != '\n') i++; continue; }
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) i++;
            i += 2;
            continue;
        }
        return i;
    }
}

static int skip_string(const char* s, int n, int i) {
    char q = s[i++];
    while (i < n && s[i] != q) { if (s[i] == '\\') i++; else if (s[i] == '\n' && q != '`') break; i++; }
    return i + 1;
}

static int is_id(int c) { return w_isalnum(c) || c == '_' || c == '$' || c >= 0x80; }

static void scan_imports(struct wjs* js, const char* s, int n, const char* base, import_cb cb) {
    int i = 0;
    int regex_ok = 1;   // a '/' here starts a regex literal
    while (i < n) {
        int c = (unsigned char)s[i];
        if (c == '/' && i + 1 < n && (s[i + 1] == '/' || s[i + 1] == '*')) { i = skip_ws_comments(s, n, i); continue; }
        if (c == '\'' || c == '"' || c == '`') { i = skip_string(s, n, i); regex_ok = 0; continue; }
        if (c == '/') {
            if (regex_ok) {
                i++;
                int cls = 0;
                while (i < n && s[i] != '\n') {
                    if (s[i] == '\\') { i += 2; continue; }
                    if (s[i] == '[') cls = 1;
                    else if (s[i] == ']') cls = 0;
                    else if (s[i] == '/' && !cls) break;
                    i++;
                }
                i++;
                while (i < n && is_id((unsigned char)s[i])) i++;
                regex_ok = 0;
            } else { i++; regex_ok = 1; }
            continue;
        }
        if (is_id(c) && !w_isdigit(c)) {
            int st = i;
            while (i < n && is_id((unsigned char)s[i])) i++;
            int wl = i - st;
            const char* w = s + st;
            int dot_before = 0;
            for (int k = st - 1; k >= 0; k--) { if (w_isspace((unsigned char)s[k])) continue; dot_before = s[k] == '.'; break; }
            if (!dot_before && wl == 6 && !memcmp(w, "import", 6)) {
                int j = skip_ws_comments(s, n, i);
                if (j < n && s[j] == '(') {
                    j = skip_ws_comments(s, n, j + 1);
                    if (j < n && (s[j] == '"' || s[j] == '\'')) {
                        int e = skip_string(s, n, j);
                        cb(js, base, s + j + 1, e - j - 2, 1);
                    }
                } else if (j < n && (s[j] == '"' || s[j] == '\'')) {
                    int e = skip_string(s, n, j);
                    cb(js, base, s + j + 1, e - j - 2, 0);
                    i = e;
                } else if (j < n && (s[j] == '*' || s[j] == '{' || (is_id((unsigned char)s[j]) && !w_isdigit((unsigned char)s[j])))) {
                    // import <bindings> from "x" (binding lists can be huge)
                    int k = j, lim = n;
                    while (k < lim) {
                        if (s[k] == ';') break;
                        if (s[k] == '"' || s[k] == '\'') {
                            int e = skip_string(s, n, k);
                            // preceded by `from`?
                            int b = k - 1;
                            while (b > j && w_isspace((unsigned char)s[b])) b--;
                            if (b >= j + 3 && !memcmp(s + b - 3, "from", 4)) { cb(js, base, s + k + 1, e - k - 2, 0); i = e; }
                            break;
                        }
                        k++;
                    }
                }
            } else if (!dot_before && wl == 6 && !memcmp(w, "export", 6)) {
                int j = skip_ws_comments(s, n, i);
                if (j < n && (s[j] == '*' || s[j] == '{')) {
                    int k = j, depth = 0, lim = n;
                    while (k < lim) {
                        if (s[k] == '{') depth++;
                        else if (s[k] == '}') depth--;
                        else if (s[k] == ';' && depth <= 0) break;
                        else if ((s[k] == '"' || s[k] == '\'') && depth <= 0) {
                            int e = skip_string(s, n, k);
                            int b = k - 1;
                            while (b > j && w_isspace((unsigned char)s[b])) b--;
                            if (b >= j + 3 && !memcmp(s + b - 3, "from", 4)) { cb(js, base, s + k + 1, e - k - 2, 0); i = e; }
                            break;
                        }
                        k++;
                    }
                }
            }
            // keywords after which a '/' starts a regex
            regex_ok = (wl == 6 && (!memcmp(w, "return", 6) || !memcmp(w, "typeof", 6) || !memcmp(w, "delete", 6))) ||
                       (wl == 4 && (!memcmp(w, "case", 4) || !memcmp(w, "void", 4))) ||
                       (wl == 2 && (!memcmp(w, "in", 2) || !memcmp(w, "do", 2))) ||
                       (wl == 5 && (!memcmp(w, "throw", 5) || !memcmp(w, "yield", 5) || !memcmp(w, "await", 5))) ||
                       (wl == 3 && !memcmp(w, "new", 3)) || (wl == 4 && !memcmp(w, "else", 4)) ||
                       (wl == 10 && !memcmp(w, "instanceof", 10));
            continue;
        }
        if (w_isdigit(c)) { while (i < n && (is_id((unsigned char)s[i]) || s[i] == '.')) i++; regex_ok = 0; continue; }
        if (!w_isspace(c)) regex_ok = !(c == ')' || c == ']' || c == '}');
        i++;
    }
}

static void on_import(struct wjs* js, const char* base, const char* spec, int len, int dynamic) {
    char url[2048];
    if (dynamic) return;   // import() targets load on demand (dyn_import_hook)
    if (resolve_spec(js, base, spec, len, url, sizeof url)) mod_add(js, url, 0);
}

static void set_import_meta(struct wjs* js, ojsv module, const char* url);

// Compile a fetched module (COMPILE_ONLY registers it by name, so linking
// later finds it through the loader) and queue the modules it requests:
// the compiler gives the exact static import list.
static void mod_compile_deps(struct wjs* js, int i) {
    ojs* ctx = js->J;
    js->mods[i].scanned = 1;
    char* url = dupn(js->mods[i].url, (int)strlen(js->mods[i].url));
    if (!url) return;
    ojsv md = ojs_find_module(ctx, url);
    if (ojs_is_undefined(md)) {
        js->deadline = wjs_now() + SCRIPT_BUDGET_MS;
        md = ojs_eval(ctx, js->mods[i].text, js->mods[i].len, url, OJS_EVAL_MODULE | OJS_EVAL_COMPILE_ONLY);
        js->deadline = 0;
        if (ojs_is_exception(md)) {
            wjs_report_exception(js, url);
            js->mods[i].state = SS_FAILED;
            w_free(url);
            return;
        }
        set_import_meta(js, md, url);
    }
    int n = ojs_module_request_count(ctx, md);
    for (int k = 0; k < n; k++) {
        char* spec = ojs_module_request(ctx, md, k);
        if (!spec) continue;
        char dep[2048];
        if (resolve_spec(js, url, spec, (int)strlen(spec), dep, sizeof dep)) mod_add(js, dep, 0);
        ojs_free_cstring(ctx, spec);
    }
    w_free(url);
}

// Discover the static deps of fetched modules (compile = 1: inside a realm
// entry). Returns the number of module fetches still outstanding
// (0 = every static graph is loadable).
static int mods_outstanding_ex(struct wjs* js, int compile) {
    int pending_scan = 0;
    for (int pass = 0; pass < 64; pass++) {
        int did = 0;
        for (int i = 0; i < js->nmod; i++) {
            if (js->mods[i].state != SS_READY || js->mods[i].scanned) continue;
            if (!compile) { pending_scan = 1; continue; }
            mod_compile_deps(js, i);
            did = 1;
        }
        if (!did) break;
    }
    int out = pending_scan;
    for (int i = 0; i < js->nmod; i++)
        if (js->mods[i].state == SS_FETCH && js->mods[i].scanned != 2) out++;
    return out;
}

static int mods_outstanding(struct wjs* js) { return mods_outstanding_ex(js, js->J && !js->dead); }

static int is_http(const char* s) {
    return s && (w_ieq_prefix(s, (int)strlen(s), "http:") || w_ieq_prefix(s, (int)strlen(s), "https:"));
}

// module hook: specifier -> module name (absolute URL)
static char* mod_resolve(ojs* ctx, const char* referrer, const char* name, void* op) {
    struct wjs* js = (struct wjs*)op;
    char url[2048];
    const char* base = is_http(referrer) ? referrer : wdoc_base(js->doc);
    if (!resolve_spec(js, base, name, (int)strlen(name), url, sizeof url)) {
        ojs_throw_type_error(ctx, "Failed to resolve module specifier \"%s\"", name);
        return 0;
    }
    return dupn(url, (int)strlen(url));
}

// import(): load now if the module (and every static dep) is fetched,
// otherwise fetch it and park the promise until wjs_run can finish it.
static int dyn_import_hook(ojs* ctx, const char* referrer, const char* spec, ojsv resolve, ojsv reject, void* op) {
    (void)ctx;
    struct wjs* js = (struct wjs*)op;
    char url[2048];
    const char* base = is_http(referrer) ? referrer : wdoc_base(js->doc);
    if (!resolve_spec(js, base, spec, (int)strlen(spec), url, sizeof url)) return 0;
    int m = mod_find(js, url);
    if (m >= 0 && js->mods[m].state != SS_FETCH && mods_outstanding(js) == 0) return 0;
    if (m < 0) m = mod_add(js, url, 0);
    if (m < 0) return 0;
    if (js->ndyn >= js->capdyn) {
        int nc = js->capdyn ? js->capdyn * 2 : 16;
        struct wjs_dyn* n = (struct wjs_dyn*)w_realloc(js->dyn, nc * sizeof(struct wjs_dyn));
        if (!n) return 0;
        js->dyn = n;
        js->capdyn = nc;
    }
    if (js->ndyn * 2 + 2 > js->capdynv) {
        int nc = js->capdynv ? js->capdynv * 2 : 32;
        if (!wjs_grow_roots(js, &js->dyn_vals, js->capdynv, nc)) return 0;
        js->capdynv = nc;
    }
    struct wjs_dyn* p = &js->dyn[js->ndyn];
    p->basename = dupn(referrer ? referrer : "", referrer ? (int)strlen(referrer) : 0);
    p->spec = dupn(spec, (int)strlen(spec));
    if (!p->basename || !p->spec) { w_free(p->basename); w_free(p->spec); return 0; }
    p->mod = m;
    p->slot = js->ndyn;
    js->dyn_vals[js->ndyn * 2] = resolve;
    js->dyn_vals[js->ndyn * 2 + 1] = reject;
    js->ndyn++;
    js->flags |= WJS_FETCH;
    return 1;
}

static void dyn_free(struct wjs_dyn* p) {
    w_free(p->basename);
    w_free(p->spec);
}

static int dyn_ready_ex(struct wjs* js, struct wjs_dyn* p, int compile) {
    return p->mod < js->nmod && js->mods[p->mod].state != SS_FETCH && mods_outstanding_ex(js, compile) == 0;
}
static int dyn_ready(struct wjs* js, struct wjs_dyn* p) { return dyn_ready_ex(js, p, 1); }

// finish parked import()s whose graphs are complete
static void dyn_run(struct wjs* js) {
    for (int i = 0; i < js->ndyn;) {
        struct wjs_dyn* p = &js->dyn[i];
        if (!dyn_ready(js, p)) { i++; continue; }
        struct wjs_dyn q = *p;
        ojsv res = js->dyn_vals[i * 2], rej = js->dyn_vals[i * 2 + 1];
        int last = --js->ndyn;
        js->dyn[i] = js->dyn[last];
        js->dyn_vals[i * 2] = js->dyn_vals[last * 2];
        js->dyn_vals[i * 2 + 1] = js->dyn_vals[last * 2 + 1];
        js->dyn_vals[last * 2] = js->dyn_vals[last * 2 + 1] = OJS_UNDEFINED;
        js->deadline = wjs_now() + SCRIPT_BUDGET_MS;
        ojs_finish_dynamic_import(js->J, q.basename, q.spec, res, rej);
        wjs_drain_jobs(js);
        js->deadline = 0;
        js->flags |= WJS_DIRTY;
        dyn_free(&q);
    }
}

static void set_import_meta(struct wjs* js, ojsv module, const char* url) {
    ojs* ctx = js->J;
    ojsv meta = ojs_module_meta(ctx, module);
    if (ojs_is_exception(meta)) { ojs_take_exception(ctx); return; }
    if (ojs_set(ctx, meta, "url", ojs_string(ctx, url)) < 0) ojs_take_exception(ctx);
}

// module hook: compile a module the graph needs (it was fetched ahead)
static ojsv mod_load(ojs* ctx, const char* name, void* op) {
    struct wjs* js = (struct wjs*)op;
    int i = mod_find(js, name);
    if (i < 0 || js->mods[i].state != SS_READY) {
        if (i < 0) mod_add(js, name, 1);   // fetch it for a later import() retry
        return ojs_throw_reference_error(ctx, "could not load module '%s' (not fetched)", name);
    }
    struct wjs_mod* m = &js->mods[i];
    ojsv md = ojs_eval(ctx, m->text, m->len, name, OJS_EVAL_MODULE | OJS_EVAL_COMPILE_ONLY);
    if (ojs_is_exception(md)) return md;
    set_import_meta(js, md, name);
    return md;
}

// evaluate a compiled module graph root; errors are reported
static void run_module(struct wjs* js, ojsv md, const char* fname) {
    ojs* ctx = js->J;
    ojsv p = ojs_run_compiled(ctx, md);
    if (ojs_is_exception(p)) { wjs_report_exception(js, fname); return; }
    wjs_drain_jobs(js);
    ojsv why;
    if (ojs_promise_state(ctx, p, &why) == 2) {
        ojs_throw(ctx, why);
        wjs_report_exception(js, fname);
    }
}

// ---- scripts --------------------------------------------------------------------------

static int js_mime(const char* t, int l) {
    while (l > 0 && w_isspace((unsigned char)t[0])) { t++; l--; }
    while (l > 0 && w_isspace((unsigned char)t[l - 1])) l--;
    int semi = 0;
    while (semi < l && t[semi] != ';') semi++;
    l = semi;
    static const char* const ok[] = { "text/javascript", "application/javascript", "text/ecmascript",
        "application/ecmascript", "application/x-javascript", "application/x-ecmascript", "text/jscript",
        "text/livescript", "text/x-javascript", "text/x-ecmascript", "text/javascript1.0",
        "text/javascript1.1", "text/javascript1.2", "text/javascript1.3", "text/javascript1.4",
        "text/javascript1.5", "module", 0 };
    for (int i = 0; ok[i]; i++) if (w_ieq(t, l, ok[i])) return ok[i][0] == 'm' ? 2 : 1;
    return 0;
}

static int utf8_valid(const char* s, int n) {
    for (int i = 0; i < n;) {
        unsigned char c = (unsigned char)s[i];
        int k = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
        if (k < 0 || i + k >= n + (k ? 0 : 1)) return 0;
        for (int j = 1; j <= k; j++) if (((unsigned char)s[i + j] >> 6) != 2) return 0;
        i += k + 1;
    }
    return 1;
}

// copy script bytes into a NUL-terminated UTF-8 buffer
static char* script_text(const char* b, int n, int* out_len) {
    if (n >= 3 && (uint8_t)b[0] == 0xEF && (uint8_t)b[1] == 0xBB && (uint8_t)b[2] == 0xBF) { b += 3; n -= 3; }
    char* t;
    int tl;
    if (utf8_valid(b, n)) {
        t = (char*)w_malloc(n + 1);
        if (!t) return 0;
        memcpy(t, b, n);
        tl = n;
    } else {
        char used[24];
        t = wcharset_decode(b, n, "windows-1252", &tl, used, sizeof used);
        if (!t) return 0;
        char* t2 = (char*)w_realloc(t, tl + 1);
        if (!t2) { w_free(t); return 0; }
        t = t2;
    }
    t[tl] = 0;
    *out_len = tl;
    return t;
}

static int script_new(struct wjs* js) {
    if (js->nsc >= MAX_SCRIPTS) return -1;
    if (js->nsc >= js->capsc) {
        int nc = js->capsc ? js->capsc * 2 : 32;
        struct wjs_script* s = (struct wjs_script*)w_realloc(js->sc, nc * sizeof(struct wjs_script));
        if (!s) return -1;
        js->sc = s;
        js->capsc = nc;
    }
    struct wjs_script* s = &js->sc[js->nsc];
    memset(s, 0, sizeof *s);
    s->node = -1;
    s->res = -1;
    return js->nsc++;
}

// Prepare a <script> element (parser or dynamic). Returns the record index.
static int prepare_script(struct wjs* js, int el, int parser, int insert_at) {
    struct wdom* d = js->d;
    if (!wjs_grow_nodes(js)) return -1;
    if (js->node_flags[el] & NF_STARTED) return -1;
    int tl;
    const char* type = wdom_attr(d, el, A_type, &tl);
    int kind;
    if (!type || !tl) {
        int ll;
        const char* lang = wdom_attr_s(d, el, "language", &ll);
        kind = (lang && ll && !w_ieq_prefix(lang, ll, "javascript") && !w_ieq_prefix(lang, ll, "jscript")) ? 0 : 1;
    } else if (w_ieq(type, tl, "importmap")) {
        js->node_flags[el] |= NF_STARTED;
        int n = 0;
        for (int c = d->n[el].first; c >= 0; c = d->n[c].next) if (d->n[c].type == WN_TEXT) n += (int)d->n[c].tlen;
        char* t = (char*)w_malloc(n + 1);
        if (t) {
            wdom_text_content(d, el, t, n + 1);
            w_free(js->importmap);
            js->importmap = t;
        }
        return -1;
    } else kind = js_mime(type, tl);
    if (!kind) return -1;                       // data block
    if (kind == 1 && wdom_attr_s(d, el, "nomodule", &tl)) return -1;
    js->node_flags[el] |= NF_STARTED | (parser ? NF_PARSER : 0);
    int idx = script_new(js);
    if (idx < 0) return -1;
    // insertion point (document.write scripts run right after the writer)
    if (insert_at >= 0 && insert_at < idx) {
        struct wjs_script tmp = js->sc[idx];
        memmove(&js->sc[insert_at + 1], &js->sc[insert_at], (idx - insert_at) * sizeof(struct wjs_script));
        js->sc[insert_at] = tmp;
        idx = insert_at;
    }
    struct wjs_script* s = &js->sc[idx];
    s->node = el;
    s->kind = kind == 2 ? SK_MODULE : SK_CLASSIC;
    s->parser = (uint8_t)parser;
    int sl;
    const char* src = wdom_attr(d, el, A_src, &sl);
    int async = wdom_attr_s(d, el, "async", &tl) != 0;
    int defer = wdom_attr_s(d, el, "defer", &tl) != 0;
    if (s->kind == SK_MODULE) s->mode = async ? SM_ASYNC : SM_DEFER;
    else if (!parser) s->mode = SM_ASYNC;
    else if (src && async) s->mode = SM_ASYNC;
    else if (src && defer) s->mode = SM_DEFER;
    else s->mode = SM_BLOCK;
    if (!parser && s->kind == SK_MODULE) s->mode = SM_ASYNC;
    if (src) {
        char url[2048];
        if (sl == 0 || wurl_resolve(wdoc_base(js->doc), src, sl, url, sizeof url) <= 0) {
            s->state = SS_FAILED;
            return idx;
        }
        s->url = dupn(url, (int)strlen(url));
        if (s->kind == SK_MODULE) {
            int m = mod_add(js, url, 0);
            s->state = SS_FETCH;
            s->res = m >= 0 ? -2 - m : -1;      // waits on the module map
            if (m < 0) s->state = SS_FAILED;
        } else {
            s->res = wdoc_res_script(js->doc, url);
            s->state = s->res >= 0 ? SS_FETCH : SS_FAILED;
            if (s->res >= 0) js->flags |= WJS_FETCH;
        }
    } else {
        int n = 0;
        for (int c = d->n[el].first; c >= 0; c = d->n[c].next) if (d->n[c].type == WN_TEXT) n += (int)d->n[c].tlen;
        s->text = (char*)w_malloc(n + 1);
        if (!s->text) { s->state = SS_FAILED; return idx; }
        s->len = wdom_text_content(d, el, s->text, n + 1);
        s->state = SS_READY;
        if (s->kind == SK_MODULE) scan_imports(js, s->text, s->len, wdoc_base(js->doc), on_import);
    }
    return idx;
}

void wjs_scan_scripts(struct wjs* js) {
    if (!js || js->dead) return;
    struct wdom* d = js->d;
    for (int el = d->n[0].first; el >= 0; el = wdom_next(d, el, 0))
        if (wdom_is(d, el, T_script)) prepare_script(js, el, 1, -1);
}

static void free_text(struct wjs_script* s) { w_free(s->text); s->text = 0; s->len = 0; }

static void fire_script_event(struct wjs* js, int node, int ok) {
    if (node < 0) return;
    ojsv a[2] = { wjs_wrap(js, node), ojs_bool(ok) };
    call_hook(js, js->h_script, 2, a, TASK_BUDGET_MS);
}

static int module_ready_ex(struct wjs* js, struct wjs_script* s, int compile) {
    if (s->kind != SK_MODULE || s->state == SS_FAILED) return 1;
    if (s->url) {
        int m = -2 - s->res;
        if (m < 0 || m >= js->nmod) return 1;
        if (js->mods[m].state == SS_FETCH) return 0;
        if (js->mods[m].state == SS_FAILED) { s->state = SS_FAILED; return 1; }
    }
    return mods_outstanding_ex(js, compile) == 0;
}
static int module_ready(struct wjs* js, struct wjs_script* s) { return module_ready_ex(js, s, 1); }

static void run_script(struct wjs* js, int idx) {
    struct wjs_script* s = &js->sc[idx];
    if (s->state == SS_DONE) return;
    if (s->state == SS_FAILED) {
        s->state = SS_DONE;
        if (s->url) {
            char m[300];
            int n = 0;
            const char* a = "failed to load script ";
            while (*a) m[n++] = *a++;
            for (const char* b = s->url; *b && n < 290; b++) m[n++] = *b;
            wjs_logf(js, 2, m, n);
        }
        fire_script_event(js, s->node, 0);
        return;
    }
    ojs* ctx = js->J;
    int node = s->node;
    s->state = SS_DONE;
    js->nscripts_run++;
    char name[600];
    const char* fname = s->url;
    if (!fname) {
        // inline scripts take the document URL as their stack filename, like Chrome (V8
        // shows the bare page URL for inline-script frames, no per-script fragment)
        const char* u = wdoc_url(js->doc);
        int n = 0;
        while (u[n] && n < 500) { name[n] = u[n]; n++; }
        name[n] = 0;
        fname = name;
    }
    js->deadline = wjs_now() + SCRIPT_BUDGET_MS;
    int t0s = wjs_now();   // TEMP probe: per-script cost
    char t[12];            // TEMP probe buffer
    if (s->kind == SK_CLASSIC) {
        int prev = js->current_script, prev_i = js->current_index;
        js->current_script = node;
        js->current_index = idx;
        // the source buffer may be released by a nested write; keep our own
        char* text = s->text;
        int len = s->len;
        s->text = 0;
        js->in_eval = 1;   // a top-level eval is on the C stack: interrupt_cb must not pump (re-entrant ojs corrupts it)
        ojsv r = text ? ojs_eval(ctx, text, len, fname, OJS_EVAL_SCRIPT) : OJS_UNDEFINED;
        js->in_eval = 0;
        if (ojs_is_exception(r)) wjs_report_exception(js, fname);
        w_free(text);
        js->current_script = prev;
        js->current_index = prev_i;
    } else {
        const char* text = s->text;
        int len = s->len;
        int m = s->url ? -2 - s->res : -1;
        if (m >= 0 && m < js->nmod) { text = js->mods[m].text; len = js->mods[m].len; }
        js->in_eval = 1;   // module link/eval: same no-pump rule as a classic script
        // an external root was compiled on arrival: link + run that module
        ojsv pre = s->url ? ojs_find_module(ctx, s->url) : OJS_UNDEFINED;
        if (!ojs_is_undefined(pre)) run_module(js, pre, fname);
        else if (text) {
            ojsv md = ojs_eval(ctx, text, len, fname, OJS_EVAL_MODULE | OJS_EVAL_COMPILE_ONLY);
            if (ojs_is_exception(md)) wjs_report_exception(js, fname);
            else {
                set_import_meta(js, md, s->url ? s->url : wdoc_url(js->doc));
                run_module(js, md, fname);
            }
        }
        js->in_eval = 0;
        free_text(&js->sc[idx]);
    }
    wjs_drain_jobs(js);
    {   // TEMP probe: per-script cost
        int dt = wjs_now() - t0s;
        if (dt > 150) {
            char tb[240]; int nb = 0;
            const char* a = "[js] script ";
            while (*a) tb[nb++] = *a++;
            { uint32_t v = (uint32_t)dt; char t[12]; int k = 0; do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v); while (k) tb[nb++] = t[--k]; }
            const char* b = "ms len=";
            while (*b) tb[nb++] = *b++;
            { uint32_t v = (uint32_t)s->len; int k = 0; do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v); while (k) tb[nb++] = t[--k]; }
            const char* c = " ";
            while (*c) tb[nb++] = *c++;
            for (const char* d = fname; *d && nb < 220; d++) tb[nb++] = *d;
            tb[nb++] = '\n'; tb[nb] = 0;
            if (wjs_host.log) wjs_host.log(tb); else w_log("%s", tb);
        }
    }
#if !(defined(KERNEL) && KERNEL)
    if (getenv("OJS_SCRIPTTIME"))   // host diagnostics: time per script (+ its microtasks)
        fprintf(stderr, "[time] %6ums %.150s\n", (unsigned)(wjs_now() - (js->deadline - SCRIPT_BUDGET_MS)), fname);
#endif
    js->deadline = 0;
    js->flags |= WJS_DIRTY;
    if (js->sc[idx].url) fire_script_event(js, node, 1);
}

void wjs_dynamic_script(struct wjs* js, int node) {
    int idx = prepare_script(js, node, 0, -1);
    if (idx < 0) return;
    struct wjs_script* s = &js->sc[idx];
    {   // TEMP probe: dump short dynamic scripts (the sibling-doc probe scripts) to trace their result flow
        const char* tx = s->text ? s->text : "";
        int tl = tx[0] ? (int)strlen(tx) : 0;
        if (tl > 0 && tl < 400) w_log("[dynscript] doc=%p node=%d len=%d [%.*s]\n", (void*)js->doc, node, tl, tl, tx);
        else if (tl >= 400) w_log("[dynscript] doc=%p node=%d len=%d [%.160s...]\n", (void*)js->doc, node, tl, tx);
    }
    if (!s->url && s->state == SS_READY && s->kind == SK_CLASSIC) run_script(js, idx);   // inline: now
}

void wjs_doc_write(struct wjs* js, const char* html, int len) {
    struct wdom* d = js->d;
    int cur = js->current_script;
    if (cur < 0 || js->dcl_fired || d->n[cur].parent < 0 || !(js->node_flags[cur] & NF_PARSER)) {
        wjs_logf(js, 2, "document.write ignored (not during parsing)", 43);
        return;
    }
    int f = wdom_create_fragment(d);
    if (f < 0) return;
    int p = d->n[cur].parent;
    int ctx_tag = d->n[p].type == WN_ELEM && d->n[p].ns == NS_HTML ? d->n[p].tag : T_body;
    if (ctx_tag == T_head || ctx_tag == T_html) ctx_tag = T_body;
    whtml_parse_fragment_ctx(d, f, ctx_tag, html, len);
    // insert after the writing script (after earlier writes from it, too)
    int ref = d->n[cur].next;
    while (ref >= 0 && js->node_cap > ref && (js->node_flags[ref] & 0x80)) ref = d->n[ref].next;
    int insert_at = js->current_index + 1;
    while (d->n[f].first >= 0) {
        int k = d->n[f].first;
        wdom_insert_before(d, p, k, ref);
        if (wjs_grow_nodes(js)) js->node_flags[k] |= 0x80;   // written by this script
        // written scripts run right after the writer, in order (parser-inserted)
        for (int e = k; e >= 0; e = wdom_next(d, e, k))
            if (wdom_is(d, e, T_script)) {
                int i = prepare_script(js, e, 1, insert_at);
                if (i >= 0) {
                    insert_at = i + 1;
                    if (js->sc[i].mode == SM_DEFER) js->sc[i].mode = SM_ASYNC;
                }
            }
        wjs_inserted(js, k);   // styles/images (scripts are already started)
    }
    js->flags |= WJS_DIRTY;
    wdoc_dom_changed(js->doc, WDC_LAYOUT | WDC_STYLE | WDC_IMG);
}

// ---- mutation side effects -------------------------------------------------------------

void wjs_inserted(struct wjs* js, int node) {
    struct wdom* d = js->d;
    js->flags |= WJS_DIRTY;
    if (!wdom_is_connected(d, node)) { wdoc_dom_changed(js->doc, WDC_LAYOUT); return; }
    int what = WDC_LAYOUT;
    int scripts[32], ns = 0;
    for (int e = node; e >= 0; e = wdom_next(d, e, node)) {
        if (d->n[e].type != WN_ELEM) continue;
        if (d->n[e].ns == NS_HTML) {
            int t = d->n[e].tag;
            if (t == T_style || t == T_link) what |= WDC_STYLE;
            else if (t == T_img || t == T_source || t == T_video || t == T_picture || t == T_input) what |= WDC_IMG;
            else if (t == T_script && ns < 32 && !(e < js->node_cap && (js->node_flags[e] & NF_STARTED))) scripts[ns++] = e;
            else if (t == T_iframe) {
                js->flags |= WJS_FRAMES;   // the shell syncs the frame slot in the same pump
                if (wjs_host.frame_sync) wjs_host.frame_sync(js);   // widget bootstraps read contentWindow in the same task they insert the frame
            }
        }
        if (wdom_has_attr(d, e, A_style)) what |= WDC_IMG;   // background-image urls
    }
    wdoc_dom_changed(js->doc, what);
    for (int i = 0; i < ns; i++) wjs_dynamic_script(js, scripts[i]);
    wdoc_ablock_touch(js->doc);           // new nodes may need hide rules
}

void wjs_removed(struct wjs* js, int parent, int node) {
    (void)parent;
    struct wdom* d = js->d;
    int what = WDC_LAYOUT;
    for (int e = node; e >= 0; e = wdom_next(d, e, node))
        if (wdom_is(d, e, T_style) || wdom_is(d, e, T_link)) what |= WDC_STYLE;
    js->flags |= WJS_DIRTY;
    wdoc_dom_changed(js->doc, what);
}

void wjs_attr_changed(struct wjs* js, int el, int a) {
    struct wdom* d = js->d;
    js->flags |= WJS_DIRTY;
    if (a == A_style && el >= 0 && el < d->nn) {
        int vl2 = 0;
        const char* v2 = wdom_attr(d, el, A_style, &vl2);
        for (int q = 0; v2 && q + 5 <= vl2; q++) {
            if (!memcmp(v2 + q, "visib", 5)) {
                char sb2[200];
                int sn2 = 0;
                for (const char* w = v2; w && *w && sn2 < (int)sizeof sb2 - 1; w++) sb2[sn2++] = *w;
                sb2[sn2] = 0;
                w_log("[ownstyle] doc=%p realm=%p node=%d [%s]\n", (void*)js->doc, (void*)js, el, sb2);
                break;
            }
        }
    }
    int what = WDC_LAYOUT;
    if (d->n[el].ns == NS_HTML) {
        int t = d->n[el].tag;
        if ((t == T_link && (a == A_href || a == A_rel || a == A_media || a == A_disabled)) ||
            (t == T_style && (a == A_media || a == A_disabled)))
            what |= WDC_STYLE;
        if (a == A_src || a == A_srcset || a == A_style || a == A_poster) what |= WDC_IMG;
        else {
            int nl;
            const char* nm = watom_name(&d->atoms, a, &nl);
            if (nl > 5 && !memcmp(nm, "data-", 5) && (t == T_img || t == T_source)) what |= WDC_IMG;
        }
        if (t == T_iframe && a == A_src) {
            js->flags |= WJS_FRAMES;   // retargeted frame: sync its slot now
            if (wjs_host.frame_sync) wjs_host.frame_sync(js);
        }
        if (t == T_script && a == A_src && wdom_is_connected(d, el) &&
            !(el < js->node_cap && (js->node_flags[el] & NF_STARTED)))
            wjs_dynamic_script(js, el);
    }
    wdoc_dom_changed(js->doc, what);
    wdoc_ablock_touch(js->doc);           // a class/id change can pull in hide rules
}

void wjs_text_changed(struct wjs* js, int node) {
    struct wdom* d = js->d;
    js->flags |= WJS_DIRTY;
    int p = d->n[node].type == WN_ELEM ? node : d->n[node].parent;
    int what = WDC_LAYOUT;
    if (p >= 0 && wdom_is(d, p, T_style)) what |= WDC_STYLE;
    if (p >= 0 && wdom_is(d, p, T_title) && p == wdom_first_tag(d, T_title)) {
        int n = wdom_text_content(d, p, d->title, sizeof d->title);
        d->title[n < (int)sizeof d->title ? n : (int)sizeof d->title - 1] = 0;
        js->flags |= WJS_TITLE;
    }
    wdoc_dom_changed(js->doc, what);
    // inline script that gained its text after insertion runs now
    if (p >= 0 && wdom_is(d, p, T_script) && wdom_is_connected(d, p) &&
        !(p < js->node_cap && (js->node_flags[p] & NF_STARTED)) && d->n[p].first >= 0)
        wjs_dynamic_script(js, p);
}

// ---- lifecycle --------------------------------------------------------------------------

// window named properties: an element whose id (or name, on the HTML nameable
// set: embed/form/iframe/img/object) matches a bare identifier is reachable as
// a global
static ojsv named_global(ojs* J, const char* name, int len) {
    struct wjs* js = (struct wjs*)ojs_get_opaque(J);
    if (!js || !js->d) return OJS_UNDEFINED;
    int el = wdom_find_id(js->d, name);
    if (el < 0) {
        static const int NAMEABLE[5] = { T_embed, T_form, T_iframe, T_img, T_object };
        for (int e = js->d->n[0].first; e >= 0; e = wdom_next(js->d, e, 0)) {
            if (js->d->n[e].type != WN_ELEM || js->d->n[e].ns != NS_HTML) continue;
            int hit = 0;
            for (int k = 0; k < 5; k++) if (js->d->n[e].tag == NAMEABLE[k]) { hit = 1; break; }
            if (!hit) continue;
            int vl;
            const char* v = wdom_attr(js->d, e, A_name, &vl);
            if (v && vl == len && !memcmp(v, name, (size_t)len)) { el = e; break; }
        }
    }
    return el >= 0 ? wjs_wrap(js, el) : OJS_UNDEFINED;
}

struct wjs* wjs_new(struct wdoc* doc) {
    struct wjs* js = (struct wjs*)w_calloc(1, sizeof(struct wjs));
    if (!js) return 0;
    js->doc = doc;
    js->d = wdoc_dom(doc);
    js->current_script = -1;
    js->current_index = -1;
    js->scroll_req = -1;
    js->focus_req = -1;
    js->submit_form = -1;
    js->submit_btn = -1;
    js->next_due = -1;
    js->t0 = wjs_now();
    js->t0_f = wjs_host.now_f ? wjs_host.now_f() : (double)js->t0;
    js->hooks = OJS_UNDEFINED;
    for (int i = 0; i < 2 * WJS_REJ_MAX; i++) js->rej[i] = OJS_UNDEFINED;
    ojsv* hv[] = { &js->hooks, &js->h_msg, &js->h_fhead, &js->h_fdata, &js->h_dispatch, &js->h_ui, &js->h_fetch, &js->h_nextdue, &js->h_rundue, &js->h_frame,
                   &js->h_dcl, &js->h_load, &js->h_script, &js->h_image, &js->h_proto, &js->h_report,
                   &js->h_mo, &js->h_click, &js->h_ready, &js->h_obs, &js->h_iframe, &js->h_blob, &js->h_restime, &js->proto_svg, &js->proto_svgroot,
                   &js->proto_math, &js->proto_text, &js->proto_comment, &js->proto_doc, &js->proto_frag, &js->proto_xml };
    for (unsigned i = 0; i < sizeof hv / sizeof hv[0]; i++) *hv[i] = OJS_UNDEFINED;
    if (!wjs_grow_nodes(js)) { w_free(js); return 0; }
#if defined(__i386__)
    uint16_t cw = 0x027F;
    __asm__ volatile("fldcw %0" :: "m"(cw));
#endif
    js->J = ojs_new();
    if (!js->J) { js->dead = 1; wjs_logf(0, 3, "script realm: out of memory", 27); return js; }
    ojs* ctx = js->J;
    ojs_enter(ctx);
    ojs_set_opaque(ctx, js);
    ojs_set_memory_limit(ctx, wjs_sys_realm_limit());
    ojs_set_memory_guard(ctx, wjs_sys_mem_ok, 0);
    ojs_set_stack_size(ctx, REALM_STACK_MAX);
    ojs_set_interrupt_handler(ctx, interrupt_cb, js);
    ojs_set_rejection_tracker(ctx, rejection_cb, js);
    ojs_set_named_lookup(ctx, named_global);
#if !(defined(KERNEL) && KERNEL)
    if (getenv("OJS_GCSTRESS")) ojs_set_gc_stress(ctx, (uint32_t)atoi(getenv("OJS_GCSTRESS")));   // host GC-root testing
#endif
    struct ojs_module_hooks mh = { mod_resolve, mod_load, dyn_import_hook, js };
    ojs_set_module_hooks(ctx, &mh);
    if (wjs_host.random) {
        uint64_t seed;
        wjs_host.random((uint8_t*)&seed, sizeof seed);
        ojs_set_random_seed(ctx, seed);
    }
    // roots: every value slot of struct wjs, and the arrays grown before the realm existed
    for (unsigned i = 0; i < sizeof hv / sizeof hv[0]; i++) ojs_add_root(ctx, hv[i]);
    ojs_add_root_range(ctx, js->node_obj, js->node_cap);
    ojs_add_root_range(ctx, js->rej, 2 * WJS_REJ_MAX);
    int cls = ojs_host_class(ctx, "Node");
    if (!wjs_class_id) wjs_class_id = cls;
    ojsv natives = ojs_object(ctx);
    ojs_set_functions(ctx, natives, env_funcs, (int)(sizeof env_funcs / sizeof env_funcs[0]));
    wjs_dom_install(js, natives);
    wjs_media_install(js, natives);
    wjs_canvas_install(js, natives);
    wjs_gl_install(js, natives);
    wjs_crypto_install(js, natives);
    wjs_wasm_install(js, natives);
    js->deadline = wjs_now() + SCRIPT_BUDGET_MS;
    // the prelude evaluates to a function(W, global) that returns the hooks
    ojsv fn = ojs_eval(ctx, wjs_prelude_src, wjs_prelude_len, "<okai-prelude>", OJS_EVAL_SCRIPT | OJS_EVAL_HIDE_SOURCE);
    ojsv hooks = OJS_UNDEFINED;
    if (ojs_is_exception(fn)) wjs_report_exception(js, "prelude compile");
    else {
        ojsv args[2] = { natives, ojs_global(ctx) };
        hooks = ojs_call(ctx, fn, OJS_UNDEFINED, 2, args);
        if (ojs_is_exception(hooks)) { wjs_report_exception(js, "prelude"); hooks = OJS_UNDEFINED; }
    }
    wjs_drain_jobs(js);
    js->deadline = 0;
    if (!ojs_is_object(hooks)) {
        wjs_logf(js, 3, "prelude failed: scripts disabled", 32);
        ojs_leave(ctx);
        js->dead = 1;   // realm unusable; free it later without running anything
        return js;
    }
    js->hooks = hooks;
    struct { ojsv* slot; const char* name; } hk[] = {
        { &js->h_dispatch, "dispatch" }, { &js->h_ui, "uiEvent" }, { &js->h_fetch, "onFetch" },
        { &js->h_nextdue, "nextDue" }, { &js->h_rundue, "runDue" }, { &js->h_frame, "runFrame" },
        { &js->h_dcl, "fireDCL" }, { &js->h_load, "fireLoad" }, { &js->h_script, "scriptEvent" },
        { &js->h_image, "imageEvent" }, { &js->h_proto, "protoFor" }, { &js->h_report, "report" },
        { &js->h_mo, "moChildList" }, { &js->h_click, "dispatchClick" }, { &js->h_ready, "setReady" },
        { &js->h_obs, "observersCheck" }, { &js->h_msg, "onFrameMessage" }, { &js->h_fhead, "onFetchHead" }, { &js->h_fdata, "onFetchData" },
        { &js->h_iframe, "iframeEvent" }, { &js->h_blob, "blobContent" }, { &js->h_restime, "onResourceTiming" } };
    for (unsigned i = 0; i < sizeof hk / sizeof hk[0]; i++) {
        ojsv v = ojs_get(ctx, hooks, hk[i].name);
        if (ojs_is_exception(v)) { ojs_take_exception(ctx); v = OJS_UNDEFINED; }
        if (!ojs_is_undefined(v) || ojs_is_undefined(*hk[i].slot)) *hk[i].slot = v;   // setProtoFor may have filled one
    }
    ojs_leave(ctx);
    return js;
}

int wjs_ok(struct wjs* js) { return js && !js->dead; }

// Deliver a Turnstile token to the page's own success callback. The real
// engine (the WebKit bridge on the host) attests; the page's own script then
// runs the rest of its flow exactly as it would in any browser. We only hand
// the page what its widget promised. Returns 0 delivered, -1 refused.
// Swap the parked widget frame's body to the challenge's success state (called by the shell
// at bridge-token delivery; the parked realm would never paint it itself).
void wjs_widget_success(struct wjs* js) {
    if (!js || !js->J || js->dead) return;
    // The parked realm never runs the widget's own success path, so we render the
    // same state the real widget shows on success: checkmark, "Success!",
    // Cloudflare mark on the right. Row sits in the first 65px (the page clips the
    // 300x150 frame there, like the normal-size widget box). No SVG/transforms:
    // our innerHTML parser is fragile on foreign content, plain spans only.
    static const char suc[] =
        "try{document.body.innerHTML='<div style=\"height:65px;display:flex;align-items:center;"
        "justify-content:space-between;padding:0 12px 0 16px;background:#fafafa\">"
        "<div style=\"display:flex;align-items:center\">"
        "<span style=\"color:#0d7a3f;font:26px sans-serif;line-height:26px\">\xe2\x9c\x93</span>"
        "<span style=\"font:14px sans-serif;color:#232323;margin-left:10px\">Success!</span></div>"
        "<span style=\"font:11px sans-serif;color:#6a6a6a\">Cloudflare</span></div>'}"
        "catch(e){try{W.log('tss '+e.message)}catch(_){}}";
    ojs_eval(js->J, suc, sizeof suc - 1, "<ts-success>", OJS_EVAL_SCRIPT | OJS_EVAL_HIDE_SOURCE);
}

// reCAPTCHA / hCaptcha token delivery: put the token where the widget would put
// it (the response textarea) and fire the site's own data-callback, so the
// page's own flow continues exactly as it would after a real pass. Tokens are
// base64url-ish; the same charset gate as the Turnstile one keeps the eval
// string a string.
int wjs_captcha_token(struct wjs* js, const char* token) {
    if (!js || !js->J || js->dead) return -1;
    for (const char* p = token; *p; p++) {
        char c = *p;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '-' || c == '_'))
            return -1;
    }
    GUARD(js, -1);
    char src[4096];
    static const char pre[] =
        "try{var tok=\"";
    static const char mid[] =
        "\";var els=document.querySelectorAll('[name=\"g-recaptcha-response\"],[name=\"h-captcha-response\"]');"
        "for(var i=0;i<els.length;i++)els[i].value=tok;"
        "var w=document.querySelector('[data-callback]');"
        "var c=w?w.getAttribute('data-callback'):'';"
        "if(c&&typeof window[c]==='function')window[c](tok);"
        "}catch(e){}";
    size_t tl = strlen(token);
    if (tl > sizeof src - sizeof pre - sizeof mid - 1) return -1;
    int n = 0;
    memcpy(src, pre, sizeof pre - 1);
    n = (int)sizeof pre - 1;
    memcpy(src + n, token, tl);
    n += (int)tl;
    memcpy(src + n, mid, sizeof mid - 1);
    n += (int)sizeof mid - 1;
    ojs_eval(js->J, src, n, "<captcha-token>", OJS_EVAL_SCRIPT | OJS_EVAL_HIDE_SOURCE);
    return 0;
}

int wjs_turnstile_token(struct wjs* js, const char* token) {    if (!js || !js->J || js->dead) return -1;
    // token charset gate: Turnstile tokens are base64url-ish. Anything outside
    // [A-Za-z0-9._-] would break out of the string literal we evaluate.
    for (const char* p = token; *p; p++) {
        char c = *p;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '-' || c == '_'))
            return -1;
    }
    GUARD(js, -1);
    char src[1184];
    static const char pre[] = "typeof onTurnstileReady===\"function\"&&onTurnstileReady(\"";
    // Deliver the token to the page's own callback and NOTHING else: the widget keeps
    // rendering (the site's turnstile.render must still work), its challenge compute is
    // stopped by the shell parking the widget's frame realm (okai.c js_pump), and a repeat
    // submit gets a fresh token through the verdict-POST re-ask.
    int n = 0;
    memcpy(src, pre, sizeof pre - 1);
    n = (int)(sizeof pre - 1);
    size_t tl = strlen(token);
    if (tl > sizeof src - n - 8) tl = sizeof src - n - 8;
    memcpy(src + n, token, tl);
    n += (int)tl;
    src[n++] = '"';
    src[n++] = ')';
    src[n] = 0;
    ojsv r = ojs_eval(js->J, src, n, "<turnstile>", OJS_EVAL_SCRIPT | OJS_EVAL_HIDE_SOURCE);
    if (ojs_is_exception(r)) wjs_report_exception(js, "<turnstile>");
    else js->flags |= WJS_FRAMES;   // the shell re-syncs frame slots: the (now redundant) widget iframe gets culled
    UNGUARD(js);
    return 0;
}

// The adblocker's scriptlets (ablock.c) must be in place before any page
// script runs: wdoc.c evaluates the generated source right after wjs_new.
void wjs_inject_scriptlets(struct wjs* js, const char* src, int len) {
    if (!js || !js->J || !src || len <= 0) return;
    GUARD(js, );
    ojsv r = ojs_eval(js->J, src, len, "<ablock>", OJS_EVAL_SCRIPT | OJS_EVAL_HIDE_SOURCE);
    if (ojs_is_exception(r)) wjs_report_exception(js, "<ablock>");
    UNGUARD(js);
}

int wjs_free(struct wjs* js) {
    if (!js) return 1;
#if defined(KERNEL) && KERNEL
    if (js->in_run) {
        // A slice is executing in (or suspended out of) THIS realm: freeing it now is a
        // use-after-free the moment the engine resumes the task (frame navigation/teardown
        // during the challenge's compute work did exactly that). Mark dead, keep everything
        // allocated, and let the DOM teardown defer too; the realm leaks (bounded, one per
        // occurrence). in_run stays > 0 across an await/suspension (wjs_run only decrements it
        // when the task truly returns), so this alone also covers a task parked in the pump.
        js->dead = 1;
        return 0;
    }
#endif
    wjs_selq_forget(js->d);
#if !(defined(KERNEL) && KERNEL)
    if (js->J && getenv("OJS_GCSTATS")) {   // host: where the realm's memory went
        ojs_gc(js->J);
        struct ojs_stats st;
        ojs_get_stats(js->J, &st);
        fprintf(stderr, "[gc] heap %zuKB live %zuKB collections %d (%.0fms) allocated %lluKB\n", st.heap_bytes >> 10, st.live_bytes >> 10, st.gc_count, st.gc_ms, st.total_alloc >> 10);
        const char* names = OJS_STATS_TYPES;
        for (int i = 0; i < 16 && *names; i++) {
            int l = 0;
            while (names[l] && names[l] != ' ') l++;
            if (st.live_by_type[i] >= 1024) fprintf(stderr, "  %.*s %zuKB\n", l, names, st.live_by_type[i] >> 10);
            names += l;
            while (*names == ' ') names++;
        }
    }
#endif
    for (int i = 0; i < js->nmq; i++) { w_free(js->mq[i].data); w_free(js->mq[i].origin); }
    js->nmq = 0;
    // the realm owns every value; freeing it releases them all at once
    wjs_wasm_free(js);
    wjs_media_free(js);
    wjs_canvas_free(js);
    wjs_gl_free(js);
    if (js->J) ojs_free(js->J);
    js->J = 0;
    for (int i = 0; i < js->ndyn; i++) dyn_free(&js->dyn[i]);
    for (int i = 0; i < js->nsc; i++) { w_free(js->sc[i].url); w_free(js->sc[i].text); }
    w_free(js->sc);
    for (int i = 0; i < js->nmod; i++) { w_free(js->mods[i].url); w_free(js->mods[i].text); }
    w_free(js->mods);
    w_free(js->importmap);
    w_free(js->dyn);
    w_free(js->dyn_vals);
    w_free(js->node_obj);
    w_free(js->node_flags);
    w_free(js->proto_html);
    w_free(js->tpl_map);
    w_free(js->nav_url);
    w_free(js);
    return 1;
}

// A hook may have set timers or queued work (a fetch() reaction calling setTimeout(..., 0)): the cached wake-up time has to
// see them, or the shell sleeps on the old value until some unrelated event (a 15 s timeout, a mouse move) wakes it.
static void refresh_due(struct wjs* js) {
    ojsv r = call_hook(js, js->h_nextdue, 0, 0, TASK_BUDGET_MS);
    double due = -1;
    ojs_to_number(js->J, &due, r);
    js->next_due = due >= 0x7fffffff ? 0x7ffffffe : (int32_t)(due <= 0 ? -1 : due + 0.999);   // ceil: never fire a fraction early
}

// performance resource timing for one completed resource (url, status, byte length; durations
// are not tracked per resource yet). Called for scripts, stylesheets, images, XHR and fetch.
static void restime_notify(struct wjs* js, const char* url, int status, int len) {
    if (!js || js->dead || !js->J || ojs_is_undefined(js->h_restime) || !url || !url[0]) return;
    GUARD(js, );
    ojsv a[3] = { ojs_string(js->J, url), ojs_int(status), ojs_int(len) };
    call_hook(js, js->h_restime, 3, a, TASK_BUDGET_MS);
    UNGUARD(js);
}

void wjs_resource_done(struct wjs* js, int res, int status, const char* headers, const char* body, int len,
                       const char* final_url) {
    if (!js || js->dead) return;
    int ok = status >= 200 && status < 300 && body && len >= 0;
    for (int i = 0; i < js->nsc; i++) {
        struct wjs_script* s = &js->sc[i];
        if (s->res != res || s->state != SS_FETCH || s->kind != SK_CLASSIC) continue;
        // classic <script src> in SM_BLOCK/SM_DEFER parks wjs_run at this slot when the
        // resource is still fetching; a failed fetch with no delivery here left the slot
        // SS_FETCH forever (any_script_pending 1 -> load never fires -> the pump
        // re-runs a no-op wjs_run every tick = 100% busy idle-spin, seen at 250k pumps/s
        // after YouTube's >RESP_MAX main script failed twice). Try modules: a classic
        // script's res id may also be referenced from a module slot (same doc res).
        s->res = -1;
        if (ok) {
            s->text = script_text(body, len, &s->len);
            s->state = s->text ? SS_READY : SS_FAILED;
        } else s->state = SS_FAILED;
        restime_notify(js, final_url, status, len);
        return;
    }
    for (int i = 0; i < js->nmod; i++) {
        struct wjs_mod* m = &js->mods[i];
        if (m->res != res || m->state != SS_FETCH) continue;
        m->res = -1;
        if (ok) {
            m->text = script_text(body, len, &m->len);
            m->state = m->text ? SS_READY : SS_FAILED;
        } else m->state = SS_FAILED;
        if (m->state == SS_FAILED) {
            char msg[300];
            int n = 0;
            const char* a = "failed to load module ";
            while (*a) msg[n++] = *a++;
            for (const char* b = m->url; *b && n < 290; b++) msg[n++] = *b;
            wjs_logf(js, 2, msg, n);
        }
        restime_notify(js, final_url, status, len);
        return;
    }
    // no script/module slot holds this res id: a delivery already consumed it (retry
    // that succeeded, a cancelled XHR) — nothing is parked, nothing to do
    restime_notify(js, final_url, status, len);
    // a fetch()/XHR request
    GUARD(js, );
    ojs* ctx = js->J;
    ojsv a[6];
    a[0] = ojs_int(res);
    a[1] = ojs_int(status);
    a[2] = ojs_string(ctx, status == 200 ? "OK" : "");
    a[3] = ojs_string(ctx, headers ? headers : "");
    a[4] = (body && len >= 0) ? ojs_arraybuffer_copy(ctx, body, (size_t)len) : OJS_NULL;
    a[5] = ojs_string(ctx, final_url ? final_url : "");
    call_hook(js, js->h_fetch, 6, a, TASK_BUDGET_MS);
    refresh_due(js);
    js->flags |= WJS_DIRTY;
    UNGUARD(js);
}

int wjs_fetch_head(struct wjs* js, int res, int status, const char* headers, const char* url) {
    if (!js || js->dead || ojs_is_undefined(js->h_fhead)) return -1;
    GUARD(js, -1);
    ojs* ctx = js->J;
    ojsv a[5] = { ojs_int(res), ojs_int(status), ojs_string(ctx, status == 200 ? "OK" : ""), ojs_string(ctx, headers ? headers : ""), ojs_string(ctx, url ? url : "") };
    call_hook(js, js->h_fhead, 5, a, TASK_BUDGET_MS);
    refresh_due(js);
    js->flags |= WJS_DIRTY;
    UNGUARD(js);
    int f = js->flags;
    js->flags = 0;
    return f;
}

int wjs_fetch_chunk(struct wjs* js, int res, const char* data, int len) {
    if (!js || js->dead || ojs_is_undefined(js->h_fdata) || len <= 0) return 0;
    GUARD(js, 0);
    ojs* ctx = js->J;
    ojsv a[2] = { ojs_int(res), ojs_arraybuffer_copy(ctx, data, (size_t)len) };
    call_hook(js, js->h_fdata, 2, a, TASK_BUDGET_MS);
    refresh_due(js);
    UNGUARD(js);
    int f = js->flags;
    js->flags = 0;
    return f;
}

void wjs_image_done(struct wjs* js, int slot, int ok) {
    if (!js || js->dead || !js->dcl_fired) return;
    GUARD(js, );
    struct wdom* d = js->d;
    for (int el = d->n[0].first; el >= 0; el = wdom_next(d, el, 0)) {
        if (!wdom_is(d, el, T_img) || wdoc_img_node_slot(js->doc, el) != slot) continue;
        if (el >= js->node_cap || ojs_is_undefined(js->node_obj[el])) continue;   // no script holds it
        ojsv a[2] = { wjs_wrap(js, el), ojs_bool(ok) };
        call_hook(js, js->h_image, 2, a, TASK_BUDGET_MS);
    }
    refresh_due(js);
    UNGUARD(js);
}

// <link rel=stylesheet> load/error: the stylesheet fetch belongs to the document, the event to the script world. The event is queued and
// fired from wjs_run (a task of its own: the caller may be in the middle of rebuilding styles). Pages wait for it: YouTube's player loader
// appends a <link id=player-css> and holds the whole player start-up until it fires `load`.
void wjs_link_event(struct wjs* js, int el, int ok) {
    if (!js || js->dead || el < 0 || !js->d || el >= js->d->nn) return;
    if (!wjs_grow_nodes(js)) return;
    if (js->node_flags[el] & NF_LINKEVT) return;
    if (js->nlink_q >= 32) return;                       // dropped: the next style rebuild asks again (the flag is not set)
    js->node_flags[el] |= NF_LINKEVT;
    js->link_q[js->nlink_q] = el;
    js->link_ok[js->nlink_q] = (uint8_t)(ok != 0);
    js->nlink_q++;
}

// <iframe> document completed (or failed): a load/error event on the element. The parent's
// pages (captcha widgets, lazy embeds) hold their start-up until it fires.
void wjs_iframe_event(struct wjs* js, int el, int ok) {
    if (!js || js->dead || el < 0 || !js->d || el >= js->d->nn) return;
    if (el >= js->node_cap || ojs_is_undefined(js->node_obj[el])) return;   // no script holds the element
    GUARD(js, );
    ojsv a[2] = { wjs_wrap(js, el), ojs_bool(ok) };
    call_hook(js, js->h_iframe, 2, a, TASK_BUDGET_MS);
    UNGUARD(js);
}

// whether this realm has fired its window load event (a frame slot's parent is told once)
int wjs_load_fired(struct wjs* js) { return js ? js->load_fired : 0; }

static void link_events_flush(struct wjs* js) {
    int n = js->nlink_q;
    if (n <= 0) return;
    int q[32]; uint8_t ok[32];
    memcpy(q, js->link_q, (size_t)n * sizeof q[0]);
    memcpy(ok, js->link_ok, (size_t)n);
    js->nlink_q = 0;
    for (int i = 0; i < n; i++) {
        if (q[i] >= js->d->nn || !wdom_is(js->d, q[i], T_link)) continue;
        ojsv a[2] = { wjs_wrap(js, q[i]), ojs_bool(ok[i]) };
        call_hook(js, js->h_image, 2, a, TASK_BUDGET_MS);
    }
    js->flags |= WJS_DIRTY;
    refresh_due(js);
}

static int any_script_pending(struct wjs* js) {
    for (int i = 0; i < js->nsc; i++)
        if (js->sc[i].state == SS_FETCH || js->sc[i].state == SS_READY) return 1;
    return 0;
}

static int ready_to_run(struct wjs* js, struct wjs_script* s) {
    if (s->state == SS_FAILED) return 1;
    if (s->kind == SK_MODULE) return (s->state == SS_READY || s->url) && module_ready(js, s);
    return s->state == SS_READY;
}

int wjs_run(struct wjs* js, int budget_ms) {
    if (!js || js->dead) return 0;
    GUARD(js, 0);
    js->in_run++;
    int start = wjs_now();
    int t_start = wjs_now();   // TEMP probe: task timeline (where the challenge's budget goes)
    int over = 0;
    if (ojs_jobs_pending(js->J)) {      // a microtask checkpoint that yielded to the shell earlier
        js->deadline = wjs_now() + TASK_BUDGET_MS;
        wjs_drain_jobs(js);
        js->deadline = 0;
        if (ojs_jobs_pending(js->J)) over = 1;
    }
    if (js->nlink_q && js->dcl_fired) link_events_flush(js);
    // 1. parser-blocking scripts, in document order
    while (js->next_block < js->nsc && !over) {
        struct wjs_script* s = &js->sc[js->next_block];
        if (!(s->parser && s->mode == SM_BLOCK) || s->state == SS_DONE) { js->next_block++; continue; }
        if (!ready_to_run(js, s)) break;
        run_script(js, js->next_block);
        js->next_block++;
        if (wjs_now() - start > budget_ms) over = 1;
    }
    int blocking_done = js->next_block >= js->nsc;
    // 2. parsing is over: readyState "interactive", then defer + module
    // scripts in order, then DOMContentLoaded
    if (blocking_done && !js->interactive && !over) {
        js->interactive = 1;
        ojsv a[1] = { ojs_string(js->J, "interactive") };
        call_hook(js, js->h_ready, 1, a, TASK_BUDGET_MS);
    }
    if (blocking_done) {
        while (js->next_defer < js->nsc && !over) {
            struct wjs_script* s = &js->sc[js->next_defer];
            if (!(s->parser && s->mode == SM_DEFER) || s->state == SS_DONE) { js->next_defer++; continue; }
            if (!ready_to_run(js, s)) break;
            run_script(js, js->next_defer);
            js->next_defer++;
            if (wjs_now() - start > budget_ms) over = 1;
        }
        if (js->next_defer >= js->nsc && !js->dcl_fired && !over) {
            js->dcl_fired = 1;
            call_hook(js, js->h_dcl, 0, 0, TASK_BUDGET_MS * 2);
            js->flags |= WJS_DIRTY;
        }
    }
    // 3. async and dynamic scripts, parked import()s: whenever ready
    if (js->ndyn && !over) dyn_run(js);
    for (int i = 0; i < js->nsc && !over; i++) {
        struct wjs_script* s = &js->sc[i];
        if (s->state == SS_DONE || (s->parser && s->mode != SM_ASYNC)) continue;
        if (!ready_to_run(js, s)) continue;
        run_script(js, i);
        if (wjs_now() - start > budget_ms) over = 1;
    }
    // 4. timers (one at a time, microtasks in between), animation frames
    if (js->dcl_fired || !any_script_pending(js)) {
        for (int k = 0; k < 256 && !over; k++) {
            ojsv a[1] = { wjs_now_arg(js) };
            ojsv r = call_hook(js, js->h_rundue, 1, a, TASK_BUDGET_MS);
            int ran = ojs_to_bool(js->J, r);
            if (!ran) break;
            js->flags |= WJS_DIRTY;
            if (wjs_now() - start > budget_ms) over = 1;
        }
        if (!over) {
            ojsv a[1] = { wjs_now_arg(js) };
            ojsv r = call_hook(js, js->h_frame, 1, a, TASK_BUDGET_MS);
            if (ojs_to_bool(js->J, r)) js->flags |= WJS_DIRTY;
        }
        if (!over && js->obs_active && !ojs_is_undefined(js->h_obs)) {      // ResizeObserver / IntersectionObserver
            uint32_t sig = obs_signature(js);
            if (sig != js->obs_sig) {
                js->obs_sig = sig;                      // taken first: a layout the callbacks cause is measured on the next pass
                ojsv r = call_hook(js, js->h_obs, 0, 0, TASK_BUDGET_MS);
                if (ojs_to_bool(js->J, r)) js->flags |= WJS_DIRTY;        // true: a callback ran
                if (wjs_now() - start > budget_ms) over = 1;
            }
        }
    }
    // 5. load
    if (js->dcl_fired && !js->load_fired && !over && !any_script_pending(js) && !wdoc_pending_load(js->doc)) {
        js->load_fired = 1;
        call_hook(js, js->h_load, 0, 0, TASK_BUDGET_MS * 2);
        js->flags |= WJS_DIRTY;
        char st[160], line[220];
        wjs_stats(js, st, sizeof st);
        int n = 0;
        const char* a = "[js] load event: ";
        while (*a) line[n++] = *a++;
        for (const char* b = st; *b && n < 200; b++) line[n++] = *b;
        line[n++] = '\n';
        line[n] = 0;
        if (wjs_host.log) wjs_host.log(line);
        else w_log("%s", line);
    }
    // cache the next wake-up
    {
        ojsv r = call_hook(js, js->h_nextdue, 0, 0, TASK_BUDGET_MS);
        double due = -1;
        ojs_to_number(js->J, &due, r);
        js->next_due = due >= 0x7fffffff ? 0x7ffffffe : (int32_t)(due <= 0 ? -1 : due + 0.999);
        if (over || ojs_jobs_pending(js->J) || (js->nsc && js->next_block < js->nsc && ready_to_run(js, &js->sc[js->next_block])))
            js->next_due = 0;
    }
    UNGUARD(js);
    js->in_run--;
    {   // TEMP probe: task timeline
        int dt = wjs_now() - t_start;
        if (dt > 800) {
#if defined(KERNEL) && KERNEL
            extern void ojs_opstat_dump_kernel(void);
            ojs_opstat_dump_kernel();
#endif
            char tb[96]; int nb = 0;
            const char* a = "[js] task ";
            while (*a) tb[nb++] = *a++;
            { uint32_t v = (uint32_t)dt; char t[12]; int k = 0; do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v); while (k) tb[nb++] = t[--k]; }
            const char* b = "ms";
            while (*b) tb[nb++] = *b++;
            tb[nb++] = '\n'; tb[nb] = 0;
            if (wjs_host.log) wjs_host.log(tb); else w_log("%s", tb);
        }
    }
    int f = js->flags;
    js->flags = 0;
    return f;
}

// What the Resize/IntersectionObservers measure against: moves when a layout finished, the page scrolled or the viewport changed.
static uint32_t obs_signature(struct wjs* js) {
    int vw, vh, sy, dw, dh;
    wdoc_viewport_get(js->doc, &vw, &vh, &sy, &dw, &dh);
    return wdoc_layout_epoch(js->doc) * 2654435761u ^ (uint32_t)sy * 40503u ^ (uint32_t)vw * 131u ^ (uint32_t)vh;
}

int wjs_next_due(struct wjs* js) {
    if (!js || js->dead) return -1;
    if (js->J && ojs_jobs_pending(js->J)) return 0;
    if (js->nlink_q && js->dcl_fired) return 0;                           // stylesheet load/error events are waiting
    if (js->obs_active && obs_signature(js) != js->obs_sig) return 0;    // observers have something to re-measure
    // fetched modules wait to be compiled (dependency discovery) in wjs_run
    for (int i = 0; i < js->nmod; i++) if (js->mods[i].state == SS_READY && !js->mods[i].scanned) return 0;
    // a script became ready (fetched) since the last run?
    for (int i = 0; i < js->nsc; i++) {
        struct wjs_script* s = &js->sc[i];
        if (s->state == SS_FAILED || (s->state == SS_READY && s->kind == SK_CLASSIC)) return 0;
        if (s->kind == SK_MODULE && s->state != SS_DONE && module_ready_ex(js, s, 0)) return 0;
    }
    for (int i = 0; i < js->ndyn; i++) if (dyn_ready_ex(js, &js->dyn[i], 0)) return 0;
    if (js->dcl_fired && !js->load_fired && !any_script_pending(js) && !wdoc_pending_load(js->doc)) return 0;
    if (!js->dcl_fired && js->next_block >= js->nsc && js->next_defer >= js->nsc) return 0;
    if (js->next_due < 0) return -1;
    double now = wjs_host.now_f ? wjs_host.now_f() - js->t0_f : (double)(wjs_now() - js->t0);
    return js->next_due <= now ? 0 : (int)(js->next_due - now);
}

int wjs_event(struct wjs* js, int node, const char* type, int x, int y, int button, int key, int* prevented) {
    if (prevented) *prevented = 0;
    if (!js || js->dead) return 0;
    GUARD(js, 0);
    ojs* ctx = js->J;
    ojsv a[6] = { node >= 0 ? wjs_wrap(js, node) : OJS_NULL, ojs_string(ctx, type), ojs_int(x),
                     ojs_int(y), ojs_int(button), ojs_int(key) };
    ojsv r = call_hook(js, js->h_ui, 6, a, TASK_BUDGET_MS);
    if (prevented && ojs_is_bool(r) && !ojs_to_bool(ctx, r)) *prevented = 1;
    {
        ojsv r2 = call_hook(js, js->h_nextdue, 0, 0, TASK_BUDGET_MS);
        int32_t due = -1;
        ojs_to_int32(ctx, &due, r2);
        js->next_due = due;
    }
    UNGUARD(js);
    int f = js->flags;
    js->flags = 0;
    return f;
}

int wjs_take_message(struct wjs* js, int* kind, int* node, char* origin, int ocap, char** data, int* len) {
    if (!js || js->nmq <= 0) return 0;
    *kind = js->mq[0].kind;
    *node = js->mq[0].node;
    int ol = (int)strlen(js->mq[0].origin);
    if (ol >= ocap) ol = ocap - 1;
    memcpy(origin, js->mq[0].origin, (size_t)ol);
    origin[ol] = 0;
    *data = js->mq[0].data;
    *len = js->mq[0].len;
    w_free(js->mq[0].origin);
    for (int i = 1; i < js->nmq; i++) js->mq[i - 1] = js->mq[i];
    js->nmq--;
    return 1;
}

int wjs_deliver_message(struct wjs* js, const char* data, int len, const char* from_origin, const char* target_origin, int src_kind, int src_node) {
    if (!js || js->dead || ojs_is_undefined(js->h_msg)) return 0;
    GUARD(js, 0);
    ojs* ctx = js->J;
    ojsv a[6] = { ojs_string_len(ctx, data, (size_t)len), ojs_string(ctx, from_origin), ojs_string(ctx, target_origin), ojs_int(src_kind),
                  src_kind == 2 && src_node >= 0 ? wjs_wrap(js, src_node) : src_kind == 3 && src_node >= 0 ? ojs_int(src_node) : OJS_NULL, OJS_UNDEFINED };
    call_hook(js, js->h_msg, 5, a, TASK_BUDGET_MS);
    {
        ojsv r2 = call_hook(js, js->h_nextdue, 0, 0, TASK_BUDGET_MS);
        double due = -1;
        ojs_to_number(ctx, &due, r2);
        js->next_due = due >= 0x7fffffff ? 0x7ffffffe : (int32_t)(due <= 0 ? -1 : due + 0.999);
    }
    UNGUARD(js);
    int f = js->flags;
    js->flags = 0;
    return f;
}

int wjs_busy(struct wjs* js) { return js && !js->dead && (any_script_pending(js) || !js->dcl_fired); }

// Bytes of a blob: URL created in this realm (the prelude's OBJURLS map), for the shell to load
// an <iframe src="blob:..."> document. Returns 1 and w_malloc'ed bytes in *out (wjs_blob_free to
// release), 0 when the URL is unknown. Guarded: entering the realm runs page-adjacent code.
int wjs_blob_content(struct wjs* js, const char* url, char** out, int* len) {
    *out = 0;
    *len = 0;
    if (!js || js->dead || !js->J || ojs_is_undefined(js->h_blob) || !url || memcmp(url, "blob:", 5)) return 0;
    GUARD(js, 0);
    ojsv a[1] = { ojs_string(js->J, url) };
    ojsv r = call_hook(js, js->h_blob, 1, a, TASK_BUDGET_MS);
    int ok = 0;
    if (!ojs_is_exception(r) && !ojs_is_undefined(r) && !ojs_is_null(r)) {
        size_t bl = 0;
        uint8_t* b = ojs_bytes(js->J, r, &bl);
        if (b && bl > 0 && bl < (64u << 20)) {
            char* copy = (char*)w_malloc(bl);
            if (copy) {
                memcpy(copy, b, bl);
                *out = copy;
                *len = (int)bl;
                ok = 1;
            }
        }
    }
    UNGUARD(js);
    return ok;
}

void wjs_blob_free(char* p) { w_free(p); }

int wjs_take_nav(struct wjs* js, char* url, int cap, int* replace, int* frame) {
    if (!js) return 0;
    if (frame) *frame = 0;
    if (js->submit_form >= 0) {
        // encoded as "#submit:<form>:<button>" for the shell
        int f = js->submit_form, b = js->submit_btn;
        js->submit_form = -1;
        if (cap > 40) {
            char tmp[40];
            int n = 0;
            const char* p = "#submit:";
            while (*p) tmp[n++] = *p++;
            int vals[2] = { f, b };
            for (int k = 0; k < 2; k++) {
                int v = vals[k];
                if (v < 0) { tmp[n++] = '-'; v = 1; }
                char d[12]; int dl = 0;
                do { d[dl++] = (char)('0' + v % 10); v /= 10; } while (v);
                while (dl) tmp[n++] = d[--dl];
                if (!k) tmp[n++] = ':';
            }
            tmp[n] = 0;
            memcpy(url, tmp, n + 1);
            if (replace) *replace = 0;
            return 1;
        }
    }
    if (js->hist_delta) {
        int dlt = js->hist_delta;
        js->hist_delta = 0;
        if (cap > 16) {
            url[0] = '#'; url[1] = 'h'; url[2] = 'i'; url[3] = 's'; url[4] = 't'; url[5] = ':';
            int n = 6;
            if (dlt < 0) { url[n++] = '-'; dlt = -dlt; }
            char d[12]; int dl = 0;
            do { d[dl++] = (char)('0' + dlt % 10); dlt /= 10; } while (dlt);
            while (dl) url[n++] = d[--dl];
            url[n] = 0;
            if (replace) *replace = 0;
            return 1;
        }
    }
    if (!js->nav_url) return 0;
    int n = (int)strlen(js->nav_url);
    if (n > cap - 1) n = cap - 1;
    memcpy(url, js->nav_url, n);
    url[n] = 0;
    if (replace) *replace = js->nav_replace;
    if (frame) *frame = js->nav_frame;
    js->nav_frame = 0;
    w_free(js->nav_url);
    js->nav_url = 0;
    return 1;
}

int wjs_take_scroll(struct wjs* js, int* y) {
    if (!js || js->scroll_req < 0) return 0;
    *y = js->scroll_req;
    js->scroll_req = -1;
    return 1;
}

int wjs_take_focus(struct wjs* js, int* node) {
    if (!js || !js->focus_set) return 0;
    *node = js->focus_req;
    js->focus_set = 0;
    return 1;
}

int wjs_take_history(struct wjs* js, int* delta) {
    if (!js || !js->hist_delta) return 0;
    *delta = js->hist_delta;
    js->hist_delta = 0;
    return 1;
}

void wjs_stats(struct wjs* js, char* out, int cap) {
    if (!js) { if (cap) out[0] = 0; return; }
    // heap: memory the realm holds; live: what survived its last collection
    struct ojs_stats st;
    memset(&st, 0, sizeof st);
    if (js->J) ojs_get_stats(js->J, &st);
    int vals[7] = { js->nsc, js->nscripts_run, js->nerrors, js->nmod, (int)(st.heap_bytes >> 10), (int)(st.live_bytes >> 10), st.gc_count };
    const char* names[7] = { "scripts=", " ran=", " errors=", " modules=", " heap=", "KB live=", "KB gcs=" };
    int n = 0;
    for (int k = 0; k < 7 && n < cap - 16; k++) {
        for (const char* p = names[k]; *p && n < cap - 16; p++) out[n++] = *p;
        int v = vals[k];
        char d[12]; int dl = 0;
        do { d[dl++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (dl && n < cap - 4) out[n++] = d[--dl];
    }
    {   // what the live heap is made of (KB) and what the collector cost so far: where memory and GC time go
        const char* tn[9] = { " [str=", " obj=", " shape=", " code=", " arr=", " bytes=", " ptrs=", " gcms=", " markms=" };
        static const int ti[7] = { 0, 4, 5, 6, 8, 9, 10 };      // GT_STR, GT_OBJ, GT_SHAPE, GT_FTEMPL, GT_VALARR, GT_BYTES, GT_PTRARR (minus one)
        for (int k = 0; k < 9 && n < cap - 24; k++) {
            for (const char* p = tn[k]; *p && n < cap - 24; p++) out[n++] = *p;
            unsigned v = k < 7 ? (unsigned)(st.live_by_type[ti[k]] >> 10) : k == 7 ? (unsigned)st.gc_ms : (unsigned)st.gc_mark_ms;
            char d[12]; int dl = 0;
            do { d[dl++] = (char)('0' + v % 10); v /= 10; } while (v);
            while (dl && n < cap - 4) out[n++] = d[--dl];
        }
        if (n < cap - 4) out[n++] = ']';
    }
    if (st.ic_stat[0] && n < cap - 40) {   // inline cache entries traced per collection (all ways, non-empty)
        const char* p = " ics=";
        while (*p) out[n++] = *p++;
        unsigned vs[2] = { st.ic_stat[0] / (st.gc_count ? (unsigned)st.gc_count : 1u), st.ic_stat[1] / (st.gc_count ? (unsigned)st.gc_count : 1u) };
        for (int k = 0; k < 2; k++) {
            unsigned v = vs[k]; char d[12]; int dl = 0;
            do { d[dl++] = (char)('0' + v % 10); v /= 10; } while (v);
            while (dl) out[n++] = d[--dl];
            if (!k) out[n++] = '/';
        }
    }
    if (js->dead && n < cap - 8) { memcpy(out + n, " dead", 5); n += 5; }
    out[n] = 0;
}

#if !(defined(KERNEL) && KERNEL)
// Host diagnostics (tests/web/wbrowse.c, WB_EVAL): run a snippet in the page's realm and log its result.
void wjs_debug_eval(struct wjs* js, const char* src) {
    if (!js || !js->J) return;
    ojs* ctx = js->J;
    js->deadline = 0;
    ojsv r = ojs_eval(ctx, src, strlen(src), "<eval>", OJS_EVAL_SCRIPT);
    if (ojs_is_exception(r)) { wjs_report_exception(js, "<eval>"); return; }
    char* s = ojs_describe(ctx, r);
    if (s) { wjs_logf(js, 1, s, (int)strlen(s)); ojs_free_cstring(ctx, s); }
    wjs_drain_jobs(js);
}
#endif
