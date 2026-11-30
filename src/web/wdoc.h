#ifndef WEB_WDOC_H
#define WEB_WDOC_H

#include <stdint.h>
#include "surface.h"

// A loaded web document: DOM + stylesheets + images + layout. The browser
// shell feeds it bytes and fetch results and asks it to paint.
//
//   d = wdoc_new();
//   wdoc_load(d, url, html, len, charset);
//   while ((id = wdoc_next_fetch(d, url, sizeof url)) >= 0) {
//       ... fetch url ...
//       wdoc_fetch_done(d, id, bytes, len, content_type);   // len < 0: failed
//   }
//   wdoc_set_viewport(d, w, h);
//   wdoc_paint(d, surf, scroll_y);   // relayouts lazily

struct wdoc;

#define WDOC_HIT_NONE   0
#define WDOC_HIT_LINK   1
#define WDOC_HIT_FIELD  2
#define WDOC_HIT_BUTTON 3

struct wdoc_hit {
    int kind;
    int node;          // DOM node of the link / control
    char href[1024];   // absolute URL (links)
};

struct wdoc* wdoc_new(void);
void wdoc_set_frame(struct wdoc* d, int depth);   // nesting depth of an <iframe> document (0 = top level); set right after wdoc_new
void wdoc_set_frame_name(struct wdoc* d, const char* name);   // the <iframe name=""> (window.name) of a frame document
const char* wdoc_frame_name(struct wdoc* d);
int  wdoc_frame_depth(struct wdoc* d);
void wdoc_free(struct wdoc* d);
// Parse a document. charset: from the HTTP Content-Type (may be NULL).
int  wdoc_load(struct wdoc* d, const char* url, const char* html, int len, const char* charset);
// Next resource to fetch (absolute URL); returns its id or -1 when none.
int  wdoc_next_fetch(struct wdoc* d, char* url, int cap);
// Deliver a fetched resource (len < 0 = failed).
void wdoc_fetch_done(struct wdoc* d, int id, const char* bytes, int len, const char* ctype);
int  wdoc_pending(struct wdoc* d);       // resources not yet delivered
// Document y range [y0, y1] that lazy <img loading=lazy> images are loaded for; returns how many became fetchable.
int  wdoc_set_view(struct wdoc* d, int y0, int y1);
int  wdoc_is_css(struct wdoc* d, int id);
void wdoc_set_viewport(struct wdoc* d, int w, int h);
// Recompute styles/layout if needed; returns 1 if layout changed.
int  wdoc_update(struct wdoc* d);
int  wdoc_height(struct wdoc* d);        // document height px
int  wdoc_width(struct wdoc* d);
void wdoc_paint(struct wdoc* d, struct wsurf* s, int scroll_y);
void wdoc_paint_stale(struct wdoc* d, struct wsurf* s, int scroll_y);   // from the existing layout, never relayouts (video frames)
void wdoc_paint_invalidate(struct wdoc* d);
int  wdoc_anim_step(struct wdoc* d);   // 1 = a css animation is running (the caller renders)   // call after clearing or otherwise changing a surface the doc painted into
extern long wdoc_last_painted_px;     // pixels the last wdoc_paint drew (the whole surface for a full paint)
extern int wdoc_paint_check;           // 1: compare every damage-based repaint with a full paint (reports [paint] MISMATCH)
// Hit test at viewport (x, y) with the given scroll. Returns kind.
int  wdoc_hit(struct wdoc* d, int x, int y, int scroll_y, struct wdoc_hit* out);
const char* wdoc_title(struct wdoc* d);
const char* wdoc_url(struct wdoc* d);
uint32_t wdoc_background(struct wdoc* d);
struct wdom* wdoc_dom(struct wdoc* d);
// Mark the DOM changed (form typing, scripts): restyle + relayout next update.
void wdoc_invalidate(struct wdoc* d);
// A control's value changed (typing / checkbox): re-emit the display list only
// (the box is unaffected), so a keystroke does not restyle + relayout the page.
void wdoc_value_changed(struct wdoc* d);
// The adblocker's hide rules are re-collected when the DOM changes
// (called by the script mutation hooks in wjs.c; picked up by wdoc_update).
void wdoc_ablock_touch(struct wdoc* d);
// Document y (px) of an element with id/name (fragment navigation), -1 if none.
int  wdoc_anchor_y(struct wdoc* d, const char* frag);
// Stylesheets not yet delivered (gate the first paint).
int  wdoc_pending_css(struct wdoc* d);
// 1 if any painted content is position:fixed (scroll must repaint those rects).
int  wdoc_has_fixed(struct wdoc* d);
// Outermost position:fixed boxes in viewport px (top-level fixed containers).
// Returns the count written (at most max), 0 when none, -1 when too many to list.
struct wdoc_frect { int x, y, w, h; };
int  wdoc_fixed_rects(struct wdoc* d, struct wdoc_frect* out, int max);
// Border box of a node in document px; 0 if it has no box.
int  wdoc_node_rect(struct wdoc* d, int node, int* x, int* y, int* w, int* h);
// the same box in LU (1/64 px), no rounding: getBoundingClientRect answers LayoutUnit-exact values
int  wdoc_layout_rect_lu(struct wdoc* d, int node, int32_t* x, int32_t* y, int32_t* w, int32_t* h);
int  wdoc_scroll_get(struct wdoc* d, int node, int* x, int* y);               // element scroll offset (px); 0 = not a scroll container
int  wdoc_scroll_set(struct wdoc* d, int node, int x, int y);                 // clamped to the scrollable range; 1 = changed
int  wdoc_scroll_extent(struct wdoc* d, int node, int* sw, int* sh);          // scrollWidth / scrollHeight; 0 = not a scroll container
// Hit regions (links, controls) of the current layout, document px.
struct wdoc_region {
    int kind, node, fixed;
    int x, y, w, h;
    char href[512];
};
int  wdoc_hit_count(struct wdoc* d);
int  wdoc_hit_get(struct wdoc* d, int i, struct wdoc_region* out);
// Diagnostics.
void wdoc_stats(struct wdoc* d, char* out, int cap);

// Base64 / data: URL helper (returns heap bytes + length, or NULL).
char* wdoc_data_url(const char* url, int len, int* out_len, char* mime, int mime_cap);

// ---- page scripts ---------------------------------------------------------
// Resource kinds (wdoc_res_kind): what the shell is fetching.
#define WDOC_RK_CSS    0
#define WDOC_RK_IMG    1
#define WDOC_RK_SCRIPT 2
#define WDOC_RK_REQ    3   // fetch()/XMLHttpRequest
#define WDOC_RK_FONT   4   // @font-face src (TTF)
struct wjs;
// Run page scripts (ojs) for the next wdoc_load. Off by default.
void wdoc_set_scripting(struct wdoc* d, int on);
struct wjs* wdoc_js(struct wdoc* d);     // NULL when scripting is off (see wjs.h)
void wdoc_set_scroll(struct wdoc* d, int y);   // shell scroll (window.scrollY)
void wdoc_set_focus(struct wdoc* d, int node); // focused control (activeElement)
int  wdoc_res_kind(struct wdoc* d, int id);
// Streaming fetch(): the script wants the body as it arrives. The shell delivers the head (status, raw header lines) once, then
// pieces of the body, then wdoc_fetch_done2(len = WDOC_STREAM_END) when the transfer is complete.
#define WDOC_STREAM_END (-3)
int  wdoc_res_request_stream(struct wdoc* d, int id);                                       // mark a request as streaming (from the script's fetch call)
int  wdoc_res_request_nocors(struct wdoc* d, int id);                                       // a media element's own load: skip the CORS check
int  wdoc_res_cancel(struct wdoc* d, int id);                                              // the page aborted a request (XHR abort, AbortController)
int  wdoc_res_cancelled(struct wdoc* d, int id);                                           // ... the host drops its transfer
int  wdoc_res_stream(struct wdoc* d, int id);                                              // the script asked to stream this request
int  wdoc_fetch_head(struct wdoc* d, int id, int status, const char* headers, const char* final_url);   // returns WJS_* flags, or -1: refused (CORS) - do not stream
int  wdoc_fetch_chunk(struct wdoc* d, int id, const char* bytes, int len);                 // returns WJS_* flags
// Request details of a resource (RES_REQ may carry method/headers/body).
int  wdoc_fetch_info(struct wdoc* d, int id, const char** method, const char** headers,
                     const char** body, int* blen);
// Completion with HTTP status, raw response headers and the final URL
// (after redirects). len < 0 = failed.
void wdoc_fetch_done2(struct wdoc* d, int id, const char* bytes, int len, const char* ctype,
                      int status, const char* headers, const char* final_url);

#endif
