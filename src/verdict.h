#ifndef VERDICT_H
#define VERDICT_H

// The Turnstile bridge client (see src/verdict.c): fetches a fresh token from
// the WebKitGTK bridge on the host and delivers it to the page's own
// onTurnstileReady callback. No shell command; browsing the site in okai is
// the whole flow.

struct wjs;
struct okai_tab;

// tab: whose tstl_done clears when the ask fails (empty cupboard, fetch error,
// realm gone) so the caller's retry loop re-asks instead of giving up.
// kind: CAP_* (okai.h) — which widget the page uses; site: the page URL the
// bridge must load and solve on (tokens are bound to the site's domain).
int  turnstile_bridge_request(struct wjs* js, struct okai_tab* tab, unsigned char kind, const char* site);   // 0 started (or already in flight), -1 refused
void turnstile_bridge_poll(void);                // drive the async fetch; call from okai_poll

#endif
