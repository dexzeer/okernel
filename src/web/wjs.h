#ifndef WEB_WJS_H
#define WEB_WJS_H

// Page scripting (one ojs realm per document). Owned by wdoc; the shell
// talks to it through the wdoc_js_* API in wdoc.h.

#include <stdint.h>

struct wdoc;
struct wdom;
struct wjs;

// Flags returned by wjs_run / wjs_event (OR-ed).
#define WJS_DIRTY   0x01   // DOM/styles changed: re-render
#define WJS_NAV     0x02   // navigation requested (wdoc_js_take_nav)
#define WJS_SCROLL  0x04   // scroll requested (wdoc_js_take_scroll)
#define WJS_TITLE   0x08   // document.title changed
#define WJS_FETCH   0x10   // new resources queued
#define WJS_URL     0x20   // history.pushState/replaceState changed the URL
#define WJS_FOCUS   0x40   // focus moved by script
#define WJS_FRAMES  0x80   // an <iframe> was inserted or retargeted: sync its frame slot NOW (widget bootstraps create and tear down frames within one task)

// Host services (set by the shell; defaults are host-test friendly).
struct wjs_host {
    void (*random)(uint8_t* out, int n);    // crypto.getRandomValues (CPRNG)
    int  (*now_ms)(void);                   // monotonic ms
    double (*now_f)(void);                  // monotonic sub-ms clock (performance.now()); 0 = fall back to now_ms
    void (*log)(const char* s);             // console output sink
    void (*yield)(void);                    // called now and then while a script runs (>= ~20 ms apart): keep the machine alive
    int  budget_scale;                      // time budgets x this (a slow CPU needs longer; 0 = 1)
    int  jsprof;                            // kernel debugging: sample the running JS function and print [profjs] lines
    void (*frame_sync)(struct wjs* js);     // shell: sync this realm's frame slots + sibling tables NOW. A widget bootstrap inserts an
                                            // <iframe> and reads its contentWindow in the same task; the pump-side sync (WJS_FRAMES) runs
                                            // only after the task, one task too late for the read.
    void (*sib_mutated)(struct wdoc* sd);   // shell: a sibling-bridge op just changed another document's DOM (the WRITER realm runs the
                                            // hooks, so the target document's own mutation path never schedules its slot's render). Find
                                            // the slot showing sd and request its render + slot sync; 0 on hosts without frame slots.
};
extern struct wjs_host wjs_host;

int  wjs_now(void);                          // ms (host clock)
void wjs_debug_eval(struct wjs* js, const char* src);   // host builds only
struct wjs* wjs_new(struct wdoc* doc);
int  wjs_free(struct wjs* js);
int  wjs_free(struct wjs* js);              // 1 = freed; 0 = deferred (a slice is mid-run in the realm: the caller must not destroy the DOM either)
// Evaluate the adblocker's generated scriptlet source in this realm (before
// the page's own scripts; called by wdoc.c right after wjs_new).
void wjs_inject_scriptlets(struct wjs* js, const char* src, int len);
void wjs_widget_success(struct wjs* js);   // swap the widget frame's body to a Success! state
int  wjs_captcha_token(struct wjs* js, const char* token);   // reCAPTCHA/hCaptcha: textarea + data-callback
int  wjs_ok(struct wjs* js);                 // realm alive (not aborted/OOM)
// Deliver a Turnstile token to the page's own onTurnstileReady callback (the
// WebKit bridge attests; the page's script does the rest). 0 delivered, -1 refused.
int  wjs_turnstile_token(struct wjs* js, const char* token);
// After wdoc parsed the document: register parser-inserted scripts.
void wjs_scan_scripts(struct wjs* js);
// A script / request resource finished (status 0 = network failure).
void wjs_resource_done(struct wjs* js, int res, int status, const char* headers,
                       const char* body, int len, const char* final_url);
// Streaming fetch(): the head of a response (status, raw header lines) and then pieces of its body; the end comes
// through wjs_resource_done with len = -3. Both return WJS_* flags.
int  wjs_fetch_head(struct wjs* js, int res, int status, const char* headers, const char* url);
int  wjs_fetch_chunk(struct wjs* js, int res, const char* data, int len);
// An image resource finished: fire load/error on <img> elements using it.
void wjs_image_done(struct wjs* js, int slot, int ok);
void wjs_link_event(struct wjs* js, int el, int ok);    // a <link rel=stylesheet> finished loading (ok) or failed: queues its load/error event (once per element)
void wjs_iframe_event(struct wjs* js, int el, int ok);  // an <iframe>'s document completed (ok) or failed: load/error on the element
int  wjs_load_fired(struct wjs* js);                    // this realm has fired its window load event
// Run what is due (scripts in order, timers, animation frames, lifecycle
// events) within roughly budget_ms. Returns WJS_* flags.
int  wjs_run(struct wjs* js, int budget_ms);
int  wjs_in_run(struct wjs* js);                        // a slice is executing in this realm (never nest into it)
// ms until something wants to run (0 = now, -1 = idle)
int  wjs_next_due(struct wjs* js);
uint32_t wjs_pending_flags(struct wjs* js);            // WJS_* flags a job set on an idle realm (fetch done, message): the pump must run once more to consume them
// Dispatch a UI event at node (-1 = window). Returns WJS_* flags; *prevented
// is set when a listener called preventDefault().
int  wjs_event(struct wjs* js, int node, const char* type, int x, int y, int button, int key,
               int* prevented);
// Scripts still loading/running (gates the load event / busy indicator).
int  wjs_busy(struct wjs* js);
// Navigation / scroll / focus requests from script.
int  wjs_take_nav(struct wjs* js, char* url, int cap, int* replace, int* frame);   // frame: 0 self, 1 parent, 2 top
int  wjs_take_scroll(struct wjs* js, int* y);
int  wjs_take_focus(struct wjs* js, int* node);
// Tab keeps a history count for history.length/back(); -1/+1 requests.
int  wjs_take_history(struct wjs* js, int* delta);
// Media (<video>/<audio>): advance every playing session and publish new video frames. Meant
// for the shell's main loop, outside any script run. Returns 1 when a video changed size (the
// document needs a new layout); frames that only changed pixels come back as rectangles in page
// px (unscrolled; fixed = pinned to the viewport), at most `max`, count in *nout.
struct wjs_rect { int x, y, w, h, fixed; };
int  wjs_media_poll(struct wjs* js, struct wjs_rect* out, int max, int* nout);
void wjs_media_tick(struct wjs* js);         // advance the sessions (decode, audio feed) from inside a running script
void wjs_media_service(void);               // the same from inside a style/layout/paint pass (never reads the document)
void wjs_sys_parallel_init(void);           // let the JS collector mark on all CPUs (kernel; a no-op on the host)
void wjs_sys_parallel_gc(int on);           // shell `gcpar on|off`: switch the parallel marking for A/B runs
int  wjs_media_worker(void);                  // video is decoded on another CPU
// A video frame that came out of the decoder while a page script was running: the shell blits it at once, without waiting for the script
// (a script can run for seconds, and the picture used to freeze meanwhile). px is the engine's stable frame buffer, w x h = the painted size.
struct wjs_present { const uint32_t* px; int w, h, x, y, fixed; struct wdoc* doc; };
int  wjs_media_take_present(struct wjs_present* out);
struct wjs_vidstat { uint32_t shown, dropped, gap_ms, dec_x10, cvt_x10, underruns, tiles_own, tiles_help, kc_tiles, kc_lf, kc_ext, kc_tsum, kc_tmax, ahead_ms; int clock_ms, valid; };
int  wjs_media_vidstat(struct wjs_vidstat* out);   // the last whole second of the first playing video (updated by wjs_media_poll); 1 = fresh
int  wjs_media_relaxed(struct wjs* js);      // ...but a poll every few ms is enough (decode on another CPU / audio only)
int  wjs_media_active(struct wjs* js);       // something is playing: keep the main loop running
int  wjs_media_any(struct wjs* js);          // sessions exist (loading, paused...): poll them now and then

// Frames: window.postMessage across <iframe> documents. A script's outgoing message is taken by the shell
// (kind 0 = to the parent, 1 = to the top document, 2 = to the child frame whose <iframe> element is `node`,
// 3 = to the sibling frame whose <iframe> element in the parent document is `node`),
// delivered to the other realm, and shown there as a MessageEvent whose source is the sending frame.
int  wjs_take_message(struct wjs* js, int* kind, int* node, char* origin, int ocap, char** data, int* len);   // data: w_malloc'ed (w_free it)
// src_kind: 0 = the message comes from the parent/top, 2 = from the child frame at <iframe> node src_node,
// 3 = from the sibling frame at <iframe> node src_node of the shared parent.
int  wjs_deliver_message(struct wjs* js, const char* data, int len, const char* from_origin, const char* target_origin, int src_kind, int src_node);

// Sibling frames: the shell tells each realm which child frames the windows it addresses through .frames
// have, refreshed before every realm run (okai.c frame_push_siblings). `which` 0 = the realm's parent's
// children (for a top-level document: its own children), 1 = its top's children, 2 = the realm's OWN
// document's iframes (kind-2 contentWindow remotes). A child carries its <iframe name="">
// (window.frames[name]), its <iframe> node id in the parent document (WindowProxy identity + message
// routing) and its document origin; `doc` is the child's document for the same-origin surface (may be
// NULL); `epoch` is the child's load generation (bridge ops on stale node ids are refused).
#define WJS_SIB_MAX 12
struct wjs_sib {
    char name[64];
    char origin[160];
    int node;
    int epoch;
    struct wdoc* doc;
};
void wjs_set_siblings(struct wjs* js, int which, const struct wjs_sib* s, int n);   // copies up to WJS_SIB_MAX

// Ancestor documents of a frame realm (the same-origin parent/top surface — a nested frame's
// UI code writes into its parent document). Pushed with the sibling tables: 0 = the parent
// document, 1 = the top document.
struct wjs_anc {
    char origin[160];
    char url[512];
    int epoch;
    struct wdoc* doc;
};
void wjs_set_ancestors(struct wjs* js, const struct wjs_anc* a, int n);   // copies up to 2

// Bytes of a blob: URL created in this realm (for <iframe src="blob:..."> documents; the shell
// loads them like about:blank). Returns 1 with w_malloc'ed bytes (wjs_blob_free releases), 0 when
// the URL is unknown or the realm cannot run.
int  wjs_blob_content(struct wjs* js, const char* url, char** out, int* len);
void wjs_blob_free(char* p);

// Stats line for diagnostics ("scripts=.. errors=.. heap=..KB").
void wjs_stats(struct wjs* js, char* out, int cap);

#endif
