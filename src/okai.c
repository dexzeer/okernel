// okai — the web browser shell over the src/web engine (see okai.h).
//
// Pipeline: the desktop loop calls okai_poll() every iteration. A tab that
// needs its document fetches it through the fetch engine (net/fetch.c:
// parallel requests over pooled keep-alive connections); the response is
// header-parsed, dechunked and gunzipped here, then handed to wdoc_load
// (HTML5 parse + stylesheet discovery). The page's stylesheets, scripts and
// images then stream in, up to OKAI_SUB_PAR at a time per tab
// (wdoc_next_fetch / wdoc_fetch_done). Rendering is
// coalesced: the first paint waits for the stylesheets (bounded), later
// image arrivals repaint at most every ~1.5s. The engine paints the visible
// viewport into a per-window pixel surface that the window system blits
// (window_set_pixels); okai paints only its chrome as an overlay.
//
// Page scripts (ojs, src/ojs + src/web/wjs*.c) run inside the document: okai
// fetches their sources and fetch()/XHR requests through the same queue,
// pumps the realm (wjs_run: scripts, timers, frames, lifecycle events) from
// okai_poll, dispatches DOM events for clicks/keys/forms/scroll before
// applying default actions, and honors script navigation/scroll/focus.
//
// All engine work runs on a dedicated 2MB stack (call_on_stack): real pages
// nest deeper than the 256KB boot stack allows, and ojs recursion is
// capped at 900KB of it.
#include "okai.h"
#include "prof.h"
#include "cpufreq.h"
#include "window.h"
#include "graphics.h"
#include "theme.h"
#include "memory.h"
#include "string.h"
#include "serial.h"
#include "net/network.h"
#include "net/fetch.h"
#include "crypto/certverify.h" // CV_ERR_* for the warning-page reason line
#include "crypto/tls_client.h" // TLS_FAIL_*, tls_ticket_drop(), tls_response_complete()
#include "crypto/rand.h"
#include "web/css.h"
#include "web/wdoc.h"
#include "web/layout.h"
#include "web/pscan.h"
#include "web/wdoc_int.h"
#include "web/wjs.h"
#include "verdict.h"
#include "web/wcookie.h"
#include "web/wcommon.h"
#include "web/wdom.h"
#include "web/wurl.h"
#include "ablock.h"
#include "web/image.h"
#include "web/surface.h"
#include "ui_draw.h"
#include <stdint.h>

// Wall-clock baseline for the tab open/close animation. okai_anim_step eases
// each tab's width toward its target once per 10ms tick (the PIT runs at 100Hz),
// so the animation duration is tied to real time, not the main-loop spin rate.
extern uint32_t tick_count;
static uint32_t okai_last_tick = 0;

// Tab chrome sizing / animation constants
#define OKAI_ANIM_FACTOR 18  // % of remaining width eased per 10ms tick (exponential
                             // ease-out; ~150ms to fully open/close a tab)
#define CHROME_PX (CHROME_TAB_H + CHROME_TOOL_H) // chrome band above the page, px
#define SCROLL_STEP 48       // j/k/arrows
#define WHEEL_STEP  80       // per wheel notch
#define SCROLL_TICKS 18      // ~180 ms glide; time-based, not 1/3 per tick
#define CSS_WAIT_TICKS 300   // first paint waits at most 3s for stylesheets
#define IMG_RENDER_TICKS 150 // image arrivals repaint at most every 1.5s
#define RENDER_BG_MAX_TICKS 500 // ...and a background render never waits more than 5s
#define MAX_BODY (16u << 20) // decompressed document cap

static struct okai okais[MAX_OKAIS];
static int okai_count = 0;

// A window with requests in flight (drives the progress-pill erase), or -1.
int okai_fetch_owner = -1;
int okai_scripts_on = 1;

// Chrome drawing + hit tests live in okai_ui.c.
int  okai_ui_tab_width(struct okai* b);
void okai_ui_paint(int id);
void okai_ui_painted_full(int id);
void okai_ui_forget(int id);

static void okai_tab_reset(struct okai_tab* T);
static void load_home(int id, int tab);
static void show_error(int id, int tab);
static void request_render(struct okai_tab* T, int delay);
static void tab_load_html(int id, int tab, const char* html, int len, const char* charset, int scripts);
static int slot_is_frame(int slot);
static int slot_is_active(struct okai* b, int slot);
static void request_render_bg(struct okai_tab* T, int delay);
static void frames_drop_children(int bi, int slot);
static void frames_sync(int bi, int slot);
static void frames_check_sizes(int bi, int slot);
static void frame_push_siblings(int bi, int slot);

// ---- small string helpers -----------------------------------------------------

static void scopy(char* dst, const char* src, int cap) {
    int i = 0;
    while (src[i] && i < cap - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static int iprefix(const char* s, const char* lit) {
    for (int i = 0; lit[i]; i++)
        if (lower((unsigned char)s[i]) != lit[i]) return 0;
    return 1;
}

static int url_is_https(const char* u) { return iprefix(u, "https:"); }
static int url_is_http(const char* u) { return iprefix(u, "http:") || iprefix(u, "https:"); }

// ---- engine jobs on the private stack ----------------------------------------------

extern void call_on_stack(void (*fn)(void*), void* arg, void* stack_top);

#define ENGINE_STACK (12u << 20) // layout peaks ~40KB; ojs may use up to 1800KB
#define STACK_FILL 0x5AC4F00Du
static uint8_t* engine_stack;
static int in_engine;
int okai_in_engine(void) { return in_engine; }   // TEMP probe: js_stack_sample gate
static uint64_t pump_calls, pump_cycles;   // TEMP probe: mid-script pump cost

enum { JOB_LOAD, JOB_FETCH_DONE, JOB_PAINT, JOB_PAINT_STALE, JOB_HIT, JOB_RECT, JOB_ANCHOR, JOB_INFLATE, JOB_LINKS,
       JOB_JS_RUN, JOB_JS_EVENT, JOB_ELEM_AT, JOB_FREE, JOB_MEDIA, JOB_JS_MESSAGE, JOB_FETCH_HEAD, JOB_FETCH_DATA,
       JOB_FIXED };

struct job {
    int op;
    struct wdoc* doc;
    const char* url;
    const char* bytes;
    int len;
    const char* charset;
    int id;
    struct wsurf* surf;
    int scroll, vw, vh;
    int x, y, w, h;
    struct wdoc_hit* hit;
    const char* frag;
    uint8_t* out;
    int out_len;
    int result;
    int status;               // JOB_FETCH_DONE: HTTP status (0 = derive)
    const char* headers;      // JOB_FETCH_DONE: raw response headers
    const char* final_url;    // JOB_FETCH_DONE: URL after redirects
    const char* type;         // JOB_JS_EVENT: event type
    int button, key;          // JOB_JS_EVENT
    struct wjs_rect* rects;   // JOB_MEDIA: frames that changed (page px), count in nrects
    int nrects;
    struct wdoc_frect* fr;    // JOB_FIXED: fixed boxes (viewport px), capacity in nrects, count in nfr
    int nfr;
};

static void job_entry(void* p) {
    struct job* j = (struct job*)p;
    switch (j->op) {
    case JOB_LOAD:
        j->result = wdoc_load(j->doc, j->url, j->bytes, j->len, j->charset);
        break;
    case JOB_FETCH_DONE: {
        int st = j->status ? j->status : ((j->len >= 0 && j->bytes) ? 200 : 0);
        wdoc_fetch_done2(j->doc, j->id, j->bytes, j->len, j->charset, st, j->headers, j->final_url);
        break;
    }
    case JOB_JS_RUN: {
        struct wjs* js = wdoc_js(j->doc);
        j->result = js ? wjs_run(js, j->len) : 0;
        break;
    }
    case JOB_JS_EVENT: {
        struct wjs* js = wdoc_js(j->doc);
        int prevented = 0;
        j->result = js ? wjs_event(js, j->id, j->type, j->x, j->y, j->button, j->key, &prevented) : 0;
        j->h = prevented;
        break;
    }
    case JOB_ELEM_AT:
        j->result = wdoc_hit_element(j->doc, j->x, j->y);
        break;
    case JOB_FETCH_HEAD:        // a streaming fetch(): the response head (result: WJS_* flags, -1 = refused)
        j->result = wdoc_fetch_head(j->doc, j->id, j->status, j->headers, j->final_url);
        break;
    case JOB_FETCH_DATA:        // ...and a piece of its body
        j->result = wdoc_fetch_chunk(j->doc, j->id, j->bytes, j->len);
        break;
    case JOB_JS_MESSAGE: {      // a window.postMessage from another frame (data, origins, sender kind/node)
        struct wjs* js = wdoc_js(j->doc);
        j->result = js ? wjs_deliver_message(js, j->bytes, j->len, j->url, j->charset, j->x, j->y) : 0;
        break;
    }
    case JOB_MEDIA: {
        struct wjs* js = wdoc_js(j->doc);
        j->result = js ? wjs_media_poll(js, j->rects, j->len, &j->nrects) : 0;
        break;
    }
    case JOB_FREE:
        wdoc_free(j->doc);
        break;
    case JOB_PAINT_STALE:
        wdoc_paint_stale(j->doc, j->surf, j->scroll);
        break;
    case JOB_PAINT:
        // vw/vh > 0: full paint (viewport may have changed); else a band
        // repaint into the clip already set on the surface.
        if (j->vw > 0) wdoc_set_viewport(j->doc, j->vw, j->vh);
        j->result = wdoc_height(j->doc);
        if (j->vw > 0) {
            int maxs = j->result - j->vh;
            if (maxs < 0) maxs = 0;
            if (j->scroll > maxs) j->scroll = maxs;
            if (j->scroll < 0) j->scroll = 0;
            j->h = wdoc_has_fixed(j->doc);
        }
        { PROF_BEGIN(PZ_PAINT); wdoc_paint(j->doc, j->surf, j->scroll); PROF_END(PZ_PAINT); }
        break;
    case JOB_HIT:
        j->result = wdoc_hit(j->doc, j->x, j->y, j->scroll, j->hit);
        break;
    case JOB_FIXED:
        j->nfr = wdoc_fixed_rects(j->doc, j->fr, j->nrects);
        break;
    case JOB_RECT:
        j->result = wdoc_node_rect(j->doc, j->id, &j->x, &j->y, &j->w, &j->h);
        break;
    case JOB_ANCHOR:
        j->result = wdoc_anchor_y(j->doc, j->frag);
        break;
    case JOB_INFLATE:
        j->out = winflate_gzip((const uint8_t*)j->bytes, j->len, &j->out_len, (int)MAX_BODY);
        break;
    case JOB_LINKS: {
        // Log the link/control regions in the viewport (headless tests aim
        // clicks with these; page px relative to the page origin).
        // j->x = 1: only when they changed since hash j->result (scripts
        // move content around); the new hash is returned in j->result.
        int n = wdoc_hit_count(j->doc), shown = 0;
        static struct wdoc_region r;
        int seen[48];
        uint32_t hash = 2166136261u;
        for (int i = 0; i < n; i++) {
            if (!wdoc_hit_get(j->doc, i, &r)) continue;
            int y = r.fixed ? r.y : r.y - j->scroll;
            if (y + r.h <= 0 || y >= j->vh || r.w <= 0 || r.h <= 0) continue;
            int v[6] = { r.kind, r.x, y, r.w, r.h, r.node };
            for (int k = 0; k < 6; k++) { hash ^= (uint32_t)v[k]; hash *= 16777619u; }
        }
        if (j->x && (uint32_t)j->result == hash) break;
        j->result = (int)hash;
        for (int i = 0; i < n && shown < 48; i++) {
            if (!wdoc_hit_get(j->doc, i, &r)) continue;
            int y = r.fixed ? r.y : r.y - j->scroll;
            if (y + r.h <= 0 || y >= j->vh || r.w <= 0 || r.h <= 0) continue;
            int dup = 0; // one line per element (its first, outermost region)
            for (int k = 0; k < shown; k++) if (seen[k] == r.node) { dup = 1; break; }
            if (dup) continue;
            seen[shown] = r.node;
            if (r.kind == WDOC_HIT_LINK)
                serial_printf("[okai] link[%d] x=%d y=%d w=%d h=%d href=%s\n",
                              shown, r.x, y, r.w, r.h, r.href);
            else
                serial_printf("[okai] field[%d] x=%d y=%d w=%d h=%d node=%d btn=%d\n",
                              shown, r.x, y, r.w, r.h, r.node, r.kind == WDOC_HIT_BUTTON);
            shown++;
        }
        break;
    }
    }
}

static void run_job_inner(struct job* j);
static void submit_form(int id, struct okai_tab* T, int node);   // forward: js_pump's parked-keypress retry runs before its definition
static void run_job(struct job* j) {
    PROF_BEGIN(PZ_JOB);
    uint64_t t0 = prof_on ? prof_tsc() : 0;
    run_job_inner(j);
    PROF_END(PZ_JOB);
    {   // damage check (sampled: the paint walk is the hot path and must not pay a full DL scan per job)
        static uint32_t n;
        if ((++n & 7u) == 0) wlay_check_all(j->op);
    }
    if (prof_on) {
        int z = j->op == JOB_LOAD ? PZ_JLOAD : j->op == JOB_FETCH_DONE ? PZ_JFETCH : j->op == JOB_JS_RUN ? PZ_JJS :
                j->op == JOB_JS_EVENT ? PZ_JEVENT : j->op == JOB_MEDIA ? PZ_JMEDIA : -1;
        if (z >= 0) { prof_cyc[z] += prof_tsc() - t0; prof_cnt[z]++; }
    }
}
static void run_job_inner(struct job* j) {
    if (!engine_stack) {
        engine_stack = (uint8_t*)kmalloc(ENGINE_STACK);
        if (engine_stack) {
            uint32_t* w = (uint32_t*)engine_stack;
            for (uint32_t i = 0; i < ENGINE_STACK / 4; i++) w[i] = STACK_FILL;
        } else serial_puts("[okai] engine stack alloc failed — using the boot stack\n");
    }
    if (!engine_stack || in_engine) { job_entry(j); return; }
    in_engine = 1;
    call_on_stack(job_entry, j, engine_stack + ENGINE_STACK);
    in_engine = 0;
}

// Free a document on the engine stack (its script realm tears down there).
static void doc_free(struct wdoc* d) {
    if (!d) return;
    struct job j;
    memset(&j, 0, sizeof j);
    j.op = JOB_FREE;
    j.doc = d;
    run_job(&j);
}

// Deepest engine stack use so far (KB), from the fill pattern.
static int engine_stack_hwm_kb(void) {
    if (!engine_stack) return 0;
    const uint32_t* w = (const uint32_t*)engine_stack;
    uint32_t i = 0;
    while (i < ENGINE_STACK / 4 && w[i] == STACK_FILL) i++;
    return (int)((ENGINE_STACK - i * 4) / 1024);
}

// ---- HTTP response handling -------------------------------------------------------

struct resp_info {
    int status;
    int gzip;
    char ctype[64];
    char charset[32];
    char location[OKAI_URL_LEN];
};

static inline int w_ishex_c(int c) { return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'f'); }
static inline int w_hexval_c(int c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }

static int header_end(const char* r, int len) {
    for (int i = 0; i + 3 < len; i++)
        if (r[i] == '\r' && r[i + 1] == '\n' && r[i + 2] == '\r' && r[i + 3] == '\n') return i;
    for (int i = 0; i + 1 < len; i++)
        if (r[i] == '\n' && r[i + 1] == '\n') return i;
    return -1;
}

// Value of header `name` (lowercase) within r[0..hend), or -1.
static int header_get(const char* r, int hend, const char* name, const char** val) {
    int nl = (int)strlen(name);
    int p = 0;
    while (p < hend) {
        int e = p;
        while (e < hend && r[e] != '\n') e++;
        if (e - p > nl && r[p + nl] == ':') {
            int ok = 1;
            for (int k = 0; k < nl; k++) if (lower((unsigned char)r[p + k]) != name[k]) { ok = 0; break; }
            if (ok) {
                int v = p + nl + 1;
                while (v < e && (r[v] == ' ' || r[v] == '\t')) v++;
                int ve = e;
                while (ve > v && (r[ve - 1] == '\r' || r[ve - 1] == ' ' || r[ve - 1] == '\t')) ve--;
                *val = r + v;
                return ve - v;
            }
        }
        p = e + 1;
    }
    return -1;
}

static void parse_resp(const char* r, int len, struct resp_info* ri) {
    ri->status = 0;
    ri->gzip = 0;
    ri->ctype[0] = ri->charset[0] = ri->location[0] = 0;
    if (len < 12 || !(r[0] == 'H' && r[1] == 'T' && r[2] == 'T' && r[3] == 'P' && r[4] == '/')) return;
    int sp = 0;
    while (sp < len && r[sp] != ' ') sp++;
    for (int k = sp + 1; k < sp + 4 && k < len && r[k] >= '0' && r[k] <= '9'; k++)
        ri->status = ri->status * 10 + (r[k] - '0');
    int he = header_end(r, len);
    if (he < 0) he = len;
    const char* v;
    int vl = header_get(r, he, "content-type", &v);
    if (vl > 0) {
        int i = 0;
        while (i < vl && v[i] != ';' && i < 63) { ri->ctype[i] = (char)lower((unsigned char)v[i]); i++; }
        ri->ctype[i] = 0;
        for (int k = 0; k + 8 <= vl; k++) {
            if (iprefix(v + k, "charset=")) {
                int s = k + 8, n = 0;
                if (s < vl && (v[s] == '"' || v[s] == '\'')) s++;
                while (s < vl && n < 31 && v[s] != ';' && v[s] != '"' && v[s] != '\'' && v[s] != ' ')
                    ri->charset[n++] = v[s++];
                ri->charset[n] = 0;
                break;
            }
        }
    }
    vl = header_get(r, he, "content-encoding", &v);
    if (vl >= 4) for (int k = 0; k + 4 <= vl; k++) if (iprefix(v + k, "gzip")) { ri->gzip = 1; break; }
    vl = header_get(r, he, "location", &v);
    if (vl > 0) {
        if (vl > OKAI_URL_LEN - 1) { serial_printf("[okai] Location of %d bytes cut to %d\n", vl, OKAI_URL_LEN - 1); vl = OKAI_URL_LEN - 1; }
        memcpy(ri->location, v, vl);
        ri->location[vl] = 0;
    }
}

// Strip headers + dechunk in place, then gunzip when encoded. Returns the
// body; *heap = 1 if it is a kmalloc'd buffer the caller must free.
static char* resp_body(char* resp, int len, const struct resp_info* ri, int* blen, int* heap) {
    *heap = 0;
    int n = http_dechunk(resp, len);
    if (n < 0) n = 0;
    *blen = n;
    if (ri->gzip && n >= 18 && (uint8_t)resp[0] == 0x1F && (uint8_t)resp[1] == 0x8B) {
        struct job j;
        memset(&j, 0, sizeof j);
        j.op = JOB_INFLATE;
        j.bytes = resp;
        j.len = n;
        run_job(&j);
        if (j.out) {
            *heap = 1;
            *blen = j.out_len;
            return (char*)j.out;
        }
        serial_printf("[okai] gzip body failed to inflate (%d bytes)\n", n);
    }
    return resp;
}

// ---- requests -----------------------------------------------------------------------

// In-flight requests. The fetch engine (net/fetch.c) runs up to FETCH_MAX
// GETs at once over pooled keep-alive connections; each record ties a
// fetch handle to its tab and to what it is for: the tab's main document
// (sub_id -1) or one resource of the document `doc`.
#define OKAI_SUB_PAR 6         // resources in flight per tab
struct oreq {
    int used;
    int bi, tab;               // window + tab index (kept in sync on close)
    struct wdoc* doc;          // document a resource belongs to (NULL = main)
    int sub_id;                // wdoc resource id, -1 = the main document
    int rk;                    // WDOC_RK_* kind of the resource, -1 = a document (Sec-Fetch-Dest / Mode)
    int https;
    int redirects, retried;
    int cors;                  // script request (fetch/XHR): send Origin cross-origin
    int as_get;                // a redirect turned the request into a bodyless GET
    const char* post;          // main document only: body of a form POST (owned by the tab), NULL = GET
    int post_len;
    const char* post_ref;      // the page the form was on
    int h;                     // fetch handle, -1 = none
    int speculative;           // preload scanner: only warm the cache, no handle kept (see preload_emit)
    int scan_next;             // main document: scan again once this many bytes have arrived
    int scan_pos;              // ...from this offset of the (decoded) body
    int scan_dead;             // ...never (not HTML, <base> seen, no use)
    uint32_t scan_tick;        // ...and not before this tick (the fetch engine had no room)
    int scan_res;              // resources handed to the cache so far
    uint32_t t_start;          // tick the request was made
    int previewed;             // main document: a preview of the partial download was built
    // streaming fetch() (the script reads Response.body): the body is handed over while it downloads
    int stream;                // the script asked for it
    int s_state;               // 0 waiting for the head, 1 streaming, 2 not streamed (redirect, encoded, refused)
    int s_hlen;                // bytes of the response head (with the blank line)
    int s_chunked, s_clen;     // transfer-encoding: chunked / content-length (-1 none)
    int s_raw;                 // raw body bytes consumed
    uint32_t s_sent;           // decoded body bytes delivered
    uint32_t s_tick;           // do not deliver small pieces before this tick
    int ck_st;                 // chunked decoder: 0 size, 1 LF after size, 2 data, 3 CR after data, 4 LF after data, 5 done
    uint32_t ck_size, ck_left;
    char url[OKAI_URL_LEN];
};
static struct oreq reqs[FETCH_MAX];

// scheme://host[:port] of an absolute URL, lowercased ("" if none).
static void url_origin(const char* u, char* out, int cap) {
    int i = 0, slashes = 0;
    for (; u[i] && i < cap - 1; i++) {
        if (u[i] == '/' && ++slashes == 3) break;
        out[i] = (char)lower((unsigned char)u[i]);
    }
    out[i] = 0;
    if (slashes < 2) out[0] = 0;
}

static struct oreq* req_new(int bi, int tab, struct wdoc* doc, int sub_id, const char* url) {
    for (int i = 0; i < FETCH_MAX; i++) {
        struct oreq* q = &reqs[i];
        if (q->used) continue;
        q->used = 1;
        q->bi = bi;
        q->tab = tab;
        q->doc = doc;
        q->sub_id = sub_id;
        q->rk = (sub_id >= 0 && doc) ? wdoc_res_kind(doc, sub_id) : -1;
        q->https = url_is_https(url);
        q->redirects = q->retried = 0;
        q->cors = 0;
        q->as_get = 0;
        q->post = 0;
        q->post_len = 0;
        q->post_ref = 0;
        q->h = -1;
        q->speculative = 0;
        q->scan_next = 0;
        q->scan_pos = 0;
        q->scan_dead = 0;
        q->scan_tick = 0;
        q->scan_res = 0;
        q->t_start = tick_count;
        q->previewed = 0;
        q->stream = sub_id >= 0 && doc && wdoc_res_stream(doc, sub_id);
        q->s_state = 0; q->s_hlen = 0; q->s_chunked = 0; q->s_clen = -1; q->s_raw = 0; q->s_sent = 0; q->s_tick = 0;
        q->ck_st = 0; q->ck_size = q->ck_left = 0;
        scopy(q->url, url, OKAI_URL_LEN);
        return q;
    }
    return 0;
}

static void req_free(struct oreq* q) {
    if (q->h >= 0) fetch_end(q->h);
    q->h = -1;
    q->used = 0;
}

// Start the GET for q->url. top: the page a resource belongs to (cookie
// SameSite context), NULL for a top-level navigation. 0 = started, -1 = no
// host in the URL, -2 = the fetch engine is full (try again later),
// -3 = blocked by the adblock filter lists (ablock.c).
// Request headers a page may not set (the browser owns them).
static int header_forbidden(const char* n, int nl) {
    static const char* const bad[] = { "host", "content-length", "connection", "keep-alive", "transfer-encoding",
        "te", "upgrade", "cookie", "cookie2", "origin", "user-agent", "accept-encoding", "referer", "expect",
        "date", "dnt", "via", "trailer", 0 };
    for (int i = 0; bad[i]; i++) {
        int l = (int)strlen(bad[i]);
        if (l == nl && w_ieq_n(n, bad[i], l)) return 1;
    }
    if (nl >= 4 && w_ieq_n(n, "sec-", 4)) return 1;
    if (nl >= 6 && w_ieq_n(n, "proxy-", 6)) return 1;
    return 0;
}

// ---- the metadata every browser sends with a request --------------------------------------------------------------
// Referer (default policy strict-origin-when-cross-origin: full URL to the same origin, the origin alone elsewhere, nothing on an
// https -> http downgrade), Fetch Metadata (Sec-Fetch-Dest/Mode/Site/User, to https and loopback only), Upgrade-Insecure-Requests on
// navigations and Origin on unsafe methods. Standard web-platform behaviour of every current browser; no client hints, no brand.

static const char* site_tail(const char* host) {            // the last two labels (eTLD+1 approximation); an IP stays whole
    const char *last = 0, *prev = 0;
    int digits = 1;
    for (const char* p = host; *p; p++) {
        if (*p == '.') { prev = last; last = p; }
        if (!(*p >= '0' && *p <= '9') && *p != '.') digits = 0;
    }
    if (digits) return host;
    return prev ? prev + 1 : host;
}

static const char* fetch_site(const char* from, const char* target) {
    char oa[256], ob[256];
    url_origin(from, oa, sizeof oa);
    url_origin(target, ob, sizeof ob);
    if (oa[0] && !strcmp(oa, ob)) return "same-origin";
    char ha[128], hb[128], sa[16], sb[16];
    if (wurl_host(from, ha, sizeof ha) > 0 && wurl_host(target, hb, sizeof hb) > 0) {
        wurl_scheme(from, sa, sizeof sa);
        wurl_scheme(target, sb, sizeof sb);
        if (!strcmp(sa, sb) && !strcmp(site_tail(ha), site_tail(hb))) return "same-site";
    }
    return "cross-site";
}

static int url_trustworthy(const char* u) {                 // https, or http to the loopback host
    if (url_is_https(u)) return 1;
    char h[128];
    if (wurl_host(u, h, sizeof h) <= 0) return 0;
    return !strcmp(h, "localhost") || !strcmp(h, "127.0.0.1") || !strcmp(h, "[::1]");
}

static int make_referer(const char* from, const char* target, char* out, int cap) {
    if (!from || !from[0] || !url_is_http(from) || !target) return 0;
    if (url_is_https(from) && !url_is_https(target)) return 0;
    char oa[256], ob[256];
    url_origin(from, oa, sizeof oa);
    url_origin(target, ob, sizeof ob);
    if (!oa[0]) return 0;
    int len = 0;
    while (from[len] && from[len] != '#') len++;
    if (oa[0] && !strcmp(oa, ob) && len <= 4000 && len < cap - 1) {
        memcpy(out, from, (size_t)len);
        out[len] = 0;
        return len;
    }
    int ol = (int)strlen(oa);
    if (ol + 2 > cap) return 0;
    memcpy(out, oa, (size_t)ol);
    out[ol] = '/';
    out[ol + 1] = 0;
    return ol + 1;
}

static int has_hdr(const char* buf, int n, const char* name) {   // a "Name:" line in the block (case-insensitive)
    int ln = (int)strlen(name);
    for (int i = 0; i + ln < n; ) {
        int k = 0;
        while (k < ln && lower((unsigned char)buf[i + k]) == lower((unsigned char)name[k])) k++;
        if (k == ln && buf[i + ln] == ':') return 1;
        while (i < n && buf[i] != '\n') i++;
        i++;
    }
    return 0;
}

static void hput(char* buf, int* np, int cap, const char* a, const char* b) {
    int la = (int)strlen(a), lb = b ? (int)strlen(b) : 0;
    if (*np + la + lb + 2 >= cap) return;
    memcpy(buf + *np, a, (size_t)la);
    if (lb) memcpy(buf + *np + la, b, (size_t)lb);
    *np += la + lb;
    buf[(*np)++] = '\r';
    buf[(*np)++] = '\n';
}

static void add_request_meta(struct oreq* q, const char* top, const char* method, char* buf, int* np, int cap) {
    int nav = q->rk < 0 && !q->speculative;
    struct okai_tab* T = (q->bi >= 0 && q->bi < MAX_OKAIS && q->tab >= 0 && q->tab < OKAI_SLOTS) ? &okais[q->bi].tabs[q->tab] : 0;
    const char* from = 0;
    int user = 0, frame = 0;
    if (nav) {
        if (T) {
            from = T->nav_from[0] ? T->nav_from : 0;
            user = T->nav_user;
            frame = T->is_frame;
            if (!from && frame && T->parent_slot >= 0 && T->parent_slot < OKAI_SLOTS) from = okais[q->bi].tabs[T->parent_slot].url;
        }
    } else from = q->doc ? wdoc_url(q->doc) : top;
    static char ref[4200];
    if (!has_hdr(buf, *np, "Referer") && make_referer(from, q->url, ref, sizeof ref)) hput(buf, np, cap, "Referer: ", ref);
    if (url_trustworthy(q->url)) {
        const char* dest = nav ? (frame ? "iframe" : "document") : q->rk == WDOC_RK_CSS ? "style" : q->rk == WDOC_RK_IMG ? "image"
                         : q->rk == WDOC_RK_SCRIPT ? "script" : "empty";
        const char* mode = nav ? "navigate" : q->rk == WDOC_RK_REQ ? "cors" : (q->rk == WDOC_RK_SCRIPT && q->cors) ? "cors" : "no-cors";
        const char* site = (nav && !from) ? "none" : fetch_site(from ? from : q->url, q->url);
        hput(buf, np, cap, "Sec-Fetch-Dest: ", dest);
        hput(buf, np, cap, "Sec-Fetch-Mode: ", mode);
        hput(buf, np, cap, "Sec-Fetch-Site: ", site);
        if (nav && user) hput(buf, np, cap, "Sec-Fetch-User: ", "?1");
    }
    if (nav) hput(buf, np, cap, "Upgrade-Insecure-Requests: ", "1");
    else if (from && method && strcmp(method, "GET") && strcmp(method, "HEAD") && !has_hdr(buf, *np, "Origin")) {
        char og[256];
        url_origin(from, og, sizeof og);
        if (og[0]) hput(buf, np, cap, "Origin: ", og);
    }
}

// ---- request/response dump (shell `fetchdump`) -------------------------------------
// Temporary investigation aid: prints method/URL and bodies of the requests and
// responses that carry YouTube's attestation flow (youtubei / jnn / googlevideo)
// to serial, so they can be diffed against a capture from a real browser.
int okai_fdbg = 0;
static int fdbg_has(const char* s, const char* sub) {
    for (; *s; s++) {
        const char* a = s;
        const char* b = sub;
        while (*b && *a == *b) { a++; b++; }
        if (!*b) return 1;
    }
    return 0;
}
static int fdbg_match(const char* url) {
    return fdbg_has(url, "youtubei") || fdbg_has(url, "/api/jnn/") ||
           fdbg_has(url, "videoplayback") || fdbg_has(url, "googlevideo") ||
           fdbg_has(url, "challenges.cloudflare.com") || fdbg_has(url, "brunhild") ||
           fdbg_has(url, "api/verdict");   // TEMP: the verdict flow's POST, remove after the E2E test
}
static void fdbg_body(const char* tag, const uint8_t* p, int n) {
    if (!p || n <= 0) return;
    int printable = 1;
    for (int i = 0; i < n && i < 64; i++)
        if (p[i] < 0x20 && p[i] != '\n' && p[i] != '\r' && p[i] != '\t') { printable = 0; break; }
    if (printable) {
        serial_printf("[fdbg] %s %d text: ", tag, n);
        char chunk[81];
        int shown = n > 8192 ? 8192 : n;
        for (int i = 0; i < shown; i++) {
            int w = 0;
            uint8_t c = p[i];
            if (c == '\n') { chunk[w++] = '\\'; chunk[w++] = 'n'; }
            else if (c == '\r') { chunk[w++] = '\\'; chunk[w++] = 'r'; }
            else if (c == '\t') { chunk[w++] = '\\'; chunk[w++] = 't'; }
            else if (c == '\\') { chunk[w++] = '\\'; chunk[w++] = '\\'; }
            else if (c >= 0x20 && c < 0x7f) chunk[w++] = (char)c;
            else { w = 4; chunk[0] = '\\'; chunk[1] = 'x'; chunk[2] = "0123456789abcdef"[c >> 4]; chunk[3] = "0123456789abcdef"[c & 15]; }
            chunk[w] = 0;
            serial_puts(chunk);
        }
        serial_puts(n > shown ? "...\n" : "\n");
    } else {
        static const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        serial_printf("[fdbg] %s %d b64:\n", tag, n);
        char line[101];
        int shown = n > 8192 ? 8192 : n;
        for (int i = 0; i < shown; i += 3) {
            uint32_t v = (uint32_t)p[i] << 16;
            int pad = 0;
            if (i + 1 < shown) v |= (uint32_t)p[i + 1] << 8; else pad = 1;
            if (i + 2 < shown) v |= (uint32_t)p[i + 2]; else pad = 2;
            line[0] = A[(v >> 18) & 63]; line[1] = A[(v >> 12) & 63];
            line[2] = pad > 1 ? '=' : A[(v >> 6) & 63];
            line[3] = pad > 0 ? '=' : A[v & 63];
            line[4] = 0;
            serial_puts(line);
        }
        serial_puts("\n");
    }
}
static void fdbg_req(struct oreq* q, const struct fetch_opts* o) {
    if (!okai_fdbg || !fdbg_match(q->url)) return;
    serial_printf("[fdbg] > %s %s\n", o->method ? o->method : "GET", q->url);
    if (o->body && o->body_len) fdbg_body("req", o->body, (int)o->body_len);
}

// ABK_* kind for the request. Resources carry their rk; documents (rk -1)
// are distinguished from iframe documents by the tab's is_frame. The
// preload scanner's speculative oreq has sub_id -1 and no doc, but a real
// rk — check rk first.
static int ablock_kind_of(const struct oreq* q) {
    if (q->rk >= 0) {
        switch (q->rk) {
        case WDOC_RK_CSS:    return ABK_CSS;
        case WDOC_RK_IMG:    return ABK_IMG;
        case WDOC_RK_SCRIPT: return ABK_SCRIPT;
        case WDOC_RK_FONT:   return ABK_FONT;
        default:             return ABK_REQ;
        }
    }
    const struct okai_tab* T = &okais[q->bi].tabs[q->tab];
    return T->is_frame ? ABK_FRAME : ABK_MAIN;
}

static int req_fetch(struct oreq* q, const char* top) {
    // the adblock lists (ablock.c) get the final say before anything goes
    // out — before the cache lookup, the prefetch and fetch_begin
    int ak = ablock_kind_of(q);
    int redir = -1;
    if (!ablock_allows2(q->url, top, ak, &redir)) {
        if (redir >= 0 && q->doc && q->sub_id >= 0) {
            // $redirect=: serve a built-in resource (noop.js, 1x1.gif, ...)
            // instead of the request, exactly like the data:-URL path does
            const char* rb;
            int rl;
            const char* rct;
            ablock_resource(redir, &rb, &rl, &rct);
            struct job j;
            memset(&j, 0, sizeof j);
            j.op = JOB_FETCH_DONE;
            j.doc = q->doc;
            j.id = q->sub_id;
            j.bytes = rb;
            j.len = rl;
            j.status = 200;
            j.charset = rct;
            j.final_url = q->url;
            run_job(&j);
            serial_printf("[ablk] redirect %s\n", q->url);
            return -4;
        }
        serial_printf("[ablk] block %s %s\n", ablock_kind_name(ak), q->url);
        return -3;
    }
    char host[128];
    static char path[OKAI_URL_LEN];
    static char cookie_hdr[NET_EXTRA_MAX + 16384];
    if (wurl_host(q->url, host, sizeof host) <= 0) return -1;
    if (wurl_path(q->url, path, sizeof path) <= 0) { path[0] = '/'; path[1] = 0; }
    int port = wurl_port(q->url);
    if (port < 0) port = 0;
    struct fetch_opts o;
    memset(&o, 0, sizeof o);
    o.gzip = 1;
    o.accept_html = top == 0;
    o.extra = 0;
    int n = 0;
    memcpy(cookie_hdr, "Cookie: ", 8);
    int cl = wcookie_header(q->url, top, cookie_hdr + 8, (int)sizeof cookie_hdr - 7000);
    if (strstr(q->url, "challenges.cloudflare.com")) serial_printf("[ck] send> %.*s\n", cl > 200 ? 200 : cl, cookie_hdr + 8);
    if (cl > 0) {
        n = 8 + cl;
        cookie_hdr[n++] = '\r';
        cookie_hdr[n++] = '\n';
    }
    // fetch()/XHR across origins carry Origin (CORS): servers answer
    // Access-Control-Allow-Origin from it — without it BBC's sign-in check
    // failed and its script bounced bbc.com <-> bbc.co.uk forever.
    // The origin is the ISSUING DOCUMENT's, not the top page's: a fetch from
    // an iframe (or its worker) must carry that frame's origin.
    if (q->cors) {
        const char* obase = q->doc ? wdoc_url(q->doc) : top;
        if (obase && obase[0]) {
            char oa[256], ob[256];
            url_origin(obase, oa, sizeof oa);
            url_origin(q->url, ob, sizeof ob);
            if (oa[0] && strcmp(oa, ob)) {
                const char* pre = "Origin: ";
                while (*pre) cookie_hdr[n++] = *pre++;
                for (int k = 0; oa[k] && n < NET_EXTRA_MAX - 3; k++) cookie_hdr[n++] = oa[k];
                cookie_hdr[n++] = '\r';
                cookie_hdr[n++] = '\n';
            }
        }
    }
    // fetch()/XHR: the page's method, headers and body (a redirect may have turned it into a GET)
    static char method[12];
    o.method = 0;
    o.body = 0;
    o.body_len = 0;
    o.own_accept = 0;
    if (q->doc && q->sub_id >= 0 && !q->as_get) {
        const char *m = "GET", *hs = 0, *bd = 0;
        int bl = 0;
        if (wdoc_fetch_info(q->doc, q->sub_id, &m, &hs, &bd, &bl) == WDOC_RK_REQ) {
            scopy(method, m, sizeof method);
            if (strcmp(method, "GET")) o.method = method;
            if (bd && bl > 0 && strcmp(method, "GET") && strcmp(method, "HEAD")) { o.body = (const uint8_t*)bd; o.body_len = (uint32_t)bl; }
            while (hs && *hs) {
                const char* e = hs;
                while (*e && *e != '\r' && *e != '\n') e++;
                const char* colon = hs;
                while (colon < e && *colon != ':') colon++;
                int nl = (int)(colon - hs);
                if (colon < e && nl > 0 && !header_forbidden(hs, nl) && n + (e - hs) + 2 < (int)sizeof cookie_hdr - 1) {
                    for (const char* p = hs; p < e; p++) cookie_hdr[n++] = *p;
                    cookie_hdr[n++] = '\r';
                    cookie_hdr[n++] = '\n';
                    if (nl == 6 && w_ieq_n(hs, "accept", 6)) o.own_accept = 1;
                }
                hs = e;
                while (*hs == '\r' || *hs == '\n') hs++;
            }
        }
    }
    if (!q->doc && q->sub_id < 0 && q->post && q->post_len > 0 && !q->as_get) {
        // a form POST navigation: the body, its type, and the Origin / Referer servers check on POSTs
        o.method = "POST";
        o.body = (const uint8_t*)q->post;
        o.body_len = (uint32_t)q->post_len;
        static const char ct[] = "Content-Type: application/x-www-form-urlencoded\r\n";
        if (n + (int)sizeof ct < (int)sizeof cookie_hdr - 600) { memcpy(cookie_hdr + n, ct, sizeof ct - 1); n += (int)sizeof ct - 1; }
        if (q->post_ref && q->post_ref[0]) {
            char og[256];
            url_origin(q->post_ref, og, sizeof og);
            const char* parts[4] = { "Origin: ", og, "\r\nReferer: ", q->post_ref };
            for (int pi = 0; pi < 4; pi++)
                for (const char* s = parts[pi]; *s && n < (int)sizeof cookie_hdr - 8; s++) cookie_hdr[n++] = *s;
            cookie_hdr[n++] = '\r';
            cookie_hdr[n++] = '\n';
        }
    }
    add_request_meta(q, top, o.method ? o.method : "GET", cookie_hdr, &n, (int)sizeof cookie_hdr - 8);
    cookie_hdr[n] = 0;
    if (okai_fdbg && fdbg_match(q->url)) {          // the headers we send (cookie VALUES hidden)
        int ckv = 0;
        const char* s = cookie_hdr;
        if (n >= 8 && memcmp(cookie_hdr, "Cookie: ", 8) == 0) {
            const char* e = cookie_hdr + 8;
            while (*e && *e != '\r' && *e != '\n') { ckv++; e++; }
            s = e;
        }
        char hb[700];
        int hn = 0;
        for (; *s && hn < (int)sizeof hb - 1; s++) hb[hn++] = (*s == '\r' || *s == '\n') ? '|' : *s;
        hb[hn] = 0;
        serial_printf("[fdbg] >hdr %s ck=%d bm=%d body=%d hdrs=%s\n",
                      o.method ? o.method : "GET", ckv, fdbg_has(cookie_hdr, "__cf_bm"),
                      (int)o.body_len, hb);
    }
    if (n > 0) o.extra = cookie_hdr;
    o.cache = (q->speculative || (q->doc != 0 && q->sub_id >= 0)) && !o.method && !o.body;       // sub-resources, not documents
    q->https = url_is_https(q->url);
    fdbg_req(q, &o);
    if (q->speculative) {
        int pr = fetch_prefetch(host, path, (uint16_t)port, q->https, &o);
        return pr < 0 ? -2 : 0;
    }
    int h = fetch_begin(host, path, (uint16_t)port, q->https, &o);
    if (h < 0) return -2;
    q->h = h;
    return 0;
}

// ---- preload scanner ------------------------------------------------------------------
// While the main document is still downloading, its first kilobytes are scanned for stylesheets, scripts and images
// (web/pscan.c) and those are fetched right away into the response cache; the real requests, made after the document is
// parsed, are then answered from the cache or take over the load that is already running. The page's resources start
// loading one document-download earlier than they otherwise would.

#define PRELOAD_FIRST 4096         // wait for this much body before the first scan
#define PRELOAD_MAX_RES 40         // speculative loads per document
#define PRELOAD_MAX_IMG 8

struct preload_ctx { struct oreq* q; const char* top; int blocked; int imgs; };

static int preload_emit(void* c, const char* url, int kind) {
    struct preload_ctx* P = (struct preload_ctx*)c;
    if (P->q->scan_res >= PRELOAD_MAX_RES || !url_is_http(url)) return 0;
    if (kind == PSCAN_IMG && P->imgs >= PRELOAD_MAX_IMG) return 0;
    static struct oreq tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.used = 1;
    tmp.h = -1;
    tmp.sub_id = -1;
    tmp.speculative = 1;
    tmp.rk = kind == PSCAN_CSS ? WDOC_RK_CSS : kind == PSCAN_SCRIPT ? WDOC_RK_SCRIPT : WDOC_RK_IMG;
    scopy(tmp.url, url, OKAI_URL_LEN);
    int r = req_fetch(&tmp, P->top);
    if (r == -2) { P->blocked = 1; return 1; }          // no room in the fetch engine right now: offer it again later
    if (r == 0) {
        P->q->scan_res++;
        if (kind == PSCAN_IMG) P->imgs++;
        serial_printf("[okai] preload %s\n", url);
    }
    return 0;
}

// Body bytes of a partial chunked message (complete chunks plus the part of the last one that arrived).
static int dechunk_partial(const char* s, int n, char* out) {
    int o = 0, i = 0;
    for (;;) {
        int sz = 0, any = 0;
        while (i < n) {
            int c = s[i], d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else break;
            sz = sz * 16 + d;
            i++;
            any = 1;
            if (sz > (1 << 28)) return o;
        }
        if (!any) return o;
        while (i < n && s[i] != 10) i++;
        if (i >= n) return o;
        i++;
        if (sz == 0) return o;
        int take = n - i < sz ? n - i : sz;
        memcpy(out + o, s + i, (size_t)take);
        o += take;
        i += take;
        if (take < sz) return o;
        if (i < n && s[i] == 13) i++;
        if (i < n && s[i] == 10) i++;
        else if (i >= n) return o;
    }
}

// A big document on a slow link: show what has arrived so far (scripts off) instead of an empty window. The real load replaces
// it when the download ends (main_loaded), keeping the scroll position. Only worth the double parse when the download is
// clearly going to take a while, so the page must have been loading for 0.6 s with at least 20 KB of markup in hand.
#define PREVIEW_AFTER_TICKS 60
#define PREVIEW_MIN_BYTES 20000

static void main_preview(struct oreq* q, const char* html, int hn, const struct resp_info* ri) {
    struct okai* b = &okais[q->bi];
    struct okai_tab* T = &b->tabs[q->tab];
    if (q->previewed || T->previewing || T->load_state != 0 || slot_is_frame(q->tab) || !slot_is_active(b, q->tab)) return;
    if (hn < PREVIEW_MIN_BYTES) return;
    if ((int)(tick_count - q->t_start) < PREVIEW_AFTER_TICKS) {                   // enough markup but too early: look again when it is time
        q->scan_next = -1;
        q->scan_tick = q->t_start + PREVIEW_AFTER_TICKS;
        return;
    }
    int cut = hn;
    while (cut > 0 && html[cut - 1] != '>') cut--;                     // never end inside a tag
    if (cut < PREVIEW_MIN_BYTES / 2) return;
    q->previewed = 1;
    tab_load_html(q->bi, q->tab, html, cut, ri->charset[0] ? ri->charset : 0, 0);
    T->previewing = 1;
    T->load_state = 1;
    T->load_tick = tick_count;
    T->sub_landed = 0;
    if (T->doc && wdoc_pending_css(T->doc) > 0) request_render(T, CSS_WAIT_TICKS);
    else request_render(T, 0);
    serial_printf("[okai] preview of %d bytes while the document downloads\n", cut);
}

static void js_apply(int id, int tab, int flags);
static int slot_valid(struct okai* b, int slot);
// ---- streaming fetch(): head and body pieces while the response downloads ----

// incremental chunked decoder: consumes raw bytes, appends decoded ones to out; 0 while more input is needed, 1 at the last chunk
static int ck_feed(struct oreq* q, const uint8_t* in, int n, uint8_t* out, int* used, int* outn) {
    int i = 0, o = 0;
    while (i < n && q->ck_st != 5) {
        uint8_t c = in[i];
        switch (q->ck_st) {
        case 0:
            if (c == '\r') q->ck_st = 1;
            else if (c == ';') { q->ck_st = 6; }
            else if (c == '\n') q->ck_st = q->ck_size ? 2 : 5, q->ck_left = q->ck_size;
            else if (w_ishex_c(c)) q->ck_size = q->ck_size * 16 + (uint32_t)w_hexval_c(c);
            i++;
            break;
        case 6:                                             // chunk extension: skip to the end of the line
            if (c == '\r') q->ck_st = 1;
            i++;
            break;
        case 1:
            i++;
            if (c == '\n') { q->ck_left = q->ck_size; q->ck_st = q->ck_size ? 2 : 5; }
            break;
        case 2: {
            uint32_t take = q->ck_left < (uint32_t)(n - i) ? q->ck_left : (uint32_t)(n - i);
            memcpy(out + o, in + i, take);
            o += (int)take; i += (int)take; q->ck_left -= take;
            if (!q->ck_left) q->ck_st = 3;
            break;
        }
        case 3: i++; q->ck_st = c == '\r' ? 4 : (c == '\n' ? 0 : 3); if (c == '\n') q->ck_size = 0; break;
        case 4: i++; q->ck_st = 0; q->ck_size = 0; break;
        }
    }
    *used = i;
    *outn = o;
    return q->ck_st == 5;
}

// One streaming step. `r`/`len`: the response so far (a peek while running, the complete message at the end); final = the
// transfer is over (deliver whatever is left whatever its size). Returns 1 when the body is complete.
static void req_stream_step(struct oreq* q, const char* r, int len, int final) {
    struct okai* b = okai_get(q->bi);
    if (!b || q->tab < 0 || q->tab >= OKAI_SLOTS || !slot_valid(b, q->tab)) return;
    struct okai_tab* T = &b->tabs[q->tab];
    if (T->doc != q->doc || T->closing) return;
    if (q->s_state == 0) {
        int he = header_end(r, len);
        if (he < 0) return;
        struct resp_info ri;
        parse_resp(r, he, &ri);
        const char* v;
        int bo = he + (r[he] == 13 ? 4 : 2);
        int enc = header_get(r, he, "content-encoding", &v) > 0 && !iprefix(v, "identity");
        q->s_chunked = header_get(r, he, "transfer-encoding", &v) > 0 && iprefix(v, "chunked");
        q->s_clen = -1;
        if (header_get(r, he, "content-length", &v) > 0) { int n = 0; for (int k = 0; v[k] >= '0' && v[k] <= '9' && k < 10; k++) n = n * 10 + (v[k] - '0'); q->s_clen = n; }
        if (ri.status < 200 || (ri.status >= 300 && ri.status <= 399) || enc || ri.status == 204 || ri.status == 304
            || (q->s_clen >= 0 && q->s_clen < 65536)) { q->s_state = 2; return; }       // small known-size bodies take the plain path
        static char hdrs[8192];
        int s0 = 0;
        while (s0 < he && r[s0] != '\n') s0++;
        s0++;
        int n = he > s0 ? he - s0 : 0;
        if (n > (int)sizeof hdrs - 1) n = (int)sizeof hdrs - 1;
        if (n > 0) memcpy(hdrs, r + s0, n);
        hdrs[n > 0 ? n : 0] = 0;
        struct job j;
        memset(&j, 0, sizeof j);
        j.op = JOB_FETCH_HEAD;
        j.doc = q->doc;
        j.id = q->sub_id;
        j.status = ri.status;
        j.headers = hdrs;
        j.final_url = q->url;
        run_job(&j);
        if (j.result < 0) { q->s_state = 2; return; }
        q->s_state = 1;
        q->s_hlen = bo;
        q->s_raw = 0;
        if (okai_fdbg && fdbg_match(q->url))
            serial_printf("[fdbg] < stream %s %d ct=%s clen=%d\n", q->url, ri.status, ri.ctype, q->s_clen);
        js_apply((int)(b - okais), q->tab, j.result);
    }
    if (q->s_state != 1) return;
    int avail = len - q->s_hlen - q->s_raw;
    if (avail <= 0) return;
    if (!final && avail < 8192 && (int)(tick_count - q->s_tick) < 0) return;       // small pieces wait a little: one JS call per ~50 ms
    static uint8_t buf[65536];
    const uint8_t* raw = (const uint8_t*)r + q->s_hlen + q->s_raw;
    while (avail > 0) {
        int used = 0, out = 0;
        if (q->s_chunked) ck_feed(q, raw, avail > 65000 ? 65000 : avail, buf, &used, &out);
        else {
            used = avail > 65536 ? 65536 : avail;
            if (q->s_clen >= 0 && (uint32_t)q->s_sent + (uint32_t)used > (uint32_t)q->s_clen) used = (int)((uint32_t)q->s_clen - q->s_sent);
            memcpy(buf, raw, used);
            out = used;
        }
        if (used <= 0) break;
        raw += used; avail -= used; q->s_raw += used;
        if (out > 0) {
            struct job j;
            memset(&j, 0, sizeof j);
            j.op = JOB_FETCH_DATA;
            j.doc = q->doc;
            j.id = q->sub_id;
            j.bytes = (const char*)buf;
            j.len = out;
            if (okai_fdbg && fdbg_match(q->url))
                fdbg_body("doc", buf, out > 16384 ? 16384 : out);   // TEMP probe: first 16 KB only (UART flooding)
            run_job(&j);
            q->s_sent += (uint32_t)out;
            js_apply((int)(b - okais), q->tab, j.result);
            if (T->doc != q->doc) return;
        }
    }
    q->s_tick = tick_count + 5;
}

static void req_stream(struct oreq* q) {
    if (!q->stream || q->s_state == 2 || q->h < 0 || fetch_status(q->h) != FETCH_RUNNING) return;
    int got = fetch_progress(q->h);
    if (got <= q->s_hlen + q->s_raw && q->s_state == 1) return;
    int len;
    const char* r = fetch_peek(q->h, &len);
    if (!r) return;
    req_stream_step(q, r, len, 0);
}

static void main_preload(struct oreq* q) {
    if (q->scan_dead || q->h < 0 || fetch_status(q->h) != FETCH_RUNNING) return;
    int got = fetch_progress(q->h);
    if (got <= q->scan_next || (int)(tick_count - q->scan_tick) < 0) return;      // nothing new, or too soon
    int len;
    const char* r = fetch_peek(q->h, &len);
    if (!r) return;
    int he = header_end(r, len);
    if (he < 0) { q->scan_next = got; return; }
    struct resp_info ri;
    parse_resp(r, he, &ri);
    if (ri.status != 200 || (ri.ctype[0] && !iprefix(ri.ctype, "text/html") && !iprefix(ri.ctype, "application/xhtml"))) {
        q->scan_dead = 1;
        return;
    }
    // okai's header_end() is the index of the blank line: the body starts after it
    int bo = he + (he + 3 < len && r[he] == 13 ? 4 : 2);
    if (bo > len) { q->scan_next = got; return; }
    int bl = len - bo;
    if (bl < (ri.gzip ? PRELOAD_FIRST / 4 : PRELOAD_FIRST)) { q->scan_next = got; return; }     // compressed bytes are worth 3-4x
    const char* v;
    int chunked = header_get(r, he, "transfer-encoding", &v) > 0 && iprefix(v, "chunked");
    char* tmp = (char*)kmalloc((uint32_t)bl + 1);
    if (!tmp) { q->scan_next = got; q->scan_tick = tick_count + 50; return; }
    int n = chunked ? dechunk_partial(r + bo, bl, tmp) : bl;
    if (!chunked) memcpy(tmp, r + bo, (size_t)bl);
    char* html = tmp;
    int hn = n, heap = 0;
    if (ri.gzip && n >= 18 && (uint8_t)tmp[0] == 0x1F && (uint8_t)tmp[1] == 0x8B) {
        struct job j;
        memset(&j, 0, sizeof j);
        j.op = JOB_INFLATE;
        j.bytes = tmp;
        j.len = n;
        run_job(&j);                                      // a truncated stream gives what it decoded so far
        if (!j.out) { kfree(tmp); q->scan_next = got; q->scan_tick = tick_count + 50; return; }
        html = (char*)j.out;
        hn = j.out_len;
        heap = 1;
    }
    struct okai_tab* T = &okais[q->bi].tabs[q->tab];
    struct preload_ctx P = { q, T->url, 0, 0 };
    int next = q->scan_pos;
    int found = pscan_html(html, hn, q->scan_pos, T->url, preload_emit, &P, &next);
    if (found < 0) q->scan_dead = 1;                      // a <base> element: the URLs would need it
    q->scan_pos = next;
    // look again as soon as more of the document is in (a gzip body is inflated from the start each time: not too often)
    int gap = ri.gzip ? (got < 131072 ? 25 : 100) : 5;
    if (P.blocked) { q->scan_tick = tick_count + 10; q->scan_next = -1; }          // no room in the fetch engine: retry soon
    else { q->scan_tick = tick_count + gap; q->scan_next = got; }
    main_preview(q, html, hn, &ri);
    if (heap) kfree(html);
    kfree(tmp);
}

static int req_has_main(int bi, int tab) {
    for (int i = 0; i < FETCH_MAX; i++)
        if (reqs[i].used && reqs[i].bi == bi && reqs[i].tab == tab && reqs[i].sub_id < 0) return 1;
    return 0;
}

// Cancel every request of a tab (navigation, close).
static void req_cancel_tab(int bi, int tab) {
    int nc = 0;
    for (int i = 0; i < FETCH_MAX; i++)
        if (reqs[i].used && reqs[i].bi == bi && reqs[i].tab == tab) { nc++; req_free(&reqs[i]); }
    if (nc) serial_printf("[okai] cancel tab=%d n=%d\n", tab, nc);
    struct okai* b = (bi >= 0 && bi < MAX_OKAIS) ? &okais[bi] : 0;
    if (b && tab >= 0 && tab < OKAI_SLOTS) b->tabs[tab].sub_inflight = 0;
}

// A tab left the array: drop its requests, renumber the tabs after it.
static void req_tab_removed(int bi, int tab) {
    req_cancel_tab(bi, tab);
    for (int i = 0; i < FETCH_MAX; i++)
        if (reqs[i].used && reqs[i].bi == bi && reqs[i].tab < OKAI_MAX_TABS && reqs[i].tab > tab) reqs[i].tab--;   // frame slots do not shift
}

// A window left the array (windows compact): same for window ids.
static void req_window_removed(int bi) {
    for (int t = 0; t < OKAI_SLOTS; t++) req_cancel_tab(bi, t);
    for (int i = 0; i < FETCH_MAX; i++)
        if (reqs[i].used && reqs[i].bi > bi) reqs[i].bi--;
}

// Every Set-Cookie of a response (redirect hops included) into the jar.
static void store_cookies(const char* url, const char* r, int len) {
    int he = header_end(r, len);
    int i = 0;
    while (i < he) {
        int e = i;
        while (e < he && r[e] != '\n') e++;
        int ll = e - i;
        if (ll > 11 && (r[i] | 32) == 's' && w_ieq_n(r + i, "set-cookie:", 11)) {
            const char* v = r + i + 11;
            int vl = ll - 11;
            while (vl > 0 && (v[vl - 1] == '\r' || v[vl - 1] == ' ')) vl--;
            while (vl > 0 && *v == ' ') { v++; vl--; }
            wcookie_set_http(url, v, vl);
            serial_printf("[ck] set< %.*s\n", vl > 150 ? 150 : vl, v);
        }
        i = e + 1;
    }
}

extern long long time(long long* t);   // kclock.c: RTC + ticks
static long long okai_epoch(void) { return time(0); }

// Default a web URL to HTTPS unless the user typed an explicit scheme.
// An explicit `https://` is kept; an explicit `http://` is RESPECTED as plain
// HTTP (typing the scheme is a deliberate choice); a bare host with no scheme
// defaults to HTTPS. The home/internal scheme and other schemes are untouched.
static void okai_normalize_https(const char* in, char* out, int outlen) {
    while (*in == ' ') in++;
    // our internal scheme passes through untouched: "okai:544" must not look
    // like host:port and grow an https:// prefix
    if (!memcmp(in, "okai:", 5)) { scopy(out, in, outlen); return; }
    int has_scheme = 0;
    for (int i = 0; in[i] && in[i] != '/'; i++) {
        if (in[i] == ':') { has_scheme = 1; break; }
    }
    // host:port (digits after the colon) is not a scheme
    if (has_scheme) {
        int c = 0;
        while (in[c] && in[c] != ':') c++;
        if (in[c + 1] >= '0' && in[c + 1] <= '9') has_scheme = 0;
    }
    int j = 0;
    if (!has_scheme) {
        // IP literals and explicit non-443 ports are local/dev servers:
        // plain HTTP (a TLS handshake against them fails closed, no fallback).
        int h = 0, digits_dots = 1, port = -1;
        while (in[h] && in[h] != '/' && in[h] != ':' && in[h] != '?' && in[h] != '#') {
            if (!((in[h] >= '0' && in[h] <= '9') || in[h] == '.')) digits_dots = 0;
            h++;
        }
        if (in[h] == ':') {
            port = 0;
            for (int k = h + 1; in[k] >= '0' && in[k] <= '9'; k++) port = port * 10 + (in[k] - '0');
        }
        const char* s = (digits_dots && h > 0) || (port > 0 && port != 443) ? "http://" : "https://";
        while (s[j] && j < outlen - 1) { out[j] = s[j]; j++; }
    }
    for (int i = 0; in[i] && j < outlen - 1; i++) out[j++] = in[i];
    while (j > 0 && out[j - 1] == ' ') j--;
    out[j] = 0;
}

// Rewrite an in-place URL from https:// to http:// (used for the one-time
// HTTP fallback after an HTTPS fetch definitively fails).
static void okai_rewrite_scheme_http(char* url) {
    if (strncmp(url, "https:", 6) == 0) {
        int n = 0; while (url[n]) n++;
        for (int i = 4; i < n; i++) url[i] = url[i + 1]; // drop the 's' after "http"
    }
}

int okai_is_home(const char* url) { return strcmp(url, OKAI_HOME_URL) == 0; }

// ---- init / tabs -----------------------------------------------------------------

// ---- script realm host services --------------------------------------------------

static int okai_now_ms(void) { return (int)(tick_count * 10); }
// Sub-ms monotonic clock for performance.now(): the TSC divided by the calibrated MHz.
// Falls back to the 100 Hz tick counter when the TSC is not usable.
static double okai_now_f(void) {
    static uint64_t tsc0;
    static int base_set;
    if (!base_set) {
        uint32_t lo, hi;
        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        tsc0 = ((uint64_t)hi << 32) | lo;
        base_set = 1;
    }
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t now = ((uint64_t)hi << 32) | lo;
    uint32_t mhz = cpufreq_tsc_mhz();
    if (!mhz) return (double)tick_count * 10.0;
    return (double)(now - tsc0) / ((double)mhz * 1000.0);
}

static void okai_js_random(uint8_t* out, int n) {
    if (rand_bytes(out, (uint32_t)n)) return;
    // CPRNG not seeded yet (very early): never hand out zeros
    static uint32_t x = 0x6A09E667u;
    uint32_t t;
    __asm__ volatile("rdtsc" : "=a"(t) :: "edx");
    x ^= t;
    for (int i = 0; i < n; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; out[i] = (uint8_t)x; }
}

static void okai_js_log(const char* s) {
#ifdef KERNEL
    if (s && s[0] == '[') {   // TEMP probe: tick-stamp [js] lines so trace gaps become measurable in the serial log
        char ts[32]; int n = 0;
        const char* t = "[t"; while (*t) ts[n++] = *t++;
        uint32_t v = tick_count; char d[12]; int k = 0; do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v); while (k) ts[n++] = d[--k];
        ts[n++] = ']'; ts[n] = 0;
        serial_puts(ts);
        serial_puts(" ");
    }
#endif
    serial_puts(s);
}

// Script time slices can be long (a big bundle on a slow CPU takes seconds): while one runs, the interpreter calls this
// every ~20 ms. It hands the CPU to the device pollers on the MAIN stack (below the point where call_on_stack left it):
// the touchpad/USB pointer keeps moving, the Wi-Fi/Ethernet receive rings are emptied and TLS handshakes advance, so
// nothing times out just because a script is busy. It never calls into the page or draws.
extern uintptr_t engine_main_sp;
extern void desktop_bg_poll(void);
extern void desktop_present_window(int win_id);
static void present_pending_video(void);
static void engine_pump_body(void* arg) {
    { (void)arg; }   // TEMP probe: the engine-stack sampler moved to engine_pump (it must see the SUSPENDED task's stack)
    // TEMP probe: the mid-script pump's own cost — it fires every ~10 ms of wall time during a
    // long script, so a 1-2 ms poll set is a 10-20% tax on the challenge's compute budget
    extern uint64_t prof_tsc(void);
    uint64_t t0 = prof_tsc();
    desktop_bg_poll();
    present_pending_video();
    // Present pending rows (the cursor is IRQ-blended but only reaches the framebuffer here) so the
    // desktop does not look dead while a page script holds the main loop: the challenge's worker
    // hooks ran 40-360 s uninterrupted (run te2e), freezing the cursor and everything else. The
    // scene itself repaints at task end as usual; this only presents what is already composed.
    {   static uint32_t last_flush;   // rate-limited: the flush is cheap but the pump fires every ~10 ms
        uint32_t now = (uint32_t)okai_now_ms();
        if (now - last_flush >= 100) { last_flush = now; graphics_flush(); }
    }
    uint64_t dt = prof_tsc() - t0;
    pump_calls++;
    pump_cycles += dt;
    // TEMP probe: report the stall sampler + pump cost from here — the main loop is blocked during
    // a long script, so its 1 Hz reports never fire while the interesting samples accumulate
    {
        static uint32_t last_rep;
        uint32_t now_ms = (uint32_t)okai_now_ms();
        if (!last_rep) last_rep = now_ms;
        if (now_ms - last_rep >= 2000) {
            last_rep = now_ms;
            if (prof_on) {
                extern void stall_report(void);
                extern void js_stack_report(void);   // TEMP probe: engine-stack JS sampler report
                stall_report();
                serial_puts("[jstack]");
                js_stack_report();
            }
            if (pump_calls) {
                extern volatile uint64_t uart_wait_cyc;   // TEMP probe: serial FIFO wait cost
                extern volatile uint32_t uart_chars;
                uint32_t mhz = cpufreq_tsc_mhz();
                uint64_t us = mhz ? pump_cycles / mhz : 0;
                uint64_t per = pump_calls ? us / pump_calls : 0;
                serial_printf("[uart] %lu chars, %lu ms waiting; [pump] %lu calls %lu ms (%lu us/call)\n",
                              (unsigned long)uart_chars, (unsigned long)(mhz ? uart_wait_cyc / mhz / 1000 : 0),
                              (unsigned long)pump_calls, (unsigned long)(us / 1000), (unsigned long)per);
                uart_wait_cyc = 0;
                uart_chars = 0;
                pump_calls = 0;
                pump_cycles = 0;
            }
        }
    }
}
static void* engine_suspend_sp;        // the engine-stack SP of the task suspended by the current engine_pump (0 = none)
static void* pump_sp_ceiling;          // the main-stack ceiling while engine_pump_body runs (0 = not pumping)
void* okai_gc_alt_stack(void);         // GC hooks (gc.c): the suspended engine task's frames
void* okai_gc_alt_top(void);
void* okai_gc_cur_top(void);
// interrupt_cb calls this right before the pump switches stacks away: record the suspension point.
// Only a true engine-stack SP counts — a pump-side (main-stack) task yields too, and recording its
// SP here would later hand the collector a main-stack address as an "engine suspension".
void okai_engine_suspend(void) {
    if (!engine_stack) return;
    uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
    if (sp < (uintptr_t)engine_stack || sp >= (uintptr_t)engine_stack + ENGINE_STACK) return;
    engine_suspend_sp = (void*)sp;
}
static void engine_pump(void) {
    static int pumping;
    if (pumping || !in_engine || !engine_stack || !engine_main_sp) return;
    pumping = 1;
    void* esp = __builtin_frame_address(0);   // TEMP probe: the engine stack top mid-JS (the JS frames live just below)
    { extern void js_stack_sample(void*); js_stack_sample(esp); }   // TEMP probe: sample the SUSPENDED task's stack before the switch (arg = the stack top mid-JS)
    pump_sp_ceiling = (void*)((char*)engine_main_sp - 64);   // pump_body and its nested jobs live below this on the main stack
    call_on_stack(engine_pump_body, esp, (void*)(engine_main_sp - 64));
    pump_sp_ceiling = 0;
    engine_suspend_sp = 0;   // the suspended task resumed: nothing is parked on the engine stack any more
    pumping = 0;
}

// A GC can run while the engine's task is suspended on the engine stack (the pump runs page JS on
// another stack): the collector must also scan the suspended frames' C locals, or the outer task's
// live values get collected and the next instruction faults on freed memory.
void* okai_gc_alt_stack(void) {
    if (!engine_stack || !engine_suspend_sp) return 0;
    uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
    if (sp >= (uintptr_t)engine_stack && sp < (uintptr_t)engine_stack + ENGINE_STACK) return 0;   // on the engine stack: the normal scan covers it
    uintptr_t a = (uintptr_t)engine_suspend_sp;
    if (a < (uintptr_t)engine_stack || a >= (uintptr_t)engine_stack + ENGINE_STACK) return 0;     // never recorded on this stack
    return engine_suspend_sp;
}
void* okai_gc_alt_top(void) {
    return engine_stack ? (void*)(engine_stack + ENGINE_STACK) : 0;   // the engine stack's true top
}
// Ceiling for scanning the stack the collector is on. J->stack_top is a BUDGET anchor (ojs_enter,
// check_stack's rebase moves it onto whatever stack tripped the check) — useless as a scan bound
// once tasks run on two stacks. The true geometry: the engine stack's own top, or engine_main_sp
// for pump-side work on the main stack (call_on_stack keeps it at the main stack's free boundary).
void* okai_gc_cur_top(void) {
    if (!engine_stack) return 0;
    uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
    if (sp >= (uintptr_t)engine_stack && sp < (uintptr_t)engine_stack + ENGINE_STACK)
        return (void*)(engine_stack + ENGINE_STACK);   // on the engine stack
    if (pump_sp_ceiling) return pump_sp_ceiling;       // pump-side work on the main stack
    return 0;                                          // not an engine context: fall back to J->stack_top
}

// The engine calls this mid-task when a script inserts/retargets an <iframe>: a widget bootstrap
// reads contentWindow / contentWindow.document in the same task it created the frame, so the slot
// and the sibling tables must exist NOW (the pump-side WJS_FRAMES sync runs one task too late).
// Nested engine work (loading the about:blank child document) is supported: run_job runs nested
// jobs inline when it is already on the engine stack.
static void okai_frame_sync(struct wjs* js) {
    static int syncing;
    if (syncing) return;   // a nested realm's prelude may insert frames: do not recurse
    syncing = 1;
    for (int i = 0; i < MAX_OKAIS; i++) {
        for (int s = 0; s < OKAI_SLOTS; s++) {
            struct okai_tab* T = &okais[i].tabs[s];
            if (T->doc && wdoc_js(T->doc) == js) {
                frames_sync(i, s);
                frame_push_siblings(i, s);
                syncing = 0;
                return;
            }
        }
    }
    syncing = 0;
}

// A sibling-bridge op just changed another document's DOM: the WRITER realm ran the hooks, so the
// document showing sd never got a render request (its own realm's mutation path is the only one
// that schedules one). Schedule its slot's render and re-sync its frame slots (a rebuild can
// create/drop <iframe>s, which need slots). Runs inside the engine: frames_sync is nesting-safe.
static void okai_sib_mutated(struct wdoc* sd) {
    static int syncing;
    if (syncing) return;
    syncing = 1;
    for (int i = 0; i < MAX_OKAIS; i++) {
        for (int s = 0; s < OKAI_SLOTS; s++) {
            struct okai_tab* T = &okais[i].tabs[s];
            if (T->doc == sd) {
                serial_printf("[okai] [sibmut] slot=%d -> render+sync\n", s);
                request_render(T, 0);
                frames_sync(i, s);
                frame_push_siblings(i, s);
                syncing = 0;
                return;
            }
        }
    }
    syncing = 0;
}

// Style / layout / paint passes call W_PROGRESS() in their loops (wcommon.h): about every 10 ms (the tick) keep the video going - decode ahead, feed
// the sound card, and put a due frame on the screen - so a 40-100 ms render does not become a 40-100 ms hole in a 25 fps picture.
static void render_progress(void) {
    static uint32_t last;
    uint32_t now = (uint32_t)okai_now_ms();
    if ((uint32_t)(now - last) < 10) return;
    last = now;
    wjs_media_service();
    engine_pump();
}

void okai_set_render_progress(int on) { w_progress_hook = on ? render_progress : 0; }

void okai_init(void) {
    wjs_host.yield = engine_pump;
    extern void* (*gc_alt_stack_sp)(void);
    extern void* (*gc_alt_stack_top)(void);
    extern void* (*gc_cur_stack_top)(void);
    gc_alt_stack_sp = okai_gc_alt_stack;
    gc_alt_stack_top = okai_gc_alt_top;
    gc_cur_stack_top = okai_gc_cur_top;
    wjs_host.frame_sync = okai_frame_sync;
    wjs_host.sib_mutated = okai_sib_mutated;
    w_progress_hook = render_progress;
    wjs_sys_parallel_init();
    wjs_host.now_ms = okai_now_ms;
    wjs_host.now_f = okai_now_f;
    wjs_host.random = okai_js_random;
    wjs_host.log = okai_js_log;
    wcookie_now = okai_epoch;
    for (int i = 0; i < MAX_OKAIS; i++) {
        okais[i].win_id = -1;
        okais[i].active_tab = 0;
        okais[i].tab_count = 0;
        okais[i].show_security = 0;
        okais[i].focus_slot = -1;
        okais[i].page_px = 0;
        okais[i].page_w = okais[i].page_h = okais[i].page_cap = 0;
        for (int t = 0; t < OKAI_SLOTS; t++) {
            okais[i].tabs[t].doc = 0;
            okais[i].tabs[t].fpx = 0;
            okais[i].tabs[t].fpx_cap = 0;
            okais[i].tabs[t].frame_used = 0;
            okais[i].tabs[t].is_frame = t >= OKAI_MAX_TABS;
            okai_tab_reset(&okais[i].tabs[t]);
            okais[i].tabs[t].anim_w = 0;
            okais[i].tabs[t].closing = 0;
        }
    }
    okai_count = 0;
    okai_fetch_owner = -1;
}

struct okai_tab* okai_tab_of(struct okai* b) { return &b->tabs[b->active_tab]; }

int okai_window_count(void) { return okai_count; }

// Per-load state (navigation keeps url/history/doc).
static void tab_post_clear(struct okai_tab* T) {
    if (T->post_body) kfree(T->post_body);
    T->post_body = 0;
    T->post_len = 0;
}

// The one site whose attestation we delegate to the bridge (owner's pick; add
// hosts here only deliberately - each is a trust decision). True when url's
// authority is exactly this host (subdomains do not count).

static void tab_reset_load(struct okai_tab* T) {
    tab_post_clear(T);
    T->load_state = 0;
    T->redirect_count = 0;
    T->https_fell_back = 0;
    T->conn_retries = 0;
    T->cert_failed = 0;
    T->cert_detail = 0;
    T->conn_failed = 0;
    T->tstl_done = 0;          // a new document may ask the bridge again
    T->tstl_tick = 0;
    T->captcha_kind = CAP_NONE;
    T->conn_kind = 0;
    T->truncated = 0;
    T->sub_inflight = 0;
    T->sub_css = T->sub_img = 0;
    T->sub_landed = 0;
    T->render_pending = 0;
    T->render_due = 0;
    T->pending_frag[0] = 0;
    T->first_paint = 0;
    T->previewing = 0;
    T->frame_load_notified = 0;
}

static void okai_tab_reset(struct okai_tab* T) {
    if (T->doc) { doc_free(T->doc); T->doc = 0; }
    T->url[0] = 0;
    T->title[0] = 0;
    T->scroll_y = 0;
    T->scroll_target = 0;
    T->scroll_anim = 0;
    T->scroll_start = 0;
    T->scroll_start_tick = 0;
    T->content_height = 0;
    T->is_https = 0;
    T->focused_node = -1;
    T->history_count = 0;
    T->history_pos = 0;
    T->has_fixed = 0;
    T->last_render_tick = 0;
    T->render_cost = 0;
    T->load_tick = 0;
    tab_reset_load(T);
}

// A tab leaves the array (close animation finished / window closed).
static void tab_dispose(int id, int tab) {
    struct okai_tab* T = &okais[id].tabs[tab];
    serial_printf("[okai] tab dispose tab=%d url=%s\n", tab, T->url);
    frames_drop_children(id, tab);
    if (T->doc) { doc_free(T->doc); T->doc = 0; }
    tab_post_clear(T);
    req_tab_removed(id, tab);
}

// Switching re-renders the tab's cached page — no refetch.
int okai_switch_tab(int id, int tab) {
    if (id < 0 || id >= okai_count) return -1;
    struct okai* b = &okais[id];
    if (tab < 0 || tab >= b->tab_count || tab == b->active_tab) return -1;
    struct okai_tab* old = okai_tab_of(b);
    old->scroll_anim = 0;
    old->scroll_target = old->scroll_y;
    b->active_tab = tab;
    b->tabs[tab].scroll_anim = 0;
    b->tabs[tab].scroll_target = b->tabs[tab].scroll_y;
    b->focus_slot = -1;
    b->chrome_dirty = 1;
    okai_render_content(id);
    serial_printf("[okai] switch tab -> %d (%s)\n", tab, b->tabs[tab].url);
    return tab;
}

int okai_new_tab(int id, const char* url) {
    if (id < 0 || id >= okai_count) return -1;
    struct okai* b = &okais[id];
    if (b->tab_count >= OKAI_MAX_TABS) {
        serial_puts("[okai] tab limit — reusing active tab\n");
        okai_navigate(id, url);
        return b->active_tab;
    }
    int tab = b->tab_count++;
    b->active_tab = tab;
    b->tabs[tab].doc = 0;
    okai_tab_reset(&b->tabs[tab]);
    b->tabs[tab].anim_w = 0;   // open animation: grow from zero width
    b->tabs[tab].closing = 0;
    okai_last_tick = tick_count; // start the ease-out cleanly from width 0
    okai_navigate(id, url);
    if (!b->tabs[tab].doc) okai_render_content(id); // blank until the page arrives
    return tab;
}

void okai_close_tab(int id, int tab) {
    if (id < 0 || id >= okai_count) return;
    struct okai* b = &okais[id];
    if (tab < 0 || tab >= b->tab_count) return;
    if (b->tab_count <= 1) { okai_close(id); return; } // last tab closes window
    // Animate: keep the tab in the array but flag it closing; okai_anim_step()
    // shrinks its width to zero and removes it once the animation finishes.
    b->tabs[tab].closing = 1;
    req_cancel_tab(id, tab);
    if (tab == b->active_tab) {
        // switch to a neighbour so the visible page updates immediately
        int nb = (tab + 1 < b->tab_count) ? tab + 1 : tab - 1;
        b->active_tab = nb;
        okai_render_content(id);
    }
    if (b->win_id >= 0) window_set_dirty(b->win_id);
    serial_printf("[okai] closing tab %d, active=%d\n", tab, b->active_tab);
}

// ---- built-in pages ----------------------------------------------------------------

static const char OKAI_HOME_HTML[] =
"<!DOCTYPE html><html><head><meta charset=utf-8><title>okai</title><style>"
"html{background:linear-gradient(160deg,#0f2027 0%,#203a43 55%,#2c5364 100%);min-height:100%}"
"body{margin:0;font-family:'Noto Sans',sans-serif;color:#e8eef5}"
".hero{text-align:center;padding:72px 24px 24px}"
".logo{font-size:96px;font-weight:700;letter-spacing:-3px;color:#7db4f5;margin:0;line-height:1.1}"
".tag{color:#9fb3c8;font-size:21px;margin:10px 0 0}"
".grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(280px,1fr));gap:22px;"
"max-width:1180px;margin:36px auto;padding:0 28px}"
".card{display:block;background:rgba(255,255,255,.07);border:1px solid rgba(255,255,255,.14);"
"border-radius:16px;padding:22px 24px;text-decoration:none;color:#e8eef5;"
"box-shadow:0 10px 28px rgba(0,0,0,.28)}"
".card b{display:block;font-size:21px;color:#fff;margin-bottom:6px}"
".card span{color:#9fb3c8;font-size:15px}"
".dot{display:inline-block;width:10px;height:10px;border-radius:50%;margin-right:10px;"
"vertical-align:middle}"
".foot{text-align:center;color:#8aa0b6;font-size:15px;margin:44px 0 56px}"
"kbd{background:#16283a;border:1px solid #3a5068;border-radius:5px;padding:1px 7px;"
"font-family:'Noto Sans Mono',monospace;color:#cfe3ff}"
"</style></head><body>"
"<div class=hero><h1 class=logo>okai</h1>"
"<p class=tag>the okernel web browser</p></div>"
"<div class=grid>"
"<a class=card href=\"http://example.com/\"><b><i class=dot style=\"background:#7db4f5\"></i>example.com</b>"
"<span>the classic test page</span></a>"
"<a class=card href=\"https://en.wikipedia.org/wiki/Operating_system\"><b><i class=dot style=\"background:#f5f5f5\"></i>wikipedia</b>"
"<span>operating system &mdash; the free encyclopedia</span></a>"
"<a class=card href=\"https://news.ycombinator.com/\"><b><i class=dot style=\"background:#ff6600\"></i>hacker news</b>"
"<span>news.ycombinator.com</span></a>"
"<a class=card href=\"http://info.cern.ch/\"><b><i class=dot style=\"background:#5fd38d\"></i>info.cern.ch</b>"
"<span>the first website</span></a>"
"<a class=card href=\"https://notdexy.ru/\"><b><i class=dot style=\"background:#c792ea\"></i>notdexy.ru</b>"
"<span>home of kanarchy</span></a>"
"<a class=card href=\"https://www.python.org/\"><b><i class=dot style=\"background:#ffd43b\"></i>python.org</b>"
"<span>python programming language</span></a>"
"</div>"
"<p class=foot>press <kbd>g</kbd> to type an address &nbsp;&middot;&nbsp; <kbd>j</kbd> <kbd>k</kbd> or the wheel to scroll"
" &nbsp;&middot;&nbsp; <kbd>tab</kbd> cycles form fields</p>"
"</body></html>";

// HTML-escape src into out (returns new length).
static int html_esc(char* out, int at, int cap, const char* src) {
    for (int i = 0; src[i] && at < cap - 8; i++) {
        char c = src[i];
        const char* e = c == '<' ? "&lt;" : c == '>' ? "&gt;" : c == '&' ? "&amp;" :
                        c == '"' ? "&quot;" : c == '\'' ? "&#39;" : 0;
        if (e) while (*e) out[at++] = *e++;
        else out[at++] = ((unsigned char)c < 32) ? '?' : c;
    }
    out[at] = 0;
    return at;
}

static int html_put(char* out, int at, int cap, const char* s) {
    while (*s && at < cap - 1) out[at++] = *s++;
    out[at] = 0;
    return at;
}

// scripts: run page JavaScript (internal and error pages never do)
static void tab_load_html(int id, int tab, const char* html, int len, const char* charset, int scripts) {
    struct okai_tab* T = &okais[id].tabs[tab];
    frames_drop_children(id, tab);                    // the frames of the document being replaced
    if (!T->doc) T->doc = wdoc_new();
    if (!T->doc) { serial_puts("[okai] out of memory (wdoc_new)\n"); return; }
    wdoc_set_frame(T->doc, slot_is_frame(tab) ? T->frame_depth : 0);     // window.parent / window.top exist inside <iframe>s
    wdoc_set_frame_name(T->doc, slot_is_frame(tab) ? T->frame_name : "");   // window.name: a frame looks itself up as parent.frames[name]
    wdoc_set_scripting(T->doc, scripts);
    T->load_tick = tick_count;                          // the bridge's epoch: node ids die with each load
    T->js_next_tick = 0;
    T->js_scroll_evt = 0;
    T->sub_js = T->sub_req = 0;
    struct job j;
    memset(&j, 0, sizeof j);
    j.op = JOB_LOAD;
    j.doc = T->doc;
    j.url = T->url;
    j.bytes = html;
    j.len = len;
    j.charset = charset;
    run_job(&j);
    T->scroll_y = 0;
    T->focused_node = -1;
    T->has_fixed = 0;
    T->first_paint = 0;
    const char* t = wdoc_title(T->doc);
    scopy(T->title, t && t[0] ? t : T->url, sizeof T->title);
    if (okais[id].active_tab == tab) {
        window_set_title(okais[id].win_id, T->title[0] ? T->title : "okai");
        okais[id].chrome_dirty = 1;
    }
}

static void load_home(int id, int tab) {
    struct okai_tab* T = &okais[id].tabs[tab];
    scopy(T->url, OKAI_HOME_URL, OKAI_URL_LEN);
    tab_reset_load(T);
    T->is_https = 0;
    tab_load_html(id, tab, OKAI_HOME_HTML, (int)sizeof(OKAI_HOME_HTML) - 1, "utf-8", 0);
    T->load_state = 1;
    request_render(T, 0);
    if (okais[id].active_tab == tab) okai_render_content(id);
    serial_puts("[br] home rendered\n");
}

// Built-in status pages (owner request): okai:iwantacoffee answers 418, okai:544
// answers the owner's own HTTP 544 "response too small". Plain one-liner text;
// the status code is the tab title; the address bar keeps the okai: URL.
static void load_status_page(int id, int slot, int code, const char* msg) {
    struct okai_tab* T = &okais[id].tabs[slot];
    static char h[512];
    int n = 0;
    char num[16];
    int k = 0;
    int v = code;
    char rev[8];
    int rl = 0;
    while (v) { rev[rl++] = (char)('0' + v % 10); v /= 10; }
    while (rl) num[k++] = rev[--rl];
    num[k] = 0;
    n = html_put(h, n, sizeof h, "<!DOCTYPE html><html><head><meta charset=utf-8><title>");
    n = html_put(h, n, sizeof h, num);
    n = html_put(h, n, sizeof h, "</title></head><body><p>");
    n = html_put(h, n, sizeof h, msg);
    n = html_put(h, n, sizeof h, "</p></body></html>");
    tab_reset_load(T);
    T->is_https = 0;
    tab_load_html(id, slot, h, n, "utf-8", 0);
    T->load_state = 1;
    scopy(T->title, num, sizeof T->title);
    if (okais[id].active_tab == slot) {
        window_set_title(okais[id].win_id, T->title);
        okais[id].chrome_dirty = 1;
    }
    request_render(T, 0);
    if (okais[id].active_tab == slot) okai_render_content(id);
    serial_printf("[okai] status page: %d for %s\n", code, T->url);
}

static int status_page_of(const char* url, int* code, const char** msg) {
    if (!strcmp(url, "okai:iwantacoffee")) {
        *code = 418;
        *msg = "oops, i always liked tea more";
        return 1;
    }
    if (!strcmp(url, "okai:544")) {
        *code = 544;
        *msg = "hey so we tried getting you a girlfriend but didnt get enough bytes gtfo";
        return 1;
    }
    return 0;
}

// Error pages are ordinary documents (rendered by the engine like any page).
static void show_error(int id, int tab) {
    struct okai_tab* T = &okais[id].tabs[tab];
    static char h[8192];
    int n = 0;
    const char* title = "unable to load page";
    const char* accent = "#ffb454";
    if (T->truncated) { title = "response truncated"; accent = "#ff6b6b"; }
    else if (T->cert_failed) { title = "security warning"; accent = "#ff6b6b"; }
    else if (T->conn_failed) title = T->conn_kind == OKAI_CONN_TOOLARGE ? "page too large" : "connection error";
    n = html_put(h, n, sizeof h, "<!DOCTYPE html><html><head><meta charset=utf-8><title>");
    n = html_put(h, n, sizeof h, title);
    n = html_put(h, n, sizeof h, "</title><style>"
        "html{background:#14181f}body{margin:0;font-family:'Noto Sans',sans-serif;color:#d6dde6}"
        ".box{max-width:760px;margin:72px auto;padding:36px 44px;background:#1d232d;border-radius:16px;"
        "border:1px solid #2c3542;box-shadow:0 14px 40px rgba(0,0,0,.45)}"
        "h1{margin:0 0 18px;font-size:34px}"
        ".u{font-family:'Noto Sans Mono',monospace;color:#ffd479;word-break:break-all;background:#151a22;"
        "padding:8px 12px;border-radius:8px;display:block;margin:10px 0 18px}"
        ".why{color:#ff9b9b}.dim{color:#8b97a6;font-size:15px}"
        "a{color:#7db4f5}</style></head><body><div class=box><h1 style=\"color:");
    n = html_put(h, n, sizeof h, accent);
    n = html_put(h, n, sizeof h, "\">");
    n = html_put(h, n, sizeof h, title);
    n = html_put(h, n, sizeof h, "</h1>");
    if (T->truncated) {
        n = html_put(h, n, sizeof h, "<p>the secure connection to</p><span class=u>");
        n = html_esc(h, n, sizeof h, T->url);
        n = html_put(h, n, sizeof h, "</span><p>ended mid-response. the page may have been cut by an attacker.</p>"
            "<p class=dim>nothing was rendered and no http fallback was attempted.</p>");
    } else if (T->cert_failed) {
        n = html_put(h, n, sizeof h, "<p>the certificate for</p><span class=u>");
        n = html_esc(h, n, sizeof h, T->url);
        n = html_put(h, n, sizeof h, "</span><p>failed verification.</p>");
        const char* why = 0;
        switch (T->cert_detail) {
        case CV_ERR_PINCHANGED: why = "site key changed since first visit"; break;
        case CV_ERR_EXPIRED: why = "certificate expired (or no clock)"; break;
        case CV_ERR_HOSTNAME: why = "name does not match certificate"; break;
        case CV_ERR_KEYUSE: why = "key not valid for this use"; break;
        case CV_ERR_ROOT: why = "unknown issuer (not in store)"; break;
        case CV_ERR_CHAIN: why = "chain signature invalid"; break;
        case CV_ERR_REVOKED: why = "certificate revoked (local blocklist)"; break;
        case CV_ERR_PRELOAD: why = "site key differs from pinned key"; break;
        }
        if (why) {
            n = html_put(h, n, sizeof h, "<p class=why>reason: ");
            n = html_put(h, n, sizeof h, why);
            n = html_put(h, n, sizeof h, ".</p>");
        }
        n = html_put(h, n, sizeof h, "<p>the connection may be intercepted, the site's certificate expired, "
            "or the identity does not match.</p><p class=dim>nothing was loaded and no http fallback was "
            "attempted. revocation: stapled ocsp is enforced when sent; absent staples are not fetched "
            "(soft-fail).</p>");
    } else if (T->conn_failed) {
        n = html_put(h, n, sizeof h, "<p>could not load</p><span class=u>");
        n = html_esc(h, n, sizeof h, T->url);
        n = html_put(h, n, sizeof h, "</span>");
        if (T->conn_kind == OKAI_CONN_TOOLARGE)
            n = html_put(h, n, sizeof h, "<p>the page is larger than the fetch buffer and was not loaded.</p>");
        else
            n = html_put(h, n, sizeof h, "<p>the secure connection broke before the page arrived. this is "
                "<b>not</b> a certificate problem &mdash; try reloading.</p>");
        n = html_put(h, n, sizeof h, "<p class=dim>nothing was loaded and no http fallback was attempted.</p>");
    } else {
        n = html_put(h, n, sizeof h, "<p>okai could not fetch</p><span class=u>");
        n = html_esc(h, n, sizeof h, T->url);
        n = html_put(h, n, sizeof h, "</span><p>check the address, or the site may be unreachable.</p>");
    }
    n = html_put(h, n, sizeof h, "<p class=dim><a href=\"");
    n = html_esc(h, n, sizeof h, T->url);
    n = html_put(h, n, sizeof h, "\">try again</a> &nbsp;&middot;&nbsp; <a href=\"okai:home\">home</a></p></div></body></html>");
    serial_printf("[okai] error page: %s for %s\n", title, T->url);
    tab_load_html(id, tab, h, n, "utf-8", 0);
    T->load_state = -1;
    T->title[0] = 0;
    scopy(T->title, title, sizeof T->title);
    if (okais[id].active_tab == tab) window_set_title(okais[id].win_id, T->title);
    request_render(T, 0);
    if (okais[id].active_tab == tab) okai_render_content(id);
}

// ---- rendering -------------------------------------------------------------------

static void request_render(struct okai_tab* T, int delay) {
    int due = (int)tick_count + delay;
    if (!T->render_pending || due - T->render_due < 0) T->render_due = due;
    T->render_pending = 1;
}

// A render nobody is waiting for (an image arrived, a script touched the DOM): wait at least three times as long as the
// last render took, so a page that keeps changing cannot eat more than a quarter of the CPU. On a fast machine the cost
// is a few ticks and this changes nothing; on a slow one a 1.4 s relayout is not repeated every 150 ms.
// Lazy images (<img loading=lazy>) are fetched once their box is within a few screens of the viewport.
static void lazy_view(struct okai_tab* T, int ph) {
    if (T->doc) wdoc_set_view(T->doc, T->scroll_y - ph, T->scroll_y + ph * 5 / 2);
}

static void request_render_bg(struct okai_tab* T, int delay) {
    if (T->render_pending) return;                                  // one is already scheduled
    int floor = T->render_cost * 3;
    if (floor > RENDER_BG_MAX_TICKS) floor = RENDER_BG_MAX_TICKS;
    int wait = (int)(T->last_render_tick + (uint32_t)floor - tick_count);   // time left until the last render is 3 costs old
    request_render(T, delay > wait ? delay : wait);
}

// Page viewport of window id: surface size and its screen origin.
static int page_geom(struct okai* b, int* sx, int* sy, int* pw, int* ph) {
    struct window* w = window_get(b->win_id);
    if (!w) return 0;
    int title_off = w->no_titlebar ? 0 : WIN_TITLE_H;
    int cw = w->w - 2 * WIN_BORDER;
    int ch = w->h - title_off - 2 * WIN_BORDER - CHROME_PX;
    if (cw < 16 || ch < 16) return 0;
    if (sx) *sx = w->x + WIN_BORDER;
    if (sy) *sy = w->y + WIN_BORDER + title_off + CHROME_PX;
    *pw = cw;
    *ph = ch;
    return 1;
}

static int ensure_surface(struct okai* b, int pw, int ph) {
    if (pw * ph > b->page_cap) {
        if (b->page_px) kfree(b->page_px);
        b->page_px = (uint32_t*)kmalloc((uint32_t)pw * (uint32_t)ph * 4);
        b->page_cap = b->page_px ? pw * ph : 0;
        if (!b->page_px) {
            serial_printf("[okai] page surface alloc failed (%dx%d)\n", pw, ph);
            window_set_pixels(b->win_id, 0, 0, 0, 0, 0, 0);
            return 0;
        }
    }
    if (pw != b->page_w || ph != b->page_h) {
        b->page_w = pw;
        b->page_h = ph;
    }
    window_set_pixels(b->win_id, b->page_px, 0, CHROME_PX, pw, ph, pw);
    return 1;
}

static void surf_of(struct okai* b, struct wsurf* s) {
    s->px = b->page_px;
    s->w = b->page_w;
    s->h = b->page_h;
    s->stride = b->page_w;
    ws_reset_clip(s);
}

// Fixed boxes do not move with the page surface. After a band blit, repaint
// just those boxes at the new scroll so they stay put without a full render.
// Returns 0 when the page has too much fixed content and needs the old path.
#define FIXED_REPAINT_MAX 32
static int scroll_fixed_repaint(int id, int ny) {
    struct okai* b = &okais[id];
    struct okai_tab* T = okai_tab_of(b);
    if (!T->doc || !b->page_px) return 1;
    struct wdoc_frect fr[FIXED_REPAINT_MAX];
    struct job fj;
    memset(&fj, 0, sizeof fj);
    fj.op = JOB_FIXED;
    fj.doc = T->doc;
    fj.fr = fr;
    fj.nrects = FIXED_REPAINT_MAX;
    run_job(&fj);
    int n = fj.nfr;
    if (n == 0) return 1;
    if (n < 0) return 0;
    long area = 0;
    for (int i = 0; i < n; i++) {
        int x0 = fr[i].x < 0 ? 0 : fr[i].x;
        int y0 = fr[i].y < 0 ? 0 : fr[i].y;
        int x1 = fr[i].x + fr[i].w; if (x1 > b->page_w) x1 = b->page_w;
        int y1 = fr[i].y + fr[i].h; if (y1 > b->page_h) y1 = b->page_h;
        if (x1 > x0 && y1 > y0) area += (long)(x1 - x0) * (y1 - y0);
    }
    if (area <= 0) return 1;
    if (area > (long)b->page_w * b->page_h / 2) return 0;   // a dialog-sized fixed layer: full paint
    for (int i = 0; i < n; i++) {
        int x0 = fr[i].x < 0 ? 0 : fr[i].x;
        int y0 = fr[i].y < 0 ? 0 : fr[i].y;
        int x1 = fr[i].x + fr[i].w; if (x1 > b->page_w) x1 = b->page_w;
        int y1 = fr[i].y + fr[i].h; if (y1 > b->page_h) y1 = b->page_h;
        if (x1 <= x0 || y1 <= y0) continue;
        struct wsurf s;
        surf_of(b, &s);
        s.cx0 = x0; s.cy0 = y0; s.cx1 = x1; s.cy1 = y1;
        struct job pj;
        memset(&pj, 0, sizeof pj);
        pj.op = JOB_PAINT;
        pj.doc = T->doc;
        pj.surf = &s;
        pj.scroll = ny;
        run_job(&pj);
    }
    return 1;
}

static int in_render;   // an engine pump may re-enter here from inside wdoc_paint
void okai_render_content(int id) {
    if (id < 0 || id >= MAX_OKAIS) return;
    struct okai* b = &okais[id];
    if (b->win_id < 0) return;
    struct okai_tab* T = okai_tab_of(b);
    if (in_render) {                                   // let the outer paint finish: a nested paint presents a half-cleared surface (black flash)
        static int deferred;
        if ((++deferred & 31) == 1) serial_printf("[okai] nested render deferred %d\n", deferred);
        request_render(T, 0);
        return;
    }
    in_render = 1;
    int pw, ph;
    T->render_pending = 0;
    if (!page_geom(b, 0, 0, &pw, &ph) || !ensure_surface(b, pw, ph)) { in_render = 0; return; }
    struct wsurf s;
    surf_of(b, &s);
    uint32_t t0 = tick_count;
    if (!T->doc) {
        // nothing loaded yet: blank white page under the chrome
        for (int i = 0; i < pw * ph; i++) b->page_px[i] = 0xFFFFFF;
        T->content_height = 0;
        window_set_content_bg_rgb(b->win_id, 0xFFFFFF);
        window_set_dirty(b->win_id);
        in_render = 0;
        return;
    }
    struct job j;
    memset(&j, 0, sizeof j);
    if (T->pending_frag[0] && T->load_state == 1) {
        j.op = JOB_ANCHOR;
        j.doc = T->doc;
        j.frag = T->pending_frag;
        run_job(&j);
        if (j.result >= 0) {
            T->scroll_y = j.result;
            T->pending_frag[0] = 0;
        }
        memset(&j, 0, sizeof j);
    }
    j.op = JOB_PAINT;
    j.doc = T->doc;
    j.surf = &s;
    j.scroll = T->scroll_y;
    j.vw = pw;
    j.vh = ph;
    run_job(&j);
    T->content_height = j.result;
    T->scroll_y = j.scroll;
    T->has_fixed = j.h;
    T->last_render_tick = tick_count;
    T->render_cost = (int)(tick_count - t0);
    lazy_view(T, ph);
    window_set_content_bg_rgb(b->win_id, 0xFFFFFF);
    window_set_dirty(b->win_id);
    b->chrome_dirty = 1;
    int first = !T->first_paint;
    T->first_paint = 1;
    frames_check_sizes(id, b->active_tab);
    if (first) {
        serial_printf("[okai] render tab=%d %dx%d doc_h=%d scroll=%d in %dms (page origin %d,%d) stack=%dKB\n",
                      b->active_tab, pw, ph, T->content_height, T->scroll_y,
                      (int)(tick_count - t0) * 10,
                      window_get(b->win_id)->x + WIN_BORDER,
                      window_get(b->win_id)->y + WIN_BORDER + CHROME_PX, engine_stack_hwm_kb());
        memset(&j, 0, sizeof j);
        j.op = JOB_LINKS;
        j.doc = T->doc;
        j.scroll = T->scroll_y;
        j.vh = ph;
        run_job(&j);
        T->links_hash = (uint32_t)j.result;
    } else {
        serial_printf("[okai] render tab=%d doc_h=%d scroll=%d in %dms painted %dKpx\n", b->active_tab,
                      T->content_height, T->scroll_y, (int)(tick_count - t0) * 10, (int)(wdoc_last_painted_px / 1000));
        if (wdoc_js(T->doc)) {
            // scripts move content: re-log the regions when they changed
            memset(&j, 0, sizeof j);
            j.op = JOB_LINKS;
            j.doc = T->doc;
            j.scroll = T->scroll_y;
            j.vh = ph;
            j.x = 1;
            j.result = (int)T->links_hash;
            run_job(&j);
            T->links_hash = (uint32_t)j.result;
        }
    }
    in_render = 0;
}

// Repaint the window from the existing page surface (no engine work).
void okai_blit_content(int id) {
    if (id < 0 || id >= MAX_OKAIS || okais[id].win_id < 0) return;
    window_set_dirty(okais[id].win_id);
}

// Scroll the active tab to document y = ny. Small moves shift the surface
// and repaint only the exposed band.
static void scroll_apply(int id, int ny) {
    struct okai* b = &okais[id];
    struct okai_tab* T = okai_tab_of(b);
    if (!T->doc || !b->page_px) return;
    int pw = b->page_w, ph = b->page_h;
    int maxs = T->content_height - ph;
    if (maxs < 0) maxs = 0;
    if (ny > maxs) ny = maxs;
    if (ny < 0) ny = 0;
    int dy = ny - T->scroll_y;
    if (!dy) return;
    int ady = dy < 0 ? -dy : dy;
    PROF_BEGIN(PZ_SCROLL);
    T->js_scroll_evt = 1;
    int fixed = T->has_fixed;
    if (ady >= ph * 3 / 4 || T->render_pending) {
        T->scroll_y = ny;
        okai_render_content(id);
        PROF_END(PZ_SCROLL);
        return;
    }
    if (dy > 0) memmove(b->page_px, b->page_px + dy * pw, (uint32_t)(ph - dy) * pw * 4);
    else memmove(b->page_px + ady * pw, b->page_px, (uint32_t)(ph - ady) * pw * 4);
    T->scroll_y = ny;
    struct wsurf s;
    surf_of(b, &s);
    if (dy > 0) { s.cy0 = ph - dy; s.cy1 = ph; }
    else { s.cy0 = 0; s.cy1 = ady; }
    struct job j;
    memset(&j, 0, sizeof j);
    j.op = JOB_PAINT;
    j.doc = T->doc;
    j.surf = &s;
    j.scroll = ny;
    run_job(&j);
    if (fixed && !scroll_fixed_repaint(id, ny)) {
        T->scroll_y = ny;
        okai_render_content(id);
    }
    window_set_dirty(b->win_id);
    lazy_view(T, ph);
    PROF_END(PZ_SCROLL);
    serial_printf("[okai] scroll dy=%d\n", dy);
}

// Any direct scroll (JS scrollTo, a scrollbar jump, navigation) wins over an
// easing animation and leaves the tab settled on its new position.
static void scroll_to(int id, int ny) {
    struct okai_tab* T = okai_tab_of(&okais[id]);
    T->scroll_anim = 0;
    scroll_apply(id, ny);
    T->scroll_target = T->scroll_y;
}

// Ease-out cubic on a 0..256 scale, over a fixed wall-clock window: a wheel
// burst settles in ~180 ms no matter how many events arrived.
static int okai_scroll_ease(uint32_t elapsed) {
    if (elapsed >= SCROLL_TICKS) return 256;
    int p = (int)(elapsed * 256u / SCROLL_TICKS);
    int q = 256 - p;
    return 256 - (q * q * q >> 16);
}

// Start (or retarget) a smooth scroll. A wheel burst adds to the goal, so
// several notches glide as one movement instead of landing individually.
static void scroll_anim_to(int id, int ny) {
    struct okai* b = &okais[id];
    struct okai_tab* T = okai_tab_of(b);
    if (!T->doc || !b->page_px) return;
    int maxs = T->content_height - b->page_h;
    if (maxs < 0) maxs = 0;
    if (ny > maxs) ny = maxs;
    if (ny < 0) ny = 0;
    T->scroll_target = ny;
    if (ny == T->scroll_y) { T->scroll_anim = 0; return; }
    if (T->render_pending) { scroll_to(id, ny); return; }
    T->scroll_start = T->scroll_y;
    T->scroll_start_tick = tick_count;
    T->scroll_anim = 1;
}

// One easing step per 10 ms tick. scroll_apply shifts the cached surface and
// repaints only the exposed band, so every step is a few rows of pixels.
static void scroll_anim_step(int id) {
    struct okai* b = &okais[id];
    struct okai_tab* T = okai_tab_of(b);
    if (!T->scroll_anim) return;
    if (!T->doc || !b->page_px) { T->scroll_anim = 0; return; }
    uint32_t elapsed = tick_count - T->scroll_start_tick;
    if ((int)elapsed < 1) return;
    int maxs = T->content_height - b->page_h;
    if (maxs < 0) maxs = 0;
    if (T->scroll_target > maxs) T->scroll_target = maxs;
    if (T->scroll_target < 0) T->scroll_target = 0;
    if (T->render_pending) { scroll_to(id, T->scroll_target); return; }
    int total = T->scroll_target - T->scroll_start;
    int want = T->scroll_target;
    if (elapsed < SCROLL_TICKS)
        want = T->scroll_start + total * okai_scroll_ease(elapsed) / 256;
    if (want == T->scroll_y) {
        if (elapsed >= SCROLL_TICKS) T->scroll_anim = 0;
        return;
    }
    scroll_apply(id, want);
    if (elapsed >= SCROLL_TICKS || T->scroll_y == T->scroll_target) T->scroll_anim = 0;
}

// ---- fetch driver ------------------------------------------------------------------

// Start the main-document fetch for tab `tab`. Returns 0 if a request is in
// flight, 1 if the page was produced locally (home/error), -1 if refused,
// 2 if the fetch engine is full (try again on a later poll).
static int is_tag(struct wdom* d, int n, int tag);
// ---- iframes -------------------------------------------------------------------------------------------------------
// An <iframe> is a document of its own: a slot of tabs[] at index >= OKAI_MAX_TABS (never shifted when tabs close) that goes
// through the same pipeline as a tab (fetch, sub-resources, scripts, render) but paints into a bitmap of its own, which the
// parent document shows as the image of the <iframe> element (wdoc_video_set: the element is laid out like a canvas, so CSS
// sizes it and the parent paints it like any replaced box). The viewport of the frame document is the box the parent
// laid out for the element. Input is routed by rectangle (frame_at / frame_click).

static int slot_is_frame(int slot) { return slot >= OKAI_MAX_TABS; }

static int slot_valid(struct okai* b, int slot) {
    return slot < OKAI_MAX_TABS ? slot < b->tab_count : b->tabs[slot].frame_used;
}

// Is the page this slot belongs to the one on screen?
static int slot_is_active(struct okai* b, int slot) {
    return (slot_is_frame(slot) ? b->tabs[slot].top_tab : slot) == b->active_tab;
}

static int slot_of(struct okai* b, const struct okai_tab* T) { return (int)(T - b->tabs); }

// URL of the top-level page a request of this slot is made on behalf of (cookie SameSite context); NULL for a top-level
// navigation of a tab.
static const char* top_url_for(int bi, int slot, int sub) {
    struct okai_tab* T = &okais[bi].tabs[slot];
    if (T->is_frame) return okais[bi].tabs[T->top_tab].url;
    return sub ? T->url : 0;
}

static void frame_free(int bi, int slot);

// ---- pending cross-frame messages ----
// A browser queues postMessage aimed at a frame whose document does not exist yet and delivers
// it to the first document that becomes active (the target browsing context's message queue).
// Turnstile's api.js posts init to the iframe's contentWindow right after inserting the
// <iframe>, before the challenge document has arrived — dropping it left the widget waiting
// for a handshake that never came.
struct okai_pend {
    int used, bi, dst;
    int src_kind, src_node;
    char from[160];
    char target[160];
    char* data;
    int len;
};
#define OKAI_PEND_MAX 32
static struct okai_pend okai_pend[OKAI_PEND_MAX];

static void frames_pend_drop_slot(int bi, int slot) {
    for (int i = 0; i < OKAI_PEND_MAX; i++) {
        struct okai_pend* p = &okai_pend[i];
        if (p->used && p->bi == bi && p->dst == slot) { p->used = 0; if (p->data) kfree(p->data); p->data = 0; }
    }
}

// Every frame whose parent document is `slot` goes away (the document is being replaced or closed).
static void frames_drop_children(int bi, int slot) {
    struct okai* b = &okais[bi];
    for (int s = OKAI_MAX_TABS; s < OKAI_SLOTS; s++)
        if (b->tabs[s].frame_used && b->tabs[s].parent_slot == slot) frame_free(bi, s);
}

static void frame_free(int bi, int slot) {
    struct okai* b = &okais[bi];
    struct okai_tab* F = &b->tabs[slot];
    if (!F->frame_used) return;
    frames_drop_children(bi, slot);
    frames_pend_drop_slot(bi, slot);
    req_cancel_tab(bi, slot);
    if (b->focus_slot == slot) b->focus_slot = -1;
    if (F->doc) { doc_free(F->doc); F->doc = 0; }
    tab_post_clear(F);
    if (F->fpx) { kfree(F->fpx); F->fpx = 0; F->fpx_cap = 0; }
    F->frame_used = 0;
    F->render_pending = 0;
    F->load_state = 0;
}

// An <iframe> node counts when it is attached to the document (JS may keep detached ones around).
static int node_attached(struct wdom* d, int n) {
    for (int guard = 0; n >= 0 && n < d->nn && guard < 4096; guard++) {
        if (n == d->root) return 1;
        n = d->n[n].parent;
    }
    return 0;
}

static int attr_px(struct wdom* d, int n, int atom, int dflt) {
    int l;
    const char* v = wdom_attr(d, n, atom, &l);
    if (!v || l <= 0) return dflt;
    int k = 0, val = 0;
    while (k < l && v[k] >= '0' && v[k] <= '9' && val < 100000) val = val * 10 + (v[k++] - '0');
    if (!k || (k < l && v[k] == '%')) return dflt;
    return val;
}

// The document of `slot` has (new) <iframe> elements, lost some, or changed a src: bring the frame slots in line.
static void frames_sync(int bi, int slot) {
    struct okai* b = &okais[bi];
    struct okai_tab* P = &b->tabs[slot];
    if (!P->doc || (slot_is_frame(slot) && !P->frame_used)) return;
    struct wdom* d = wdoc_dom(P->doc);
    if (!d) return;
    int depth = slot_is_frame(slot) ? P->frame_depth + 1 : 1;
    int top = slot_is_frame(slot) ? P->top_tab : slot;
    int keep[OKAI_SLOTS];
    memset(keep, 0, sizeof keep);
    int made = 0;
    for (int n = 0; n < d->nn; n++) {
        if (d->n[n].type != WN_ELEM || !is_tag(d, n, T_iframe) || !node_attached(d, n)) continue;
        static char url[OKAI_URL_LEN];
        url[0] = 0;
        int sl;
        const char* src = wdom_attr(d, n, A_src, &sl);
        int usable = 0;
        if (src && sl > 0 && wurl_resolve(P->url, src, sl, url, sizeof url) > 0 && url_is_http(url)) usable = 1;
        else if (src && sl > 5 && !memcmp(src, "blob:", 5)) {
            // a blob: frame document: the bytes live in the parent realm's blob store, the
            // origin is the creator's (Turnstile nests its UI frame this way)
            if (sl < (int)sizeof url) { memcpy(url, src, (size_t)sl); url[sl] = 0; usable = 1; }
        }
        else if (!src || sl == 0 || (sl >= 11 && !memcmp(src, "about:blank", 11))) {
            // a src-less / about:blank frame is a real document: empty, scripting on, and it
            // inherits the parent's origin (widgets stage their UI into it — reCAPTCHA's api.js)
            scopy(url, "about:blank", sizeof url);
            usable = 1;
        }
        int found = -1;
        // (no widget cull here: the widget keeps rendering; okai.c js_pump parks its frame
        // realm after load so the challenge compute never runs — see the park below)
        for (int s = OKAI_MAX_TABS; s < OKAI_SLOTS; s++)
            if (b->tabs[s].frame_used && b->tabs[s].parent_slot == slot && b->tabs[s].parent_node == n) { found = s; break; }
        if (found >= 0) {
            keep[found] = 1;
            struct okai_tab* F = &b->tabs[found];
            {   // a parent-DOM rebuild resets the parent's image slots: the child's bitmap binding is
                // gone until the child renders again and pushes it (video_set). Without this the
                // child looks painted (its own bitmap is fine) but is unroutable and invisible.
                int iw, ih, ist;
                if (!wdoc_img_info(P->doc, n, &iw, &ih, &ist) || ist != 1) request_render(F, 0);
            }
            if (usable && strcmp(F->frame_src, url)) {
                // src changed: load the new document into the same frame (the old picture stays until it arrives)
                req_cancel_tab(bi, found);
                frames_drop_children(bi, found);
                scopy(F->url, url, OKAI_URL_LEN);
                scopy(F->frame_src, url, OKAI_URL_LEN);
                tab_reset_load(F);
                serial_printf("[okai] frame %d: src -> %s\n", found, url);
            }
            {   // the name attribute can be set after the slot exists (widgets rename their frames):
                // keep the slot's name and the child's window.name current so parent.frames[name] resolves
                int nl2;
                const char* nm2 = wdom_attr(d, n, A_name, &nl2);
                if (nm2 && nl2 > 0 && nl2 < (int)sizeof F->frame_name && strncmp(F->frame_name, nm2, nl2)) {
                    memcpy(F->frame_name, nm2, (size_t)nl2);
                    F->frame_name[nl2] = 0;
                    if (F->doc) wdoc_set_frame_name(F->doc, F->frame_name);
                }
            }
            continue;
        }
        if (!usable || depth > OKAI_MAX_FRAME_DEPTH) continue;
        int s = -1;
        for (int k = OKAI_MAX_TABS; k < OKAI_SLOTS; k++) if (!b->tabs[k].frame_used) { s = k; break; }
        if (s < 0) { serial_puts("[okai] no free frame slot\n"); break; }
        struct okai_tab* F = &b->tabs[s];
        okai_tab_reset(F);
        F->is_frame = 1;
        F->frame_used = 1;
        F->top_tab = top;
        F->parent_slot = slot;
        F->parent_node = n;
        F->frame_depth = depth;
        F->fw = attr_px(d, n, A_width, 300);
        F->fh = attr_px(d, n, A_height, 150);
        if (F->fw < 1) F->fw = 1;
        if (F->fh < 1) F->fh = 1;
        F->frame_name[0] = 0;
        { int nl; const char* nm = wdom_attr(d, n, A_name, &nl); if (nm && nl > 0 && nl < (int)sizeof F->frame_name) { memcpy(F->frame_name, nm, (size_t)nl); F->frame_name[nl] = 0; } }
        scopy(F->url, url, OKAI_URL_LEN);
        scopy(F->frame_src, url, OKAI_URL_LEN);
        F->is_https = url_is_https(F->url);
        keep[s] = 1;
        made++;
        serial_printf("[okai] frame %d: %s (in slot %d, node %d, %dx%d, name=\"%s\")\n", s, F->url, slot, n, F->fw, F->fh, F->frame_name);
        if (!strcmp(F->url, "about:blank")) {
            // load the blank document NOW: the parent reads contentWindow.document in the same
            // task it inserted the <iframe> (widgets stage their UI immediately)
            static const char ab_html[] = "<!doctype html><html><head></head><body></body></html>";
            tab_load_html(bi, s, ab_html, (int)sizeof(ab_html) - 1, "utf-8", 1);
            F->load_state = 1;
            request_render(&b->tabs[s], 0);   // nothing else schedules a frame slot's first paint
        }
        else if (!memcmp(F->url, "blob:", 5)) {
            // the blob bytes are in the creating realm (the parent document): load at once, the
            // bootstrap polls for the child's effects (Turnstile's nested UI frame)
            char* body = 0;
            int bl = 0;
            struct okai_tab* PP = &b->tabs[slot];
            if (PP->doc && wdoc_js(PP->doc) && wjs_blob_content(wdoc_js(PP->doc), F->url, &body, &bl)) {
                tab_load_html(bi, s, body, bl, "utf-8", 1);
                F->load_state = 1;
                wjs_blob_free(body);
                serial_printf("[okai] blob frame loaded (%d bytes)\n", bl);
            }
        }
    }
    for (int s = OKAI_MAX_TABS; s < OKAI_SLOTS; s++)
        if (b->tabs[s].frame_used && b->tabs[s].parent_slot == slot && !keep[s]) {
            serial_printf("[okai] frame %d removed\n", s);
            frame_free(bi, s);
        }
    (void)made;
}

// Repaint a rectangle of the page surface (page px, scroll already applied) from the document of tab `ti` of window `bi`.
static void page_region_repaint(int bi, int ti, int x0, int y0, int x1, int y1) {
    struct okai* b = &okais[bi];
    struct okai_tab* T = &b->tabs[ti];
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > b->page_w) x1 = b->page_w;
    if (y1 > b->page_h) y1 = b->page_h;
    if (x0 >= x1 || y0 >= y1 || !b->page_px) return;
    struct wsurf s;
    surf_of(b, &s);
    s.cx0 = x0; s.cx1 = x1; s.cy0 = y0; s.cy1 = y1;
    struct job p;
    memset(&p, 0, sizeof p);
    p.op = JOB_PAINT;
    p.doc = T->doc;
    p.surf = &s;
    p.scroll = T->scroll_y;
    run_job(&p);
    window_dirty_pixels(b->win_id, x0, y0, x1 - x0, y1 - y0);
}

// Paint the frame document into its bitmap and show it in the parent.
static void frame_render(int bi, int slot) {
    struct okai* b = &okais[bi];
    struct okai_tab* F = &b->tabs[slot];
    F->render_pending = 0;
    if (!F->frame_used || !F->doc || F->load_state != 1) {
        serial_printf("[okai] [fpush] slot=%d skip used=%d doc=%p load=%d\n", slot, F->frame_used, (void*)F->doc, F->load_state);
        return;
    }
    struct okai_tab* P = &b->tabs[F->parent_slot];
    if (!P->doc) return;
    // size: the box the parent laid out for the element (CSS decides); the attributes are the first guess
    int w = F->fw, h = F->fh, dx, dy, dw, dh, fixed;
    if (F->first_paint && wdoc_video_dest(P->doc, F->parent_node, &dx, &dy, &dw, &dh, &fixed) && dw > 0 && dh > 0) { w = dw; h = dh; }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w > 4096) w = 4096;
    if (h > 4096) h = 4096;
    if ((int64_t)w * h > (6 << 20)) h = (6 << 20) / w;
    if (w * h > F->fpx_cap) {
        if (F->fpx) kfree(F->fpx);
        F->fpx = (uint32_t*)kmalloc((uint32_t)w * (uint32_t)h * 4);
        F->fpx_cap = F->fpx ? w * h : 0;
        if (!F->fpx) { serial_printf("[okai] frame bitmap alloc failed (%dx%d)\n", w, h); return; }
    }
    for (int i = 0; i < w * h; i++) F->fpx[i] = 0xFFFFFFFFu;
    wdoc_paint_invalidate(F->doc);                                   // the bitmap was just cleared
    struct wsurf s;
    s.px = F->fpx;
    s.w = w;
    s.h = h;
    s.stride = w;
    ws_reset_clip(&s);
    struct job j;
    memset(&j, 0, sizeof j);
    j.op = JOB_PAINT;
    j.doc = F->doc;
    j.surf = &s;
    j.scroll = F->scroll_y;
    j.vw = w;
    j.vh = h;
    run_job(&j);
    F->content_height = j.result;
    F->scroll_y = j.scroll;
    F->has_fixed = j.h;
    F->fw = w;
    F->fh = h;
    int first = !F->first_paint;
    F->first_paint = 1;
    F->last_render_tick = tick_count;
    // show it: the parent learns the size (layout) or just repaints the box
    int changed = wdoc_video_set(P->doc, F->parent_node, F->fpx, w, h);
    {   // TEMP probe: the widget frame's page rect (to aim test clicks at the checkbox)
        struct job rj; memset(&rj, 0, sizeof rj);
        rj.op = JOB_RECT; rj.doc = P->doc; rj.id = F->parent_node;
        run_job(&rj);
        if (rj.result == 0) serial_printf("[okai] [fpush] slot=%d pnode=%d %dx%d changed=%d rect=%d,%d %dx%d\n", slot, F->parent_node, w, h, changed, rj.x, rj.y, rj.w, rj.h);
        else serial_printf("[okai] [fpush] slot=%d pnode=%d %dx%d changed=%d\n", slot, F->parent_node, w, h, changed);
    }
    if (first) serial_printf("[okai] frame %d rendered %dx%d doc_h=%d\n", slot, w, h, F->content_height);
    if (changed) { request_render(P, 0); return; }
    int pslot = F->parent_slot;
    if (!slot_is_frame(pslot) && pslot == b->active_tab && P->first_paint && !P->render_pending &&
        wdoc_video_dest(P->doc, F->parent_node, &dx, &dy, &dw, &dh, &fixed) && dw > 0 && dh > 0) {
        int y0 = dy - (fixed ? 0 : P->scroll_y);
        page_region_repaint(bi, pslot, dx, y0, dx + dw, y0 + dh);
    } else request_render(P, 0);
}

// After the parent was laid out: frames whose box changed size need a repaint at the new size.
static void frames_check_sizes(int bi, int slot) {
    struct okai* b = &okais[bi];
    struct okai_tab* P = &b->tabs[slot];
    if (!P->doc) return;
    for (int s = OKAI_MAX_TABS; s < OKAI_SLOTS; s++) {
        struct okai_tab* F = &b->tabs[s];
        if (!F->frame_used || F->parent_slot != slot || !F->first_paint) continue;
        int dx, dy, dw, dh, fixed;
        if (wdoc_video_dest(P->doc, F->parent_node, &dx, &dy, &dw, &dh, &fixed) && dw > 0 && dh > 0 && (dw != F->fw || dh != F->fh))
            request_render(F, 0);
    }
}

// Scroll the document of a slot: the tab's page (scroll_to) or an iframe's own content.
static void scroll_slot(int id, int slot, int ny) {
    if (!slot_is_frame(slot)) { scroll_to(id, ny); return; }
    struct okai_tab* F = &okais[id].tabs[slot];
    int maxs = F->content_height - F->fh;
    if (maxs < 0) maxs = 0;
    if (ny > maxs) ny = maxs;
    if (ny < 0) ny = 0;
    if (ny != F->scroll_y) { F->scroll_y = ny; F->js_scroll_evt = 1; request_render(F, 0); }
}

// Keyboard/wheel scroll: both top documents and iframes ease toward the goal.
// An iframe repaints into its own bitmap each step, which is small enough to
// stay smooth.
static void scroll_slot_anim(int id, int slot, int ny) {
    if (!slot_is_frame(slot)) { scroll_anim_to(id, ny); return; }
    struct okai_tab* F = &okais[id].tabs[slot];
    int maxs = F->content_height - F->fh;
    if (maxs < 0) maxs = 0;
    if (ny > maxs) ny = maxs;
    if (ny < 0) ny = 0;
    F->scroll_target = ny;
    if (ny == F->scroll_y) { F->scroll_anim = 0; return; }
    F->scroll_start = F->scroll_y;
    F->scroll_start_tick = tick_count;
    F->scroll_anim = 1;
}

static void frame_scroll_step(int id, int slot) {
    struct okai_tab* F = &okais[id].tabs[slot];
    if (!F->scroll_anim) return;
    uint32_t elapsed = tick_count - F->scroll_start_tick;
    if ((int)elapsed < 1) return;
    int maxs = F->content_height - F->fh;
    if (maxs < 0) maxs = 0;
    if (F->scroll_target > maxs) F->scroll_target = maxs;
    if (F->scroll_target < 0) F->scroll_target = 0;
    int total = F->scroll_target - F->scroll_start;
    int want = F->scroll_target;
    if (elapsed < SCROLL_TICKS)
        want = F->scroll_start + total * okai_scroll_ease(elapsed) / 256;
    if (want != F->scroll_y) {
        F->scroll_y = want;
        F->js_scroll_evt = 1;
        request_render(F, 0);
    }
    if (elapsed >= SCROLL_TICKS || F->scroll_y == F->scroll_target) F->scroll_anim = 0;
}

// Frame documents that are due to paint.
static void frames_render_due(int bi) {
    struct okai* b = &okais[bi];
    for (int s = OKAI_MAX_TABS; s < OKAI_SLOTS; s++) {
        struct okai_tab* F = &b->tabs[s];
        if (F->frame_used && F->render_pending && (int)(tick_count - (uint32_t)F->render_due) >= 0) frame_render(bi, s);
    }
}

static int start_main_fetch(int id, int tab) {
    struct okai* b = &okais[id];
    struct okai_tab* T = &b->tabs[tab];
    if (okai_is_home(T->url)) { load_home(id, tab); return 1; }
    int sp_code; const char* sp_msg;
    if (status_page_of(T->url, &sp_code, &sp_msg)) {
        load_status_page(id, tab, sp_code, sp_msg);
        return 1;
    }
    if (!strcmp(T->url, "about:blank")) {
        static const char ab_html[] = "<!doctype html><html><head></head><body></body></html>";
        tab_load_html(id, tab, ab_html, (int)sizeof(ab_html) - 1, "utf-8", 1);   // scripting on: the parent stages content and scripts into it
        T->load_state = 1;
        return 1;
    }
    if (!memcmp(T->url, "blob:", 5)) {
        // the bytes live in the creating realm's blob store: the parent frame's realm, else this one
        char* body = 0;
        int bl = 0;
        struct okai_tab* P = slot_is_frame(tab) && T->parent_slot >= 0 ? &b->tabs[T->parent_slot] : T;
        int ok = 0;
        if (P->doc && wdoc_js(P->doc)) ok = wjs_blob_content(wdoc_js(P->doc), T->url, &body, &bl);
        if (!ok && T->doc && wdoc_js(T->doc)) ok = wjs_blob_content(wdoc_js(T->doc), T->url, &body, &bl);
        if (ok) {
            tab_load_html(id, tab, body, bl, "utf-8", 1);
            T->load_state = 1;
            wjs_blob_free(body);
            serial_printf("[okai] blob frame loaded (%d bytes)\n", bl);
            return 1;
        }
        serial_printf("[okai] blob frame has no content: %s\n", T->url);
        show_error(id, tab);
        return 1;
    }
    if (!url_is_http(T->url)) {
        serial_printf("[okai] unsupported scheme in '%s'\n", T->url);
        show_error(id, tab);
        return 1;
    }
    T->is_https = url_is_https(T->url);
    struct oreq* q = req_new(id, tab, 0, -1, T->url);
    if (!q) return 2;
    q->post = T->post_body;
    q->post_len = T->post_len;
    q->post_ref = T->post_ref;
    int r = req_fetch(q, top_url_for(id, tab, 0));
    if (r == -2) { q->used = 0; return 2; }
    if (r == -3) {
        // blocked by the filter lists (ablock.c)
        q->used = 0;
        serial_printf("[ablk] navigation to %s blocked\n", T->url);
        show_error(id, tab);
        return -1;
    }
    if (r < 0) {
        // No hostname (e.g. a malformed address-bar entry). Never fire the
        // request — a DNS query for an empty host wedged the old fetch owner.
        q->used = 0;
        serial_printf("[okai] refusing fetch: empty host in '%s'\n", T->url);
        show_error(id, tab);
        return -1;
    }
    serial_printf("[okai] fetch %s\n", T->url);
    return 0;
}

// Does the path of url (before ? or #) end in ext1 or ext2 (case-insensitive)?
static int url_has_ext(const char* url, const char* ext1, const char* ext2) {
    int n = 0;
    while (url[n] && url[n] != '?' && url[n] != '#') n++;
    for (int k = 0; k < 2; k++) {
        const char* e = k ? ext2 : ext1;
        int el = (int)strlen(e), ok = n >= el;
        for (int i = 0; ok && i < el; i++) ok = lower((unsigned char)url[n - el + i]) == e[i];
        if (ok) return 1;
    }
    return 0;
}

static const char* kind_name(int kind) {
    return kind == WDOC_RK_CSS ? "CSS" : kind == WDOC_RK_IMG ? "IMG" : kind == WDOC_RK_SCRIPT ? "JS" : "XHR";
}

// Deliver a failure for resource id (scripts/requests get their error events).
static void sub_fail(struct okai_tab* T, int id, const char* url) {
    struct job j;
    memset(&j, 0, sizeof j);
    j.op = JOB_FETCH_DONE;
    j.doc = T->doc;
    j.id = id;
    j.len = -1;
    j.final_url = url;
    run_job(&j);
}

static int req_slot_free(void) {
    for (int i = 0; i < FETCH_MAX; i++) if (!reqs[i].used) return 1;
    return 0;
}

// Start the next resource of tab (bi, ti). Returns 1 if a request started,
// 0 when the document's queue is drained, 2 when the engine is full. One
// fetch slot always stays free for main documents (navigation must never
// queue behind another page's images).
static int start_next_sub(int bi, int ti) {
    struct okai_tab* T = &okais[bi].tabs[ti];
    if (!T->doc) return 0;
    static char url[OKAI_URL_LEN];
    for (;;) {
        if (fetch_free_slots() < 2 || !req_slot_free()) return 2;
        int id = wdoc_next_fetch(T->doc, url, sizeof url);
        if (id < 0) return 0;
        int kind = wdoc_res_kind(T->doc, id);
        const char *method = "GET", *hdrs = 0, *body = 0;
        int blen = 0;
        wdoc_fetch_info(T->doc, id, &method, &hdrs, &body, &blen);
        int capped = (kind == WDOC_RK_CSS && T->sub_css >= OKAI_MAX_CSS_FETCH) ||
                     (kind == WDOC_RK_IMG && T->sub_img >= OKAI_MAX_IMG_FETCH) ||
                     (kind == WDOC_RK_SCRIPT && T->sub_js >= OKAI_MAX_JS_FETCH) ||
                     (kind == WDOC_RK_REQ && T->sub_req >= OKAI_MAX_REQ_FETCH);
        // every method goes out except the ones browsers forbid
        int unsupported = kind == WDOC_RK_REQ && (!strcmp(method, "CONNECT") || !strcmp(method, "TRACE") || !strcmp(method, "TRACK"));
        // glTF models are only ever fetched for WebGL, which okai does not have: skip the download
        if (kind == WDOC_RK_REQ && url_has_ext(url, ".glb", ".gltf")) {
            serial_printf("[okai] skipping 3D model (no WebGL): %s\n", url);
            sub_fail(T, id, url);
            continue;
        }
        if (capped || unsupported) {
            if (unsupported) serial_printf("[okai] %s request not supported: %s\n", method, url);
            sub_fail(T, id, url);
            continue;
        }
        if (iprefix(url, "data:")) {
            int bl = 0;
            char mime[64];
            char* bytes = wdoc_data_url(url, (int)strlen(url), &bl, mime, sizeof mime);
            struct job j;
            memset(&j, 0, sizeof j);
            j.op = JOB_FETCH_DONE;
            j.doc = T->doc;
            j.id = id;
            j.bytes = bytes;
            j.len = bytes ? bl : -1;
            j.charset = mime;
            j.status = bytes ? 200 : 0;
            j.final_url = url;
            run_job(&j);
            if (bytes) kfree(bytes);
            T->js_next_tick = 0;
            continue;
        }
        if (!url_is_http(url)) { sub_fail(T, id, url); continue; }
        if (kind == WDOC_RK_CSS) T->sub_css++;
        else if (kind == WDOC_RK_IMG) T->sub_img++;
        else if (kind == WDOC_RK_SCRIPT) T->sub_js++;
        else T->sub_req++;
        // captcha widgets announce themselves with their loader script; remember which
        // one this page uses so the bridge is asked for the right kind of token. The
        // widget iframes themselves (challenges.cloudflare.com/... without api.js)
        // must not set the kind.
        if (kind == WDOC_RK_SCRIPT && !T->captcha_kind) {
            if ((strstr(url, "google.com/recaptcha") || strstr(url, "/recaptcha/api.js") ||
                 strstr(url, "recaptcha/releases")) && !strstr(url, "challenges.cloudflare.com"))
                T->captcha_kind = CAP_RECAPTCHA;
            else if (strstr(url, "hcaptcha.com/1/api.js") || strstr(url, "hcaptcha.com/captcha"))
                T->captcha_kind = CAP_HCAPTCHA;
            else if (strstr(url, "challenges.cloudflare.com/turnstile/") && strstr(url, "api.js"))
                T->captcha_kind = CAP_TURNSTILE;
        }
        struct oreq* q = req_new(bi, ti, T->doc, id, url);
        if (q) q->cors = kind == WDOC_RK_REQ;
        // the site just consumed its turnstile token (the verdict POST): clear the delivered
        // flag so the bridge is asked again and the page gets a fresh token for the next
        // submit — the widget stays culled, so no challenge compute ever comes back
        if (T->tstl_done && strstr(url, "/api/verdict")) { T->tstl_done = 0; T->tstl_tick = 0; }
        serial_printf("[okai] sub-res fetch: %s %s (tab=%d)\n", kind_name(kind), url, ti);
        int r = -1;
        if (!q || (r = req_fetch(q, top_url_for(bi, ti, 1))) != 0) {
            if (q) q->used = 0;
            if (r != -4) sub_fail(T, id, url);   // -4: served from a built-in redirect resource
            continue;
        }
        T->sub_inflight++;
        return 1;
    }
}

// Follow a 3xx for the main document: T->url becomes the target. Returns 1
// if the caller should fetch it.
static int follow_redirect(int id, struct okai_tab* T, const struct resp_info* ri) {
    if (ri->status < 300 || ri->status > 399 || !ri->location[0]) return 0;
    if (T->redirect_count >= OKAI_MAX_REDIRECTS) return 0;
    char abs[OKAI_URL_LEN];
    if (wurl_resolve(T->url, ri->location, (int)strlen(ri->location), abs, sizeof abs) <= 0) return 0;
    if (!url_is_http(abs)) return 0;
    T->redirect_count++;
    if (ri->status != 307 && ri->status != 308) tab_post_clear(T);   // 301/302/303: the POST becomes a GET
    scopy(T->url, abs, OKAI_URL_LEN);
    // a redirect replaces the history entry (it is not a new page)
    if (T->history_count > 0) scopy(T->history[T->history_pos], T->url, OKAI_URL_LEN);
    T->is_https = url_is_https(T->url);
    okais[id].chrome_dirty = 1;
    serial_printf("[okai] redirect %d -> %s\n", T->redirect_count, abs);
    return 1;
}

static void main_loaded(int id, int tab, char* resp, int len) {
    struct okai_tab* T = &okais[id].tabs[tab];
    struct resp_info ri;
    parse_resp(resp, len, &ri);
    if (ri.status == 400 || ri.status == 431 || ri.status == 414)
        serial_printf("[okai] HTTP %d for a document: url len %d cookies %d: %s\n", ri.status, (int)strlen(T->url), wcookie_count(), T->url);
    int blen, heap;
    char* body = resp_body(resp, len, &ri, &blen, &heap);
    char* page = body;
    int plen = blen;
    int page_heap = 0;
    if (okai_fdbg && fdbg_match(T->url)) {
        serial_printf("[fdbg] < main %d %d ct=%s\n", ri.status, blen, ri.ctype);
        fdbg_body("main", (const uint8_t*)body, blen > 16384 ? 16384 : blen);   // TEMP probe: first 16 KB only (UART flooding)
    }
    // Non-HTML documents: plain text in a <pre>, images in an <img>.
    if (ri.ctype[0] && !iprefix(ri.ctype, "text/html") && !iprefix(ri.ctype, "application/xhtml")) {
        int is_img = iprefix(ri.ctype, "image/");
        int cap = is_img ? OKAI_URL_LEN * 2 + 512 : blen * 5 + 512;
        char* w = (char*)kmalloc((uint32_t)cap);
        if (w) {
            int n = html_put(w, 0, cap, "<!DOCTYPE html><html><head><meta charset=utf-8></head>");
            if (is_img) {
                n = html_put(w, n, cap, "<body style=\"margin:0;background:#0e0e0e;min-height:100vh;display:flex;"
                                        "align-items:center;justify-content:center\"><img src=\"");
                n = html_esc(w, n, cap, T->url);
                n = html_put(w, n, cap, "\" style=\"max-width:100%\"></body></html>");
            } else {
                n = html_put(w, n, cap, "<body><pre style=\"white-space:pre-wrap;margin:16px;font-size:14px\">");
                for (int i = 0; i < blen && n < cap - 16; i++) {
                    char c = body[i];
                    const char* e = c == '<' ? "&lt;" : c == '>' ? "&gt;" : c == '&' ? "&amp;" : 0;
                    if (e) while (*e) w[n++] = *e++;
                    else w[n++] = c;
                }
                n = html_put(w, n, cap, "</pre></body></html>");
            }
            page = w;
            plen = n;
            page_heap = 1;
        }
    }
    int was_preview = T->previewing, saved_scroll = T->scroll_y;
    if (was_preview) req_cancel_tab(id, tab);                          // what the preview was loading belongs to the old DOM
    tab_load_html(id, tab, page, plen, ri.charset[0] ? ri.charset : 0, okai_scripts_on);
    if (was_preview) T->scroll_y = saved_scroll;                       // the reader keeps their place
    struct wdom* dom = T->doc ? wdoc_dom(T->doc) : 0;
    serial_printf("[br] %sparse: count=%d len=%d dom_nodes=%d status=%d%s ctype=%s%s\n",
                  T->is_https ? "https " : "", dom ? dom->nn : 0, blen, dom ? dom->nn : 0,
                  ri.status, heap ? " gzip" : "", ri.ctype[0] ? ri.ctype : "-",
                  (T->doc && wdoc_js(T->doc)) ? " js" : "");
    if (page_heap) kfree(page);
    if (heap) kfree(body);
    T->load_state = dom ? 1 : -1;
    T->load_tick = tick_count;
    T->sub_landed = 0;
    // #fragment: scroll there once laid out
    {
        const char* hsh = 0;
        for (const char* p = T->url; *p; p++) if (*p == '#') { hsh = p + 1; break; }
        if (hsh && *hsh) scopy(T->pending_frag, hsh, sizeof T->pending_frag);
    }
    if (T->doc && wdoc_pending_css(T->doc) > 0) request_render(T, CSS_WAIT_TICKS);
    else request_render(T, 0);
    frames_sync(id, tab);                             // <iframe> elements of the new document
}

// A resource finished (st: 1 done, -1 failed, -2 truncated). Delivers it to
// the document and returns 0 — or returns 1 when the same resource should
// be fetched again from q->url (redirect / one-shot transport retry; the
// caller re-issues after releasing the old handle).
static int sub_done(struct okai_tab* T, struct oreq* q, int st, char* resp, int len) {
    int rid = q->sub_id;
    int kind = wdoc_res_kind(T->doc, rid);
    struct job j;
    memset(&j, 0, sizeof j);
    j.op = JOB_FETCH_DONE;
    j.doc = T->doc;
    j.id = rid;
    j.len = -1;
    j.final_url = q->url;
    int status = 0, blen = 0, heap = 0;
    char* body = 0;
    const char* rct = "";
    static char hdrs[8192];
    hdrs[0] = 0;
    if (st == 1 && resp && len > 0) {
        struct resp_info ri;
        parse_resp(resp, len, &ri);
        status = ri.status;
        rct = ri.ctype;
        store_cookies(q->url, resp, len);
        if (q->stream && q->s_state == 1) req_stream_step(q, resp, len, 1);       // the rest of the body
        else if (q->stream && q->s_state == 0) q->s_state = 2;
        // raw header lines (after the status line) for scripts (XHR
        // getResponseHeader, CORS)
        if (kind == WDOC_RK_REQ || kind == WDOC_RK_SCRIPT) {
            int he = header_end(resp, len);
            int s0 = 0;
            while (s0 < he && resp[s0] != '\n') s0++;
            s0++;
            int n = he > s0 ? he - s0 : 0;
            if (n > (int)sizeof hdrs - 1) n = (int)sizeof hdrs - 1;
            if (n > 0) memcpy(hdrs, resp + s0, n);
            hdrs[n > 0 ? n : 0] = 0;
            j.headers = hdrs;
        }
        if (status >= 300 && status <= 399 && ri.location[0] && q->redirects < 4) {
            char abs[OKAI_URL_LEN];
            if (wurl_resolve(q->url, ri.location, (int)strlen(ri.location), abs, sizeof abs) > 0 &&
                url_is_http(abs)) {
                q->redirects++;
                if (kind == WDOC_RK_REQ && (status == 303 || ((status == 301 || status == 302) && !q->as_get))) {
                    const char *m = "GET", *hs = 0, *bd = 0;
                    int bl = 0;
                    wdoc_fetch_info(T->doc, rid, &m, &hs, &bd, &bl);
                    if (strcmp(m, "GET") && strcmp(m, "HEAD")) q->as_get = 1;     // POST -> GET (303 for any method)
                }
                scopy(q->url, abs, OKAI_URL_LEN);
                serial_printf("[okai] sub-res redirect -> %s\n", abs);
                return 1;
            }
        } else if (q->stream && q->s_state == 1) {
            j.bytes = "";
            j.len = WDOC_STREAM_END;               // everything went out piece by piece
            j.status = status;
        } else if ((status >= 200 && status <= 299) || (kind == WDOC_RK_REQ && status >= 200)) {
            // requests see error statuses too (XHR status 404 + body)
            body = resp_body(resp, len, &ri, &blen, &heap);
            j.bytes = body;
            j.len = blen;
            j.charset = ri.ctype;
            j.status = status;
        }
    }
    if (status == 0 && !q->retried && !(q->stream && q->s_state == 1)) {
        // transport blip (reset, stale connection): retry once
        q->retried = 1;
        serial_printf("[okai] sub-res retry %s\n", q->url);
        return 1;
    }
    uint32_t jt0 = tick_count;
    run_job(&j);
    uint32_t jdt = tick_count - jt0;
    if (jdt >= 20)                                     // a response callback that cost real time (decode-heavy payloads)
        serial_printf("[okai] js job %ums %s\n", (unsigned)jdt * 10, q->url);
    if (heap) kfree(body);
    serial_printf("[okai] sub-res %s: status=%d %d bytes%s\n", kind_name(kind), status,
                  j.len, j.len < 0 ? " (failed)" : "");
    if (kind == WDOC_RK_REQ && status >= 400) {              // what the page actually sent (401 diagnostics)
        const char *m = "GET", *hs = 0, *bd = 0;
        int bl = 0;
        wdoc_fetch_info(T->doc, rid, &m, &hs, &bd, &bl);
        char hb[300];
        int hn = 0;
        for (const char* s = hs; s && *s && hn < (int)sizeof hb - 1; s++)
            hb[hn++] = (*s == '\r' || *s == '\n') ? '|' : *s;
        hb[hn] = 0;
        serial_printf("[okai] req %s %d blen=%d hdrs=%s\n", m, status, bl, hb);
        if (j.bytes && j.len > 0 && j.len <= 64) {
            char bb[72];
            int k = 0;
            for (int i2 = 0; i2 < j.len && k < 64; i2++) {
                unsigned char c = ((const unsigned char*)j.bytes)[i2];
                bb[k++] = (c >= 32 && c < 127) ? (char)c : '.';
            }
            bb[k] = 0;
            serial_printf("[okai] req body=%s\n", bb);
        }
    }
    if (okai_fdbg && fdbg_match(q->url)) {
        serial_printf("[fdbg] < %s %d %d ct=%s\n", kind_name(kind), status, j.len, rct);
        if (j.bytes && j.len > 0)
            // TEMP probe: the FIRST 16 KB of the body only — dumping every 8 KB chunk of a
            // multi-MB response floods the UART (the 2 MB program took ~3 min of serial)
            fdbg_body("res", (const uint8_t*)j.bytes, j.len > 16384 ? 16384 : j.len);
    }
    return 0;
}

// Bookkeeping once a resource is delivered (or given up).
static void sub_landed(struct okai_tab* T, int kind) {
    T->sub_landed++;
    if (kind == WDOC_RK_CSS) {
        if (wdoc_pending_css(T->doc) == 0) request_render(T, 0);
    } else if (kind == WDOC_RK_IMG) {
        if (T->first_paint || wdoc_pending_css(T->doc) == 0) request_render_bg(T, IMG_RENDER_TICKS);
    } else {
        T->js_next_tick = 0;   // a script/response arrived: pump the realm now
    }
}

// ---- page scripts ------------------------------------------------------------------

static void set_focus(int id, struct okai_tab* T, int node);
static void submit_form_node(int id, struct okai_tab* T, int form, int submitter, int fire_event);
static void navigate_ex(int id, const char* url, int push);
// who starts the next navigation (consumed by navigate_slot): the page a link / form / script came from, and whether a user
// gesture did it. Nothing set = typed address, reload or history (Sec-Fetch-Site: none, no Referer).
static char nav_ctx_from[OKAI_URL_LEN];
static int nav_ctx_user;
static void nav_ctx_set(const char* from, int user) { scopy(nav_ctx_from, from ? from : "", sizeof nav_ctx_from); nav_ctx_user = user; }
static void navigate_slot(int id, int slot, const char* url, int push);

// ---- window.postMessage between frames ----
// A script's outgoing messages (wjs_take_message) are handed to the realm of the frame they address. The receiving
// realm checks the target origin and builds the MessageEvent; the shell only moves bytes between documents.
// Service due timers + pending jobs from the engine pump (called mid-script every ~10 ms):
// the challenge's async chain awaits timer callbacks and worker replies, and those only ran
// at task boundaries before — a 55 ms ack measured 410 ms while the owner's VM callback ran
// for seconds. Nested wjs_run slice, same as js_pump but only for work that is due NOW.
void okai_pump_due(void) {
    static int in_pump;
    if (in_pump) return;
    in_pump = 1;
    for (int bi = 0; bi < MAX_OKAIS; bi++) {
        struct okai* b = okai_get(bi);
        if (!b) continue;
        for (int ti = 0; ti < OKAI_SLOTS; ti++) {
            if (!slot_valid(b, ti)) continue;
            struct okai_tab* T = &b->tabs[ti];
            if (!T->doc || T->load_state != 1 || T->closing) continue;
            struct wjs* js = wdoc_js(T->doc);
            if (!js || wjs_in_run(js)) continue;      // never nest into a realm that is mid-slice
            if (T->js_next_tick && (int)(tick_count - T->js_next_tick) < 0) continue;
            int due = wjs_next_due(js);
            if (due > 0) { T->js_next_tick = tick_count + (uint32_t)((due + 9) / 10); continue; }
            if (due < 0 && !wjs_pending_flags(js) && wjs_load_fired(js)) { T->js_next_tick = 0; continue; }   // idle and fully loaded (pending flags: a job on an idle realm changed the DOM — run once more to consume them)
            struct job j;
            memset(&j, 0, sizeof j);
            j.op = JOB_JS_RUN;
            j.doc = T->doc;
            j.len = 3;      // 30 ms nested slice
            run_job(&j);
            js_apply(bi, ti, j.result);
            T->js_next_tick = 0;
        }
    }
    in_pump = 0;
}
static void js_apply(int id, int tab, int flags);
static int slot_valid(struct okai* b, int slot);

// Tell a realm which child frames the windows it addresses through .frames / contentWindow have,
// refreshed before every realm run and before a delivered message runs: table 0 = its parent's
// children (a top-level document: its own children), 1 = its top's children, 2 = its own
// document's iframes. Each child carries its <iframe name="">, routing node id, origin
// (about:blank frames inherit the parent's origin), load epoch and document. A frame realm also
// sees itself in its parent's children (its own WindowProxy for parent.frames[window.name] comes
// from the prelude's FRAME_NAME check).
static void frame_push_siblings(int bi, int slot) {
    struct okai* b = &okais[bi];
    struct okai_tab* T = &b->tabs[slot];
    if (!T->doc) return;
    struct wjs* js = wdoc_js(T->doc);
    if (!js) return;
    int views[3];
    if (slot_is_frame(slot) && T->parent_slot >= 0) {
        views[0] = T->parent_slot;
        views[1] = (T->top_tab != T->parent_slot && T->top_tab >= 0 && T->top_tab < OKAI_SLOTS) ? T->top_tab : T->parent_slot;
    } else {
        views[0] = slot;                      // top-level document: parent/top views are its own children
        views[1] = slot;
    }
    views[2] = slot;                          // own children (contentWindow documents)
    for (int v = 0; v < 3; v++) {
        struct wjs_sib sb[WJS_SIB_MAX];
        int ns = 0;
        const char* purl = b->tabs[views[v]].url;
        for (int s = OKAI_MAX_TABS; s < OKAI_SLOTS && ns < WJS_SIB_MAX; s++) {
            struct okai_tab* F = &b->tabs[s];
            if (!F->frame_used || F->parent_slot != views[v] || !slot_valid(b, s)) continue;
            struct wjs_sib* e = &sb[ns++];
            scopy(e->name, F->frame_name, sizeof e->name);
            if (!strcmp(F->url, "about:blank") || !memcmp(F->url, "blob:", 5))
                url_origin(purl, e->origin, sizeof e->origin);    // inherited from the creator document
            else url_origin(F->url, e->origin, sizeof e->origin);
            e->node = F->parent_node;
            e->epoch = (int)F->load_tick;
            e->doc = F->doc;
        }
        wjs_set_siblings(js, v, sb, ns);
    }
    // ancestor documents (parent / top): the same-origin surface a nested frame's UI writes into
    if (slot_is_frame(slot) && T->parent_slot >= 0) {
        struct wjs_anc an[2];
        int na = 0;
        int slots2[2] = { T->parent_slot, T->top_tab };
        for (int v = 0; v < 2 && na < 2; v++) {
            int ps = slots2[v];
            if (ps < 0 || ps >= OKAI_SLOTS || !slot_valid(b, ps)) continue;
            struct okai_tab* PP = &b->tabs[ps];
            if (!PP->doc) continue;
            url_origin(PP->url, an[na].origin, sizeof an[na].origin);
            scopy(an[na].url, PP->url, sizeof an[na].url);
            an[na].epoch = (int)PP->load_tick;
            an[na].doc = PP->doc;
            na++;
        }
        wjs_set_ancestors(js, an, na);
    }
}

static void frames_route_messages(int bi, int slot);
// Deliver one routed message to a ready destination realm (the shell only moves bytes between
// documents; the receiving realm checks the target origin and builds the MessageEvent).
static void frame_deliver_msg(int bi, int dst, int src_kind, int src_node, const char* from, const char* target, char* data, int len) {
    struct okai* b = &okais[bi];
    struct okai_tab* D = &b->tabs[dst];
    frame_push_siblings(bi, dst);                     // the handler may resolve frames[] itself
    struct job j;
    memset(&j, 0, sizeof j);
    j.op = JOB_JS_MESSAGE;
    j.doc = D->doc;
    j.bytes = data;
    j.len = len;
    j.url = from;
    j.charset = target;
    j.x = src_kind;
    j.y = src_node;
    run_job(&j);
    js_apply(bi, dst, j.result);
    D->js_next_tick = 0;
}

// Queue a message for a frame slot that exists but has no active document yet.
static void frame_pend_msg(int bi, int dst, int src_kind, int src_node, const char* from, const char* target, char* data, int len) {
    for (int i = 0; i < OKAI_PEND_MAX; i++) {
        struct okai_pend* p = &okai_pend[i];
        if (p->used) continue;
        p->used = 1; p->bi = bi; p->dst = dst;
        p->src_kind = src_kind; p->src_node = src_node;
        scopy(p->from, from, sizeof p->from);
        scopy(p->target, target, sizeof p->target);
        p->data = data; p->len = len;
        return;
    }
    kfree(data);                                      // queue full: dropped, as a busy browser may
}

// Deliver queued messages whose destination document became active. Runs after every realm run.
static void frames_flush_pending(int bi) {
    static int depth;
    if (depth > 2) return;
    depth++;
    for (int i = 0; i < OKAI_PEND_MAX; i++) {
        struct okai_pend* p = &okai_pend[i];
        if (!p->used || p->bi != bi) continue;
        struct okai* b = &okais[bi];
        if (p->dst < 0 || p->dst >= OKAI_SLOTS || !b->tabs[p->dst].frame_used) { p->used = 0; kfree(p->data); p->data = 0; continue; }
        struct okai_tab* D = &b->tabs[p->dst];
        if (!(D->doc && D->load_state == 1 && wdoc_js(D->doc))) continue;
        p->used = 0;
        char* data = p->data; int len = p->len; p->data = 0;
        frame_deliver_msg(bi, p->dst, p->src_kind, p->src_node, p->from, p->target, data, len);
        kfree(data);
    }
    depth--;
}

static void frames_route_messages(int bi, int slot) {
    static int depth;
    struct okai* b = &okais[bi];
    struct okai_tab* S = &b->tabs[slot];
    if (!S->doc || depth > 3) return;
    struct wjs* sjs = wdoc_js(S->doc);
    if (!sjs) return;
    int kind, node, guard = 0, len;
    char target[160], from[160];
    char* data;
    depth++;
    while (guard++ < 32 && wjs_take_message(sjs, &kind, &node, target, sizeof target, &data, &len)) {
        url_origin(S->url, from, sizeof from);
        int dst = -1, src_kind = 0, src_node = -1;
        if (kind == 2) {
            for (int s2 = OKAI_MAX_TABS; s2 < OKAI_SLOTS; s2++)
                if (b->tabs[s2].frame_used && b->tabs[s2].parent_slot == slot && b->tabs[s2].parent_node == node) { dst = s2; break; }
            src_kind = 0;
        } else if (kind == 3) {
            // to a sibling: a child of MY parent whose <iframe> element is `node` in the parent
            // document. The receiver sees the sender as its own sibling (its parent's child).
            int P = S->parent_slot;
            if (P >= 0) for (int s2 = OKAI_MAX_TABS; s2 < OKAI_SLOTS; s2++)
                if (b->tabs[s2].frame_used && b->tabs[s2].parent_slot == P && b->tabs[s2].parent_node == node) { dst = s2; break; }
            src_kind = 3;
            src_node = S->parent_node;
        } else if (slot_is_frame(slot)) {
            dst = kind == 1 ? S->top_tab : S->parent_slot;
            int cur = slot;
            while (b->tabs[cur].parent_slot != dst && slot_is_frame(b->tabs[cur].parent_slot)) cur = b->tabs[cur].parent_slot;
            src_kind = 2;
            src_node = b->tabs[cur].parent_node;
        }
        struct okai_tab* D = dst >= 0 ? &b->tabs[dst] : 0;
        if (D && D->doc && D->load_state == 1 && wdoc_js(D->doc) && (!slot_is_frame(dst) || D->frame_used)) {
            frame_deliver_msg(bi, dst, src_kind, src_node, from, target, data, len);
            kfree(data);
        } else if (D && slot_is_frame(dst) && D->frame_used) {
            frame_pend_msg(bi, dst, src_kind, src_node, from, target, data, len);   // first document gets it
        } else {
            kfree(data);
        }
    }
    depth--;
}

// Apply what a realm entry asked for (WJS_* flags).
static void js_apply(int id, int tab, int flags) {
    struct okai* b = &okais[id];
    frames_flush_pending(id);
    struct okai_tab* T = &b->tabs[tab];
    if (!T->doc) return;
    struct wjs* js = wdoc_js(T->doc);
    if (!js) return;
    int active = slot_is_active(b, tab);
    int frame = slot_is_frame(tab);
    if (flags & WJS_FRAMES) frames_sync(id, tab);   // script-inserted/retargeted <iframe>: sync its slot in the same pump (widget bootstraps)
    if (flags & WJS_TITLE) {
        const char* t = wdoc_title(T->doc);
        scopy(T->title, t && t[0] ? t : T->url, sizeof T->title);
        if (active && !frame) window_set_title(b->win_id, T->title);
        b->chrome_dirty = 1;
    }
    if (flags & WJS_URL) {
        scopy(T->url, wdoc_url(T->doc), OKAI_URL_LEN);
        if (T->history_count > 0 && !frame) scopy(T->history[T->history_pos], T->url, OKAI_URL_LEN);
        b->chrome_dirty = 1;
        serial_printf("[okai] script URL -> %s\n", T->url);
    }
    if (flags & WJS_FOCUS) {
        int node;
        if (wjs_take_focus(js, &node) && active) { serial_printf("[okai] page script asked for focus: node %d\n", node); set_focus(id, T, node); }
    }
    if (flags & WJS_SCROLL) {
        int y;
        if (wjs_take_scroll(js, &y)) {
            if (active && !frame && T->first_paint) scroll_to(id, y);
            else { T->scroll_y = y; if (frame) request_render(T, 0); }
        }
    }
    if (flags & WJS_DIRTY) {
        if (T->first_paint) request_render_bg(T, 15);
        else if (wdoc_pending_css(T->doc) == 0) request_render(T, 0);
        if ((int)(tick_count - T->frames_sync_tick) >= 0) {       // scripts add / remove / retarget <iframe> elements
            T->frames_sync_tick = tick_count + 20;
            frames_sync(id, tab);
        }
    }
    if (flags & WJS_NAV) {
        static char u[OKAI_URL_LEN];
        int rep = 0, nav_frame = 0;
        if (wjs_take_nav(js, u, sizeof u, &rep, &nav_frame) && (active || frame) && T->load_state == 1) {
            int dst = tab;
            if (nav_frame) {
                // A same-origin frame set parent.location / top.location (DDG's /post3.html
                // redirect helper does exactly this). Only the shell knows the target slot,
                // so resolve it here and re-check that both documents share an origin.
                dst = nav_frame == 1 ? T->parent_slot : T->top_tab;
                char o1[160], o2[160];
                if (dst == tab || dst < 0 || dst >= OKAI_SLOTS || !b->tabs[dst].doc || b->tabs[dst].load_state != 1) dst = -1;
                if (dst >= 0) {
                    url_origin(T->url, o1, sizeof o1);
                    url_origin(b->tabs[dst].url, o2, sizeof o2);
                    if (strcmp(o1, o2)) dst = -1;
                }
                if (dst < 0) serial_printf("[okai] cross-frame navigation refused -> %s\n", u);
                else {
                    serial_printf("[okai] frame navigation -> %s\n", u);
                    nav_ctx_set(b->tabs[dst].url, 1);
                    navigate_slot(id, dst, u, !rep && !slot_is_frame(dst));
                }
            } else if (!strncmp(u, "#submit:", 8)) {
                int f = 0, btn = 0, neg = 0, k = 8;
                while (u[k] >= '0' && u[k] <= '9') f = f * 10 + (u[k++] - '0');
                if (u[k] == ':') k++;
                if (u[k] == '-') { neg = 1; k++; }
                while (u[k] >= '0' && u[k] <= '9') btn = btn * 10 + (u[k++] - '0');
                submit_form_node(id, T, f, neg ? -1 : btn, 0);
            } else if (!strncmp(u, "#hist:", 6)) {
                if (!frame) {
                    if (u[6] == '-') okai_nav_back(id);
                    else okai_nav_fwd(id);
                }
            } else {
                serial_printf("[okai] script navigation%s -> %s\n", frame ? " (frame)" : "", u);
                nav_ctx_set(T->url, 0);
                navigate_slot(id, tab, u, !rep && !frame);
            }
        }
    }
    frames_route_messages(id, tab);
}

// Dispatch a UI event to the page (node -1 = window). Returns 1 when a
// listener called preventDefault().
static int js_event(int id, struct okai_tab* T, int node, const char* type, int x, int y, int button, int key) {
    if (!T->doc || !wdoc_js(T->doc) || T->load_state != 1) return 0;
    struct job j;
    memset(&j, 0, sizeof j);
    j.op = JOB_JS_EVENT;
    j.doc = T->doc;
    j.id = node;
    j.type = type;
    j.x = x;
    j.y = y;
    j.button = button;
    j.key = key;
    run_job(&j);
    js_apply(id, (int)(T - okais[id].tabs), j.result);
    T->js_next_tick = 0;
    return j.h;
}

// Run due scripts/timers/frames for every loaded tab (background tabs at
// most once a second).
static uint32_t jsdbg_run[32], jsdbg_ms[32];   // [JSPUMP-DBG]
void okai_jsdbg_dump(void) {   // [JSPUMP-DBG]
    int any = 0;
    for (int i = 0; i < 32; i++) if (jsdbg_run[i] || jsdbg_ms[i]) any = 1;
    if (!any) return;
    serial_printf("[jsdbg]");
    for (int i = 0; i < 32; i++) if (jsdbg_run[i] || jsdbg_ms[i]) {
        serial_printf(" s%d:%u/%ums", i, jsdbg_run[i], jsdbg_ms[i]);
        jsdbg_run[i] = jsdbg_ms[i] = 0;
    }
    serial_printf("\n");
}
static void js_pump(void) {
    for (int bi = 0; bi < MAX_OKAIS; bi++) {
        struct okai* b = okai_get(bi);
        if (!b) continue;
        for (int ti = 0; ti < OKAI_SLOTS; ti++) {
            if (!slot_valid(b, ti)) continue;
            struct okai_tab* T = &b->tabs[ti];
            if (!T->doc || T->load_state != 1 || T->closing) continue;
            struct wjs* js = wdoc_js(T->doc);
            if (slot_is_frame(ti) && T->parent_slot >= 0 && !T->frame_load_notified) {
                // the frame document is done: fire load on the parent's <iframe> (captcha widgets, lazy
                // embeds). Script-less frame documents have no realm at all (doc_wants_scripts) — their
                // document is complete as soon as it is parsed.
                struct wjs* fjs = wdoc_js(T->doc);
                if (!fjs || wjs_load_fired(fjs)) {
                    T->frame_load_notified = 1;
                    struct okai_tab* P = &b->tabs[T->parent_slot];
                    if (P->doc && wdoc_js(P->doc)) wjs_iframe_event(wdoc_js(P->doc), T->parent_node, 1);
                }
            }
            if (!js) continue;
            {   // Turnstile + reCAPTCHA widget frames: once the realm has spent ~2 s of CPU (its
                // bootstrap, async challenge script and rendered UI fit in that), park it. The
                // challenge hooks would otherwise burn 40-360 s of CPU per task and make the
                // whole page stutter (clicking the reCAPTCHA box froze the desktop 10-20 s);
                // the bridge does the attestation instead, the rendered widget UI stays and
                // the parked realm just idles.
                if (slot_is_frame(ti) && T->frame_used && T->js_ms_spent > 2000 &&
                    (strstr(T->url, "challenges.cloudflare.com") ||
                     strstr(T->url, "recaptcha/api2/anchor") ||
                     strstr(T->url, "recaptcha/enterprise/anchor") ||
                     strstr(T->url, "recaptcha/api2/bframe") ||
                     strstr(T->url, "recaptcha/enterprise/bframe"))) {
                    T->js_next_tick = tick_count + 1000;
                    continue;
                }
            }
            int active = slot_is_active(b, ti);
            if (T->pending_keypress && !wjs_in_run(js)) {
                // a keypress(Enter) that was parked while the realm was mid-run: dispatch it now
                int pfn = T->pending_keypress - 1;
                T->pending_keypress = 0;
                if (!js_event(bi, T, pfn, "keypress", 0, 0, 0, 13)) {
                    if (wjs_in_run(js)) T->pending_keypress = pfn + 1;   // still busy: keep waiting
                    else submit_form(bi, T, pfn);                        // dispatched, unhandled: the old fallback
                }
            }
            if (T->js_next_tick && (int)(tick_count - T->js_next_tick) < 0) continue;
            if (T->js_scroll_evt && active) {
                T->js_scroll_evt = 0;
                js_event(bi, T, 0, "scroll", 0, 0, 0, 0);
            }
            int due = wjs_next_due(js);
            if (due < 0 && !wjs_pending_flags(js) && wjs_load_fired(js)) { T->js_next_tick = 0; continue; }   // idle and fully loaded (pending flags: a job on an idle realm changed the DOM — run once more to consume them)
            if (due < 0) due = 0;             // not yet past its window load: one more run fires it (frame realms go idle first)
            if (due > 0) {
                T->js_next_tick = tick_count + (uint32_t)((due + 9) / 10);
                if (!active && due < 1000) T->js_next_tick = tick_count + 100;
                continue;
            }
            struct job j;
            memset(&j, 0, sizeof j);
            j.op = JOB_JS_RUN;
            j.doc = T->doc;
            j.len = active ? 60 : 20;   // ms budget per pump
            uint32_t t0 = tick_count;
            frame_push_siblings(bi, ti);              // parent.frames / top.frames see the current frame tree
            run_job(&j);
            if (tick_count - t0 >= 10)
                serial_printf("[okai] js tab=%d ran %dms (stack %dKB)\n", ti, (int)(tick_count - t0) * 10,
                              engine_stack_hwm_kb());
            // [JSPUMP-DBG]
            jsdbg_run[ti < 32 ? ti : 31]++;
            jsdbg_ms[ti < 32 ? ti : 31] += (uint32_t)(tick_count - t0) * 10;
            if (slot_is_frame(ti)) T->js_ms_spent += (uint32_t)(tick_count - t0) * 10;
            T->js_next_tick = active ? 0 : tick_count + 100;
            js_apply(bi, ti, j.result);
        }
    }
}

// Media sessions (<video>/<audio>): playback is driven from here, not from page scripts. New
// video frames are painted straight into the page surface (only the video's rectangle) and
// pushed to the screen as a dirty rectangle.
#define MEDIA_RECTS 8
static uint32_t media_next[MAX_OKAIS][OKAI_MAX_TABS];   // earliest tick of the next look at an idle session

// Video frame-rate counter (shell `vidfps`): once a second the decoder's numbers (frames handed to the page, dropped, longest gap) are
// joined with what happened on this side - frames painted into the page picture and frames that actually reached the framebuffer flush
// (okai_note_flush from the desktop loop) - printed on the video's corner and to the serial log as `[vidfps]`.
static int vid_overlay_on = 1;
static uint32_t vid_paints, vid_scr, vid_paints_last, vid_scr_last, vid_next_tick;
static int vid_flush_pending;
static char vid_text[80];
void okai_vidfps_set(int on) { vid_overlay_on = on; }
int okai_vidfps_get(void) { return vid_overlay_on; }
// prefers-color-scheme flipped (shell `scheme`): restyle every live document
// (tabs and frame slots) — eval_mqs reruns on the next style pass, so marking
// the docs dirty is all the engine needs.
void okai_set_color_scheme(int dark) {
    css_set_color_scheme(dark);
    for (int i = 0; i < MAX_OKAIS; i++) {
        struct okai* b = &okais[i];
        if (b->win_id < 0) continue;
        for (int s = 0; s < OKAI_SLOTS; s++) {
            struct okai_tab* T = &b->tabs[s];
            if (!T->doc) continue;
            wdoc_invalidate(T->doc);
            if (s == b->active_tab) request_render(T, 0);
        }
    }
}
void okai_note_flush(void) { if (vid_flush_pending) { vid_flush_pending = 0; vid_scr++; } }
static void vid_put(char* d, int* n, const char* s) { while (*s && *n < 78) d[(*n)++] = *s++; d[*n] = 0; }
static void vid_putu(char* d, int* n, uint32_t v) {
    char t[12]; int k = 0;
    do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v && k < 11);
    while (k && *n < 78) d[(*n)++] = t[--k];
    d[*n] = 0;
}
static void vid_second(void) {
    if ((int)(tick_count - vid_next_tick) < 0) return;
    vid_next_tick = tick_count + 100;
    struct wjs_vidstat st;
    if (!wjs_media_vidstat(&st)) { vid_paints_last = vid_paints; vid_scr_last = vid_scr; return; }
    uint32_t paint = vid_paints - vid_paints_last, scr = vid_scr - vid_scr_last;
    vid_paints_last = vid_paints; vid_scr_last = vid_scr;
    int n = 0;
    vid_text[0] = 0;
    vid_put(vid_text, &n, "dec "); vid_putu(vid_text, &n, st.shown);
    vid_put(vid_text, &n, "  scr "); vid_putu(vid_text, &n, scr);
    vid_put(vid_text, &n, "  drop "); vid_putu(vid_text, &n, st.dropped);
    vid_put(vid_text, &n, "  gap "); vid_putu(vid_text, &n, st.gap_ms); vid_put(vid_text, &n, "ms");
    vid_put(vid_text, &n, "  buf "); vid_putu(vid_text, &n, st.ahead_ms / 1000); vid_put(vid_text, &n, "."); vid_putu(vid_text, &n, st.ahead_ms / 100 % 10); vid_put(vid_text, &n, "s");
    // Three clocks to tell "the tick counter is slow" from "the sound card runs fast": the media clock (the card), rtc (the 100 Hz tick
    // counter, seconds) and tsc (the CPU's cycle counter, ms: real time on every hypervisor, calibrated once at boot).
    uint32_t tsc_ms = 0;
    {
        uint32_t lo, hi, mhz = cpufreq_tsc_mhz();
        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        if (mhz) tsc_ms = (uint32_t)((((uint64_t)hi << 32 | lo) / ((uint64_t)mhz * 1000)) % 100000000u);
    }
    serial_printf("[vidfps] dec %u paint %u scr %u drop %u gap %ums decode %u.%u + convert %u.%u ms tiles own %u helped %u kcyc/frame tiles %u (sum %u max %u) lf %u ext %u clock %dms underruns %u buffered %ums rtc %u tsc %ums\n", st.shown, paint, scr, st.dropped,
                  st.gap_ms, st.dec_x10 / 10, st.dec_x10 % 10, st.cvt_x10 / 10, st.cvt_x10 % 10, st.tiles_own, st.tiles_help, st.kc_tiles, st.kc_tsum, st.kc_tmax, st.kc_lf, st.kc_ext, st.clock_ms, st.underruns, st.ahead_ms, (unsigned)(okai_epoch() % 100000), tsc_ms);
}
// A frame that was decoded while a page script runs (wjs_media_tick): copy it into the page picture and put it on the screen now.
// Only its rectangle is touched and nothing of the page is called; the normal media_pump repaints it with the page's overlays later.
static void present_pending_video(void) {
    struct wjs_present p;
    if (!wjs_media_take_present(&p)) return;
    for (int bi = 0; bi < MAX_OKAIS; bi++) {
        struct okai* b = okai_get(bi);
        if (!b || !b->page_px) continue;
        for (int ti = 0; ti < b->tab_count; ti++) {
            struct okai_tab* T = &b->tabs[ti];
            if (T->doc != p.doc || ti != b->active_tab || !T->first_paint || T->closing) continue;
            struct wsurf s;
            surf_of(b, &s);
            int y0 = p.y - (p.fixed ? 0 : T->scroll_y);
            int x0 = p.x, x1 = p.x + p.w, y1 = y0 + p.h;
            int cx0 = x0 < 0 ? 0 : x0, cy0 = y0 < 0 ? 0 : y0;
            if (x1 > s.w) x1 = s.w;
            if (y1 > s.h) y1 = s.h;
            if (cx0 >= x1 || cy0 >= y1) return;
            for (int y = cy0; y < y1; y++)
                memcpy(s.px + (size_t)y * (size_t)s.stride + cx0, p.px + (size_t)(y - y0) * (size_t)p.w + (size_t)(cx0 - x0), (size_t)(x1 - cx0) * 4);
            vid_paints++;
            vid_flush_pending = 1;
            window_dirty_pixels(b->win_id, cx0, cy0, x1 - cx0, y1 - cy0);
            desktop_present_window(b->win_id);
            return;
        }
    }
}

static void media_pump(void) {
    static struct wjs_rect rects[MEDIA_RECTS];
    vid_second();
    for (int bi = 0; bi < MAX_OKAIS; bi++) {
        struct okai* b = okai_get(bi);
        if (!b) continue;
        for (int ti = 0; ti < b->tab_count; ti++) {
            struct okai_tab* T = &b->tabs[ti];
            if (!T->doc || T->load_state != 1 || T->closing) continue;
            struct wjs* js = wdoc_js(T->doc);
            int active = js && wjs_media_active(js);
            if (!active) {
                if (!js || !wjs_media_any(js)) continue;
                // paused / waiting sessions have nothing to do between page calls: look at them ten times a second
                // (a pass costs a stack switch plus a poll of every session: once per main-loop pass was 70% of a CPU)
                if ((int)(tick_count - media_next[bi][ti]) < 0) continue;
                media_next[bi][ti] = tick_count + 10;
            }
            struct job j;
            memset(&j, 0, sizeof j);
            j.op = JOB_MEDIA;
            j.doc = T->doc;
            j.rects = rects;
            j.len = MEDIA_RECTS;
            run_job(&j);
            if (j.result) request_render(T, 0);
            // (a pending render does not stop the video: its rectangle is painted from the layout on screen)
            if (ti != b->active_tab || !b->page_px || !T->first_paint) continue;
            for (int k = 0; k < j.nrects; k++) {
                int x0 = rects[k].x, x1 = rects[k].x + rects[k].w;
                int y0 = rects[k].y - (rects[k].fixed ? 0 : T->scroll_y), y1 = y0 + rects[k].h;
                if (x0 < 0) x0 = 0;
                if (y0 < 0) y0 = 0;
                if (x1 > b->page_w) x1 = b->page_w;
                if (y1 > b->page_h) y1 = b->page_h;
                if (x0 >= x1 || y0 >= y1) continue;
                struct wsurf s;
                surf_of(b, &s);
                s.cx0 = x0; s.cx1 = x1; s.cy0 = y0; s.cy1 = y1;
                struct job p;
                memset(&p, 0, sizeof p);
                p.op = JOB_PAINT_STALE;
                p.doc = T->doc;
                p.surf = &s;
                p.scroll = T->scroll_y;
                run_job(&p);
                vid_paints++;
                vid_flush_pending = 1;
                if (vid_overlay_on && vid_text[0]) {              // counter on the video's corner (inside the clip: only this rect is touched)
                    int tw = ui_text_w(14, 1, vid_text, (int)strlen(vid_text));
                    int ox = x0 + 8, oy = y0 + 8;
                    if (ox + tw + 16 <= x1 && oy + 26 <= y1) {
                        ui_rrect(&s, ox, oy, tw + 16, 24, 6, 0xB0000000u);
                        ui_text_draw(&s, ox + 8, oy + 12, 14, 1, 0xFFFFFFFFu, vid_text, (int)strlen(vid_text), tw + 4, 0x00000000u);
                    }
                }
                window_dirty_pixels(b->win_id, x0, y0, x1 - x0, y1 - y0);
            }
        }
    }
}

// Re-issue a request record for cur.url (redirect / retry / fallback).
// Returns 1 if it is in flight again.
static int req_reissue(const struct oreq* cur, const char* top) {
    struct oreq* q = req_new(cur->bi, cur->tab, cur->doc, cur->sub_id, cur->url);
    if (!q) return 0;
    q->redirects = cur->redirects;
    q->retried = cur->retried;
    q->cors = cur->cors;
    q->as_get = cur->as_get;
    q->post = cur->post;
    q->post_len = cur->post_len;
    q->post_ref = cur->post_ref;
    if (req_fetch(q, top) != 0) { q->used = 0; return 0; }
    return 1;
}

// A resource request finished. `cur` is a detached copy of its record (the
// table slot is already free: delivering may run scripts that navigate,
// and navigation cancels the tab's requests).
static void sub_complete(struct okai_tab* T, struct oreq* cur, int st, char* resp, int len) {
    int kind = wdoc_res_kind(T->doc, cur->sub_id);
    if (st == -2) serial_puts("[okai] TLS sub-resource truncated, skipping\n");
    int again = sub_done(T, cur, st, resp, len);
    fetch_end(cur->h);
    cur->h = -1;
    if (again) {
        if (req_reissue(cur, top_url_for(cur->bi, cur->tab, 1))) return;   // still in flight (sub_inflight unchanged)
        sub_fail(T, cur->sub_id, cur->url);
    }
    T->sub_inflight--;
    sub_landed(T, kind);
    // a script/response landed: let the page run first so the scripts it
    // inserts are queued ahead of the remaining images
    if (kind == WDOC_RK_SCRIPT || kind == WDOC_RK_REQ) js_pump();
    if (T->doc && T->sub_inflight <= 0 && wdoc_pending(T->doc) == 0) {
        T->sub_inflight = 0;
        request_render(T, 0);
        serial_printf("[okai] sub-res done: %d css, %d img\n", T->sub_css, T->sub_img);
    }
}

// The main document request finished (cur: detached record).
static void main_complete(int bi, int tab, struct oreq* cur, int st, char* resp, int len) {
    struct okai* b = &okais[bi];
    struct okai_tab* T = &b->tabs[tab];
    if (st == -2) {
        fetch_end(cur->h);
        serial_printf("[okai] TLS response truncated for %s, no HTTP fallback\n", T->url);
        T->truncated = 1;
        show_error(bi, tab);
        return;
    }
    if (st == 1) {
        struct resp_info ri;
        parse_resp(resp, len, &ri);
        store_cookies(T->url, resp, len);
        if (follow_redirect(bi, T, &ri)) {
            fetch_end(cur->h);
            scopy(cur->url, T->url, OKAI_URL_LEN);
            cur->post = T->post_body;                      // still there after a 307/308, gone after 301/302/303
            cur->post_len = T->post_len;
            cur->post_ref = T->post_ref;
            if (!req_reissue(cur, top_url_for(bi, tab, 0))) show_error(bi, tab);
            return;
        }
        main_loaded(bi, tab, resp, len);   // resources start from okai_poll
        fetch_end(cur->h);
        return;
    }
    // st == -1: the fetch gave up.
    int fr = fetch_fail_reason(cur->h);
    int fdetail = fetch_fail_detail(cur->h);
    int unaccepted = fetch_offer_unaccepted(cur->h);
    fetch_end(cur->h);
    if (T->is_https) {
        // Classify: certificate failures AND secure-channel failures MUST NOT
        // fall back to plain HTTP — a MITM can force that downgrade by killing
        // the handshake. Only transport failures (timeout / unreachable / no A
        // record) downgrade. Cert problems render the SECURITY WARNING;
        // everything else renders a connection error — never the cert warning.
        int cert_fail = (fr == TLS_FAIL_CERT || fr == TLS_FAIL_HOSTNAME);
        int conn_fail = (fr == TLS_FAIL_PROTO || fr == TLS_FAIL_MAC || fr == TLS_FAIL_ALERT ||
                         fr == TLS_FAIL_RNG || fr == TLS_FAIL_OVERFLOW);
        if (cert_fail) {
            serial_printf("[okai] TLS cert failure (reason=%d), no HTTP fallback for %s\n", fr, T->url);
            T->cert_failed = 1;
            T->cert_detail = fdetail;
        } else if (conn_fail) {
            // Resumption fallback first: if the server aborted our PSK
            // resumption, retry with a full handshake (same origin, not a
            // downgrade). Only resumption-abort signatures retry.
            if (T->conn_retries < OKAI_CONN_MAX_RETRIES &&
                (fr == TLS_FAIL_PROTO || fr == TLS_FAIL_ALERT || fr == TLS_FAIL_MAC)) {
                T->conn_retries++;
                if (unaccepted) {
                    char host[128];
                    if (wurl_host(T->url, host, sizeof host) > 0) tls_ticket_drop(host);
                    serial_printf("[okai] resumption aborted, retrying full handshake: %s\n", T->url);
                } else {
                    serial_printf("[okai] fetch failed, retrying (%d/%d): %s\n",
                                  T->conn_retries, OKAI_CONN_MAX_RETRIES, T->url);
                }
                serial_printf("[okai] resumption retry in flight for %s\n", T->url);
                scopy(cur->url, T->url, OKAI_URL_LEN);
                if (req_reissue(cur, top_url_for(bi, tab, 0))) return;
            } else {
                serial_printf("[okai] TLS connection failure (reason=%d), no HTTP fallback for %s\n", fr, T->url);
                T->conn_failed = 1;
                T->conn_kind = (fr == TLS_FAIL_OVERFLOW) ? OKAI_CONN_TOOLARGE : OKAI_CONN_PROTO;
            }
        } else if (!T->https_fell_back) {
            // transport failure: one-time plain-HTTP retry (http-only hosts)
            T->https_fell_back = 1;
            okai_rewrite_scheme_http(T->url);
            if (T->history_count > 0) scopy(T->history[T->history_pos], T->url, OKAI_URL_LEN);
            T->is_https = 0;
            b->chrome_dirty = 1;
            serial_printf("[okai] https failed, retrying http: %s\n", T->url);
            serial_printf("[okai] http fallback in flight for %s\n", T->url);
            scopy(cur->url, T->url, OKAI_URL_LEN);
            if (req_reissue(cur, top_url_for(bi, tab, 0))) return;
        }
    }
    show_error(bi, tab);
}

// Check one request for completion.
static void req_poll(struct oreq* q) {
    if (q->sub_id >= 0 && q->doc && wdoc_res_cancelled(q->doc, q->sub_id)) {
        struct oreq cur = *q;      // detach, end the transfer (an HTTP/2 stream is reset, an HTTP/1.1 connection closed)
        q->used = 0;
        q->h = -1;
        fetch_end(cur.h);
        serial_printf("[okai] request cancelled by the page: %s\n", cur.url);
        struct okai* b = okai_get(cur.bi);
        if (!b || cur.tab < 0 || cur.tab >= OKAI_SLOTS || !slot_valid(b, cur.tab)) return;
        struct okai_tab* T = &b->tabs[cur.tab];
        if (T->doc != cur.doc || T->closing) return;
        wdoc_fetch_done2(T->doc, cur.sub_id, 0, -1, 0, 0, 0, 0);
        T->sub_inflight--;
        sub_landed(T, WDOC_RK_REQ);
        return;
    }
    static int okai_reqpoll_trace = 1;   // TEMP probe (1 = on)
    int fst = fetch_status(q->h);
    if (fst != FETCH_RUNNING && okai_reqpoll_trace) {
        struct wjs* jsdbg = q->sub_id >= 0 && q->doc ? wdoc_js(q->doc) : 0;
        serial_printf("[okai] reqpoll tab=%d fst=%d ir=%d url=%s\n", q->tab, fst, jsdbg ? wjs_in_run(jsdbg) : -1, q->url);
    }
    if (fst == FETCH_RUNNING) return;
    // NOTE: deliveries DO nest into a mid-slice realm (that is what okai_poll_deliveries is for):
    // the challenge's await chains only progress when the fetch/XHR callback runs while its realm's
    // script VM is suspended at the await. Script-resource deliveries just flip the state to SS_READY
    // and the realm's own script loop (which is mid-iteration) picks the script up in order.
    struct oreq cur = *q;          // detach: the slot is free from here on
    q->used = 0;
    q->h = -1;
    struct okai* b = okai_get(cur.bi);
    if (!b || cur.tab < 0 || cur.tab >= OKAI_SLOTS || !slot_valid(b, cur.tab)) { fetch_end(cur.h); return; }
    struct okai_tab* T = &b->tabs[cur.tab];
    char* resp = 0;
    int len = 0, st = -1;          // 1 done, -1 failed, -2 truncated
    if (fst == FETCH_DONE) {
        resp = fetch_response(cur.h, &len);
        st = (resp && len > 0) ? 1 : -1;
        // Truncation integrity (cryptoholes #1): without an authenticated
        // close_notify, HTTP framing must prove the message complete.
        if (st == 1 && cur.https && !fetch_saw_close(cur.h) &&
            tls_response_complete((const uint8_t*)resp, (uint32_t)len) == TLS_RESP_SHORT)
            st = -2;
    }
    if (cur.sub_id >= 0) {
        if (T->doc != cur.doc || T->closing) {
            serial_printf("[okai] sub-res dropped (doc replaced) tab=%d url=%s\n", cur.tab, cur.url);
            fetch_end(cur.h); return; }   // document replaced
        sub_complete(T, &cur, st, resp, len);
    } else {
        main_complete(cur.bi, cur.tab, &cur, st, resp, len);
    }
}

// Deliver completed fetches only (called from okai_poll and from the engine pump during a
// long page script: the challenge's async chain awaits network results, and deliveries
// otherwise wait for the whole task to end — which under the raised budgets can be minutes).
// Delivery runs the page's fetch callback (nested engine work, like sub_complete always did).
void okai_poll_deliveries(void) {
    for (int i = 0; i < FETCH_MAX; i++)
        if (reqs[i].used && reqs[i].h >= 0) req_poll(&reqs[i]);
    for (int i = 0; i < FETCH_MAX; i++)
        if (reqs[i].used && reqs[i].h >= 0 && reqs[i].stream) req_stream(&reqs[i]);
}

// Pump-side repaints: pending coalesced renders, the css animation clock and frame-slot
// repaints, called from the engine pump while a page script holds the main loop (the
// challenge hooks run 40-360 s). Everything here is C-only: the paint reads the layout
// that is already built, and the anim tick only advances a clock and re-runs layout —
// no page JS, so nothing nests beyond what the pump's fetch deliveries already do.
void okai_bg_render(void) {
    if (in_render) return;   // never nest a paint (or a present) under the painter
    for (int bi = 0; bi < MAX_OKAIS; bi++) {
        struct okai* b = okai_get(bi);
        if (!b) continue;
        for (int ti = 0; ti < OKAI_SLOTS; ti++) {
            if (!slot_valid(b, ti)) continue;
            struct okai_tab* T = &b->tabs[ti];
            if (!T->doc || T->closing || T->load_state != 1) continue;
            if (wdoc_anim_step(T->doc)) request_render(T, 0);
            // a fetch()/XHR a page handler queued mid-script: start it now, or it waits
            // for the whole hook (start_next_sub is the same function the main loop uses)
            while (T->sub_inflight < OKAI_SUB_PAR && start_next_sub(bi, ti) == 1) {}
        }
        struct okai_tab* T = okai_tab_of(b);
        if (T->render_pending && (int)tick_count - T->render_due >= 0) {
            okai_render_content(bi);
            desktop_present_window(b->win_id);   // recompose + present NOW: the main loop is busy and only presents
        }
        frames_render_due(bi);
    }
}

void okai_poll(void) {
    for (int i = 0; i < FETCH_MAX; i++)
        if (reqs[i].used && reqs[i].h >= 0) req_poll(&reqs[i]);
    for (int i = 0; i < FETCH_MAX; i++)
        if (reqs[i].used && reqs[i].h >= 0 && reqs[i].sub_id < 0) main_preload(&reqs[i]);
    for (int i = 0; i < FETCH_MAX; i++)
        if (reqs[i].used && reqs[i].h >= 0 && reqs[i].stream) req_stream(&reqs[i]);
    // Main documents first (active tabs first).
    for (int pass = 0; pass < 2; pass++)
        for (int bi = 0; bi < MAX_OKAIS; bi++) {
            struct okai* b = okai_get(bi);
            if (!b) continue;
            for (int ti = 0; ti < OKAI_SLOTS; ti++) {
                if (!slot_valid(b, ti)) continue;
                if ((pass == 0) != slot_is_active(b, ti)) continue;
                struct okai_tab* T = &b->tabs[ti];
                if (T->load_state != 0 || T->closing || req_has_main(bi, ti)) continue;
                start_main_fetch(bi, ti);
            }
        }
    // Resources (stylesheets, scripts, images, script requests): up to
    // OKAI_SUB_PAR per tab in parallel, active tabs first. Scripts insert
    // more resources after the initial queue drained — this picks them up.
    for (int pass = 0; pass < 2; pass++)
        for (int bi = 0; bi < MAX_OKAIS; bi++) {
            struct okai* b = okai_get(bi);
            if (!b) continue;
            for (int ti = 0; ti < OKAI_SLOTS; ti++) {
                if (!slot_valid(b, ti)) continue;
                if ((pass == 0) != slot_is_active(b, ti)) continue;
                struct okai_tab* T = &b->tabs[ti];
                if (T->load_state != 1 || !T->doc || T->closing) continue;
                while (T->sub_inflight < OKAI_SUB_PAR && start_next_sub(bi, ti) == 1) {}
                // Captcha sites: one background token request per document once the
                // page has painted (the bridge attests; the page's own script takes it
                // from there). Kind comes from the loader-script detection above, so
                // any site (Turnstile, reCAPTCHA, hCaptcha) gets the right token.
                // TOP DOCUMENTS ONLY: a widget iframe's realm sees the same loader
                // scripts and would ask with the CHALLENGE URL as its site — the
                // bridge would mint tokens for the wrong host forever and the page
                // would churn on repeated deliveries (starved the count-up raf).
                if (slot_is_frame(ti)) continue;
                if (!T->tstl_done && T->first_paint && T->captcha_kind != CAP_NONE &&
                    (int)(tick_count - T->tstl_tick) >= 0) {
                    T->tstl_tick = tick_count + 100;
                    struct wjs* tjs = wdoc_js(T->doc);
                    if (tjs && wjs_ok(tjs) &&
                        turnstile_bridge_request(tjs, T, T->captcha_kind, wdoc_url(T->doc)) >= 0)
                        T->tstl_done = 1;
                }
            }
        }
    js_pump();
    media_pump();
    turnstile_bridge_poll();   // deliver bridge tokens to waiting page realms
    // css animation clock: a running animation re-renders its document at ~25 Hz
    for (int bi2 = 0; bi2 < MAX_OKAIS; bi2++) {
        struct okai* b2 = okai_get(bi2);
        if (!b2) continue;
        for (int ti2 = 0; ti2 < OKAI_SLOTS; ti2++) {
            if (!slot_valid(b2, ti2)) continue;
            struct okai_tab* T2 = &b2->tabs[ti2];
            if (!T2->doc || T2->load_state != 1 || T2->closing) continue;
            if (wdoc_anim_step(T2->doc)) request_render(T2, 0);
        }
    }
    // Smooth scrolling: ease the active tab toward its wheel/key target. Runs
    // before the coalesced render so a frame shows the newest position.
    for (int bi = 0; bi < MAX_OKAIS; bi++) {
        struct okai* b = okai_get(bi);
        if (!b) continue;
        struct okai_tab* T = okai_tab_of(b);
        if (T->scroll_anim) scroll_anim_step(bi);
        for (int s = OKAI_MAX_TABS; s < OKAI_SLOTS; s++)
            if (b->tabs[s].frame_used && b->tabs[s].scroll_anim) frame_scroll_step(bi, s);
    }
    // Coalesced renders (active tabs only; others render on switch).
    for (int bi = 0; bi < MAX_OKAIS; bi++) {
        struct okai* b = okai_get(bi);
        if (!b) continue;
        struct okai_tab* T = okai_tab_of(b);
        if (T->render_pending && (int)tick_count - T->render_due >= 0) okai_render_content(bi);
        frames_render_due(bi);                      // iframe documents paint into their bitmaps (and the parent shows them)
    }
    // Fetch-pill erase: the progress pill is an overlay; when a window's
    // requests end repaint it once so its pixels go away.
    okai_fetch_owner = -1;
    for (int i = 0; i < FETCH_MAX; i++)
        if (reqs[i].used) { okai_fetch_owner = reqs[i].bi; break; }
    {
        static int pill_win = -1;
        if (okai_fetch_owner >= 0) pill_win = okai_fetch_owner;
        else if (pill_win >= 0) {
            if (okai_get(pill_win)) okai_blit_content(pill_win);
            pill_win = -1;
        }
    }
}

// ---- open / close / navigate ---------------------------------------------------------

int okai_open(const char* url) {
    if (okai_count >= MAX_OKAIS) return -1;
    int id = okai_count;
    struct okai* b = &okais[id];
    b->win_id = -1;
    b->active_tab = 0;
    b->tab_count = 1;
    b->addr_bar_focused = 0;
    b->addr_input_len = 0;
    b->addr_input[0] = 0;
    b->show_security = 0;
    b->focus_slot = -1;
    b->chrome_dirty = 1;
    okai_tab_reset(&b->tabs[0]);
    b->tabs[0].anim_w = 0;
    b->tabs[0].closing = 0;

    // One browser window, full-screen on open. The dock is an overlay, so it
    // floats over the bottom of the page instead of reserving a strip.
    int win = window_create("okai", 0, 0, SCREEN_W, SCREEN_H);
    if (win < 0) return -1;
    window_set_close_button(win, 1);
    window_set_minimize_button(win, 1);
    window_set_no_titlebar(win, 1); // browser draws its own chrome at the top
    window_set_hide_cursor(win, 1); // no blinking text cursor in the browser
    b->win_id = win;
    okai_count++;
    window_set_focus(win); // take focus so keyboard input (g/j/k) works immediately
    okai_last_tick = tick_count;
    okai_navigate(id, url);
    if (!okai_tab_of(b)->doc) okai_render_content(id); // blank until the page arrives
    return id;
}

void okai_close(int id) {
    if (id < 0 || id >= okai_count) return;
    struct okai* b = &okais[id];
    req_window_removed(id);
    for (int t = 0; t < OKAI_SLOTS; t++) {
        if (b->tabs[t].doc) { wdoc_free(b->tabs[t].doc); b->tabs[t].doc = 0; }
        if (b->tabs[t].fpx) { kfree(b->tabs[t].fpx); b->tabs[t].fpx = 0; b->tabs[t].fpx_cap = 0; }
        b->tabs[t].frame_used = 0;
    }
    if (b->win_id >= 0) {
        window_destroy(b->win_id);
        b->win_id = -1;
    }
    if (b->page_px) { kfree(b->page_px); b->page_px = 0; }
    b->page_cap = b->page_w = b->page_h = 0;
    for (int i = 0; i < MAX_OKAIS; i++) okai_ui_forget(i); // slots shift below
    // Compact so the one-window policy (`okai` reuses slot 0) never targets
    // a dead slot (okai_get would return NULL mid-click-handler).
    for (int i = id; i < okai_count - 1; i++) okais[i] = okais[i + 1];
    okai_count--;
    okais[okai_count].win_id = -1;
    okais[okai_count].page_px = 0;
    okais[okai_count].page_cap = 0;
    for (int t = 0; t < OKAI_SLOTS; t++) { okais[okai_count].tabs[t].doc = 0; okais[okai_count].tabs[t].fpx = 0; okais[okai_count].tabs[t].fpx_cap = 0; okais[okai_count].tabs[t].frame_used = 0; }
    okais[okai_count].tab_count = 0;
}

// Load `url` into the active tab. push = add a history entry.
static void navigate_ex(int id, const char* url, int push) {
    navigate_slot(id, okais[id].active_tab, url, push);
}

// Load `url` into a tab slot (a browser tab, or an iframe document: no history, no address bar).
static void navigate_slot(int id, int slot, const char* url, int push) {
    struct okai* b = &okais[id];
    struct okai_tab* T = &b->tabs[slot];
    int frame = slot_is_frame(slot);
    if (b->win_id < 0) return;
    // Cancel this tab's requests (old document's resources included) so
    // the new URL loads and nothing lands in the page being replaced.
    req_cancel_tab(id, slot);
    char norm[OKAI_URL_LEN];
    okai_normalize_https(url, norm, OKAI_URL_LEN);
    scopy(T->url, norm, OKAI_URL_LEN);
    scopy(T->nav_from, nav_ctx_from, OKAI_URL_LEN);
    T->nav_user = nav_ctx_user;
    nav_ctx_set(0, 0);
    if (push && !frame) {
        if (T->history_count > 0 && T->history_pos < T->history_count - 1)
            T->history_count = T->history_pos + 1;    // drop forward history
        if (T->history_count == OKAI_MAX_HISTORY) {
            for (int i = 1; i < OKAI_MAX_HISTORY; i++) scopy(T->history[i - 1], T->history[i], OKAI_URL_LEN);
            T->history_count--;
        }
        scopy(T->history[T->history_count], T->url, OKAI_URL_LEN);
        T->history_pos = T->history_count++;
    }
    tab_reset_load(T);
    T->is_https = url_is_https(T->url);
    if (T->focused_node >= 0 && T->doc && wdoc_dom(T->doc)) {
        struct wdom* d = wdoc_dom(T->doc);
        if (T->focused_node < d->nn) d->n[T->focused_node].flags &= ~(WNF_FOCUSED);
    }
    T->focused_node = -1;
    b->chrome_dirty = 1;
    serial_printf("[okai] navigate %s%s\n", frame ? "(frame) " : "", T->url);
    if (okai_is_home(T->url)) { load_home(id, slot); return; }
    int sp_code; const char* sp_msg;
    if (status_page_of(T->url, &sp_code, &sp_msg)) {
        load_status_page(id, slot, sp_code, sp_msg);
        return;
    }
    // otherwise okai_poll starts the fetch; the old page stays visible
    // until the new one arrives.
}

void okai_navigate(int id, const char* url) {
    if (id < 0 || id >= MAX_OKAIS) return;
    navigate_ex(id, url, 1);
}

static void okai_goto_history(int id, int pos) {
    struct okai* b = &okais[id];
    struct okai_tab* T = okai_tab_of(b);
    if (pos < 0 || pos >= T->history_count) return;
    T->history_pos = pos;
    char u[OKAI_URL_LEN];
    scopy(u, T->history[pos], sizeof u);
    navigate_ex(id, u, 0);
}

void okai_nav_back(int id) {
    struct okai* b = &okais[id];
    if (b->win_id < 0) return;
    struct okai_tab* T = okai_tab_of(b);
    if (T->history_pos > 0) okai_goto_history(id, T->history_pos - 1);
}

void okai_nav_fwd(int id) {
    struct okai* b = &okais[id];
    if (b->win_id < 0) return;
    struct okai_tab* T = okai_tab_of(b);
    if (T->history_pos + 1 < T->history_count) okai_goto_history(id, T->history_pos + 1);
}

void okai_nav_reload(int id) {
    struct okai* b = &okais[id];
    if (b->win_id < 0) return;
    char u[OKAI_URL_LEN];
    scopy(u, okai_tab_of(b)->url, sizeof u);
    fetch_cache_clear();                       // a reload asks for everything again
    navigate_ex(id, u, 0);
}

void okai_nav_home(int id) {
    if (okais[id].win_id < 0) return;
    okai_navigate(id, OKAI_HOME_URL); // a real Home: pushes history
}

// ---- forms + input -----------------------------------------------------------------

static int is_tag(struct wdom* d, int n, int tag) {
    return n >= 0 && n < d->nn && d->n[n].type == WN_ELEM && d->n[n].tag == tag && d->n[n].ns == NS_HTML;
}

static int attr_ieq(struct wdom* d, int n, int atom, const char* lit) {
    int l;
    const char* v = wdom_attr(d, n, atom, &l);
    if (!v) return 0;
    int i = 0;
    for (; i < l && lit[i]; i++) if (lower((unsigned char)v[i]) != lit[i]) return 0;
    return i == l && !lit[i];
}

// input types that take typed text
static int is_text_input(struct wdom* d, int n) {
    if (is_tag(d, n, T_textarea)) return 1;
    if (!is_tag(d, n, T_input)) return 0;
    int l;
    const char* t = wdom_attr(d, n, A_type, &l);
    if (!t || !l) return 1;
    static const char* const txt[] = { "text", "search", "email", "url", "password", "tel", "number", 0 };
    for (int i = 0; txt[i]; i++) if (attr_ieq(d, n, A_type, txt[i])) return 1;
    return 0;
}

static int focusable(struct wdom* d, int n) {
    if (d->n[n].type != WN_ELEM || d->n[n].ns != NS_HTML) return 0;
    if (wdom_has_attr(d, n, A_disabled)) return 0;
    int t = d->n[n].tag;
    if (t == T_input) return !attr_ieq(d, n, A_type, "hidden");
    return t == T_select || t == T_textarea || t == T_button;
}

static void set_focus(int id, struct okai_tab* T, int node) {
    static int in_focus;   // focus handlers may move focus again: no recursion
    struct wdom* d = T->doc ? wdoc_dom(T->doc) : 0;
    if (!d) return;
    if (T->focused_node == node) return;
    if (node >= d->nn) node = -1;
    int old = T->focused_node;
    if (node >= 0) {
        char tb[48], ib[48];
        int tl, il = 0;
        const char* tn = watom_name(&d->atoms, d->n[node].tag, &tl);
        const char* idv = wdom_attr(d, node, A_id, &il);
        if (tl > 46) tl = 46;
        if (!idv || il < 0) il = 0;
        if (il > 46) il = 46;
        memcpy(tb, tn, (size_t)tl); tb[tl] = 0;
        if (il) memcpy(ib, idv, (size_t)il);
        ib[il] = 0;
        serial_printf("[okai] focus %d -> %d <%s id=%s>\n", old, node, tb, ib);
    }
    if (old >= 0 && old < d->nn) {
        d->n[old].flags &= ~WNF_FOCUSED;
        for (int p = old; p >= 0; p = d->n[p].parent) d->n[p].flags &= ~WNF_FOCUS_WITHIN;
    }
    T->focused_node = node;
    if (node >= 0) {
        d->n[node].flags |= WNF_FOCUSED;
        for (int p = node; p >= 0; p = d->n[p].parent) d->n[p].flags |= WNF_FOCUS_WITHIN;
    }
    wdoc_set_focus(T->doc, node);
    wdoc_invalidate(T->doc);
    request_render(T, 0);
    if (!in_focus && wdoc_js(T->doc)) {
        in_focus = 1;
        if (old >= 0 && old < d->nn) { js_event(id, T, old, "blur", 0, 0, 0, 0); js_event(id, T, old, "focusout", 0, 0, 0, 0); }
        if (node >= 0) { js_event(id, T, node, "focus", 0, 0, 0, 0); js_event(id, T, node, "focusin", 0, 0, 0, 0); }
        in_focus = 0;
    }
}

// URL-encode s[0..n) (application/x-www-form-urlencoded) onto out.
static int form_enc(char* out, int at, int cap, const char* s, int n) {
    static const char hex[] = "0123456789ABCDEF";
    for (int i = 0; i < n && at < cap - 4; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '*') out[at++] = (char)c;
        else if (c == ' ') out[at++] = '+';
        else { out[at++] = '%'; out[at++] = hex[c >> 4]; out[at++] = hex[c & 15]; }
    }
    return at;
}

static int form_pair(char* q, int ql, int cap, const char* nm, int nl, const char* v, int vl) {
    if (ql > 0 && ql < cap - 1) q[ql++] = '&';
    ql = form_enc(q, ql, cap, nm, nl);
    if (ql < cap - 1) q[ql++] = '=';
    return form_enc(q, ql, cap, v, vl);
}

// Value of a control (value attr, or text for textarea / option), into buf.
static int control_value(struct wdom* d, int n, char* buf, int cap) {
    int l = wdom_attr_copy(d, n, A_value, buf, cap);
    if (l >= 0) return l;
    if (is_tag(d, n, T_textarea) || is_tag(d, n, T_option)) return wdom_text_content(d, n, buf, cap);
    return 0;
}

// Submit the form owning `submitter` (GET; POST forms are sent as GET).
static void submit_form(int id, struct okai_tab* T, int submitter) {
    struct wdom* d = T->doc ? wdoc_dom(T->doc) : 0;
    if (!d) return;
    int form = -1;
    for (int p = submitter; p >= 0; p = d->n[p].parent) if (is_tag(d, p, T_form)) { form = p; break; }
    if (form < 0) { serial_puts("[okai] submit: control is not in a form\n"); return; }
    submit_form_node(id, T, form, submitter, 1);
}

// Build the GET query of `form` (submitter: the clicked button or -1) and
// navigate. fire_event: dispatch `submit` first (a script may cancel it).
static void submit_form_node(int id, struct okai_tab* T, int form, int submitter, int fire_event) {
    struct wdom* d = T->doc ? wdoc_dom(T->doc) : 0;
    if (!d || form < 0 || form >= d->nn || !is_tag(d, form, T_form)) return;
    if (fire_event && js_event(id, T, form, "submit", 0, 0, 0, 0)) {
        serial_puts("[okai] submit prevented by script\n");
        return;
    }
    if (T->load_state != 1 || !T->doc || wdoc_dom(T->doc) != d) return;   // a handler navigated
    static char q[2048];
    static char val[1024];
    int ql = 0;
    q[0] = 0;
    for (int n = d->n[form].first; n >= 0; n = wdom_next(d, n, form)) {
        if (d->n[n].type != WN_ELEM || wdom_has_attr(d, n, A_disabled)) continue;
        int nl;
        const char* nm = wdom_attr(d, n, A_name, &nl);
        if (!nm || !nl) continue;
        if (is_tag(d, n, T_input)) {
            if (attr_ieq(d, n, A_type, "checkbox") || attr_ieq(d, n, A_type, "radio")) {
                if (!wdom_has_attr(d, n, A_checked)) continue;
                int vl = control_value(d, n, val, sizeof val);
                if (!wdom_has_attr(d, n, A_value)) { memcpy(val, "on", 2); vl = 2; }
                ql = form_pair(q, ql, sizeof q, nm, nl, val, vl);
            } else if (attr_ieq(d, n, A_type, "submit") || attr_ieq(d, n, A_type, "image") ||
                       attr_ieq(d, n, A_type, "button") || attr_ieq(d, n, A_type, "reset") ||
                       attr_ieq(d, n, A_type, "file")) {
                if (n != submitter || attr_ieq(d, n, A_type, "button") || attr_ieq(d, n, A_type, "reset")) continue;
                int vl = control_value(d, n, val, sizeof val);
                ql = form_pair(q, ql, sizeof q, nm, nl, val, vl);
            } else {
                int vl = control_value(d, n, val, sizeof val);
                ql = form_pair(q, ql, sizeof q, nm, nl, val, vl);
            }
        } else if (is_tag(d, n, T_textarea)) {
            int vl = control_value(d, n, val, sizeof val);
            ql = form_pair(q, ql, sizeof q, nm, nl, val, vl);
        } else if (is_tag(d, n, T_select)) {
            int first = -1, sel = -1;
            for (int c = d->n[n].first; c >= 0; c = wdom_next(d, c, n)) {
                if (!is_tag(d, c, T_option)) continue;
                if (first < 0) first = c;
                if (wdom_has_attr(d, c, A_selected)) { sel = c; break; }
            }
            if (sel < 0) sel = first;
            if (sel < 0) continue;
            int vl = control_value(d, sel, val, sizeof val);
            ql = form_pair(q, ql, sizeof q, nm, nl, val, vl);
        } else if (is_tag(d, n, T_button) && n == submitter && !attr_ieq(d, n, A_type, "button")) {
            int vl = control_value(d, n, val, sizeof val);
            ql = form_pair(q, ql, sizeof q, nm, nl, val, vl);
        }
    }
    q[ql] = 0;
    static char action[OKAI_URL_LEN];
    char url[OKAI_URL_LEN];
    int al;
    const char* a = wdom_attr(d, form, A_action, &al);
    if (!a || !al || wurl_resolve(T->url, a, al, action, sizeof action) <= 0) scopy(action, T->url, sizeof action);
    if (attr_ieq(d, form, A_method, "post")) {
        // method=post: the fields travel in the request body (urlencoded; multipart uploads are not supported)
        static char referer[OKAI_URL_LEN];
        scopy(referer, T->url, sizeof referer);
        serial_printf("[okai] submit form (POST, %d bytes) -> %s\n", ql, action);
        nav_ctx_set(T->url, 1);
        navigate_slot(id, slot_of(&okais[id], T), action, 1);                       // resets the tab's load state (and any older POST body)
        T->post_body = (char*)kmalloc((size_t)ql + 1);
        if (T->post_body) {
            memcpy(T->post_body, q, (size_t)ql + 1);
            T->post_len = ql;
            scopy(T->post_ref, referer, sizeof T->post_ref);
        }
        return;
    }
    // the query replaces the action's query + fragment
    int ul = 0;
    while (action[ul] && action[ul] != '?' && action[ul] != '#' && ul < OKAI_URL_LEN - 2) { url[ul] = action[ul]; ul++; }
    url[ul++] = '?';
    for (int i = 0; q[i] && ul < OKAI_URL_LEN - 1; i++) url[ul++] = q[i];
    url[ul] = 0;
    serial_printf("[okai] submit form -> %s\n", url);
    nav_ctx_set(T->url, 1);
    navigate_slot(id, slot_of(&okais[id], T), url, 1);
}

// Click / Enter on a non-text control.
static void activate_control(int id, struct okai_tab* T, int node) {
    struct wdom* d = wdoc_dom(T->doc);
    if (is_tag(d, node, T_input) && (attr_ieq(d, node, A_type, "checkbox") || attr_ieq(d, node, A_type, "radio"))) {
        int radio = attr_ieq(d, node, A_type, "radio");
        if (radio) {
            int nl;
            const char* nm = wdom_attr(d, node, A_name, &nl);
            if (nm) {
                for (int n = 0; n < d->nn; n++) {
                    if (n == node || !is_tag(d, n, T_input) || !attr_ieq(d, n, A_type, "radio")) continue;
                    int ol;
                    const char* on = wdom_attr(d, n, A_name, &ol);
                    if (on && ol == nl && !memcmp(on, nm, nl)) wdom_remove_attr(d, n, A_checked);
                }
            }
            wdom_set_attr(d, node, A_checked, "", 0);
        } else if (wdom_has_attr(d, node, A_checked)) wdom_remove_attr(d, node, A_checked);
        else wdom_set_attr(d, node, A_checked, "", 0);
        serial_printf("[okai] toggle node=%d checked=%d\n", node, wdom_has_attr(d, node, A_checked));
        set_focus(id, T, node);
        wdoc_value_changed(T->doc);   // the check mark is display-only (the box is fixed 13x13)
        request_render(T, 0);
        js_event(id, T, node, "input", 0, 0, 0, 0);
        js_event(id, T, node, "change", 0, 0, 0, 0);
        return;
    }
    if (is_tag(d, node, T_select)) {
        // cycle to the next option (no popup menu yet)
        int first = -1, sel = -1, next = -1;
        for (int c = d->n[node].first; c >= 0; c = wdom_next(d, c, node)) {
            if (!is_tag(d, c, T_option)) continue;
            if (first < 0) first = c;
            if (sel >= 0 && next < 0) next = c;
            if (sel < 0 && wdom_has_attr(d, c, A_selected)) sel = c;
        }
        if (sel < 0) { sel = first; next = -1; for (int c = first; c >= 0; c = wdom_next(d, c, node)) if (c != first && is_tag(d, c, T_option)) { next = c; break; } }
        if (next < 0) next = first;
        if (sel >= 0) wdom_remove_attr(d, sel, A_selected);
        if (next >= 0) wdom_set_attr(d, next, A_selected, "", 0);
        set_focus(id, T, node);
        wdoc_value_changed(T->doc);   // the shown option is display-only (the box is the widest option)
        request_render(T, 0);
        js_event(id, T, node, "input", 0, 0, 0, 0);
        js_event(id, T, node, "change", 0, 0, 0, 0);
        return;
    }
    int submit = is_tag(d, node, T_button) ? !attr_ieq(d, node, A_type, "button") && !attr_ieq(d, node, A_type, "reset")
                                           : (attr_ieq(d, node, A_type, "submit") || attr_ieq(d, node, A_type, "image"));
    if (submit) submit_form(id, T, node);
    else set_focus(id, T, node);
}

static void scroll_node_into_view(int id, struct okai_tab* T, int node) {
    struct okai* b = &okais[id];
    struct job j;
    memset(&j, 0, sizeof j);
    j.op = JOB_RECT;
    j.doc = T->doc;
    j.id = node;
    run_job(&j);
    if (!j.result) return;
    if (j.y < T->scroll_y + 8 || j.y + j.h > T->scroll_y + b->page_h - 8) {
        T->scroll_y = j.y - b->page_h / 3;
        if (T->scroll_y < 0) T->scroll_y = 0;
        request_render(T, 0);
    }
}

static void focus_next(int id, struct okai_tab* T) {
    struct wdom* d = T->doc ? wdoc_dom(T->doc) : 0;
    if (!d) return;
    int start = T->focused_node >= 0 ? T->focused_node : 0;
    int n = start;
    for (int k = 0; k < d->nn; k++) {
        n = wdom_next(d, n, 0);
        if (n < 0) n = d->n[0].first;
        if (n < 0) return;
        if (n != T->focused_node && focusable(d, n)) {
            set_focus(id, T, n);
            serial_printf("[okai] tab focus node=%d\n", n);
            scroll_node_into_view(id, T, n);
            return;
        }
    }
}

// The control a click on `node` reaches through a <label> ancestor: the element its `for` names, else the first control inside
// the label; -1 when node is not inside a label (or the label has no control).
static int label_control(struct wdom* d, int node) {
    for (int a = node; a >= 0 && a < d->nn; a = d->n[a].parent) {
        if (d->n[a].type != WN_ELEM) continue;
        if (is_tag(d, a, T_a) || is_tag(d, a, T_button) || is_tag(d, a, T_input) || is_tag(d, a, T_select) || is_tag(d, a, T_textarea)) return -1;
        if (!is_tag(d, a, T_label)) continue;
        int fl;
        const char* f = wdom_attr(d, a, A_for, &fl);
        if (f && fl > 0) {
            char idbuf[128];
            if (fl >= (int)sizeof idbuf) return -1;
            memcpy(idbuf, f, (size_t)fl);
            idbuf[fl] = 0;
            int c = wdom_find_id(d, idbuf);
            if (c >= 0 && (is_tag(d, c, T_input) || is_tag(d, c, T_select) || is_tag(d, c, T_textarea) || is_tag(d, c, T_button))) return c;
            return -1;
        }
        for (int c = d->n[a].first; c >= 0; c = wdom_next(d, c, a))
            if (d->n[c].type == WN_ELEM && (is_tag(d, c, T_input) || is_tag(d, c, T_select) || is_tag(d, c, T_textarea) || is_tag(d, c, T_button))) return c;
        return -1;
    }
    return -1;
}

static void scroll_slot(int id, int slot, int ny);

// A click at (x, y) in the viewport of `slot` (a tab's page area or an iframe's bitmap). (mx, my): screen position, for the log.
static int tab_click(int id, int slot, int x, int y, int mx, int my) {
    struct okai* b = &okais[id];
    struct okai_tab* T = &b->tabs[slot];
    if (!T->doc) return 0;
    // an iframe under the pointer takes the click (and the keyboard focus)
    for (int s = OKAI_MAX_TABS; s < OKAI_SLOTS; s++) {
        struct okai_tab* F = &b->tabs[s];
        if (!F->frame_used || F->parent_slot != slot || !F->first_paint) continue;
        int dx, dy, dw, dh, fixed;
        if (!wdoc_video_dest(T->doc, F->parent_node, &dx, &dy, &dw, &dh, &fixed)) continue;
        int ry = dy - (fixed ? 0 : T->scroll_y);
        if (x >= dx && x < dx + dw && y >= ry && y < ry + dh) {
            b->focus_slot = s;
            serial_printf("[okai] click in frame %d at %d,%d\n", s, x - dx, y - ry);
            return tab_click(id, s, x - dx, y - ry, mx, my);
        }
    }
static struct wdoc_hit hit;
    struct job j;
    memset(&j, 0, sizeof j);
    j.op = JOB_HIT;
    j.doc = T->doc;
    j.x = x;
    j.y = y;
    j.scroll = T->scroll_y;
    j.hit = &hit;
    wdoc_hit_set_force(1);      // a user click must hit-test the CURRENT layout, not a budget-throttled stale one
    run_job(&j);
    serial_printf("[okai] click x=%d y=%d (mx=%d my=%d) hit=%d node=%d\n", x, y, mx, my, hit.kind, hit.node);
    if (hit.kind == WDOC_HIT_NONE && hit.node < 0) wdoc_docstat(T->doc);
    if (wdoc_js(T->doc) && T->load_state == 1) {
        // scripts see the click first (the deepest element under the
        // pointer); preventDefault() cancels the default action below
        int target = hit.node;
        if (target < 0) {
            memset(&j, 0, sizeof j);
            j.op = JOB_ELEM_AT;
            j.doc = T->doc;
            j.x = x;
            j.y = y;
            run_job(&j);
            target = j.result;
        }
        if (target >= 0) {
            struct wdoc* before = T->doc;
            js_event(id, T, target, "pointerdown", x, y, 0, 0);
            js_event(id, T, target, "mousedown", x, y, 0, 0);
            js_event(id, T, target, "pointerup", x, y, 0, 0);
            js_event(id, T, target, "mouseup", x, y, 0, 0);
            int prevented = js_event(id, T, target, "click", x, y, 0, 0);
            if (T->doc != before || T->load_state != 1) return 1;   // a handler navigated
            if (prevented) {
                struct wdom* dd = wdoc_dom(T->doc);
                int tl = 0, hl = 0;
                const char* tn = dd ? wdom_tag_name(dd, target, &tl) : 0;
                const char* hh = dd ? wdom_attr(dd, target, A_href, &hl) : 0;
                char tagb[32], hrefb[512], txt[160];
                int tn2 = tl < (int)sizeof tagb - 1 ? tl : (int)sizeof tagb - 1;
                int hn2 = hl < (int)sizeof hrefb - 1 ? hl : (int)sizeof hrefb - 1;
                memcpy(tagb, tn ? tn : "", (size_t)(tn ? tn2 : 0)); tagb[tn ? tn2 : 0] = 0;
                memcpy(hrefb, hh ? hh : "", (size_t)(hh ? hn2 : 0)); hrefb[hh ? hn2 : 0] = 0;
                txt[0] = 0;
                if (dd) wdom_text_content(dd, target, txt, sizeof txt);
                serial_printf("[okai] click default prevented by script (node=%d tag=%s href=%s text=%s)\n",
                              target, tagb, hrefb, txt);
                return 1;
            }
        }
    }
    if (hit.kind == WDOC_HIT_LINK) {
        if (!hit.href[0] || iprefix(hit.href, "javascript:")) return 1;
        serial_printf("[okai] LINK HIT -> %s\n", hit.href);
        // same-document fragment link: just scroll
        const char* hs = 0;
        for (const char* p = hit.href; *p; p++) if (*p == '#') { hs = p; break; }
        if (hs) {
            int n = (int)(hs - hit.href), m = 0;
            while (T->url[m] && T->url[m] != '#') m++;
            if (n == m && !strncmp(hit.href, T->url, n)) {
                memset(&j, 0, sizeof j);
                j.op = JOB_ANCHOR;
                j.doc = T->doc;
                j.frag = hs + 1;
                run_job(&j);
                if (j.result >= 0) scroll_slot(id, slot, j.result);
                return 1;
            }
        }
        nav_ctx_set(T->url, 1);
        navigate_slot(id, slot, hit.href, !slot_is_frame(slot));
        return 1;
    }
    if (hit.kind == WDOC_HIT_NONE) {
        // a click on a <label> (its text, or an image inside it) acts on the control it belongs to
        int el = hit.node;
        if (el < 0) {
            memset(&j, 0, sizeof j);
            j.op = JOB_ELEM_AT;
            j.doc = T->doc;
            j.x = x;
            j.y = y;
            run_job(&j);
            el = j.result;
        }
        struct wdom* d = wdoc_dom(T->doc);
        int ctl = el >= 0 && d ? label_control(d, el) : -1;
        if (ctl >= 0) {
            serial_printf("[okai] label click -> control node=%d\n", ctl);
            js_event(id, T, ctl, "click", x, y, 0, 0);
            if (T->doc && wdoc_dom(T->doc) == d && T->load_state == 1) {
                if (is_text_input(d, ctl) || is_tag(d, ctl, T_textarea)) set_focus(id, T, ctl);
                else activate_control(id, T, ctl);
            }
            return 1;
        }
    }
    if (hit.kind == WDOC_HIT_FIELD) {
        struct wdom* d = wdoc_dom(T->doc);
        if (is_tag(d, hit.node, T_select)) activate_control(id, T, hit.node);
        else set_focus(id, T, hit.node);
        serial_printf("[okai] focus input node=%d\n", hit.node);
        return 1;
    }
    if (hit.kind == WDOC_HIT_BUTTON) {
        activate_control(id, T, hit.node);
        return 1;
    }
    if (T->focused_node >= 0) set_focus(id, T, -1);
    return 0;
}

// Click in the page area at screen (mx, my).
int okai_content_click(int id, int mx, int my) {
    if (id < 0 || id >= MAX_OKAIS) return 0;
    struct okai* b = &okais[id];
    if (b->win_id < 0) return 0;
    struct okai_tab* T = okai_tab_of(b);
    int sx, sy, pw, ph;
    if (!page_geom(b, &sx, &sy, &pw, &ph)) return 0;
    int x = mx - sx, y = my - sy;
    if (x < 0 || y < 0 || x >= pw || y >= ph || !T->doc) return 0;
    // a click that does not land in a frame gives the keyboard back to the tab (frames set focus_slot themselves)
    if (b->focus_slot >= 0 && b->focus_slot < OKAI_SLOTS && b->tabs[b->focus_slot].frame_used) {
        struct okai_tab* old = &b->tabs[b->focus_slot];
        if (old->doc && old->focused_node >= 0 && wdoc_dom(old->doc) && old->focused_node < wdoc_dom(old->doc)->nn)
            wdoc_dom(old->doc)->n[old->focused_node].flags &= ~(WNF_FOCUSED);
        old->focused_node = -1;
    }
    b->focus_slot = -1;
    return tab_click(id, b->active_tab, x, y, mx, my);
}

static void edit_field(struct okai_tab* T, char c) {
    struct wdom* d = wdoc_dom(T->doc);
    int n = T->focused_node;
    static char cur[1024];
    int l = control_value(d, n, cur, sizeof cur);
    if (l < 0) l = 0;
    if (c == '\b') {
        if (l > 0) {
            l--;
            while (l > 0 && ((unsigned char)cur[l] & 0xC0) == 0x80) l--;
        }
    } else if (l < (int)sizeof cur - 1) cur[l++] = c;
    wdom_set_attr(d, n, A_value, cur, l);
    wdoc_value_changed(T->doc);   // typing only changes the drawn text, not the box: no restyle/relayout
    request_render(T, 2);
}

void okai_handle_key(int id, char c) {
    struct okai* b = &okais[id];
    if (b->win_id < 0) return;
    struct okai_tab* T = okai_tab_of(b);
    serial_printf("[okai] key %d focus=%d addr=%d\n", (unsigned char)c, T->focused_node, b->addr_bar_focused);
    b->show_security = 0; // any keypress dismisses the security popup
    b->chrome_dirty = 1;  // addr text / focus / popup may have changed

    if (b->addr_bar_focused) {
        if (c == '\n') {
            b->addr_bar_focused = 0;
            if (b->addr_input_len > 0) okai_navigate(id, b->addr_input);
            b->addr_input_len = 0;
            b->addr_input[0] = 0;
        } else if (c == '\b') {
            if (b->addr_input_len > 0) b->addr_input[--b->addr_input_len] = 0;
        } else if (c == 27) { // Escape
            b->addr_bar_focused = 0;
            b->addr_input_len = 0;
            b->addr_input[0] = 0;
        } else if (c >= 32 && c < 127 && b->addr_input_len < OKAI_URL_LEN - 1) {
            b->addr_input[b->addr_input_len++] = c;
            b->addr_input[b->addr_input_len] = 0;
        }
        // The address text is drawn by the chrome overlay — no page work.
        return;
    }

    // a click inside an iframe gave it the keyboard
    int kslot = b->active_tab;
    if (b->focus_slot >= OKAI_MAX_TABS && b->focus_slot < OKAI_SLOTS && b->tabs[b->focus_slot].frame_used &&
        b->tabs[b->focus_slot].doc && slot_is_active(b, b->focus_slot)) {
        kslot = b->focus_slot;
        T = &b->tabs[kslot];
    }
    struct wdom* d = T->doc ? wdoc_dom(T->doc) : 0;
    int fn = T->focused_node;
    if (d && fn >= 0 && fn < d->nn) {
        if (c == 27) { set_focus(id, T, -1); return; }
        if (c == '\t') { focus_next(id, T); return; }
        if (is_text_input(d, fn)) {
            if (c == '\n') {
                if (js_event(id, T, fn, "keydown", 0, 0, 0, 13)) return;
                if (is_tag(d, fn, T_textarea)) { edit_field(T, '\n'); js_event(id, T, fn, "input", 0, 0, 0, 10); }
                else {
                    // a real browser fires keypress for Enter in text inputs; sites listen for it.
                    // If the realm is mid-run (a challenge hook can run for minutes) wjs_event
                    // refuses the dispatch silently — park the keypress and retry from js_pump
                    // when it frees, instead of dropping it into the form-submit fallback.
                    if (js_event(id, T, fn, "keypress", 0, 0, 0, 13)) return;
                    struct wjs* js2 = T->doc ? wdoc_js(T->doc) : 0;
                    if (js2 && wjs_in_run(js2)) { T->pending_keypress = fn + 1; return; }
                    submit_form(id, T, fn);
                }
                return;
            }
            if (c == '\b' || (c >= 32 && c < 127)) {
                int key = c == '\b' ? 8 : (unsigned char)c;
                if (js_event(id, T, fn, "keydown", 0, 0, 0, key)) return;
                if (T->focused_node != fn || !T->doc) return;
                edit_field(T, c);
                js_event(id, T, fn, "input", 0, 0, 0, key);
                js_event(id, T, fn, "keyup", 0, 0, 0, key);
                return;
            }
            // arrows fall through to scrolling
        } else if (c == '\n' || c == ' ') {
            activate_control(id, T, fn);
            return;
        }
    }

    if (c == 'g' || c == 'G') {
        b->addr_bar_focused = 1;
        b->addr_input_len = 0;
        b->addr_input[0] = 0;
    } else if (c == 'J') {
        okai_scripts_on = !okai_scripts_on;
        serial_printf("[okai] page scripts %s\n", okai_scripts_on ? "on" : "off");
        okai_nav_reload(id);
    } else if (c == '\t') {
        focus_next(id, T);
    } else if (c == 'j' || c == '\n' || c == '\x10') {
        scroll_slot_anim(id, kslot, T->scroll_y + SCROLL_STEP);
    } else if (c == 'k' || c == '\x11') {
        scroll_slot_anim(id, kslot, T->scroll_y - SCROLL_STEP);
    } else if (c == ' ' || c == '\x04') { // space / Page Down
        scroll_slot_anim(id, kslot, T->scroll_y + ((slot_is_frame(kslot) ? T->fh : b->page_h) > 120 ? (slot_is_frame(kslot) ? T->fh : b->page_h) - 80 : 40));
    } else if (c == '\x12') {             // Page Up
        scroll_slot_anim(id, kslot, T->scroll_y - ((slot_is_frame(kslot) ? T->fh : b->page_h) > 120 ? (slot_is_frame(kslot) ? T->fh : b->page_h) - 80 : 40));
    } else if (c == 'r') {
        okai_nav_reload(id);
    } else if (c == 'b') {
        okai_nav_back(id);
    } else if (c == 'f') {
        okai_nav_fwd(id);
    }
}

void okai_handle_mouse_scroll(int id, int dy) {
    struct okai* b = &okais[id];
    if (b->win_id < 0) return;
    struct okai_tab* T = okai_tab_of(b);
    serial_printf("[okai] wheel dy=%d old_scroll=%d\n", dy, T->scroll_y);
    scroll_anim_to(id, (T->scroll_anim ? T->scroll_target : T->scroll_y) + dy * WHEEL_STEP);
}

// The iframe of document `slot` under viewport point (x, y): its slot (the point becomes frame coordinates), or -1.
static int frame_child_at(struct okai* b, int slot, int* x, int* y) {
    struct okai_tab* T = &b->tabs[slot];
    if (!T->doc) return -1;
    for (int s = OKAI_MAX_TABS; s < OKAI_SLOTS; s++) {
        struct okai_tab* F = &b->tabs[s];
        if (!F->frame_used || F->parent_slot != slot || !F->first_paint) continue;
        int dx, dy, dw, dh, fixed;
        if (!wdoc_video_dest(T->doc, F->parent_node, &dx, &dy, &dw, &dh, &fixed)) continue;
        int ry = dy - (fixed ? 0 : T->scroll_y);
        if (*x >= dx && *x < dx + dw && *y >= ry && *y < ry + dh) { *x -= dx; *y -= ry; return s; }
    }
    return -1;
}

// Wheel at screen (mx, my): the innermost iframe under the pointer that can scroll that way takes it, else the page.
void okai_handle_wheel_at(int id, int dy, int mx, int my) {
    struct okai* b = &okais[id];
    if (b->win_id < 0) return;
    int sx, sy, pw, ph;
    if (page_geom(b, &sx, &sy, &pw, &ph)) {
        int x = mx - sx, y = my - sy;
        if (x >= 0 && y >= 0 && x < pw && y < ph) {
            int chain[OKAI_MAX_FRAME_DEPTH + 2], n = 0, slot = b->active_tab;
            chain[n++] = slot;
            for (int s; n < OKAI_MAX_FRAME_DEPTH + 2 && (s = frame_child_at(b, slot, &x, &y)) >= 0; slot = s) chain[n++] = s;
            for (int k = n - 1; k >= 1; k--) {
                struct okai_tab* F = &b->tabs[chain[k]];
                int maxs = F->content_height - F->fh;
                if (maxs > 0 && ((dy > 0 && F->scroll_y < maxs) || (dy < 0 && F->scroll_y > 0))) {
                    serial_printf("[okai] wheel in frame %d dy=%d old_scroll=%d\n", chain[k], dy, F->scroll_y);
                    scroll_slot_anim(id, chain[k], (F->scroll_anim ? F->scroll_target : F->scroll_y) + dy * WHEEL_STEP);
                    return;
                }
            }
        }
    }
    okai_handle_mouse_scroll(id, dy);
}


// Advance tab open/close animations. Eases every live tab's rendered width
// (anim_w) toward its target with a frame-rate-independent exponential ease-out
// (tied to the 100Hz tick clock), then removes any tab whose close finished.
// Returns 1 while still animating. The chrome is repainted every frame by
// okai_paint_overlays and flushed by graphics_flush(), so no full window
// re-render is needed here.
// Read-only tab-animation check: 1 while any tab's width still eases toward
// its target (mirrors okai_anim_step's targets without advancing state).
int okai_is_animating(int id) {
    if (id < 0 || id >= MAX_OKAIS) return 0;
    struct okai* b = &okais[id];
    if (b->win_id < 0) return 0;
    struct window* w = window_get(b->win_id);
    if (!w) return 0;
    int tw = okai_ui_tab_width(b);
    for (int ti = 0; ti < b->tab_count; ti++) {
        int target = b->tabs[ti].closing ? 0 : tw;
        if (b->tabs[ti].anim_w != target) return 1;
    }
    return 0;
}

static int okai_anim_step(int id) {
    struct okai* b = &okais[id];
    if (b->win_id < 0) return 0;
    struct window* w = window_get(b->win_id);
    if (!w) return 0;
    int tw = okai_ui_tab_width(b);

    // Real-time delta since the last step, in ticks (10ms each at 100Hz).
    int dt = (int)(tick_count - okai_last_tick);
    okai_last_tick = tick_count;
    if (dt < 0) dt = 0;
    if (dt > 10) dt = 10;   // clamp after a long stall / hidden window

    // Ease each tab's width toward its target (exponential ease-out).
    int animating = 0;
    for (int ti = 0; ti < b->tab_count; ti++) {
        int target = b->tabs[ti].closing ? 0 : tw;
        int cur = b->tabs[ti].anim_w;
        if (cur != target && dt > 0) {
            for (int k = 0; k < dt; k++) {
                int delta = target - cur;
                int step = (delta * OKAI_ANIM_FACTOR + 50) / 100;
                if (step == 0) step = (delta > 0 ? 1 : -1);
                cur += step;
                if ((delta > 0 && cur >= target) || (delta < 0 && cur <= target)) { cur = target; break; }
            }
        }
        if (cur != target) animating = 1;
        b->tabs[ti].anim_w = cur;
    }

    // Remove tabs whose close animation finished (width hit zero).
    for (int i = 0; i < b->tab_count; ) {
        if (b->tabs[i].closing && b->tabs[i].anim_w <= 0) {
            tab_dispose(id, i);
            for (int j = i; j < b->tab_count - 1; j++) b->tabs[j] = b->tabs[j + 1];
            b->tabs[b->tab_count - 1].doc = 0;
            b->tab_count--;
            for (int s = OKAI_MAX_TABS; s < OKAI_SLOTS; s++) {        // frames name their tab by index
                if (!b->tabs[s].frame_used) continue;
                if (b->tabs[s].top_tab > i) b->tabs[s].top_tab--;
                if (b->tabs[s].parent_slot < OKAI_MAX_TABS && b->tabs[s].parent_slot > i) b->tabs[s].parent_slot--;
            }
            if (b->active_tab >= b->tab_count) b->active_tab = b->tab_count - 1;
            else if (i < b->active_tab) b->active_tab--;
        } else {
            i++;
        }
    }
    if (b->tab_count == 0) { okai_close(id); return 0; } // last tab closed -> close window
    return animating;
}

// Loading state of a tab for the chrome spinner: 2 = main document in
// flight, 1 = resources in flight, 0 = idle.
// Does any browser window need the main loop to keep spinning (loading,
// a coalesced render pending, a tab animation)? Otherwise the desktop may
// halt until the next interrupt.
int okai_tab_busy(int id, int tab);
int okai_wants_cpu(void) {
    int io_wait = 0, timed = 0;
    for (int id = 0; id < MAX_OKAIS; id++) {
        if (okais[id].win_id < 0) continue;
        struct okai* b = &okais[id];
        if (okai_is_animating(id)) timed = 1;                     // spinner / tab animation: a frame every few ms is plenty
        for (int t = 0; t < OKAI_SLOTS; t++) {
            if (!slot_valid(b, t)) continue;
            struct okai_tab* RT = &b->tabs[t];
            if (RT->render_pending) {
                if ((int)(tick_count - (uint32_t)RT->render_due) >= 0) return 1;
                timed = 1;                                        // coalescing delay: wait for it, do not spin
            }
            if (okai_tab_busy(id, t)) io_wait = 1;                // requests in flight: waiting for the network, not for the CPU
            if (t < OKAI_MAX_TABS && RT->doc && RT->load_state == 1 && !RT->closing && wjs_media_active(wdoc_js(RT->doc))) {
                if (wjs_media_relaxed(wdoc_js(RT->doc))) timed = 1;     // the decoder runs elsewhere: a poll every few ms, not every pass
                else return 1;
            }
            // page JS with work due right now (js_pump runs it every iteration): the active tab and its frames
            if (slot_is_active(b, t) && RT->scroll_anim) timed = 1;   // smooth scroll frame due
            if (slot_is_active(b, t) && RT->doc && RT->load_state == 1 && !RT->closing) {
                struct wjs* js = wdoc_js(RT->doc);
                if (js && wjs_next_due(js) == 0) return 1;
            }
        }
    }
    return io_wait ? 2 : timed ? 3 : 0;
}

int okai_tab_busy(int id, int tab) {
    if (id < 0 || id >= MAX_OKAIS || okais[id].win_id < 0) return 0;
    if (req_has_main(id, tab)) return 2;
    return okais[id].tabs[tab].sub_inflight > 0 ? 1 : 0;
}

// Bytes received so far for the active tab's fetches (main document alone
// while it loads, else the sum over its resources), -1 when none run.
long okai_fetch_bytes(int id, int* subs) {
    struct okai* b = &okais[id];
    long rxb = -1;
    *subs = 0;
    for (int i = 0; i < FETCH_MAX; i++) {
        struct oreq* q = &reqs[i];
        if (!q->used || q->bi != id || q->tab != b->active_tab || q->h < 0) continue;
        long p = fetch_progress(q->h);
        if (q->sub_id < 0) { *subs = 0; return p; }
        rxb = (rxb < 0 ? 0 : rxb) + p;
        (*subs)++;
    }
    return rxb;
}

// Scroll position indicator along the right edge of the page area.
static void okai_draw_scrollbar(int id) {
    struct okai* b = &okais[id];
    if (b->win_id < 0) return;
    struct window* w = window_get(b->win_id);
    if (!w || !w->visible || w->minimized) return;
    struct okai_tab* T = okai_tab_of(b);
    int sx, sy, pw, ph;
    if (!page_geom(b, &sx, &sy, &pw, &ph)) return;
    int total = T->content_height;
    if (total <= ph || ph < 40) return;
    int track = ph - 8;
    int th = (int)((long)track * ph / total);
    if (th < 32) th = 32;
    int maxs = total - ph;
    int pos = T->scroll_y > maxs ? maxs : T->scroll_y;
    // 32-bit safe: (track - th) <= ~1100, pos scaled down for huge pages
    int den = maxs, num = pos;
    while (den > 1000000) { den >>= 4; num >>= 4; }
    int ty = sy + 4 + (den > 0 ? (track - th) * num / den : 0);
    round_rect_fill(sx + pw - 10, ty, 6, th, 0x008F8F9D, 3);
}

// Chrome overlay for one window. desktop.c paints it right after the window
// itself (in z-order). The security panel (okai_ui.c) must sit ON TOP of
// page content, so the page-area overlays go first and chrome last.
void okai_paint_overlays(int id) {
    // This *is* the live render path (desktop.c calls it every main-loop
    // iteration for each visible okai window). Stepping the animation here
    // grows/shrinks each tab's anim_w; the chrome drawn below is flushed every
    // frame by graphics_flush(), so no full window re-render is needed during
    // the animation (the page only repaints when its content changes).
    okai_anim_step(id);
    if (!okai_get(id)) return;
    okai_draw_scrollbar(id);
    okai_ui_paint(id);
}

// Draw okai's chrome overlay clipped to the given sub-rects (okai's window
// minus any higher-z overlapping windows). This keeps the overlay from
// painting over a covering window, so that window does NOT need to be force-
// repainted every frame — which was tanking FPS when a window sat over okai.
// rects[i] = {x, y, w, h} in screen coords; nr may be 0 (fully covered).
void okai_paint_overlays_rects(int id, int rects[][4], int nr) {
    okai_anim_step(id);
    if (!okai_get(id)) return;
    for (int i = 0; i < nr; i++) {
        graphics_set_clip(rects[i][0], rects[i][1], rects[i][2], rects[i][3]);
        okai_draw_scrollbar(id);
        okai_ui_paint(id);
    }
    graphics_clip_reset();
    okai_ui_painted_full(id);
}

int okai_find_by_win(int win_id) {
    for (int i = 0; i < MAX_OKAIS; i++) {
        if (okais[i].win_id == win_id) return i;
    }
    return -1;
}

struct okai* okai_get(int id) {
    if (id < 0 || id >= MAX_OKAIS) return 0;
    if (okais[id].win_id < 0) return 0;
    return &okais[id];
}

// The bridge token landed: show the challenge's success state in the widget frame. The
// frame's realm is parked (its pump slices stopped after the 2 s bootstrap budget), so the
// page's own script would never paint this — a direct eval into the parked realm does.
// Idempotent: every delivery re-applies it; the parked realm never overwrites the text.
void okai_widget_success(struct okai_tab* P) {
    for (int bi = 0; bi < MAX_OKAIS; bi++) {
        struct okai* b = &okais[bi];
        if (b->win_id < 0) continue;
        if (P < &b->tabs[0] || P >= &b->tabs[OKAI_SLOTS]) continue;
        int ti = (int)(P - b->tabs);
        for (int s = OKAI_MAX_TABS; s < OKAI_SLOTS; s++) {
            struct okai_tab* F = &b->tabs[s];
            if (!F->frame_used || F->parent_slot != ti) continue;
            if (!strstr(F->url, "challenges.cloudflare.com")) continue;
            struct wjs* js = F->doc ? wdoc_js(F->doc) : 0;
            if (js && wjs_ok(js)) wjs_widget_success(js);
            request_render(F, 0);
        }
        return;
    }
}
