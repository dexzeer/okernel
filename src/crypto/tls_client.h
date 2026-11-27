#ifndef TLS_CLIENT_H
#define TLS_CLIENT_H

#include <stdint.h>
#include "tls_record.h"
#include "tls12.h"

// Top-level TLS client driver (1.3, and 1.2 when the server has nothing newer: tls12.h). Connects to `host:port` over TCP using
// the provided send/recv callbacks, performs the 1-RTT handshake, sends
// `request` (must already be a complete HTTP request), receives the
// response, decrypts it, and stores plaintext into `out`.
//
// Returns the number of plaintext bytes written to `out` (up to `out_cap`),
// or -1 on failure.
//
// Callbacks:
//   tcp_send(buf, len) -> 0 on success, nonzero on error.
//   tcp_recv(buf, cap, timeout_ms) -> bytes read (>=0), -1 on timeout/err.
//
// On host: pass plain BSD socket wrappers. On kernel: wrap tcp_send_data
// and the e1000 RX path.

struct tls_client_io {
    int (*send)(const uint8_t* buf, uint32_t len, void* user);
    int (*recv)(uint8_t* buf, uint32_t cap, uint32_t timeout_ms, void* user);
    void* user;
    // Optional: bytes send() will take right now (flow control for large requests); NULL = any.
    uint32_t (*send_space)(void* user);
};

// Resumable client state. tls_client_run() is a thin synchronous wrapper that
// loops tls_state_step() to completion (host tests, blocking I/O). The kernel
// drives tls_state_step() one call at a time from the main loop so the desktop
// never freezes during the handshake/download.
//
// CONCURRENCY CONTRACT (review #6/#33): single-threaded, main-loop only.
// No IRQ handler may enter tls_state_step/cert_verify/ec_verify/rsa_verify
// (the timer ISR stirs the RNG only, and rand_* hold cli across transitions).
// The ticket/pin caches are process-global by design (single connection at a
// time; tls_net's fetch-owner model enforces it) — they persist across
// connections with documented lifetimes, never across threads (none exist).
// g_last_fail_reason is host-test-only for the same reason.
//
// recv() contract: returns >0 bytes read, -1 on peer close/error, 0 to signal
// "would block" (no data yet) — the driver then yields to the main loop and
// retries next tick. Blocking callers (host) never return 0.

#define TLS_STEP_AGAIN 0   // need more I/O; driver should yield and retry
#define TLS_STEP_DONE   1   // out/out_len hold the full plaintext response
#define TLS_STEP_ERR   -1   // handshake or transport failure

// Handshake reassembly cap (review #9): complete flights must fit. Real
// flights run 1-4KB (our RSA-2048 chains ~2KB); a full 16KB record on top of
// a partial message still fits. Past this: reject, never truncate.
#define TLS_HS_REASSEMBLY_MAX 32768

// Why the state machine stopped. Recorded in tls_state.fail_reason so the
// caller can distinguish "clean end" from "peer killed us" from "the
// certificate chain failed to verify" — the okai must NOT fall back to plain
// HTTP on the latter two (a MITM can force that by killing the handshake).
#define TLS_FAIL_NONE        0
#define TLS_FAIL_ALERT_CLOSE 1  // close_notify — clean EOF
#define TLS_FAIL_ALERT       2  // fatal alert (tls_state.alert_desc)
#define TLS_FAIL_MAC         3  // record decrypt/MAC failure (tampering?)
#define TLS_FAIL_CERT        4  // certificate chain verification failed
#define TLS_FAIL_HOSTNAME    5  // hostname does not match certificate
#define TLS_FAIL_PROTO       6  // protocol violation
#define TLS_FAIL_RNG         7  // entropy source unavailable (never synthesize keys)
#define TLS_FAIL_OVERFLOW    8  // response exceeded caller buffer (page too
                                // large — distinct from PROTO so the UI can
                                // say so instead of crying certificate)

enum tls_phase {
    TLS_PH_SEND_CH = 0,  // build + send ClientHello
    TLS_PH_RECV_SH,      // read ServerHello (cleartext)
    TLS_PH_RECV_HS,      // read encrypted EE/Cert/CV/Finished
    TLS_PH_RECV_12,      // TLS 1.2: read Certificate .. ServerHelloDone, answer
    TLS_PH_RECV_12F,     // TLS 1.2: read the server's CCS + Finished
    TLS_PH_RECV_BODY,    // read encrypted application data
    TLS_PH_DONE
};

struct tls_state {
    int phase;
    uint16_t suite;    // negotiated cipher suite (TLS_CIPHER_*), from ServerHello
    const char* host; // ALWAYS canonical (see tls_canon_host): set once in
                      // tls_state_init from the caller string into host_canon
                      // below, so SNI/cert/pin/ticket provably agree. Points
                      // at host_canon (struct-owned, never caller memory).
                      // Empty ("") iff the caller name was invalid — the
                      // handshake then fails closed at certificate check.
    char host_canon[64];
#ifndef KERNEL
    const char* verify_host;   // HOST-ONLY test hook (review 2026-09-10 #12):
                               // hostname used for certificate verification;
                               // NULL = use `host`. Lets tests keep a truthful
                               // SNI on the wire while checking a wrong name
                               // (the MITM-accommodation scenario). Absent
                               // from production: authentication parameters
                               // must not be mutable convenience fields.
#endif
    uint16_t port;
    const uint8_t* request;
    uint32_t request_len;
    uint8_t* out;
    uint32_t out_cap;
    uint32_t out_len;

    // Ephemeral handshake material
    uint8_t priv[32], pub[32], random[32], session_id[32];
    uint8_t ch[1024]; uint32_t ch_len;
    uint8_t sh_body[4096]; uint32_t sh_bl;
    uint8_t c_hs_key[32], c_hs_iv[12];
    uint8_t s_hs_key[32], s_hs_iv[12];
    uint8_t c_hs_secret[32];
    uint8_t hs_secret[32];
    uint8_t s_fin_key[32];
    uint64_t s_seq, c_seq;
    uint8_t ee_body[4096], cert_body[12288], cv_body[1024], fin_body[64];
    uint32_t ee_bl, cert_bl, cv_bl, fin_bl;
    int got_ee, got_cert, got_cv, got_sfin;
    uint8_t c_ap_key[32], c_ap_iv[12], s_ap_key[32], s_ap_iv[12];
    uint8_t c_fin_key[32];
    uint64_t c_ap_seq, s_ap_seq;

    // Resumption basis (stashed at handshake end): master secret + the
    // resumption master (through BOTH Finished messages). have_res gates
    // ticket storage — no resumption state, no tickets kept.
    uint8_t master[32]; int have_master;
    uint8_t res_master[32]; int have_res;
    // Clock for ticket-age accounting (ms). Set via tls_state_set_now_ms;
    // 0 = unknown (ticket stored with age 0 — plausible, servers tolerate).
    uint64_t now_ms;
    // PSK offer state (this connection): 1 while a ticket was offered in
    // the CH (early secret stashed for the handshake keys); psk_accepted
    // set in RECV_SH iff the server selected our identity.
    int offer_psk; int psk_accepted;
    uint8_t psk_early[32];

    // OCSP staple noted (RFC 8446 §4.4.2.1): a CertificateEntry carried a
    // well-formed status_request. Presence only — content unenforced (see
    // tls_cert_has_staple). Surfaced for the warning-page honesty note.
    int got_staple;
    // Stapled OCSP response bytes (copied for post-auth validation — the
    // cert_body views stay alive, but an explicit bounded copy keeps the
    // validator's lifetime independent). Cap 8KB (direct staples run
    // 500-1500B, delegated ones carry a 1-2KB responder cert); larger
    // staples fail the flight, not the parser.
    uint8_t staple[8192];   // delegated-responder staples carry a cert (2-3KB seen)
    uint32_t staple_len;

    // Handshake flight order: 0=expect EE, 1=CERT, 2=CV, 3=Finished.
    int hs_next;
    // Certificate-failure detail (CV_ERR_* or 0): set whenever fail_reason
    // becomes TLS_FAIL_CERT/HOSTNAME so the browser can print WHY (expired?
    // hostname? pin change?) instead of a generic warning.
    int cert_detail;
    // Diagnostics / failure classification for the caller.
    int fail_reason;   // TLS_FAIL_* (TLS_FAIL_NONE while running)
    int alert_desc;    // alert description when fail_reason == TLS_FAIL_ALERT

    // Reassembly buffer for the record currently being read across steps.
    uint8_t rec_buf[TLS_RECORD_MAX_PAYLOAD + 5];
    uint32_t rec_have;
    uint32_t rec_pl;
    uint32_t req_off;       // request bytes already sent (application phase)

    // Handshake-message reassembly (RFC 8446 §5.1: messages may fragment
    // across records). Decrypted HANDSHAKE payloads accumulate here;
    // complete messages are dispatched in order, leftovers compacted.
    // Zeroed by tls_state_init with the rest of the struct.
    uint8_t hs_buf[TLS_HS_REASSEMBLY_MAX];
    uint32_t hs_have;
    // Set on authenticated close_notify (cryptoholes #1): lets the caller
    // distinguish "complete, peer-closed-cleanly" from "EOF with no
    // close" (which needs HTTP Content-Length framing to prove complete
    // — see tls_response_complete). Preserved by tls_state_wipe (like
    // out/fail codes, unlike key material).
    int saw_close;
    // HTTP layer's proof that the response on this session was framed
    // complete (tls_state_mark_complete). tls_state_reuse refuses without
    // it and clears it on reuse, so no current or future caller can reuse
    // a connection mid-body by forgetting the framing check first.
    int resp_complete;
    // HTTP/2 (set by the caller before the first step): offer "h2" in ALPN. alpn_h2 is set when the server chose it; the
    // connection then carries no HTTP/1.1 request - the caller feeds frames through tls_state_queue and reads them from out.
    int offer_h2;
    int alpn_h2;
    // TLS 1.2 (tls12.h, step12_* in tls_client.c). Traffic keys and sequence
    // numbers are c_ap_*/s_ap_*, the chain cert_body (rewritten to the 1.3
    // layout), the ServerKeyExchange signature cv_body.
    int is12;
    int h12_next;      // first flight: 0 Certificate, 1 Status or SKE, 2 SKE, 3 CR or Done, 4 Done, 5 complete
    int h12_status;    // the server answered status_request
    int h12_ems;       // ... and extended_master_secret
    int h12_cr;        // it asked for a client certificate
    int h12_ccs;       // its ChangeCipherSpec arrived
    uint16_t h12_sig_alg;
    uint16_t h12_group;
    uint8_t h12_params[TLS12_SKE_PARAMS_MAX];
    uint32_t h12_params_len;
    uint8_t h12_master[TLS12_MASTER_LEN];
    tls12_hash t12;
};

void tls_state_init(struct tls_state* st, const char* host, uint16_t port,
                    const uint8_t* request, uint32_t request_len,
                    uint8_t* out, uint32_t out_cap);
// Optional wall clock (ms) for ticket-age accounting. The kernel passes
// ms since boot (tick_count * 10); host callers pass gettimeofday-ish ms.
// Default 0 = unknown (stored tickets read age 0).
void tls_state_set_now_ms(struct tls_state* st, uint64_t now_ms);
int tls_state_step(struct tls_state* st, const struct tls_client_io* io);
// HTTP keep-alive: send another request on a session whose previous
// response has been fully read (phase RECV_BODY, no failure, no
// close_notify). The response accumulates in out from offset 0; drive it
// with tls_state_step as before. 0 = sent, -1 = session not reusable.
int tls_state_reuse(struct tls_state* st, const struct tls_client_io* io,
                    const uint8_t* request, uint32_t request_len,
                    uint8_t* out, uint32_t out_cap);
// Called by the HTTP layer once it has PROVEN the response complete
// (Content-Length/chunked framing or a body-less status). tls_state_reuse
// requires this flag, so the reuse contract is enforced here instead of
// living only at the call site.
void tls_state_mark_complete(struct tls_state* st);

// Wipe all ephemeral key material in a finished/failed state (review #30):
// ECDHE private, handshake/app secrets + keys/ivs, master + resumption
// master, PSK offer state, transcript + record + reassembly buffers, plus
// the static AEAD/decrypt scratch (send_inner/send_ct/dec_pt — wiped here
// because they live outside the struct under the single-connection
// contract). Preserves: out/out_len/out_cap (caller response), fail codes
// + detail, phase, host pointers, saw_close. Ticket/pin stores are
// connection-independent and intentionally survive (documented lifetimes,
// not per-connection state).
void tls_state_wipe(struct tls_state* st);
// Raw application-data mode (HTTP/2): queue bytes to send once the previous ones are out (0 = queued, -1 = still sending).
// The bytes must stay valid until tls_state_sent_all() says they went out.
int tls_state_queue(struct tls_state* st, const uint8_t* data, uint32_t len);
int tls_state_sent_all(const struct tls_state* st);

int tls_last_fail_reason(void); // TLS_FAIL_* of the most recent tls_client_run

int tls_client_run(const char* host, uint16_t port,
                   const uint8_t* request, uint32_t request_len,
                   uint8_t* out, uint32_t out_cap,
                   const struct tls_client_io* io);

// ---- Hostname canonicalization (cryptoholes round 4, P0) ----
// ONE canonical form (ASCII lowercase, one terminal dot stripped, LDH
// labels, total <= 63) feeds SNI, certificate matching, pin lookup/storage
// and ticket lookup/storage, so "pinned" means exactly what the verifier
// checked. Returns 0 + fills out[64] on success, -1 on invalid input
// (callers fail closed). IPv4 literals pass through unchanged.
int tls_canon_host(char out[64], const char* in);
// Self-check: every compiled preload_pins[] entry is already canonical
// (a non-canonical entry would NEVER match — silent dead pin). Returns 0
// iff all entries canonicalize to themselves. Host-test entry point.
int tls_preload_selfcheck(void);

// ---- Trust-On-First-Use pinning ----
// Pin store (kept across reboots in /.pins): hostname → SPKI hash of the CA
// that issued the verified leaf, or of the leaf itself when the flight proves
// no issuer. A renewal under the same CA passes, whatever its new key. A chain
// from a DIFFERENT CA fails closed (a rogue-but-valid cert, or the site really
// moved: indistinguishable, and there is no override UX yet, so that host stays
// locked until 8 newer hosts evict its pin).
// Preloaded hosts (compiled table in tls_client.c): first visit MUST match
// (-2 below) — narrows the TOFU first-visit window for high-value hosts.
// Returns 0 (first-seen stored, or match), -1 (changed — old pin kept, so
// every visit warns until reboot/re-pin window), -2 (preload mismatch).
// Test hook: tls_pin_clear() drops all pins.
int tls_pin_check_chain(const char* host, const uint8_t leaf_hash[32], const uint8_t* issuer_hash);
int tls_pin_check(const char* host, const uint8_t spki_hash[32]);   // no issuer known
// OCSP anti-stripping memory (tls_client.c): a host that stapled on
// STAPLE_TRUST_CONNS connections is remembered, and a later staple-less
// handshake to it fails closed (absent staples otherwise soft-fail).
// Cleared by tls_pin_clear; not persisted.
int tls_pin_staple_required(const char* host);
void tls_pin_note_staple_ok(const char* host);
void tls_pin_clear(void);
// Persistence (desktop serializes to VFS `/.pins` on change, loads at
// boot; network-attacker threat model — see tls_client.c).
int tls_pin_dirty(void);
void tls_pin_clean(void);
uint32_t tls_pin_export(uint8_t* out, uint32_t cap); // bytes written, 0 = cap
int tls_pin_import(const uint8_t* in, uint32_t len); // 0 ok, -1 malformed

// ---- Session-ticket cache (RFC 8446 §4.6.1) ----
// Process-global, freestanding-safe (static slots, no allocation). Keyed by
// hostname; each new connection to a known host may offer the ticket as a
// PSK (see the offer path in tls_client.c). Tickets fuel resumption ONLY —
// the first handshake to a host always fully verifies the chain.
// Test/diagnostic hooks:
int tls_ticket_have(const char* host, uint64_t now_ms); // 1 if an unexpired
    // ticket is cached AS OF now_ms (explicit trusted time, ms — pass the
    // same clock given to tls_state_set_now_ms; 0/unknown is NOT fresh).
void tls_ticket_clear(void);           // drop all (tests, memory hygiene)
void tls_ticket_drop(const char* host); // drop one host (resumption fallback)

// ---- HTTP response completeness over a TLS stream (cryptoholes #1) ----
// A clean EOF (or missing close_notify) ends the STREAM, not provably the
// MESSAGE: an on-path attacker cutting TCP turns a complete response into
// a prefix. Verdicts: COMPLETE (framing proves it), SHORT (provably cut),
// UNKNOWN (close-delimited: no length signal — unknowable, curl-parity
// accept). Pure function of response bytes (host-testable); the caller
// (desktop fetch-complete) fails SHORT as truncation (no HTTP fallback).
#define TLS_RESP_COMPLETE 0
#define TLS_RESP_SHORT    1
#define TLS_RESP_UNKNOWN  2
int tls_response_complete(const uint8_t* resp, uint32_t len);

// ---- Shared HTTP framing parser (cryptoholes round 4, P1) ----
// Line-oriented header analysis (RFC 9112 §5) used by BOTH the
// completeness gate above and the body consumer (http_dechunk in
// net/network.c) — one parser, zero framing differentials. `hdr` is the
// header block WITHOUT the terminating blank line (every byte belongs to
// a CRLF-terminated line). Policy: duplicate Content-Length accepted only
// if byte-identical (else malformed); Transfer-Encoding + Content-Length
// together are malformed; TE without chunked-final is close-delimited
// (not malformed); anything structurally unparseable is malformed.
// Callers map malformed -> fail closed (gate: SHORT; consumer: no dechunk).
struct http_framing {
    int malformed;
    int has_cl;
    uint32_t content_length; // valid iff has_cl
    int te_present;
    int chunked;             // TE present with chunked as FINAL coding
};
void http_parse_framing(const uint8_t* hdr, uint32_t hdr_len,
                        struct http_framing* out);

#endif