// verdict.c — the Turnstile bridge client.
//
// Division of labor (owner decision, 2026-11-21): our engine does NOT attempt
// the Turnstile attestation (it cannot pass; the door is closed by engine
// fingerprint — see build-host/TURNSTILE_STATE.md). A real WebKitGTK engine on
// the host solves it and hands out fresh single-use tokens over plain HTTP
// (127.0.0.1:8011 on the host, 10.0.2.2:8011 from the guest; run
// build-host/bridge_run.cmd to keep it alive).
//
// This module fetches a token and delivers it to the PAGE's own
// onTurnstileReady callback (wjs_turnstile_token), so the page's own script
// runs the rest of its flow exactly as it would in any browser. There is no
// shell command and no kernel-side verdict POST: browsing the site in okai is
// the whole flow.
//
// Driven by turnstile_bridge_poll() from okai_poll; requested per document by
// okai.c once the page has painted.

#include "verdict.h"
#include "okai.h"
#include "serial.h"
#include "string.h"
#include "memory.h"
#include "net/fetch.h"
#include "net/network.h"   // http_dechunk
#include "web/wjs.h"
#define BRIDGE_HOST "10.0.2.2"
#define BRIDGE_PORT 8011
#define TOKEN_MAX   4096   // reCAPTCHA tokens run ~1.9 KB; Turnstile ~0.7 KB

static int          tb_fh = -1;     // fetch handle; -1 = idle
static struct wjs*  tb_js;          // realm to deliver to (checked with wjs_ok before use)
static struct okai_tab* tb_tab;     // tab whose tstl_done clears when the ask fails
static unsigned char tb_kind = CAP_NONE;   // what we asked the bridge for

// body = response past the blank line, dechunked if needed
static const char* body_of(char* resp, int* len) {
    char* b = strstr(resp, "\r\n\r\n");
    if (!b) return resp;
    b += 4;
    *len -= (int)(b - resp);
    if (*len < 0) *len = 0;
    if (strstr(resp, "Transfer-Encoding: chunked") || strstr(resp, "transfer-encoding: chunked"))
        *len = http_dechunk(b, *len);
    return b;
}

// HTTP status code of a raw fetch response (0 if the shape is wrong)
static int http_code_of(const char* r) {
    if (!r || strncmp(r, "HTTP/", 5)) return 0;
    const char* p = r;
    while (*p && *p != ' ') p++;
    if (*p != ' ') return 0;
    p++;
    int code = 0;
    for (int i = 0; i < 3 && p[i] >= '0' && p[i] <= '9'; i++) code = code * 10 + (p[i] - '0');
    return (p[3] == ' ') ? code : 0;
}

// percent-encode a URL for the site= query parameter (unreserved chars stay bare)
static void enc_site(char* dst, size_t cap, const char* url) {
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    for (const char* p = url; *p && n + 4 < cap; p++) {
        char c = *p;
        int safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                   c == '-' || c == '_' || c == '.' || c == '~' || c == '/';
        if (safe) dst[n++] = c;
        else {
            dst[n++] = '%';
            dst[n++] = hex[(c >> 4) & 15];
            dst[n++] = hex[c & 15];
        }
    }
    dst[n] = 0;
}

int turnstile_bridge_request(struct wjs* js, struct okai_tab* tab, unsigned char kind, const char* site) {
    if (tb_fh >= 0) return 0;   // one request at a time; other tabs retry on their throttle
    if (!wjs_ok(js)) return -1;
    char enc[OKAI_URL_LEN], q[OKAI_URL_LEN + 32];
    enc_site(enc, sizeof enc, site ? site : "");
    static const char pfx[] = "/token?kind=";
    int n = 0;
    memcpy(q, pfx, sizeof pfx - 1);
    n = (int)sizeof pfx - 1;
    q[n++] = (char)('0' + (kind % 10));
    static const char mid[] = "&site=";
    memcpy(q + n, mid, sizeof mid - 1);
    n += (int)sizeof mid - 1;
    size_t el = strlen(enc);
    if (el > sizeof q - (size_t)n - 1) el = sizeof q - (size_t)n - 1;
    memcpy(q + n, enc, el);
    n += (int)el;
    q[n] = 0;
    struct fetch_opts o = {0};  // plain GET; the bridge answers Content-Length
    tb_fh = fetch_begin(BRIDGE_HOST, q, BRIDGE_PORT, 0, &o);
    if (tb_fh < 0) return -1;
    tb_js = js;
    tb_tab = tab;
    tb_kind = kind;
    serial_printf("[turnstile] asking the bridge for a %s token\n",
                  kind == CAP_RECAPTCHA ? "recaptcha" : kind == CAP_HCAPTCHA ? "hcaptcha" : "turnstile");
    return 0;
}

void turnstile_bridge_poll(void) {
    if (tb_fh < 0) return;
    int st = fetch_status(tb_fh);
    if (st == FETCH_RUNNING) return;
    if (st != FETCH_DONE) {
        serial_puts("[turnstile] bridge fetch failed\n");
        fetch_end(tb_fh);
        tb_fh = -1;
        tb_js = 0;
        if (tb_tab) { tb_tab->tstl_done = 0; tb_tab = 0; }   // re-ask on the next throttle tick
        return;
    }
    int len = 0;
    char* r = fetch_response(tb_fh, &len);
    int code = http_code_of(r);
    const char* body = code == 200 ? body_of(r, &len) : 0;
    // trim whitespace around the token
    while (body && len > 0 && (*body == ' ' || *body == '\r' || *body == '\n' || *body == '\t')) {
        body++;
        len--;
    }
    size_t tlen = 0;
    while (body && tlen < (size_t)len && body[tlen] && body[tlen] != '\r' && body[tlen] != '\n' &&
           body[tlen] != ' ' && body[tlen] != '\t')
        tlen++;
    if (code != 200) {
        serial_puts("[turnstile] bridge has no token (running? see bridge_run.cmd)\n");
        if (tb_tab) { tb_tab->tstl_done = 0; tb_tab = 0; }   // empty cupboard: re-ask until the mint lands
    } else if (!body || !tlen || tlen >= TOKEN_MAX) {
        serial_puts("[turnstile] bridge sent no usable token\n");
        if (tb_tab) { tb_tab->tstl_done = 0; tb_tab = 0; }   // re-ask until a real token lands
    } else if (wjs_ok(tb_js) &&
               (tb_kind == CAP_TURNSTILE ? wjs_turnstile_token(tb_js, body) == 0
                                         : wjs_captcha_token(tb_js, body) == 0)) {
        serial_printf("[turnstile] token delivered to the page (%lu bytes)\n", (unsigned long)tlen);
        if (tb_kind == CAP_TURNSTILE) okai_widget_success(tb_tab);   // the widget's frame shows Success! (the challenge is parked)
        tb_tab = 0;
    } else {
        serial_puts("[turnstile] realm gone; token dropped\n");
        if (tb_tab) { tb_tab->tstl_done = 0; tb_tab = 0; }
    }
    fetch_end(tb_fh);
    tb_fh = -1;
    tb_js = 0;
}
