// HTTP/HTTPS fetch engine (see fetch.h).
//
// Slots are requests; connections are pooled sockets (+ a TLS session for
// https). A waiting slot takes an idle connection to its origin when one
// exists (keep-alive), else opens a new one within the per-host and total
// limits. A connection walks DNS -> TCP -> (TLS handshake, which sends the
// request) -> response; a response complete by HTTP framing on a
// keep-alive-capable connection leaves it idle in the pool.
//
// Every TLS session and socket is independent; the TLS client's scratch
// buffers are only used within one step, so steps of different sessions
// may interleave freely (fetch_poll runs them one at a time).

#include "fetch.h"
#include "network.h"
#include "../bw.h"            // the wall: scheme/host verdicts before anything leaves
#include "../memory.h"
#include "../string.h"
#include "../serial.h"
#include "../crypto/tls_client.h"
#include "fcache.h"
#include "h2.h"
#include "../web/wua.h"

extern uint32_t tick_count;   // 100 Hz

#define CONN_MAX       12         // pooled connections (sockets: TCP_MAX_SOCKS)
#define CONN_PER_HOST  6          // like browsers
#define RESP_INIT      (64 * 1024)
#define RESP_MAX       (64 * 1024 * 1024)   // 8 MB was under modern uncompressed bundles (YouTube's 10.9 MB main app over plain HTTP failed twice)
#define RESP_HEADROOM  (TLS_RECORD_MAX_PAYLOAD + 64)
#define IDLE_TICKS     3000       // keep-alive: close after 30s unused
#include "../prof.h"
#define CONNECT_TICKS  1500       // DNS + TCP connect bound (15s) for a document navigation
#define CONNECT_SUB_TICKS 700     // ...for everything else (7s): a dead ad/tracking host must not hold a slot for long
#define STALL_TICKS    2500       // nothing received for 25s -> fail
#define STEP_TICKS     3          // TLS work per connection per poll (~30ms)

enum { CN_FREE = 0, CN_DNS, CN_TCP, CN_RUN, CN_IDLE, CN_H2 };
enum { SL_FREE = 0, SL_WAIT, SL_RUN, SL_DONE, SL_FAIL };

struct fconn {
    int st;
    int https;
    uint16_t port;
    char host[128];
    uint32_t ip;
    int sock;
    struct tls_state* tls;        // heap, kept across reuse of this pool entry
    struct tls_client_io io;
    int slot;                     // request being served, or -1
    uint32_t t0;                  // tick the current state began
    uint32_t t_progress;          // last tick bytes arrived / phase moved
    int served;                   // responses completed on this connection
    struct h2* h2;                // CN_H2: the HTTP/2 session (many requests at once)
    uint8_t* h2_in;               // ...bytes decrypted from the peer, handed to h2_input after every TLS record
    uint8_t* h2_send;             // ...the chunk of h2 output the TLS layer is sending
    int tls_noted;                // the wall already recorded this host's verified handshake
};

struct fslot {
    int st;
    uint32_t seq;                 // begin order (FIFO assignment)
    int https;
    uint16_t port;
    char host[128];
    char what[100];               // host + path prefix, for logs
    uint8_t* req;
    uint32_t req_len;
    char* resp;
    uint32_t resp_len, resp_cap;
    int conn;
    int fail_reason, fail_detail, offer_unaccepted, saw_close;
    int reused, stale_retried;
    uint32_t t_start;
    uint32_t req_off;       // plain HTTP: request bytes handed to TCP so far
    struct fcache_key key;  // cache key (valid when cacheable)
    int cacheable;          // a response to this request may be stored
    int prefetch;           // speculative: frees itself when done
    int nav;                // a document navigation (never failed fast by the recent-failure list)
    int h2sid;              // HTTP/2: the stream this request travels on
    int h2_over;            // HTTP/2: the response did not fit the buffer
};

static struct fconn conns[CONN_MAX];
static struct fslot slots[FETCH_MAX];
static uint32_t slot_seq;

static int io_send(const uint8_t* buf, uint32_t len, void* user) {
    struct fconn* c = (struct fconn*)user;
    return tcp_send(c->sock, buf, len) == 0 ? 0 : -1;
}

static uint32_t io_send_space(void* user) {
    struct fconn* c = (struct fconn*)user;
    return tcp_send_space(c->sock);
}

static int io_recv(uint8_t* buf, uint32_t cap, uint32_t timeout_ms, void* user) {
    (void)timeout_ms;   // never blocks: 0 = nothing yet, -1 = end of stream
    struct fconn* c = (struct fconn*)user;
    return tcp_recv(c->sock, buf, cap);
}

static void scopy(char* d, const char* s, int cap) {
    int i = 0;
    while (s[i] && i < cap - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}

static int host_eq(const char* a, const char* b) {
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
    }
    return *a == *b;
}

// ---- response buffer -------------------------------------------------------------

// Make room for `need` more bytes (+1 for the terminating NUL). Grows
// geometrically up to RESP_MAX; returns -1 when it cannot.
static int resp_reserve(struct fslot* s, uint32_t need) {
    if (s->resp && s->resp_cap - s->resp_len > need) return 0;
    uint32_t want = s->resp_cap ? s->resp_cap : RESP_INIT;
    while (want - s->resp_len <= need && want < RESP_MAX) want *= 2;
    if (want > RESP_MAX) want = RESP_MAX;
    if (want <= s->resp_cap) return -1;
    char* n = (char*)krealloc(s->resp, want);
    if (!n) return -1;
    s->resp = n;
    s->resp_cap = want;
    return s->resp_cap - s->resp_len > need ? 0 : -1;
}

// ---- HTTP message framing ----------------------------------------------------------

static int header_end(const char* r, uint32_t n) {
    for (uint32_t i = 0; i + 3 < n; i++)
        if (r[i] == '\r' && r[i + 1] == '\n' && r[i + 2] == '\r' && r[i + 3] == '\n') return (int)i + 4;
    return -1;
}

static int lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

// Does header `name` (lowercase) carry `token` (lowercase) in its value?
static int header_has(const char* r, int he, const char* name, const char* token) {
    int nl = (int)strlen(name), tl = (int)strlen(token);
    for (int i = 0; i < he; i++) {
        if (i > 0 && r[i - 1] != '\n') continue;
        int k = 0;
        while (k < nl && i + k < he && lc(r[i + k]) == name[k]) k++;
        if (k != nl || i + k >= he || r[i + k] != ':') continue;
        int e = i + k + 1;
        while (e < he && r[e] != '\r' && r[e] != '\n') e++;
        for (int p = i + k + 1; p + tl <= e; p++) {
            int m = 0;
            while (m < tl && lc(r[p + m]) == token[m]) m++;
            if (m == tl) return 1;
        }
    }
    return 0;
}

// 1 = the message is complete (by Content-Length / chunked framing, or a
// body-less status); *ka = the connection may carry another request.
// 2 = close-delimited body (read to EOF, no reuse). 0 = need more bytes.
static int message_state(const char* r, uint32_t n, int* ka) {
    *ka = 0;
    int he = header_end(r, n);
    if (he < 0) return 0;
    int status = 0;
    if (n > 12 && r[0] == 'H' && r[8] == ' ')
        status = (r[9] - '0') * 100 + (r[10] - '0') * 10 + (r[11] - '0');
    int http11 = n > 8 && r[5] == '1' && r[7] == '1';
    int body_less = status == 204 || status == 304;
    int v = body_less ? TLS_RESP_COMPLETE : tls_response_complete((const uint8_t*)r, n);
    if (v == TLS_RESP_UNKNOWN) return 2;
    if (v != TLS_RESP_COMPLETE) return 0;
    *ka = http11 && !header_has(r, he, "connection", "close");
    return 1;
}

// ---- connections ---------------------------------------------------------------------

static void conn_close(struct fconn* c, int abort_it) {
    if (c->st == CN_FREE) return;
    if (c->sock >= 0) {
        if (abort_it) tcp_abort(c->sock);
        else tcp_close(c->sock);
    }
    c->sock = -1;
    if (c->tls) tls_state_wipe(c->tls);
    if (c->h2) { h2_free(c->h2); c->h2 = 0; }
    if (c->h2_in) { kfree(c->h2_in); c->h2_in = 0; }
    if (c->h2_send) { kfree(c->h2_send); c->h2_send = 0; }
    c->st = CN_FREE;
    c->slot = -1;
}

void fetch_close_idle(void) {
    for (int i = 0; i < CONN_MAX; i++)
        if (conns[i].st == CN_IDLE || (conns[i].st == CN_H2 && h2_active(conns[i].h2) == 0)) conn_close(&conns[i], 0);
}

// ---- HTTP/2 ------------------------------------------------------------------------------------------------------
// One TLS connection per origin carries every request to it as a stream (net/h2.c does the framing). The first connection
// to an origin offers "h2" in ALPN; what the server answers is remembered, so later requests either join the session or go
// the HTTP/1.1 way. Requests are built as HTTP/1.1 messages like always; h2_open turns them into header blocks, and the
// responses come back as an HTTP/1.1 head plus body, so everything above this file sees the same bytes either way.

#define H2_IN_CAP (80 * 1024)        // decrypted bytes from one or two TLS records, handed to the session right away
#define H2_SEND_CHUNK (16 * 1024)

#define ORIGINS_MAX 32
static struct { char host[128]; uint16_t port; uint8_t state; } origins[ORIGINS_MAX];   // state: 0 unknown, 1 h2, 2 http/1.1 only
static int origin_cursor;

static int origin_find(const char* host, uint16_t port) {
    for (int i = 0; i < ORIGINS_MAX; i++)
        if (origins[i].host[0] && origins[i].port == port && host_eq(origins[i].host, host)) return i;
    return -1;
}

static int origin_state(const char* host, uint16_t port) {
    int i = origin_find(host, port);
    return i < 0 ? 0 : origins[i].state;
}

static void origin_set(const char* host, uint16_t port, int state) {
    int i = origin_find(host, port);
    if (i < 0) {
        i = origin_cursor++ % ORIGINS_MAX;
        scopy(origins[i].host, host, sizeof origins[i].host);
        origins[i].port = port;
    }
    origins[i].state = (uint8_t)state;
}

static void slot_fail(struct fslot* s, struct fconn* c, int reason, const char* why);
static int conn_matches(const struct fconn* c, const struct fslot* s);

static struct fslot* slot_of_user(void* u) { return &slots[(int)(intptr_t)u]; }

static void h2_on_head(void* u, const char* head, uint32_t len) {
    struct fslot* s = slot_of_user(u);
    if (resp_reserve(s, len) != 0) { s->h2_over = 1; return; }
    memcpy(s->resp + s->resp_len, head, len);
    s->resp_len += len;
}

static void h2_on_data(void* u, const uint8_t* d, uint32_t len) {
    struct fslot* s = slot_of_user(u);
    if (s->h2_over) return;
    if (resp_reserve(s, len) != 0) { s->h2_over = 1; return; }
    memcpy(s->resp + s->resp_len, d, len);
    s->resp_len += len;
}

// Send a request that had no answer yet through the queue again (a new session, or HTTP/1.1).
static void slot_requeue(struct fslot* s) {
    s->stale_retried = 1;
    s->h2sid = 0;
    s->h2_over = 0;
    s->resp_len = 0;
    s->conn = -1;
    s->reused = 0;
    s->st = SL_WAIT;
}

// The session carrying slot s is gone (or broke): try once more, otherwise fail it.
static void slot_h2_lost(struct fslot* s) {
    struct fconn* c = s->conn >= 0 ? &conns[s->conn] : 0;
    if (!s->stale_retried && s->resp_len == 0) {
        if (c && c->served == 0) origin_set(s->host, s->port, 2);          // it never worked even once: stop trying HTTP/2 here
        serial_printf("[fetch] HTTP/2 connection lost before an answer, retrying (%s)\n", s->what);
        slot_requeue(s);
        return;
    }
    slot_fail(s, 0, 0, "http/2 connection lost");
}

static void h2_on_end(void* u, int how, uint32_t code) {
    struct fslot* s = slot_of_user(u);
    struct fconn* c = s->conn >= 0 ? &conns[s->conn] : 0;
    (void)code;
    if (how == H2_END_OK) {
        if (s->h2_over) { slot_fail(s, 0, TLS_FAIL_OVERFLOW, "response too large"); return; }
        if (resp_reserve(s, 1) != 0) { slot_fail(s, 0, TLS_FAIL_OVERFLOW, "response too large"); return; }
        s->resp[s->resp_len] = 0;
        s->st = SL_DONE;
        s->saw_close = 0;
        s->conn = -1;
        if (c) { c->served++; c->t0 = tick_count; }
        serial_printf("[tls-net] received %u bytes (%s, %ums) [h2]%s\n", s->resp_len, s->what, (tick_count - s->t_start) * 10,
                      c && c->served > 1 ? " [reused]" : "");
        if (s->cacheable) fcache_store(&s->key, s->resp, s->resp_len, tick_count, s->prefetch);
        return;
    }
    if (how == H2_END_RETRY && !s->stale_retried) {
        serial_printf("[fetch] HTTP/2 stream not processed by the server, retrying (%s)\n", s->what);
        slot_requeue(s);
        return;
    }
    if (how == H2_END_BROKEN) { slot_h2_lost(s); return; }
    slot_fail(s, 0, 0, "http/2 stream reset");
}

static const struct h2_cb h2_callbacks = { h2_on_head, h2_on_data, h2_on_end };

// Is a connection to this slot's origin still working its way through DNS / TCP / the TLS handshake?
static int handshaking(const struct fslot* s) {
    for (int i = 0; i < CONN_MAX; i++) {
        const struct fconn* c = &conns[i];
        if (c->st == CN_FREE || c->st == CN_IDLE || c->st == CN_H2 || !conn_matches(c, s)) continue;
        if (c->st == CN_DNS || c->st == CN_TCP) return 1;
        if (c->st == CN_RUN && c->tls && c->tls->offer_h2 && c->tls->phase < TLS_PH_RECV_BODY) return 1;
    }
    return 0;
}

// Put slot si on an HTTP/2 session to its origin. 1 = started, -1 = wait (the session is full), 0 = not applicable.
static int h2_assign(int si) {
    struct fslot* s = &slots[si];
    if (origin_state(s->host, s->port) == 2) return 0;
    int full = 0;
    for (int i = 0; i < CONN_MAX; i++) {
        struct fconn* c = &conns[i];
        if (c->st != CN_H2 || !conn_matches(c, s) || !c->h2) continue;
        if (h2_can_open(c->h2)) {
            int id = h2_open(c->h2, s->req, s->req_len, (void*)(intptr_t)si);
            if (id < 0) continue;
            s->h2sid = id;
            s->conn = i;
            s->st = SL_RUN;
            s->reused = c->served > 0;
            s->resp_len = 0;
            c->t0 = tick_count;
            return 1;
        }
        if (!h2_draining(c->h2)) full = 1;
    }
    return full ? -1 : 0;
}

// The TLS handshake of c (carrying slot s's request) ended with ALPN h2: switch the connection to a session.
static void h2_attach(struct fconn* c, struct fslot* s) {
    origin_set(c->host, c->port, 1);
    c->h2 = h2_new(&h2_callbacks);
    c->h2_in = (uint8_t*)kmalloc(H2_IN_CAP);
    c->h2_send = (uint8_t*)kmalloc(H2_SEND_CHUNK);
    if (!c->h2 || !c->h2_in || !c->h2_send) { slot_fail(s, c, 0, "out of memory"); return; }
    c->tls->out = c->h2_in;
    c->tls->out_cap = H2_IN_CAP;
    c->tls->out_len = 0;
    c->st = CN_H2;
    c->slot = -1;
    serial_printf("[tls-net] HTTP/2 with %s\n", c->host);
    s->resp_len = 0;
    int id = h2_open(c->h2, s->req, s->req_len, (void*)(intptr_t)(s - slots));
    if (id < 0) { slot_fail(s, c, 0, "http/2 request refused"); return; }
    s->h2sid = id;
    c->t0 = c->t_progress = tick_count;
}

// The connection died under its streams.
static void h2_conn_lost(struct fconn* c) {
    int ci = (int)(c - conns);
    for (int i = 0; i < FETCH_MAX; i++)
        if (slots[i].st == SL_RUN && slots[i].conn == ci && slots[i].h2sid) slot_h2_lost(&slots[i]);
    conn_close(c, 1);
}

static void h2_run(struct fconn* c) {
    uint32_t t0 = tick_count;
    for (int iter = 0; iter < 256; iter++) {
        if (tls_state_sent_all(c->tls)) {
            uint32_t n;
            const uint8_t* p = h2_out(c->h2, &n);
            if (n) {
                if (n > H2_SEND_CHUNK) n = H2_SEND_CHUNK;
                memcpy(c->h2_send, p, n);
                h2_out_done(c->h2, n);
                tls_state_queue(c->tls, c->h2_send, n);
                c->t_progress = tick_count;
            }
        }
        int avail = tcp_rx_avail(c->sock);
        c->tls->out = c->h2_in;
        c->tls->out_cap = H2_IN_CAP;
        PROF_BEGIN(PZ_TLS);
        int r = tls_state_step(c->tls, &c->io);
        PROF_END(PZ_TLS);
        if (r == TLS_STEP_ERR) { h2_conn_lost(c); return; }
        if (c->tls->out_len) {
            c->t_progress = tick_count;
            int hr = h2_input(c->h2, c->h2_in, c->tls->out_len);
            c->tls->out_len = 0;
            if (hr < 0 || h2_dead(c->h2)) { h2_conn_lost(c); return; }
        }
        if (r == TLS_STEP_DONE) { h2_conn_lost(c); return; }                   // the peer closed
        uint32_t pending;
        h2_out(c->h2, &pending);
        if (avail == 0 && !pending && tls_state_sent_all(c->tls)) break;
        if ((uint32_t)(tick_count - t0) >= STEP_TICKS) break;
    }
    if (h2_active(c->h2) == 0) {
        if (h2_draining(c->h2) || (uint32_t)(tick_count - c->t0) > IDLE_TICKS) conn_close(c, 0);
        return;
    }
    c->t0 = tick_count;
    if ((uint32_t)(tick_count - c->t_progress) > STALL_TICKS) h2_conn_lost(c);
}

static void slot_finish(struct fslot* s, struct fconn* c, int keep) {
    s->st = SL_DONE;
    if (s->resp) s->resp[s->resp_len] = 0;
    s->saw_close = (c->https && c->tls) ? c->tls->saw_close : 0;
    s->conn = -1;
    c->served++;
    if (c->https)
        serial_printf("[tls-net] received %u bytes (%s, %ums)%s\n", s->resp_len, s->what,
                      (tick_count - s->t_start) * 10, s->reused ? " [reused]" : "");
    else
        serial_printf("[http] received %u bytes (%s, %ums)%s\n", s->resp_len, s->what,
                      (tick_count - s->t_start) * 10, s->reused ? " [reused]" : "");
    if (s->cacheable && s->resp) {
        int ka2 = 0;
        if (s->h2sid || message_state(s->resp, s->resp_len, &ka2) == 1) fcache_store(&s->key, s->resp, s->resp_len, tick_count, s->prefetch);
    }
    if (keep && c->st == CN_RUN && !tcp_failed(c->sock) && tcp_state(c->sock) == TCP_STATE_ESTABLISHED) {
        // keep came from message_state()==1, i.e. the response was framed
        // complete: record it so tls_state_reuse() itself insists on it.
        if (c->https && c->tls) tls_state_mark_complete(c->tls);
        c->st = CN_IDLE;
        c->slot = -1;
        c->t0 = tick_count;
    } else {
        conn_close(c, 0);
    }
}

// A reused connection that dies before the first response byte was closed
// by the server while idle (keep-alive timeout race): the request was
// never processed — run it again on a fresh connection.
static int slot_retry_stale(struct fslot* s, struct fconn* c) {
    if (!s->reused || s->stale_retried || s->resp_len != 0) return 0;
    serial_printf("[fetch] stale keep-alive connection for %s, retrying fresh\n", s->what);
    conn_close(c, 1);
    s->stale_retried = 1;
    s->reused = 0;
    s->conn = -1;
    s->st = SL_WAIT;
    return 1;
}

static void slot_fail(struct fslot* s, struct fconn* c, int reason, const char* why) {
    if (c && slot_retry_stale(s, c)) return;
    s->st = SL_FAIL;
    s->fail_reason = reason;
    if (c && c->https && c->tls && reason) {
        s->fail_detail = c->tls->cert_detail;
        s->offer_unaccepted = c->tls->offer_psk && !c->tls->psk_accepted;
        serial_printf("[tls-net] handshake/download FAILED (reason=%d detail=%d phase=%d) %s\n",
                      reason, s->fail_detail, c->tls->phase, s->what);
    } else {
        serial_printf("[%s] fetch failed: %s (%s)\n", s->https ? "tls-net" : "http", why, s->what);
    }
    s->conn = -1;
    if (c) conn_close(c, 1);
}

// TLS session for pool entry c (allocated once, reused).
static int conn_tls(struct fconn* c) {
    if (!c->tls) c->tls = (struct tls_state*)kmalloc(sizeof(struct tls_state));
    return c->tls ? 0 : -1;
}

// Point the TLS output at the slot's (possibly regrown) buffer.
static void tls_bind_out(struct fconn* c, struct fslot* s) {
    resp_reserve(s, RESP_HEADROOM);
    c->tls->out = (uint8_t*)s->resp;
    c->tls->out_cap = s->resp_cap ? s->resp_cap - 1 : 0;
}

// Plain HTTP: hand the rest of the request to TCP as far as the send buffer / peer window allow.
// 1 = all sent, 0 = more to go (call again), -1 = failed.
static int http_push(struct fconn* c, struct fslot* s) {
    while (s->req_off < s->req_len) {
        uint32_t sp = tcp_send_space(c->sock);
        if (!sp) return tcp_failed(c->sock) ? -1 : 0;
        uint32_t n = s->req_len - s->req_off;
        if (n > sp) n = sp;
        if (tcp_send(c->sock, s->req + s->req_off, n) != 0) return -1;
        s->req_off += n;
        c->t_progress = tick_count;
    }
    return 1;
}

static void conn_start_request(struct fconn* c, struct fslot* s) {
    if (c->https) {
        if (conn_tls(c) != 0 || resp_reserve(s, RESP_HEADROOM) != 0) {
            slot_fail(s, c, 0, "out of memory");
            return;
        }
        tls_state_init(c->tls, c->host, c->port, s->req, s->req_len,
                       (uint8_t*)s->resp, s->resp_cap - 1);
        tls_state_set_now_ms(c->tls, (uint64_t)tick_count * 10);
        c->tls->offer_h2 = origin_state(c->host, c->port) != 2;      // HTTP/2 unless this origin is known not to speak it
        serial_printf("[tls-net] TCP established, handshake... (%s)\n", s->what);
    } else {
        s->req_off = 0;
        if (http_push(c, s) < 0) { slot_fail(s, c, 0, "send failed"); return; }
        serial_printf("[http] sending request to %s\n", s->what);
    }
    c->st = CN_RUN;
    c->t0 = c->t_progress = tick_count;
}

// Drive one running connection.
static void conn_run(struct fconn* c) {
    struct fslot* s = &slots[c->slot];
    uint32_t t0 = tick_count;
    if (c->https) {
        for (int iter = 0; iter < 512; iter++) {
            int avail = tcp_rx_avail(c->sock);
            int phase = c->tls->phase;
            uint32_t before = c->tls->out_len;
            uint32_t req_before = c->tls->req_off;
            tls_bind_out(c, s);
            PROF_BEGIN(PZ_TLS);
            int r = tls_state_step(c->tls, &c->io);
            PROF_END(PZ_TLS);
#ifdef BW_ENABLED
            if (c->tls->phase == TLS_PH_RECV_BODY && !c->tls_noted) {   // a verified handshake completed
                c->tls_noted = 1;
                bw_note_tls(c->host);
            }
#endif
            if (c->tls->phase == TLS_PH_RECV_BODY && c->tls->offer_h2 && r != TLS_STEP_ERR) {
                if (c->tls->alpn_h2) { h2_attach(c, s); return; }
                origin_set(c->host, c->port, 2);                                // the server answered http/1.1
                c->tls->offer_h2 = 0;
            }
            if (c->tls->req_off != req_before) c->t_progress = tick_count;      // a big request is going out
            s->resp_len = c->tls->out_len;
            if (r == TLS_STEP_ERR) {
                slot_fail(s, c, c->tls->fail_reason ? c->tls->fail_reason : TLS_FAIL_PROTO, "tls");
                return;
            }
            if (avail > 0 || c->tls->phase != phase) c->t_progress = tick_count;
            if (r == TLS_STEP_DONE) {
                // End of stream (EOF at a record boundary / close_notify).
                if (s->resp_len == 0) {
                    if (slot_retry_stale(s, c)) return;
                    slot_fail(s, c, 0, "connection closed before a response");
                    return;
                }
                slot_finish(s, c, 0);
                return;
            }
            if (c->tls->phase == TLS_PH_RECV_BODY && s->resp_len != before) {
                int ka = 0;
                int ms = message_state(s->resp, s->resp_len, &ka);
                if (ms == 1) { slot_finish(s, c, ka); return; }
            }
            if (avail == 0 && c->tls->phase == phase) break;   // waiting for bytes
            if ((uint32_t)(tick_count - t0) >= STEP_TICKS) break;
        }
    } else {
        if (s->req_off < s->req_len && http_push(c, s) < 0) { slot_fail(s, c, 0, "send failed"); return; }
        for (int iter = 0; iter < 64; iter++) {
            if (resp_reserve(s, 16384) != 0) { slot_fail(s, c, 0, "response too large"); return; }
            int n = tcp_recv(c->sock, (uint8_t*)s->resp + s->resp_len, s->resp_cap - 1 - s->resp_len);
            if (n < 0) {
                if (s->resp_len == 0) {
                    if (slot_retry_stale(s, c)) return;
                    slot_fail(s, c, 0, "connection closed before a response");
                    return;
                }
                slot_finish(s, c, 0);   // close-delimited (or truncated: okai judges framing)
                return;
            }
            if (n == 0) break;
            s->resp_len += (uint32_t)n;
            c->t_progress = tick_count;
            int ka = 0;
            if (message_state(s->resp, s->resp_len, &ka) == 1) { slot_finish(s, c, ka); return; }
        }
    }
    if ((uint32_t)(tick_count - c->t_progress) > STALL_TICKS) slot_fail(s, c, 0, "timed out");
}

// An idle pooled connection: watch for the server closing it, absorb
// post-response records (NewSessionTicket), expire it.
static void conn_idle(struct fconn* c) {
    if (tcp_failed(c->sock) || tcp_state(c->sock) != TCP_STATE_ESTABLISHED ||
        (uint32_t)(tick_count - c->t0) > IDLE_TICKS) {
        conn_close(c, 0);
        return;
    }
    if (tcp_rx_avail(c->sock) <= 0) return;
    if (!c->https) { conn_close(c, 1); return; }   // unsolicited bytes: unusable
    static uint8_t sink[1];
    for (int iter = 0; iter < 8 && tcp_rx_avail(c->sock) > 0; iter++) {
        c->tls->out = sink;
        c->tls->out_cap = 0;
        c->tls->out_len = 0;
        int r = tls_state_step(c->tls, &c->io);
        if (r != TLS_STEP_AGAIN || c->tls->out_len) { conn_close(c, 1); return; }
    }
}

// Hosts that just failed to resolve or connect: requests to them fail at once for a while instead of each holding a
// connection slot for the whole DNS/connect bound (an ad or tracking host that is blocked or gone is retried by pages in
// bursts, and a handful of those starve every other request).
#define NEG_MAX 16
static struct { char host[64]; uint32_t until; } neg[NEG_MAX];
static int neg_blocked(const char* host) {
    for (int i = 0; i < NEG_MAX; i++)
        if (neg[i].until && (int32_t)(neg[i].until - tick_count) > 0 && !strncmp(neg[i].host, host, sizeof neg[i].host - 1)) return 1;
    return 0;
}
static void neg_add(const char* host, uint32_t ticks) {
    int slot = 0;
    for (int i = 0; i < NEG_MAX; i++) {
        if (neg[i].until && !strncmp(neg[i].host, host, sizeof neg[i].host - 1)) { slot = i; goto set; }
        if (!neg[i].until || (int32_t)(neg[i].until - tick_count) <= 0) { slot = i; goto set; }
        if ((int32_t)(neg[i].until - neg[slot].until) < 0) slot = i;
    }
set:
    strncpy(neg[slot].host, host, sizeof neg[slot].host - 1);
    neg[slot].host[sizeof neg[slot].host - 1] = 0;
    neg[slot].until = tick_count + ticks;
}

static void conn_step(struct fconn* c) {
    struct fslot* s = c->slot >= 0 ? &slots[c->slot] : 0;
    switch (c->st) {
    case CN_DNS: {
        uint32_t ip;
        if (s && !s->nav && neg_blocked(c->host)) { slot_fail(s, c, 0, "host failed a moment ago"); return; }
        int r = dns_lookup(c->host, &ip);
        if (r < 0) { neg_add(c->host, 1000); slot_fail(s, c, 0, "DNS failed (no A record)"); return; }
        if (r > 0) {
            c->ip = ip;
            c->sock = tcp_open(ip, c->port);
            if (c->sock >= 0) { c->st = CN_TCP; return; }   // keep t0: one connect bound
        }
        if ((uint32_t)(tick_count - c->t0) > ((s && s->nav) ? CONNECT_TICKS : CONNECT_SUB_TICKS)) slot_fail(s, c, 0, "DNS timed out");
        return;
    }
    case CN_TCP: {
        int st = tcp_state(c->sock);
        if (st == TCP_STATE_ESTABLISHED) { conn_start_request(c, s); return; }
        if (tcp_failed(c->sock) || st == TCP_STATE_CLOSED) { neg_add(c->host, 500); slot_fail(s, c, 0, "connect failed"); return; }
        if ((uint32_t)(tick_count - c->t0) > ((s && s->nav) ? CONNECT_TICKS : CONNECT_SUB_TICKS)) { neg_add(c->host, 1500); slot_fail(s, c, 0, "connect timed out"); }
        return;
    }
    case CN_RUN:
        conn_run(c);
        return;
    case CN_H2:
        h2_run(c);
        return;
    case CN_IDLE:
        conn_idle(c);
        return;
    }
}

// ---- assignment ----------------------------------------------------------------------

static int conn_matches(const struct fconn* c, const struct fslot* s) {
    return c->https == s->https && c->port == s->port && host_eq(c->host, s->host);
}

// Give waiting slot s a connection. Returns 1 if it started.
static int slot_assign(int si) {
    struct fslot* s = &slots[si];
    if (s->https) {
        int r = h2_assign(si);
        if (r) return r > 0;
    }
    // 1. an idle keep-alive connection to the same origin
    for (int i = 0; i < CONN_MAX; i++) {
        struct fconn* c = &conns[i];
        if (c->st != CN_IDLE || !conn_matches(c, s)) continue;
        int ok;
        if (c->https) {
            ok = resp_reserve(s, RESP_HEADROOM) == 0 &&
                 tls_state_reuse(c->tls, &c->io, s->req, s->req_len,
                                 (uint8_t*)s->resp, s->resp_cap - 1) == 0;
        } else {
            s->req_off = 0;
            ok = http_push(c, s) >= 0;
        }
        if (!ok) { conn_close(c, 1); continue; }
        c->st = CN_RUN;
        c->slot = si;
        c->t0 = c->t_progress = tick_count;
        s->conn = i;
        s->st = SL_RUN;
        s->reused = 1;
        return 1;
    }
    // 2. a new connection, within the per-host and pool limits
    int per_host = 0, free_i = -1, idle_other = -1;
    for (int i = 0; i < CONN_MAX; i++) {
        struct fconn* c = &conns[i];
        if (c->st == CN_FREE) { if (free_i < 0) free_i = i; continue; }
        if (conn_matches(c, s)) per_host++;
        else if ((c->st == CN_IDLE || (c->st == CN_H2 && c->h2 && h2_active(c->h2) == 0)) &&      // an HTTP/2 session with no stream open is idle too
                 (idle_other < 0 || (int32_t)(c->t0 - conns[idle_other].t0) < 0))
            idle_other = i;
    }
    if (per_host >= CONN_PER_HOST) return 0;
    if (s->https && origin_state(s->host, s->port) != 2 && handshaking(s)) return 0;     // the first connection decides h2 or not
    if (free_i < 0 && idle_other >= 0) {   // evict the longest-idle other origin
        conn_close(&conns[idle_other], 0);
        free_i = idle_other;
    }
    if (free_i < 0) return 0;
    struct fconn* c = &conns[free_i];
    c->st = CN_DNS;
    c->https = s->https;
    c->port = s->port;
    scopy(c->host, s->host, sizeof c->host);
    c->sock = -1;
    c->slot = si;
    c->served = 0;
    c->t0 = c->t_progress = tick_count;
    c->io.send = io_send;
    c->io.recv = io_recv;
    c->io.send_space = io_send_space;
    c->io.user = c;
    s->conn = free_i;
    s->st = SL_RUN;
    s->reused = 0;
    return 1;
}

void fetch_poll(void) {
    // Assign waiting requests in the order they were made.
    for (;;) {
        int best = -1;
        for (int i = 0; i < FETCH_MAX; i++)
            if (slots[i].st == SL_WAIT && (best < 0 || (int32_t)(slots[i].seq - slots[best].seq) < 0))
                best = i;
        if (best < 0) break;
        if (!slot_assign(best)) {
            // Blocked (limits): let later requests to other hosts go ahead.
            int any = 0;
            for (int i = 0; i < FETCH_MAX; i++)
                if (i != best && slots[i].st == SL_WAIT && slot_assign(i)) any = 1;
            (void)any;
            break;
        }
    }
    for (int i = 0; i < CONN_MAX; i++)
        if (conns[i].st != CN_FREE) conn_step(&conns[i]);
    // speculative loads free themselves (a finished one is already in the cache)
    for (int i = 0; i < FETCH_MAX; i++)
        if (slots[i].prefetch && (slots[i].st == SL_DONE || slots[i].st == SL_FAIL)) fetch_end(i);
}

// ---- public API ----------------------------------------------------------------------

static void put(uint8_t* b, uint32_t* n, uint32_t cap, const char* s) {
    while (*s && *n < cap) b[(*n)++] = (uint8_t)*s++;
}

// Cache key of a request: everything that makes two requests the same thing for a cache.
static void request_key(struct fcache_key* k, const char* host, const char* path, uint16_t port, int https,
                        const struct fetch_opts* o) {
    fcache_key_init(k);
    char pb[8];
    pb[0] = https ? 's' : 'p';
    pb[1] = (char)(port & 0xFF);
    pb[2] = (char)(port >> 8);
    pb[3] = o && o->gzip ? 'z' : 'r';
    pb[4] = o && o->accept_html ? 'h' : 'a';
    fcache_key_add(k, pb, 5);
    fcache_key_add(k, host, (uint32_t)strlen(host));
    fcache_key_add(k, path, (uint32_t)strlen(path));
    if (o && o->extra) {                 // Origin selects the CORS variant of a response
        for (const char* p = o->extra; *p; ) {
            const char* e = p;
            while (*e && *e != '\r' && *e != '\n') e++;
            if (e - p > 8 && (p[0] | 32) == 'o' && (p[1] | 32) == 'r' && (p[2] | 32) == 'i' && (p[3] | 32) == 'g' &&
                (p[4] | 32) == 'i' && (p[5] | 32) == 'n' && p[6] == ':')
                fcache_key_add(k, p, (uint32_t)(e - p));
            p = e;
            while (*p == '\r' || *p == '\n') p++;
        }
    }
}

// A ranged request is never answered from (or stored into) the cache: the key is the URL, and a stored whole-body 200 handed to a
// `Range: bytes=0-739` request makes a player that walks a file in byte ranges get the whole file again for every piece.
static int has_range_header(const char* extra) {
    for (const char* p = extra; p && *p; ) {
        if ((p[0] | 32) == 'r' && (p[1] | 32) == 'a' && (p[2] | 32) == 'n' && (p[3] | 32) == 'g' && (p[4] | 32) == 'e' && p[5] == ':') return 1;
        while (*p && *p != '\n') p++;
        while (*p == '\r' || *p == '\n') p++;
    }
    return 0;
}

static int begin_request(const char* host, const char* path, uint16_t port, int https,
                         const struct fetch_opts* o, int prefetch) {
    if (!host || !host[0]) return -1;
    if (!path || !path[0]) path = "/";
    uint16_t eport = port ? port : (uint16_t)(https ? 443 : 80);
    const char* meth = o && o->method && o->method[0] ? o->method : "GET";
    int cacheable = o && o->cache && !strcmp(meth, "GET") && !(o->body && o->body_len) && !has_range_header(o ? o->extra : 0);
    struct fcache_key key;
    if (cacheable) {
        request_key(&key, host, path, eport, https, o);
        if (!prefetch) {
            for (int i = 0; i < FETCH_MAX; i++)   // a speculative load of exactly this: take it over
                if (slots[i].st != SL_FREE && slots[i].prefetch && slots[i].key.h1 == key.h1 && slots[i].key.h2 == key.h2) {
                    slots[i].prefetch = 0;
                    serial_printf("[cache] adopted prefetch %s\n", slots[i].what);
                    return i;
                }
        }
    }
    int h = -1;
    for (int i = 0; i < FETCH_MAX; i++) if (slots[i].st == SL_FREE) { h = i; break; }
    if (h < 0) return -1;
    struct fslot* s = &slots[h];
    memset(s, 0, sizeof *s);
    s->prefetch = prefetch;
    s->nav = o && o->accept_html;
#ifdef BW_ENABLED
    {   // the wall: verdict over scheme/host/kind before anything leaves — a
        // blocked request becomes a natural FETCH_FAILED (no cache lookups, no wire)
        if (bw_fetch_verdict(host, https, s->nav)) {
            int k = 0;
            for (const char* p = host; *p && k < 60; p++) s->what[k++] = *p;
            s->what[k] = 0;
            s->https = https ? 1 : 0;
            s->conn = -1;
            s->st = SL_FAIL;
            return h;
        }
    }
#endif
    if (cacheable) {
        s->key = key;
        s->cacheable = 1;
        const char* data;
        uint32_t dl;
        if (!prefetch && fcache_lookup(&key, tick_count, &data, &dl)) {
            s->resp = (char*)kmalloc(dl + 1);
            if (s->resp) {
                memcpy(s->resp, data, dl);
                s->resp[dl] = 0;
                s->resp_len = dl;
                s->resp_cap = dl + 1;
                s->https = https ? 1 : 0;
                int k = 0;
                for (const char* p = host; *p && k < 60; p++) s->what[k++] = *p;
                for (const char* p = path; *p && k < (int)sizeof s->what - 1; p++) s->what[k++] = *p;
                s->what[k] = 0;
                s->conn = -1;
                s->reused = 1;
                s->st = SL_DONE;
                s->cacheable = 0;
                serial_printf("[cache] hit %s (%u bytes)\n", s->what, dl);
                return h;
            }
        }
    }
    s->https = https ? 1 : 0;
    s->port = port ? port : (uint16_t)(https ? 443 : 80);
    scopy(s->host, host, sizeof s->host);
    if (!path || !path[0]) path = "/";
    // Request: GET path HTTP/1.1, Host (with a non-default port), UA,
    // Accept, Accept-Encoding, extra headers. No "Connection: close" —
    // HTTP/1.1 keeps the connection for the next request.
    const char* method = o && o->method && o->method[0] ? o->method : "GET";
    uint32_t blen = o && o->body ? o->body_len : 0;
    if (blen > (1u << 20)) return -1;
    uint32_t cap = (uint32_t)strlen(path) + (uint32_t)strlen(host) + (uint32_t)strlen(method) + 512 +
                   (o && o->extra ? (uint32_t)strlen(o->extra) : 0) + blen;
    s->req = (uint8_t*)kmalloc(cap);
    if (!s->req) return -1;
    uint32_t n = 0;
    put(s->req, &n, cap, method);
    put(s->req, &n, cap, " ");
    put(s->req, &n, cap, path);
    put(s->req, &n, cap, " HTTP/1.1\r\nHost: ");
    put(s->req, &n, cap, host);
    if (s->port != (https ? 443 : 80)) {
        char pb[8];
        int k = 0, v = s->port;
        char t[6];
        int tn = 0;
        while (v) { t[tn++] = (char)('0' + v % 10); v /= 10; }
        pb[k++] = ':';
        while (tn) pb[k++] = t[--tn];
        pb[k] = 0;
        put(s->req, &n, cap, pb);
    }
    // Google Fonts serves WOFF2 to modern UAs and plain TTF to old ones; our font stack
    // reads TTF/WOFF1 only (WOFF2 is a Brotli container). Ask for the TTF variant: the
    // AppleWebKit/534 UA gets format('truetype') links from the css2 endpoint. The main
    // UA stays Chrome-shaped everywhere else (attestation fidelity).
    if (host && strstr(host, "fonts.googleapis.com"))
        put(s->req, &n, cap, "\r\nUser-Agent: Mozilla/5.0 (Linux; U; Android 4.0.3) AppleWebKit/534.30");
    else
        put(s->req, &n, cap, "\r\nUser-Agent: " OKAI_USER_AGENT "");
    put(s->req, &n, cap, "\r\n");
    put(s->req, &n, cap, "Accept-Language: " OKAI_ACCEPT_LANGUAGE "\r\n");
    if (!(o && o->own_accept)) put(s->req, &n, cap, o && o->accept_html ? NET_ACCEPT_HTML : "Accept: */*\r\n");
    if (o && o->gzip) put(s->req, &n, cap, "Accept-Encoding: gzip\r\n");
    if (o && o->extra) put(s->req, &n, cap, o->extra);
    if (blen || !strcmp(method, "POST") || !strcmp(method, "PUT") || !strcmp(method, "PATCH")) {
        char cl[40];
        int k = 0;
        const char* pre = "Content-Length: ";
        while (*pre) cl[k++] = *pre++;
        char t[12];
        int tn = 0;
        uint32_t v = blen;
        do { t[tn++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (tn) cl[k++] = t[--tn];
        cl[k++] = '\r';
        cl[k++] = '\n';
        cl[k] = 0;
        put(s->req, &n, cap, cl);
    }
    put(s->req, &n, cap, "\r\n");
    if (blen && n + blen <= cap) { memcpy(s->req + n, o->body, blen); n += blen; }
    s->req_len = n;
    {   // log name: host + path prefix
        int k = 0;
        for (const char* p = host; *p && k < 60; p++) s->what[k++] = *p;
        for (const char* p = path; *p && k < (int)sizeof s->what - 1; p++) s->what[k++] = *p;
        s->what[k] = 0;
    }
    s->conn = -1;
    s->seq = ++slot_seq;
    s->t_start = tick_count;
    s->st = SL_WAIT;
    if (https) serial_printf("[tls-net] queued HTTPS %s\n", s->what);
    slot_assign(h);
    return h;
}

int fetch_begin(const char* host, const char* path, uint16_t port, int https, const struct fetch_opts* o) {
    return begin_request(host, path, port, https, o, 0);
}

#define PREFETCH_MAX 4        // speculative loads in flight at once
#define PREFETCH_SPARE 3      // ...and always this many free slots left for real requests

int fetch_prefetch(const char* host, const char* path, uint16_t port, int https, const struct fetch_opts* o) {
    if (!o || !o->cache || !host || !host[0]) return 0;
    if (!path || !path[0]) path = "/";
    uint16_t eport = port ? port : (uint16_t)(https ? 443 : 80);
    struct fcache_key key;
    request_key(&key, host, path, eport, https, o);
    const char* data;
    uint32_t dl;
    if (fcache_lookup(&key, tick_count, &data, &dl)) return 0;
    int running = 0;
    for (int i = 0; i < FETCH_MAX; i++) {
        if (slots[i].st == SL_FREE) continue;
        if (slots[i].cacheable && slots[i].key.h1 == key.h1 && slots[i].key.h2 == key.h2) return 0;
        if (slots[i].prefetch) running++;
    }
    if (running >= PREFETCH_MAX || fetch_free_slots() <= PREFETCH_SPARE) return -1;
    return begin_request(host, path, port, https, o, 1) >= 0 ? 1 : -1;
}

void fetch_cache_clear(void) { fcache_clear(); }

static struct fslot* slot_get(int h) {
    if (h < 0 || h >= FETCH_MAX || slots[h].st == SL_FREE) return 0;
    return &slots[h];
}

int fetch_status(int h) {
    struct fslot* s = slot_get(h);
    if (!s) return FETCH_FAILED;
    return s->st == SL_DONE ? FETCH_DONE : s->st == SL_FAIL ? FETCH_FAILED : FETCH_RUNNING;
}

char* fetch_response(int h, int* len) {
    struct fslot* s = slot_get(h);
    if (!s || s->st != SL_DONE) { if (len) *len = 0; return 0; }
    if (len) *len = (int)s->resp_len;
    return s->resp;
}

int fetch_progress(int h) { struct fslot* s = slot_get(h); return s ? (int)s->resp_len : 0; }
const char* fetch_peek(int h, int* len) {
    struct fslot* s = slot_get(h);
    if (!s || s->st != SL_RUN || !s->resp) { if (len) *len = 0; return 0; }
    if (len) *len = (int)s->resp_len;
    return s->resp;
}
int fetch_fail_reason(int h) { struct fslot* s = slot_get(h); return s ? s->fail_reason : 0; }
int fetch_fail_detail(int h) { struct fslot* s = slot_get(h); return s ? s->fail_detail : 0; }
int fetch_offer_unaccepted(int h) { struct fslot* s = slot_get(h); return s ? s->offer_unaccepted : 0; }
int fetch_saw_close(int h) { struct fslot* s = slot_get(h); return s ? s->saw_close : 0; }

void fetch_end(int h) {
    struct fslot* s = slot_get(h);
    if (!s) return;
    if (s->st == SL_RUN && s->conn >= 0) {
        struct fconn* hc = &conns[s->conn];
        if (hc->st == CN_H2 && hc->h2) h2_cancel(hc->h2, s->h2sid);
        else conn_close(hc, 1);
    }
    if (s->req) kfree(s->req);
    if (s->resp) kfree(s->resp);
    memset(s, 0, sizeof *s);
    s->conn = -1;
}

int fetch_busy_slots(void) { return FETCH_MAX - fetch_free_slots(); }

int fetch_free_slots(void) {
    int n = 0;
    for (int i = 0; i < FETCH_MAX; i++) if (slots[i].st == SL_FREE) n++;
    return n;
}
