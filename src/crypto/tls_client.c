#include "tls_client.h"
#include "tls_record.h"
#include "tls_handshake.h"
#include "tls_keysched.h"
#include "tls12.h"
#include "x25519.h"
#include "aead.h"
#include "aes.h"
#include "hmac.h"
#include "certverify.h"
#include "ocsp.h"
#include "x509.h"
#include "rsa.h"
#include "ec.h"
#include "sha256.h"
#include "sha512.h"
#include <string.h>
#include "tls_dbg.h"
#include "memwipe.h" // secure_zero: unconditional, path-independent (#8)

#ifdef KERNEL
#include "rand.h"
#endif
#if defined(OKAI_PORT)
#include "rand.h"       // the Windows port links the kernel CPRNG (crypto/rand.c)
#endif

#ifndef KERNEL
#include <stdio.h>
#include <time.h>
#if !defined(OKAI_PORT)
// Host-test RNG (review 2026-09-10 #5/#8): /dev/urandom ONLY — the old
// time/pid-xorshift fallback was predictable, and silently downgrading
// cryptographic randomness is never acceptable. If urandom is unavailable
// the handshake aborts (tls_fill_random returns 0 → TLS_FAIL_RNG), exactly
// like the kernel's not-ready CPRNG. Host binaries stay test-only
// (production = kernel CPRNG); this just refuses to run them broken.
static int host_rng(uint8_t* out, uint32_t n) {
    FILE* f = fopen("/dev/urandom", "rb");
    if (!f) return 0;
    size_t got = fread(out, 1, n, f);
    fclose(f);
    return got == n;
}
#endif
#endif

// Fills `out` with n random bytes. Returns 0 on failure — callers MUST abort
// the handshake in that case. Never synthesize deterministic "random": these
// bytes become the ECDHE private key and the ClientHello nonce.
static int tls_fill_random(uint8_t* out, uint32_t n) {
#if defined(KERNEL) || defined(OKAI_PORT)
    return rand_bytes(out, n) == 1;
#else
    return host_rng(out, n);
#endif
}

// ---- Session-ticket cache (RFC 8446 §4.6.1) ----
// Process-global static slots (freestanding-safe, no allocation). One slot
// per host; a new ticket for a known host replaces the old (latest wins —
// servers commonly send 2; either resumes). Tickets authenticate NOTHING:
// the first handshake always fully verifies the chain, and the ticket only
// re-proves that same server later (bound to the resumption master secret
// derived under the verified handshake).
#define TLS_TICKET_SLOTS 4
#define TLS_TICKET_MAX 1024
#define TLS_TICKET_NONCE_MAX 64  // RFC allows 255; real nonces are ~8-32B
struct tls_ticket_slot {
    int used;
    char host[64];
    uint8_t ticket[TLS_TICKET_MAX]; uint32_t ticket_len;
    uint8_t nonce[TLS_TICKET_NONCE_MAX]; uint32_t nonce_len;
    uint8_t res_master[32];
    uint32_t lifetime;   // seconds (0 = treat as expired)
    uint32_t age_add;
    uint64_t received_ms;
};
static struct tls_ticket_slot ticket_slots[TLS_TICKET_SLOTS];

static void ticket_host_copy(char dst[64], const char* src) {
    uint32_t i = 0;
    while (src[i] && i < 63) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

// ---- Hostname canonicalization (cryptoholes round 4, P0) ----
// ONE canonical form feeds SNI, certificate matching, pin lookup/storage,
// and ticket lookup/storage, so "this hostname is pinned" means exactly
// what the certificate verifier checked. Form: ASCII lowercase, one
// terminal dot removed (FQDN form), LDH labels (letters/digits/hyphen,
// no empty/leading/trailing-hyphen labels, no underscores), total ≤ 63
// (fits the pin/ticket slots; longer names fail closed here rather than
// truncating into a colliding cache key). IPv4 literals pass through
// unchanged (digits+dots satisfy the label rules; the matcher routes
// them to iPAddress SANs). Non-ASCII (no IDNA in this stack), IPv6
// literals, and empty names are rejected. Returns 0 + fills `out` on
// success, -1 on invalid input (all callers fail closed).
int tls_canon_host(char out[64], const char* in) {
    if (!in) return -1;
    uint32_t len = 0;
    while (in[len]) {
        len++;
        if (len > 64) return -1; // overlong even before stripping
    }
    if (len == 0) return -1;
    if (in[len - 1] == '.') len--; // strip one FQDN dot ("a.." stays invalid)
    if (len == 0 || len > 63) return -1;
    uint32_t label_len = 0;
    for (uint32_t i = 0; i < len; i++) {
        char c = in[i];
        if (c >= 'A' && c <= 'Z') c += 32; // ASCII fold
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '.')) return -1;
        if (c == '.') {
            // Label just ended: must be non-empty and not end in '-'.
            // (label_len==0 also catches a leading dot.)
            if (label_len == 0 || out[i - 1] == '-') return -1;
            label_len = 0;
            out[i] = '.';
            continue;
        }
        // Label must not start with '-'.
        if (label_len == 0 && c == '-') return -1;
        out[i] = c;
        label_len++;
    }
    // Final label: non-empty (no trailing dot remains) and no trailing '-'.
    if (label_len == 0 || out[len - 1] == '-') return -1;
    out[len] = 0;
    return 0;
}

// Byte-exact compare of canonical hostnames. Both sides are NUL-
// terminated within 63 bytes by construction (tls_canon_host at every
// entry point), so the loop always terminates at the NUL; the bound is
// explicit (cryptoholes round 4, #9 — the old ternary-guarded form
// confused -Warray-bounds once both sides became char[64]).
static int ticket_host_eq(const char a[64], const char* b) {
    for (uint32_t i = 0; i < 64; i++) {
        if (a[i] != b[i]) return 0;
        if (a[i] == 0) return 1;
    }
    return 0; // unreachable (canonical names NUL-terminate by <= 63)
}

// Expiry check against `now_ms` (cryptoholes #7: freshness REQUIRES an
// explicit trusted time — now_ms == 0 (clock unknown) is NOT fresh, never
// "don't expire". The old zero-means-eternal mode let tls_ticket_have()
// report arbitrarily old tickets as fresh. A zero lifetime still rejects
// (the server said "don't resume").
// NOTE: freestanding i386 has no 64-bit divide (no libgcc) — compare in
// milliseconds with a multiply, never divide.
static int ticket_fresh(const struct tls_ticket_slot* s, uint64_t now_ms) {
    if (!s->used || s->ticket_len == 0 || s->lifetime == 0) return 0;
    if (now_ms == 0) return 0; // unknown clock: fail closed, not eternal
    if (now_ms >= s->received_ms) {
        if (now_ms - s->received_ms > (uint64_t)s->lifetime * 1000u) return 0;
    }
    return 1;
}

int tls_ticket_have(const char* host, uint64_t now_ms) {
    if (!host) return 0;
    // Canonicalize at the boundary (cryptoholes round 4, P0): a ticket
    // stored for "example.com" must be found via "EXAMPLE.COM." too.
    char chost[64];
    if (tls_canon_host(chost, host) != 0) return 0;
    for (int i = 0; i < TLS_TICKET_SLOTS; i++)
        if (ticket_host_eq(ticket_slots[i].host, chost) &&
            ticket_fresh(&ticket_slots[i], now_ms))
            return 1;
    return 0;
}

void tls_ticket_clear(void) {
    for (uint32_t i = 0; i < sizeof(ticket_slots); i++)
        ((uint8_t*)ticket_slots)[i] = 0;
}

// Drop one host's ticket (resumption fallback: a backend that aborts our
// PSK resumption would abort the identical retry forever — forget the
// ticket so the next connection fully handshakes). Other hosts keep theirs.
void tls_ticket_drop(const char* host) {
    if (!host || !host[0]) return;
    char chost[64];
    if (tls_canon_host(chost, host) != 0) return;
    for (int i = 0; i < TLS_TICKET_SLOTS; i++)
        if (ticket_slots[i].used &&
            ticket_host_eq(ticket_slots[i].host, chost)) {
            for (uint32_t k = 0; k < sizeof(ticket_slots[i]); k++)
                ((uint8_t*)&ticket_slots[i])[k] = 0;
        }
}

// ---- HTTP framing parser (cryptoholes round 4, P1) ----
// Line-oriented header analysis SHARED by the completeness gate
// (tls_response_complete below) and the body consumer (http_dechunk in
// net/network.c). One parser, zero framing differentials by construction:
// both sides read the same verdict struct (declared in tls_client.h, full
// policy documented there). The old code did substring scans
// ("content-length:" / "chunked" matchable mid-line inside another
// header's value); this parses header-line := field-name ":" OWS
// field-value one line at a time (RFC 9112 §5) and only recognizes a
// framing header when the field-NAME itself matches exactly.
static int http_is_tchar(uint8_t c) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9')) return 1;
    switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'':
    case '*': case '+': case '-': case '.': case '^': case '_':
    case '`': case '|': case '~':
        return 1;
    default:
        return 0;
    }
}

static int http_is_ows(uint8_t c) { return c == ' ' || c == '\t'; }

// ASCII case-insensitive compare of a name span against a lowercase literal.
static int http_name_eq(const uint8_t* p, uint32_t n, const char* lit) {
    uint32_t i = 0;
    for (;;) {
        char l = lit[i];
        if (l == 0) return n == i;
        if (i >= n) return 0;
        uint8_t c = p[i];
        if (c >= 'A' && c <= 'Z') c += 32;
        if (c != (uint8_t)l) return 0;
        i++;
    }
}

// Compare two value spans for byte-identity.
static int http_val_eq(const uint8_t* a, uint32_t an,
                       const uint8_t* b, uint32_t bn) {
    if (an != bn) return 0;
    for (uint32_t i = 0; i < an; i++)
        if (a[i] != b[i]) return 0;
    return 1;
}

// Parse one Transfer-Encoding field-value: comma-separated tokens, chunked
// must appear exactly once and LAST. Returns 1 if chunked-final, 0 if a
// valid non-chunked-final list, -1 if malformed.
static int http_parse_te_value(const uint8_t* v, uint32_t vn) {
    uint32_t i = 0;
    int items = 0, chunked_seen = 0, last_chunked = 0;
    for (;;) {
        while (i < vn && http_is_ows(v[i])) i++;
        uint32_t ts = i;
        // Scan to ',' or end; interior bytes must be tchar or OWS (OWS
        // before the comma is legal: "gzip , chunked").
        while (i < vn && v[i] != ',') {
            if (!http_is_tchar(v[i]) && !http_is_ows(v[i])) return -1;
            i++;
        }
        uint32_t te = i;
        while (te > ts && http_is_ows(v[te - 1])) te--;
        if (te == ts) return -1; // empty element ("a,,b", leading/trailing comma)
        for (uint32_t k = ts; k < te; k++)
            if (!http_is_tchar(v[k])) return -1; // interior space, not a token
        items++;
        last_chunked = (te - ts == 7 && http_name_eq(v + ts, te - ts, "chunked"));
        if (last_chunked) {
            if (chunked_seen) return -1; // "chunked" applied twice (RFC: MUST NOT)
            chunked_seen = 1;
        }
        if (i >= vn) break;
        i++; // skip ','
    }
    if (!items) return -1;
    return (chunked_seen && last_chunked) ? 1 : 0;
}

// Parse the header block `hdr[0..hdr_len)`: every byte must belong to a
// CRLF-terminated, non-empty line; the first line is the status line
// (required non-empty, otherwise unvalidated — framing doesn't depend on
// it); the rest must be field-lines. Pure function, single pass, all
// loops bounded by hdr_len (fuzzed under ASan — see test_adversarial.c).
void http_parse_framing(const uint8_t* hdr, uint32_t hdr_len,
                        struct http_framing* out) {
    struct http_framing fr;
    fr.malformed = 0; fr.has_cl = 0; fr.content_length = 0;
    fr.te_present = 0; fr.chunked = 0;
    const uint8_t* cl_val = 0;
    uint32_t cl_len = 0;
    uint32_t pos = 0;
    int first = 1;
    while (pos < hdr_len) {
        // Find end of line (must be CRLF; bare CR or LF inside is malformed).
        uint32_t eol = pos;
        while (eol < hdr_len && hdr[eol] != '\r' && hdr[eol] != '\n') eol++;
        if (eol + 1 >= hdr_len || hdr[eol] != '\r' || hdr[eol + 1] != '\n') {
            fr.malformed = 1;
            break;
        }
        uint32_t llen = eol - pos;
        if (llen == 0) { fr.malformed = 1; break; } // blank line in block
        if (first) {
            first = 0;
            pos = eol + 2;
            continue; // status line: required present, otherwise unparsed
        }
        // Obs-fold (continuation) has no place in a pre-split block: a
        // line starting with OWS is malformed, not a continuation.
        if (http_is_ows(hdr[pos])) { fr.malformed = 1; break; }
        // field-name: non-empty run of tchars ending at ':'.
        uint32_t ns = pos;
        while (pos < eol && http_is_tchar(hdr[pos])) pos++;
        uint32_t nn = pos - ns;
        if (nn == 0 || pos >= eol || hdr[pos] != ':') {
            fr.malformed = 1;
            break;
        }
        pos++; // skip ':'
        while (pos < eol && http_is_ows(hdr[pos])) pos++;
        uint32_t vs = pos, ve = eol;
        while (ve > vs && http_is_ows(hdr[ve - 1])) ve--;
        if (http_name_eq(hdr + ns, nn, "content-length")) {
            // Value must be 1*DIGIT (after OWS strip). Saturate, never wrap.
            if (ve == vs) { fr.malformed = 1; break; }
            uint32_t val = 0;
            for (uint32_t k = vs; k < ve; k++) {
                if (hdr[k] < '0' || hdr[k] > '9') {
                    fr.malformed = 1;
                    break;
                }
                if (val <= 0xFFFFFFFu)
                    val = val * 10 + (uint32_t)(hdr[k] - '0');
                else
                    val = 0xFFFFFFFFu;
            }
            if (fr.malformed) break;
            if (!fr.has_cl) {
                fr.has_cl = 1;
                fr.content_length = val;
                cl_val = hdr + vs;
                cl_len = ve - vs;
            } else if (!http_val_eq(cl_val, cl_len, hdr + vs, ve - vs)) {
                fr.malformed = 1; // conflicting duplicate CL
                break;
            }
        } else if (http_name_eq(hdr + ns, nn, "transfer-encoding")) {
            int r = http_parse_te_value(hdr + vs, ve - vs);
            if (r < 0) { fr.malformed = 1; break; }
            fr.te_present = 1;
            if (r == 1) fr.chunked = 1;
        }
        pos = eol + 2;
    }
    // TE + CL together are forbidden (RFC 9112 §6.2/6.3): no framing
    // verdict both sides could agree on, so report malformed and let both
    // sides fail closed (gate: SHORT; consumer: no dechunk).
    if (!fr.malformed && fr.te_present && fr.has_cl) {
        fr.malformed = 1;
        fr.has_cl = 0;
        fr.chunked = 0;
    }
    *out = fr;
}

// HTTP response completeness (cryptoholes #1): decides whether `len`
// bytes prove a COMPLETE message, are provably SHORT (truncated), or
// carry no length signal (UNKNOWN, close-delimited). Framing comes from
// the shared line-oriented parser above (never substring scans); the
// chunked-body walk below is the read-only mirror of the dechunker.
// Pure function.
int tls_response_complete(const uint8_t* resp, uint32_t len) {
    if (!resp || len == 0) return TLS_RESP_SHORT; // nothing arrived
    // Headers end at the first blank line.
    uint32_t body = 0;
    int found = 0;
    for (uint32_t i = 0; i + 3 < len; i++) {
        if (resp[i] == '\r' && resp[i+1] == '\n' &&
            resp[i+2] == '\r' && resp[i+3] == '\n') {
            body = i + 4;
            found = 1;
            break;
        }
    }
    if (!found) return TLS_RESP_SHORT; // headers themselves cut
    // Header block = [0, body-2): every header line with its CRLF (the
    // remaining \r\n is the blank line). body >= 4 always, so body-2 >= 2.
    struct http_framing fr;
    http_parse_framing(resp, body - 2, &fr);
    if (fr.malformed) return TLS_RESP_SHORT; // fail closed, never guess
    if (fr.chunked) {
        // Walk chunk sizes to the terminal 0-chunk. A chunked body without
        // its terminator is truncated, full stop.
        uint32_t rd = body;
        int complete = 0;
        while (rd < len) {
            uint32_t size = 0;
            int digits = 0;
            while (rd < len) {
                uint8_t c = resp[rd];
                int v = -1;
                if (c >= '0' && c <= '9') v = c - '0';
                else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
                else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
                else break;
                if (size > 0xFFFFFFFu) break; // absurd: malformed
                size = size * 16 + (uint32_t)v;
                digits++;
                rd++;
            }
            if (!digits) break; // malformed mid-body
            while (rd < len && resp[rd] != '\n') rd++;
            if (rd < len) rd++;
            if (size == 0) {
                // terminal chunk: need the final blank line
                if (rd + 1 < len && resp[rd] == '\r' &&
                    resp[rd+1] == '\n') complete = 1;
                break;
            }
            if (size > len - rd) break; // data runs off the end (no u32 wrap)
            rd += size;
            if (rd + 1 < len && resp[rd] == '\r' &&
                resp[rd+1] == '\n') rd += 2;
            else break; // missing chunk CRLF
        }
        return complete ? TLS_RESP_COMPLETE : TLS_RESP_SHORT;
    }
    if (fr.has_cl) {
        return (len - body < fr.content_length) ? TLS_RESP_SHORT
                                                : TLS_RESP_COMPLETE;
    }
    return TLS_RESP_UNKNOWN; // close-delimited: no signal either way
}

// ---- Trust-On-First-Use leaf pinning (see tls_client.h) ----
#define TLS_PIN_SLOTS 8
struct tls_pin_slot {
    int used;
    char host[64];
    uint8_t spki_hash[32];
    uint32_t seq; // insertion order: true oldest-first eviction (review #35)
    // Verified OCSP staples seen for this host (anti-stripping memory, see
    // tls_pin_staple_required). RAM-only: export/import deliberately skip
    // it, so a reboot only relaxes back to the documented soft-fail.
    uint16_t staple_ok;
};
static struct tls_pin_slot pin_slots[TLS_PIN_SLOTS];
static uint32_t pin_seq;

void tls_pin_clear(void) {
    for (uint32_t i = 0; i < sizeof(pin_slots); i++)
        ((uint8_t*)pin_slots)[i] = 0;
}

// ---- Preloaded first-visit pins (cryptoholes follow-up — nano-HPKP) ----
// Curated (hostname, SPKI-hash) pairs for high-value hosts. The hash is the
// key of the CA that issues the host's certificates, NOT the leaf's: leaf keys
// change with every renewal (two of these three hosts were locked out that way
// within two months of being pinned). A fixture may still pin a leaf. On the
// FIRST verified visit (no dynamic pin yet) it MUST match — a mismatch
// fails closed (CV_ERR_PRELOAD, returns -2 below). Later visits use the
// normal dynamic TOFU pin (seeded by the verified first visit).
// Contract notes (read before touching):
// - EXACT hostname match only (no suffix/wildcard scope — surprises kill).
// - NO expiry: expiry would silently unprotect (worse than a loud brick).
//   A host moving to another CA is bricked to the warning page until the
//   pin is updated here. Acceptable because the set is tiny, curated, and
//   updated with the tree (same cadence as roots.c).
// - Update procedure: run tools/gen_preload.py HOST (fetches the live
//   issuer's SPKI hash AND prints the C snippet — NEVER hand-type hashes; a
//   transcription slip bricked a host in testing, bisected 2026-09-12).
//   VERIFY with a live fetch before committing (a wrong pin bricks the
//   host — the hash pipeline must match our SPKI view byte-exactly,
//   validated once via test hook below).
// - Only list hosts verified to serve ONE issuer. Never list a host you
//   haven't checked.
struct preload_pin { const char* host; uint8_t hash[32]; };
static const struct preload_pin preload_pins[] = {
    // github.com: Sectigo Public Server Authentication CA DV E36 (2026-11-05)
    { "github.com", { 0x65,0x26,0xa0,0xbc,0x3c,0xe3,0x96,0xd2,0xe4,0x7b,0x05,0xc4,0x06,0xe0,0xf1,0x23,
                      0x3a,0x56,0xfd,0xda,0x55,0xc3,0x52,0x6e,0xbe,0xf9,0x9d,0xd2,0x18,0x64,0xcd,0xd6 } },
    // cloudflare.com: Google Trust Services WE1 (2026-11-05)
    { "cloudflare.com", { 0x90,0x87,0x69,0xe8,0xd3,0x44,0x77,0xcc,0x2c,0xba,0x06,0x32,0xc8,0x86,0x05,0xb2,
                      0x2d,0x72,0x94,0xc0,0x84,0x0f,0x78,0x59,0x6d,0x24,0x7c,0x64,0x5b,0x1a,0xfc,0x0e } },
    // www.ssl.com: SSL.com TLS Issuing RSA CA R1, anchors to our embedded RSA root (2026-11-05)
    { "www.ssl.com", { 0xd0,0x52,0x81,0x57,0x19,0xf2,0x77,0x82,0x6a,0xf2,0xff,0x12,0x4f,0xed,0xec,0x8c,
                      0xef,0x96,0xa0,0x1e,0xcf,0x2c,0x11,0x29,0x49,0xd8,0xb1,0x6c,0x71,0x35,0x2f,0x88 } },
#ifndef KERNEL
    // Suite fixture (host tests only): at_leaf's key for a test hostname.
    // SPKI d2ce9d30... (verified byte-exact vs our parser).
    { "preload-test.example.com", { 0xd2,0xce,0x9d,0x30,0x1d,0x3a,0xa6,0xdb,0x0b,0xf0,0xe4,0xa3,0x23,0xbf,0x1b,0xa9,
                      0xcf,0x00,0x10,0x1e,0xe9,0xf2,0xfa,0x52,0x6c,0xd1,0x04,0x30,0x75,0xd5,0x4c,0x04 } },
#endif
};

// A non-canonical preload entry (uppercase, FQDN dot, overlong) would
// NEVER match a canonicalized lookup — a silent dead pin. Self-check it.
int tls_preload_selfcheck(void) {
    for (unsigned i = 0;
         i < sizeof(preload_pins) / sizeof(preload_pins[0]); i++) {
        char c[64];
        if (tls_canon_host(c, preload_pins[i].host) != 0) return -1;
        if (!ticket_host_eq(c, preload_pins[i].host)) return -1;
    }
    return 0;
}

// ---- Pin persistence (P2: TOFU pins survive reboot via VFS) ----
// Wire format: "OKPIN1"(6) || version u8 (1) || count u8 (<=8) ||
// entries of host[64] + spki_hash[32]. Version 1 held leaf keys, which would
// all read as "changed" at their next renewal: those files are dropped, and
// the sites pin again. The desktop serializes on change
// and loads at boot (see desktop.c); the threat model is network-only
// attackers (disk-write attackers already own VFS + kernel — persistence
// buys nothing against them, and claims nothing more).
static int pin_dirty_flag = 0;

int tls_pin_dirty(void) { return pin_dirty_flag; }
void tls_pin_clean(void) { pin_dirty_flag = 0; }

uint32_t tls_pin_export(uint8_t* out, uint32_t cap) {
    uint32_t n = 0;
    for (int i = 0; i < TLS_PIN_SLOTS; i++)
        if (pin_slots[i].used) n++;
    if (cap < 8 + n * (64 + 32)) return 0;
    out[0] = 'O'; out[1] = 'K'; out[2] = 'P'; out[3] = 'I'; out[4] = 'N';
    out[5] = '1'; out[6] = 2; out[7] = (uint8_t)n;
    uint32_t p = 8;
    for (int i = 0; i < TLS_PIN_SLOTS; i++) {
        if (!pin_slots[i].used) continue;
        for (int j = 0; j < 64; j++) out[p++] = (uint8_t)pin_slots[i].host[j];
        for (int j = 0; j < 32; j++) out[p++] = pin_slots[i].spki_hash[j];
    }
    return p;
}

int tls_pin_import(const uint8_t* in, uint32_t len) {
    if (!in || len < 8) return -1;
    if (in[0] != 'O' || in[1] != 'K' || in[2] != 'P' || in[3] != 'I' ||
        in[4] != 'N' || in[5] != '1' || in[6] != 2)
        return -1;
    uint32_t n = in[7];
    if (n > TLS_PIN_SLOTS || 8 + n * (64 + 32) != len) return -1;
    tls_pin_clear();
    uint32_t p = 8;
    for (uint32_t i = 0; i < n; i++) {
        char raw[64];
        int valid = 0;
        for (int j = 0; j < 64; j++) {
            raw[j] = (char)in[p++];
            if (raw[j]) valid = 1;
        }
        if (!valid) { tls_pin_clear(); return -1; } // empty hostname
        // Re-canonicalize on load (cryptoholes round 4, P0): pins written
        // by older builds may hold non-canonical names (case/FQDN-dot);
        // normalize so lookups hit, and drop anything invalid. Disk is
        // trusted for integrity here (threat model: network-only), so
        // this is hygiene, not a security boundary.
        if (tls_canon_host(pin_slots[i].host, raw) != 0) {
            tls_pin_clear();
            return -1;
        }
        for (int j = 0; j < 32; j++)
            pin_slots[i].spki_hash[j] = in[p++];
        pin_slots[i].seq = ++pin_seq;
        pin_slots[i].used = 1;
    }
    pin_dirty_flag = 0;
    return 0;
}

static int pin_eq(const uint8_t* a, const uint8_t* b) {
    uint8_t diff = 0;
    for (int j = 0; j < 32; j++) diff |= a[j] ^ b[j];
    return diff == 0;
}

// ---- OCSP anti-stripping memory ----
// Policy is "an ABSENT staple soft-fails" (attacker-strippable by design),
// with Must-Staple as the only hard signal. That leaves every other host
// open to staple stripping, so a host that has PROVEN it staples is
// remembered next to its pin: once STAPLE_TRUST_CONNS staples have
// verified, a later staple-less handshake to that host fails closed.
// TOFU caveat, identical to the key pin: an attacker present from the very
// first visit is never detected. Three consecutive connections before
// enforcement keeps a flaky edge/CDN mix from bricking a host.
#define STAPLE_TRUST_CONNS 3
static struct tls_pin_slot* pin_find(const char* host) {
    if (!host || !host[0]) return 0;
    char chost[64];
    if (tls_canon_host(chost, host) != 0) return 0;
    for (int i = 0; i < TLS_PIN_SLOTS; i++)
        if (pin_slots[i].used && ticket_host_eq(pin_slots[i].host, chost))
            return &pin_slots[i];
    return 0;
}

int tls_pin_staple_required(const char* host) {
    struct tls_pin_slot* s = pin_find(host);
    return s && s->staple_ok >= STAPLE_TRUST_CONNS;
}

void tls_pin_note_staple_ok(const char* host) {
    struct tls_pin_slot* s = pin_find(host);
    if (s && s->staple_ok < 0xFFFF) s->staple_ok++;
}

int tls_pin_check_chain(const char* host, const uint8_t leaf_hash[32], const uint8_t* issuer_hash) {
    if (!host || !host[0] || !leaf_hash) return -1;
    // Canonicalize at the boundary: "GITHUB.COM" must hit the same slot
    // as "github.com" (cryptoholes round 4, P0). Invalid → refuse.
    char chost[64];
    if (tls_canon_host(chost, host) != 0) return -1;
    for (int i = 0; i < TLS_PIN_SLOTS; i++) {
        if (!pin_slots[i].used) continue;
        if (!ticket_host_eq(pin_slots[i].host, chost)) continue;
        int m_leaf = pin_eq(pin_slots[i].spki_hash, leaf_hash);
        int m_issuer = issuer_hash && pin_eq(pin_slots[i].spki_hash, issuer_hash);
        if (m_leaf || m_issuer) {
            if (issuer_hash && !m_issuer) {   // pinned without a chain, now we have one
                memcpy(pin_slots[i].spki_hash, issuer_hash, 32);
                pin_slots[i].staple_ok = 0;   // new issuer must re-earn staples
                pin_dirty_flag = 1;
            }
            return 0;
        }
        tls_dbg("[tls] PIN CHANGED for %s (possible MITM, or a new CA)\n", chost);
        return -1; // changed: old pin kept (warns every visit until it is evicted)
    }
    // No dynamic pin yet: consult the preload table (canonical hostnames —
    // self-checked by tls_preload_selfcheck in host tests).
    // A preloaded host MUST match on first visit (-2 = preload mismatch,
    // distinct from key-change so the UI can name it). Non-preloaded
    // hosts fall through to first-visit store below (plain TOFU).
    for (unsigned i = 0; i < sizeof(preload_pins) / sizeof(preload_pins[0]); i++) {
        if (!ticket_host_eq(chost, preload_pins[i].host)) continue;
        if (!pin_eq(preload_pins[i].hash, leaf_hash) &&
            !(issuer_hash && pin_eq(preload_pins[i].hash, issuer_hash))) {
            tls_dbg("[tls] PRELOAD pin mismatch for %s (possible MITM)\n", chost);
            return -2;
        }
        break; // matched: store below like any first visit
    }
    // First verified visit: store. Past capacity, evict the OLDEST pin
    // (lowest insertion seq — review #35: the old code always overwrote
    // slot 0 despite claiming oldest-first). 8 hosts cover a session.
    int slot = -1;
    for (int i = 0; i < TLS_PIN_SLOTS; i++)
        if (!pin_slots[i].used) { slot = i; break; }
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < TLS_PIN_SLOTS; i++)
            if (pin_slots[i].seq < pin_slots[slot].seq) slot = i;
    }
    ticket_host_copy(pin_slots[slot].host, chost);
    memcpy(pin_slots[slot].spki_hash, issuer_hash ? issuer_hash : leaf_hash, 32);
    pin_slots[slot].seq = ++pin_seq;
    pin_slots[slot].staple_ok = 0;   // an evicted host's staple history must not
                                     // transfer to the host taking its slot
    pin_slots[slot].used = 1;
    pin_dirty_flag = 1; // desktop persists on change
    return 0;
}

int tls_pin_check(const char* host, const uint8_t spki_hash[32]) {
    return tls_pin_check_chain(host, spki_hash, 0);
}

// Store (or replace) `host`'s ticket. Caps lengths; oversized tickets are
// dropped (a server can always issue a smaller one next time — and a
// multi-KB "ticket" smells like a fingerprinting probe, not resumption).
static void ticket_store(const char* host,
                         const uint8_t* ticket, uint32_t ticket_len,
                         const uint8_t* nonce, uint32_t nonce_len,
                         const uint8_t res_master[32],
                         uint32_t lifetime, uint32_t age_add,
                         uint64_t now_ms) {
    if (!host || !host[0] || !ticket || ticket_len == 0 ||
        ticket_len > TLS_TICKET_MAX || !res_master || lifetime == 0)
        return;
    // Canonicalize at the boundary (cryptoholes round 4, P0): the ticket
    // key must be the same string the pin layer and SNI use. (In practice
    // `host` here is always st->host, already canonical — this is defense
    // in depth, and it replaces the old silent 63-char truncation, which
    // let distinct long names collide in the cache.)
    char chost[64];
    if (tls_canon_host(chost, host) != 0) return; // invalid: don't store
    host = chost;
    // Oversized nonces are REJECTED, never truncated (review #32): the
    // nonce feeds PSK derivation, and silently hashing a prefix would
    // derive a different PSK than the server — worse, it normalizes
    // shaking the client into degenerate inputs. Drop the ticket; the
    // connection still completes (tickets are optional).
    if (nonce_len > TLS_TICKET_NONCE_MAX) {
        tls_dbg("[tls] ticket nonce too long (%uB), dropped\n", nonce_len);
        return;
    }
    int slot = -1;
    for (int i = 0; i < TLS_TICKET_SLOTS; i++)
        if (ticket_slots[i].used &&
            ticket_host_eq(ticket_slots[i].host, host)) { slot = i; break; }
    if (slot < 0) {
        // Evict the oldest (received_ms 0 sorts first — empty slots win).
        slot = 0;
        for (int i = 1; i < TLS_TICKET_SLOTS; i++)
            if (ticket_slots[i].received_ms < ticket_slots[slot].received_ms)
                slot = i;
    }
    struct tls_ticket_slot* s = &ticket_slots[slot];
    ticket_host_copy(s->host, host);
    memcpy(s->ticket, ticket, ticket_len); s->ticket_len = ticket_len;
    s->nonce_len = nonce_len; // bounded above (<= NONCE_MAX) by the reject
    if (nonce && s->nonce_len) memcpy(s->nonce, nonce, s->nonce_len);
    memcpy(s->res_master, res_master, 32);
    s->lifetime = lifetime;
    s->age_add = age_add;
    s->received_ms = now_ms;
    s->used = 1;
    tls_dbg("[tls] ticket stored for %s (%uB, lifetime %us)\n",
            host, ticket_len, lifetime);
}

static void make_nonce(uint8_t nonce[12], const uint8_t iv[12], uint64_t seq) {
    memcpy(nonce, iv, 12);
    // (The64-bit counter is BIG-ENDIAN, left-padded — see HANDOFF.)
    nonce[4] ^= (uint8_t)((seq >> 56) & 0xff);
    nonce[5] ^= (uint8_t)((seq >> 48) & 0xff);
    nonce[6] ^= (uint8_t)((seq >> 40) & 0xff);
    nonce[7] ^= (uint8_t)((seq >> 32) & 0xff);
    nonce[8] ^= (uint8_t)((seq >> 24) & 0xff);
    nonce[9] ^= (uint8_t)((seq >> 16) & 0xff);
    nonce[10] ^= (uint8_t)((seq >> 8) & 0xff);
    nonce[11] ^= (uint8_t)(seq & 0xff);
}

static int send_record(uint8_t type, const uint8_t* payload, uint32_t plen,
                       const struct tls_client_io* io) {
    // Static scratch (stack-exhaustion fix): this was an 18KB stack frame
    // on top of a state machine that already holds 16KB+ of reassembly.
    // Single-connection contract (tls_client.h) makes static safe: one
    // fetch at a time, main-loop only, no IRQ entry. Wiped after use
    // (may carry the HTTP request).
    static uint8_t buf[5 + 18432];
    uint32_t total = tls_record_build(type, payload, plen, buf);
    if (total == 0) { secure_zero(buf, sizeof(buf)); return -1; }
    int rc = io->send(buf, total, io->user);
    secure_zero(buf, sizeof(buf));
    return rc;
}

// Static AEAD scratch (same stack-exhaustion rationale as send_record:
// ~36KB of stack became static). Single-connection contract applies.
// Both buffers are wiped on every exit (inner carries plaintext).
static uint8_t send_inner[18432 + 1];
static uint8_t send_ct[18432 + 16 + 1];
// Static decrypt scratch shared by the RECV_HS / RECV_BODY phases (never
// concurrent: the state machine is in exactly one phase). Wiped after each
// record is consumed.
static uint8_t dec_pt[TLS_RECORD_MAX_PAYLOAD];

// Record AEAD for the negotiated suite (keys are 32 bytes for ChaCha20,
// the first 16 for AES-128-GCM).
static int rec_seal(uint16_t suite, const uint8_t key[32], const uint8_t nonce[12], const uint8_t* aad,
                    uint32_t aad_len, const uint8_t* in, uint32_t len, uint8_t* out, uint8_t tag[16]) {
    if (suite == TLS_CIPHER_AES_128_GCM_SHA256)
        return aead_aes128gcm_encrypt(key, nonce, aad, aad_len, in, len, out, tag);
    return aead_chacha20_poly1305_encrypt(key, nonce, aad, aad_len, in, len, out, tag);
}
static int rec_open(uint16_t suite, const uint8_t key[32], const uint8_t nonce[12], const uint8_t* aad,
                    uint32_t aad_len, const uint8_t* in, uint32_t len, const uint8_t tag[16], uint8_t* out) {
    if (suite == TLS_CIPHER_AES_128_GCM_SHA256)
        return aead_aes128gcm_decrypt(key, nonce, aad, aad_len, in, len, tag, out);
    return aead_chacha20_poly1305_decrypt(key, nonce, aad, aad_len, in, len, tag, out);
}
static uint32_t suite_key_len(uint16_t suite) { return suite == TLS_CIPHER_AES_128_GCM_SHA256 ? 16 : 32; }

static int send_aead(uint16_t suite, uint8_t key[32], const uint8_t iv[12], uint64_t* seq,
                     uint8_t ct_type, const uint8_t* pt, uint32_t pt_len,
                     const struct tls_client_io* io) {
    uint8_t* inner = send_inner;
    // Overflow discipline (review 2026-09-10 #2): NEVER add before
    // checking. `pt_len + 1 > sizeof` wraps at UINT32_MAX (→0, check
    // passes, 4GB memcpy). Bound pt_len itself; every sum below is then
    // safe by construction (pt_len ≤ 18432 → ct_len ≤ 18449).
    if (pt_len >= sizeof(send_inner)) return -1;
    memcpy(inner, pt, pt_len);
    inner[pt_len] = ct_type;

    uint8_t nonce[12];
    // Sequence exhaustion (review #8/#29): TLS 1.3 forbids nonce reuse —
    // terminate before 2^64 wraps (practically unreachable; encoded anyway).
    if (*seq == (uint64_t)0xFFFFFFFFFFFFFFFFull) {
        secure_zero(inner, sizeof(send_inner));
        return -1;
    }
    make_nonce(nonce, iv, *seq); (*seq)++;

    uint8_t* ct = send_ct;
    uint8_t tag[16];
    uint8_t aad[5];
    uint32_t ct_len = pt_len + 1 + 16;
    aad[0] = TLS_CT_APPDATA; aad[1] = 0x03; aad[2] = 0x03;
    aad[3] = (uint8_t)(ct_len >> 8); aad[4] = (uint8_t)(ct_len & 0xff);
    // AEAD refusal (oversize) aborts the connection — never emit untagged
    // records (review 2026-09-10 #1).
    if (rec_seal(suite, key, nonce, aad, 5, inner, pt_len + 1, ct, tag) != 0) {
        secure_zero(inner, sizeof(send_inner));
        secure_zero(ct, sizeof(send_ct));
        secure_zero(tag, sizeof(tag));
        secure_zero(nonce, sizeof(nonce));
        return -1;
    }
    memcpy(ct + pt_len + 1, tag, 16);

    uint8_t hdr[5];
    hdr[0] = TLS_CT_APPDATA; hdr[1] = 0x03; hdr[2] = 0x03;
    hdr[3] = (uint8_t)(ct_len >> 8); hdr[4] = (uint8_t)(ct_len & 0xff);
    if (io->send(hdr, 5, io->user) != 0) {
        secure_zero(inner, sizeof(send_inner));
        secure_zero(ct, sizeof(send_ct));
        secure_zero(tag, sizeof(tag));
        secure_zero(nonce, sizeof(nonce));
        return -1;
    }
    if (io->send(ct, ct_len, io->user) != 0) {
        secure_zero(inner, sizeof(send_inner));
        secure_zero(ct, sizeof(send_ct));
        secure_zero(tag, sizeof(tag));
        secure_zero(nonce, sizeof(nonce));
        return -1;
    }
    secure_zero(inner, sizeof(send_inner));
    secure_zero(ct, sizeof(send_ct));
    secure_zero(tag, sizeof(tag));
    secure_zero(nonce, sizeof(nonce));
    return 0;
}

static uint32_t parse_hs(const uint8_t* buf, uint32_t buf_len,
                         uint8_t* t, uint32_t* bl) {
    if (buf_len < 4) return 0;
    *t = buf[0];
    *bl = ((uint32_t)buf[1] << 16) | ((uint32_t)buf[2] << 8) | buf[3];
    if (buf_len < 4 + *bl) return 0;
    return 4 + *bl;
}

static void transcript_of(const uint8_t* ch, uint32_t ch_len,
                          const uint8_t* sh_body, uint32_t sh_bl,
                          const uint8_t* ee_body, uint32_t ee_bl,
                          const uint8_t* cert_body, uint32_t cert_bl,
                          const uint8_t* cv_body, uint32_t cv_bl,
                          const uint8_t* fin_body, uint32_t fin_bl,
                          uint8_t out[32]) {
    tls_transcript t;
    tls_transcript_init(&t);
    tls_transcript_update_msg(&t, TLS_HS_CLIENT_HELLO, ch + 4, ch_len - 4);
    tls_transcript_update_msg(&t, TLS_HS_SERVER_HELLO, sh_body, sh_bl);
    if (ee_body)  tls_transcript_update_msg(&t, TLS_HS_ENCRYPTED_EXTENSIONS,
                                            ee_body, ee_bl);
    if (cert_body) tls_transcript_update_msg(&t, TLS_HS_CERTIFICATE,
                                             cert_body, cert_bl);
    if (cv_body)   tls_transcript_update_msg(&t, TLS_HS_CERTIFICATE_VERIFY,
                                             cv_body, cv_bl);
    if (fin_body)  tls_transcript_update_msg(&t, TLS_HS_FINISHED,
                                             fin_body, fin_bl);
    tls_transcript_final(&t, out);
}

// State-aware transcript: Certificate/CertificateVerify legs are OMITTED
// entirely (not hashed even as empty) when the server accepted PSK — they
// were never sent. with_sfin adds the server Finished; cfin (or NULL) adds
// the client Finished (resumption-master computation).
static void transcript_st(const struct tls_state* st, int with_sfin,
                          const uint8_t* cfin, uint8_t out[32]) {
    tls_transcript t;
    tls_transcript_init(&t);
    tls_transcript_update_msg(&t, TLS_HS_CLIENT_HELLO,
                              st->ch + 4, st->ch_len - 4);
    tls_transcript_update_msg(&t, TLS_HS_SERVER_HELLO,
                              st->sh_body, st->sh_bl);
    tls_transcript_update_msg(&t, TLS_HS_ENCRYPTED_EXTENSIONS,
                              st->ee_body, st->ee_bl);
    if (!st->psk_accepted) {
        tls_transcript_update_msg(&t, TLS_HS_CERTIFICATE,
                                  st->cert_body, st->cert_bl);
        tls_transcript_update_msg(&t, TLS_HS_CERTIFICATE_VERIFY,
                                  st->cv_body, st->cv_bl);
    }
    if (with_sfin)
        tls_transcript_update_msg(&t, TLS_HS_FINISHED,
                                  st->fin_body, st->fin_bl);
    if (cfin)
        tls_transcript_update_msg(&t, TLS_HS_FINISHED, cfin, 32);
    tls_transcript_final(&t, out);
}

// Accumulates one TLS record's bytes (header + payload) into st->rec_buf across
// calls, so a main-loop tick that only receives part of a record returns
// TLS_STEP_AGAIN and resumes next tick. Returns 1 when a full record is buffered
// (st->rec_pl set), 0 if recv() would block (no progress), -1 on close/error.
static int tls_recv_record_st(struct tls_state* st, const struct tls_client_io* io) {
    for (;;) {
        if (st->rec_have >= 5) {
            uint32_t pl = ((uint32_t)st->rec_buf[3] << 8) | st->rec_buf[4];
            if (pl > TLS_RECORD_MAX_PAYLOAD) return -1;
            uint32_t need = 5 + pl;
            if (st->rec_have >= need) { st->rec_pl = pl; return 1; }
            uint32_t want = need - st->rec_have;
            int n = io->recv(st->rec_buf + st->rec_have, want, 5000, io->user);
            if (n < 0) return -1;
            if (n == 0) return 0;
            st->rec_have += (uint32_t)n;
        } else {
            uint32_t want = 5 - st->rec_have;
            int n = io->recv(st->rec_buf + st->rec_have, want, 5000, io->user);
            if (n < 0) return -1;
            if (n == 0) return 0;
            st->rec_have += (uint32_t)n;
        }
    }
}

// Decrypt the single fully-buffered record (st->rec_buf) under the given keys.
// Returns inner plaintext length (minus trailing content-type byte) on success,
// 0 for a ChangeCipherSpec (caller skips), -2 for a plaintext protocol
// violation (alert record, or malformed CCS shape — recorded in
// st->alert_desc for alerts), -1 on any other error (including MAC failure).
static int tls_decrypt_one(struct tls_state* st, uint8_t key[32], uint8_t iv[12],
                           uint64_t* seq, uint8_t* pt, uint32_t ptcap,
                           uint8_t* ctype) {
    uint32_t rec_pl = st->rec_pl;
    tls_record v;
    if (tls_record_parse_header(st->rec_buf, 5, &v) != 5) return -1;
    if (v.type == TLS_CT_CHANGE_CIPHER_SPEC) {
        // Middlebox-compat CCS is exactly one 0x01 byte (review #25): any
        // other shape is a protocol violation, not something to skip over.
        // Mapped to -2 (plaintext protocol violation, like plaintext
        // alerts below) so callers file it as PROTO, not MAC: no AEAD was
        // involved, so "MAC failure" would mislead.
        if (rec_pl != 1 || st->rec_buf[5] != 0x01) return -2;
        *ctype = TLS_CT_CHANGE_CIPHER_SPEC; return 0;
    }
    if (v.type == TLS_CT_ALERT) {
        // Plaintext alert (pre-handshake). Body = level(1) + description(1).
        if (rec_pl == 2) st->alert_desc = st->rec_buf[6];
        *ctype = TLS_CT_ALERT;
        return -2;
    }
    if (v.type != TLS_CT_APPDATA) return -1;
    if (rec_pl < 16) return -1;
    uint32_t ct_len = rec_pl - 16;
    if (ct_len > ptcap) return -1;
    // Narrowing proof (cryptoholes round 4, #9): ct_len <= ptcap, and every
    // ptcap at every call site is a stack record buffer (<= 18432) — fits
    // int with huge margin. The range check makes it executable; plen stays
    // signed because -1 is the error return below.
    if (ct_len > 0x7FFFFFFFu) return -1;
    int plen = (int)ct_len;
    // Sequence consumes ONLY on successful decrypt (review 2026-09-10 #11):
    // bumping before verification desyncs the stream the day any retry
    // logic exists. (Today every failure aborts, so this is hygiene — but
    // cheap hygiene.)
    uint8_t nonce[12];
    // Same exhaustion guard as the send path (review #8/#29).
    if (*seq == (uint64_t)0xFFFFFFFFFFFFFFFFull) return -1;
    make_nonce(nonce, iv, *seq);
    uint8_t aad[5]; memcpy(aad, st->rec_buf, 5);
    uint8_t* enc = st->rec_buf + 5;
    if (rec_open(st->suite, key, nonce, aad, 5, enc, ct_len, enc + ct_len, pt) != 0)
        return -1;
    (*seq)++;
    // Inner content-type + padding (RFC 8446 §5.4 — cryptoholes #6 was a
    // FALSE POSITIVE, kept strip-first deliberately): the wire layout is
    // content || zero-padding || inner_content_type, and the parse is to
    // strip trailing zeros FIRST, then read the last remaining byte as the
    // type. Type-first (read last byte, then strip) BREAKS close_notify:
    // alert [01,00] + type 21 would strip the 0x00 description byte and
    // misdeliver [01] (proven by test: type-first fails CLOSE_NOTIFY).
    // Strip-first is provably safe: the type byte is last and nonzero for
    // every valid record, so stripping can never reach past it into
    // content. Zero-tailed content + padding stays ambiguous by design
    // (indistinguishable — the receiver correctly delivers both).
    while (plen > 0 && pt[plen - 1] == 0) plen--;
    if (plen == 0) return -1;
    *ctype = pt[plen - 1];
    // A PROTECTED change_cipher_spec is a protocol violation (RFC 8446 §5:
    // MUST abort with unexpected_message) — only the plaintext middlebox-
    // compat record above may be skipped.
    if (*ctype == TLS_CT_CHANGE_CIPHER_SPEC) return -2;
    return plen - 1;
}

void tls_state_set_now_ms(struct tls_state* st, uint64_t now_ms) {
    if (st) st->now_ms = now_ms;
}

// The request goes out as application data, at most TLS_REQ_CHUNK bytes per record and one record
// per tls_state_step() call, so a large POST body never needs more than a few KB of send buffer
// at a time (the first step of the application phase starts it; req_off tracks the progress).
#define TLS_REQ_CHUNK 4096
#define TLS_REQ_MAX (1u << 20)

void tls_state_mark_complete(struct tls_state* st) {
    if (st) st->resp_complete = 1;
}

int tls_state_reuse(struct tls_state* st, const struct tls_client_io* io,
                    const uint8_t* request, uint32_t request_len,
                    uint8_t* out, uint32_t out_cap) {
    // Only a healthy, authenticated session whose last response PROVABLY
    // completed: still in the application phase, no failure, no
    // close_notify seen, no half-read record pending, and the HTTP layer
    // marked the framing complete. Reusing on a partially-read body would
    // splice the next response onto the old one (response desync).
    if (!st || st->phase != TLS_PH_RECV_BODY || st->fail_reason != TLS_FAIL_NONE ||
        st->saw_close || st->rec_have != 0 || !st->resp_complete)
        return -1;
    st->resp_complete = 0;
    if (request_len == 0 || request_len > TLS_REQ_MAX) return -1;
    st->request = request;
    st->request_len = request_len;
    st->out = out;
    st->out_cap = out_cap;
    st->out_len = 0;
    (void)io;
    st->req_off = 0;                     // the next steps send it
    return 0;
}

int tls_state_queue(struct tls_state* st, const uint8_t* data, uint32_t len) {
    if (!st || st->phase != TLS_PH_RECV_BODY || st->req_off < st->request_len) return -1;
    st->request = data;
    st->request_len = len;
    st->req_off = 0;
    return 0;
}

int tls_state_sent_all(const struct tls_state* st) { return st->req_off >= st->request_len; }

void tls_state_init(struct tls_state* st, const char* host, uint16_t port,
                    const uint8_t* request, uint32_t request_len,
                    uint8_t* out, uint32_t out_cap) {
    for (uint32_t i = 0; i < sizeof(*st); i++) ((uint8_t*)st)[i] = 0;
    // Canonicalize ONCE at the boundary (cryptoholes round 4, P0): every
    // downstream consumer (SNI, cert_verify, pin, ticket) sees this same
    // string. Invalid input → empty host → SNI omitted + cert check fails
    // (fail closed, no silent truncation, no caller-lifetime dependence).
    if (!host || tls_canon_host(st->host_canon, host) != 0) {
        st->host_canon[0] = 0;
        tls_dbg("[tls] invalid hostname rejected at init\n");
    }
    st->host = st->host_canon;
    st->port = port;
    st->request = request;
    st->request_len = request_len;
    st->out = out;
    st->out_cap = out_cap;
    st->out_len = 0;
    st->phase = TLS_PH_SEND_CH;
    st->rec_have = 0;
    st->rec_pl = 0;
    st->hs_next = 0;
    st->fail_reason = TLS_FAIL_NONE;
    st->alert_desc = -1;
}

// The server's identity, for both versions: chain -> anchor -> hostname, then the leaf.
static int auth_chain(struct tls_state* st, x509_cert* leaf) {
#ifdef KERNEL
    const char* vhost = st->host;
#else
    // Test hook: canonicalize the override too, so the tested
    // identity is always the canonical form (invalid → "" → the
    // hostname check fails closed below).
    char vhost_canon[64];
    const char* vhost = st->host;
    if (st->verify_host) {
        if (tls_canon_host(vhost_canon, st->verify_host) != 0)
            vhost_canon[0] = 0;
        vhost = vhost_canon;
    }
#endif
    int cvr = cert_verify(st->cert_body, st->cert_bl, vhost);
    if (cvr != CV_OK) {
        tls_dbg("[tls] cert verification failed: %s\n",
                cert_verify_strerror(cvr));
        st->fail_reason = TLS_FAIL_CERT;
        st->cert_detail = cvr;
        return -1;
    }

    // CertificateVerify: signs 64 sp || "TLS 1.3, server
    // CertificateVerify" || 0x00, hashed per the signature algorithm,
    // with the LEAF certificate's key. Transcript covers CH..Certificate.
    if (cert_leaf(st->cert_body, st->cert_bl, leaf) != 0) {
        tls_dbg("[tls] leaf certificate parse failed (len=%u)\n", st->cert_bl);
        st->fail_reason = TLS_FAIL_CERT;
        st->cert_detail = CV_ERR_PARSE;
        return -1;
    }
    return 0;
}

// The flight's second certificate, once PROVEN to be the leaf's issuer: its
// name matches and its key verifies the leaf's signature. When the leaf anchors
// directly on a store root, cert_verify never looked at entry 1, so an attacker
// could append anything there. 0 or -1 (no proof: treat it as absent).
static int proven_issuer(const struct tls_state* st, const x509_cert* leaf, x509_cert* issuer) {
    if (cert_issuer(st->cert_body, st->cert_bl, issuer) != 0 ||
        issuer->subject.len != leaf->issuer.len ||
        memcmp(issuer->subject.p, leaf->issuer.p, leaf->issuer.len) != 0 ||
        cert_sig_verify(leaf->sig_alg, issuer, leaf->tbs.p, leaf->tbs.len,
                        leaf->signature.p, leaf->signature.len) != 0)
        return -1;
    return 0;
}

// After the proof of possession: the pin and the OCSP staple.
static int auth_pin_staple(struct tls_state* st, const x509_cert* leaf) {
    // TOFU pin (see tls_client.h): the first verified visit stores the key of
    // the issuing CA; a later chain from a DIFFERENT CA fails closed here (no
    // fallback — same gate as every CERT failure). Pin against the verified
    // identity (host-only verify_host override in tests).
    x509_cert issuer;
    int have_issuer = proven_issuer(st, leaf, &issuer) == 0;
    // Identity the pin and the staple memory are keyed on (host-only
    // verify_host override in tests); needed after the pin block as well.
#ifdef KERNEL
    const char* phost = st->host;
#else
    const char* phost = st->verify_host ? st->verify_host : st->host;
#endif
    {
        uint8_t ph[32], ih[32];
        sha256(leaf->spki.p, leaf->spki.len, ph);
        if (have_issuer) sha256(issuer.spki.p, issuer.spki.len, ih);
        int prc = tls_pin_check_chain(phost, ph, have_issuer ? ih : 0);
        if (prc != 0) {
            st->fail_reason = TLS_FAIL_CERT;
            st->cert_detail = (prc == -2) ? CV_ERR_PRELOAD
                                          : CV_ERR_PINCHANGED;
            return -1;
        }
    }
    // OCSP staple validation (P2): the chain verified above, so
    // `leaf` is authentic and the flight's second cert is the
    // direct issuer the responder must be. A staple that VERIFIES and says
    // revoked/unknown fails closed; one we cannot verify is soft-fail
    // (policy note below), and the anti-stripping memory is what closes
    // the "just strip it" gap for hosts that staple consistently.
    // Must-Staple (RFC 7633, cryptoholes follow-up): a leaf
    // asserting TLSFeature status_request(5) WITHOUT a staple
    // fails closed too — that combination means revocation went
    // unchecked against the issuer's explicit policy (previously
    // soft-fail; the industry fix for silent-OCSP-stripping).
    if (!st->got_staple && leaf->has_must_staple) {
        tls_dbg("[tls] Must-Staple leaf without staple: refusing\n");
        st->fail_reason = TLS_FAIL_CERT;
        st->cert_detail = CV_ERR_OCSP;
        return -1;
    }
    // Absent staple: soft-fail proceed (documented model) — UNLESS the host
    // is remembered as a consistent stapler (anti-stripping memory above),
    // where a missing staple is itself the downgrade signal.
    if (!st->got_staple && tls_pin_staple_required(phost)) {
        tls_dbg("[tls] staple stripped from a host that staples: refusing\n");
        st->fail_reason = TLS_FAIL_CERT;
        st->cert_detail = CV_ERR_OCSP;
        return -1;
    }
    if (st->got_staple) {
        int ocsp_rc;
        // The staple is checked against the proven issuer: without one an attacker
        // holding a revoked Must-Staple leaf could append a cert of its own plus a
        // "good" response signed by it. Unprovable issuer = unverifiable staple
        // (soft-fail unless Must-Staple).
        if (!have_issuer) {
            tls_dbg("[tls] staple: flight has no verifiable leaf issuer\n");
            ocsp_rc = OCSP_ERR_RESPONDER;
        } else {
            ocsp_rc = ocsp_check_staple(st->staple, st->staple_len,
                                       leaf, &issuer, x509_get_now());
        }
        tls_dbg("[tls] OCSP staple verdict: %s\n",
                ocsp_strerror(ocsp_rc));
        // Policy (2026-10-07): a VERIFIED revoked/unknown status
        // always fails; a staple we cannot verify (stale, unknown
        // responder form, bad signature) fails only for Must-Staple
        // leaves and is otherwise treated like an absent staple.
        // Hard-failing it bought nothing — an attacker can strip
        // the staple instead (absent = soft-fail) — and it broke
        // most real sites whose CAs sign through delegated
        // responders (Firefox soft-fails the same way).
        if (ocsp_rc == OCSP_ERR_STATUS_BAD ||
            (ocsp_rc != OCSP_OK && leaf->has_must_staple)) {
            st->fail_reason = TLS_FAIL_CERT;
            st->cert_detail = CV_ERR_OCSP;
            return -1;
        }
        if (ocsp_rc == OCSP_OK)
            tls_pin_note_staple_ok(phost);   // arms the anti-stripping gate
        else
            tls_dbg("[tls] unverifiable OCSP staple ignored (soft-fail)\n");
    }
    return 0;
}

// ---- TLS 1.2 handshake (a server that answered without supported_versions) ----
//   RECV_SH -> RECV_12: Certificate, [CertificateStatus,] ServerKeyExchange,
//     [CertificateRequest,] ServerHelloDone, in that order, each once. A hello
//     and its flight may share records, unlike 1.3. The chain, the pin and the
//     staple go through the same checks as 1.3, then the signature on the key.
//   RECV_12 -> RECV_12F: [empty Certificate,] ClientKeyExchange, CCS, Finished.
//   RECV_12F -> RECV_BODY: the server's CCS and Finished, nothing else.
// Keys live in c_ap_*/s_ap_* from the CCS on; their sequence numbers start at 0
// with the Finished messages.
static int fail12(struct tls_state* st, int reason) {
    st->fail_reason = reason;
    return TLS_STEP_ERR;
}

static int send12(struct tls_state* st, uint8_t type, const uint8_t* pt, uint32_t n,
                  const struct tls_client_io* io) {
    uint32_t wl = 0;
    if (tls12_seal(st->suite, st->c_ap_key, st->c_ap_iv, st->c_ap_seq, type, pt, n, send_ct, &wl) != 0) {
        secure_zero(send_ct, sizeof(send_ct));
        return -1;
    }
    st->c_ap_seq++;
    uint8_t hdr[5] = { type, 0x03, 0x03, (uint8_t)(wl >> 8), (uint8_t)wl };
    int rc = io->send(hdr, 5, io->user);
    if (rc == 0) rc = io->send(send_ct, wl, io->user);
    secure_zero(send_ct, sizeof(send_ct));
    return rc;
}

// Same answers as tls_decrypt_one: the plaintext length, -1 for a bad record,
// -2 for something that must not appear once the keys are live.
static int decrypt12(struct tls_state* st, uint8_t* pt, uint8_t* ctype) {
    tls_record v;
    if (tls_record_parse_header(st->rec_buf, 5, &v) != 5) return -1;
    *ctype = v.type;
    if (v.type == TLS_CT_CHANGE_CIPHER_SPEC) return -2;
    uint32_t n = 0;
    if (tls12_open(st->suite, st->s_ap_key, st->s_ap_iv, st->s_ap_seq, v.type,
                   st->rec_buf + 5, st->rec_pl, pt, &n) != 0)
        return -1;
    st->s_ap_seq++;
    return (int)n;
}

// One complete message of the server's first flight.
static int step12_msg(struct tls_state* st, uint8_t t, const uint8_t* body, uint32_t bl, uint32_t raw_len) {
    if (t == TLS_HS_CERTIFICATE && st->h12_next == 0) {
        if (tls12_cert_to_13(body, bl, st->cert_body, sizeof(st->cert_body), &st->cert_bl) != 0 ||
            tls_parse_certificate(st->cert_body, st->cert_bl) != 0) {
            tls_dbg("[tls] 1.2 Certificate rejected (len=%u)\n", bl);
            return -1;
        }
        st->got_cert = 1;
        st->h12_next = 1;
    } else if (t == TLS12_HS_CERT_STATUS && st->h12_next == 1 && st->h12_status) {
        const uint8_t* resp = 0;
        uint32_t rl = 0;
        if (tls12_parse_cert_status(body, bl, &resp, &rl) != 0 || rl > sizeof(st->staple)) return -1;
        memcpy(st->staple, resp, rl);
        st->staple_len = rl;
        st->got_staple = 1;
        st->h12_next = 2;
    } else if (t == TLS12_HS_SERVER_KEY_EXCHANGE && (st->h12_next == 1 || st->h12_next == 2)) {
        const uint8_t* sig = 0;
        uint32_t sl = 0;
        if (tls12_parse_ske(body, bl, &st->h12_group, &st->h12_params_len, &st->h12_sig_alg, &sig, &sl) != 0 ||
            sl > sizeof(st->cv_body)) {
            tls_dbg("[tls] 1.2 ServerKeyExchange rejected (len=%u)\n", bl);
            return -1;
        }
        memcpy(st->h12_params, body, st->h12_params_len);
        memcpy(st->cv_body, sig, sl);
        st->cv_bl = sl;
        st->got_cv = 1;
        st->h12_next = 3;
    } else if (t == TLS12_HS_CERT_REQUEST && st->h12_next == 3) {
        st->h12_cr = 1;                  // answered with an empty Certificate: we have none
        st->h12_next = 4;
    } else if (t == TLS12_HS_SERVER_HELLO_DONE && (st->h12_next == 3 || st->h12_next == 4)) {
        if (bl != 0) return -1;
        st->h12_next = 5;
    } else {
        tls_dbg("[tls] 1.2 flight order violation: type %u at step %d\n", t, st->h12_next);
        return -1;
    }
    tls12_hash_update(&st->t12, body - 4, raw_len);
    return 0;
}

// Everything from a complete first flight to our Finished.
static int step12_client_flight(struct tls_state* st, const struct tls_client_io* io) {
    x509_cert leaf;
    uint8_t hash[TLS12_MAX_HASH];
    if (auth_chain(st, &leaf) != 0) return TLS_STEP_ERR;
    const uint8_t* cr = st->random;
    const uint8_t* sr = st->sh_body + 2;
    if (tls12_verify_ske(st->suite, &leaf, st->h12_sig_alg, cr, sr, st->h12_params, st->h12_params_len,
                         st->cv_body, st->cv_bl) != 0) {
        tls_dbg("[tls] 1.2 ServerKeyExchange signature INVALID (alg=%04x)\n", st->h12_sig_alg);
        st->fail_reason = TLS_FAIL_CERT;
        st->cert_detail = CV_ERR_CHAIN;
        return TLS_STEP_ERR;
    }
    tls_dbg("[tls] certificate chain verified, host matched\n");
    if (auth_pin_staple(st, &leaf) != 0) return TLS_STEP_ERR;

    // Our side of the key exchange. X25519 keys were made for the hello; the NIST
    // curves only cost anything now that a server has actually chosen one.
    uint8_t pms[48], cke[4 + 1 + 97];
    uint32_t pms_len = 32, point_len = 32;
    const uint8_t* peer = st->h12_params + 4;
    if (st->h12_group == TLS_GROUP_X25519) {
        memcpy(cke + 5, st->pub, 32);
        if (!x25519_shared_secret(pms, st->priv, peer)) return fail12(st, TLS_FAIL_PROTO);
    } else {
        uint8_t ec_priv[48];
        point_len = ec_ecdh_point_len(st->h12_group);
        pms_len = (point_len - 1) / 2;
        int got = 0;
        for (int i = 0; i < 16 && !got; i++) {
            if (!tls_fill_random(ec_priv, pms_len)) {
                secure_zero(ec_priv, sizeof ec_priv);
                return fail12(st, TLS_FAIL_RNG);
            }
            got = ec_ecdh_keygen(st->h12_group, ec_priv, cke + 5) == 0;
        }
        got = got && ec_ecdh_shared(st->h12_group, ec_priv, peer, point_len, pms) == 0;
        secure_zero(ec_priv, sizeof ec_priv);
        if (!got) {
            tls_dbg("[tls] 1.2 key exchange failed (group %04x)\n", st->h12_group);
            return fail12(st, TLS_FAIL_PROTO);
        }
    }
    if (st->h12_cr) {
        static const uint8_t none[7] = { TLS_HS_CERTIFICATE, 0, 0, 3, 0, 0, 0 };
        tls12_hash_update(&st->t12, none, sizeof none);
        if (send_record(TLS_CT_HANDSHAKE, none, sizeof none, io) != 0) {
            secure_zero(pms, sizeof pms);
            return fail12(st, TLS_FAIL_PROTO);
        }
    }
    uint32_t cke_len = 4 + 1 + point_len;
    cke[0] = TLS12_HS_CLIENT_KEY_EXCHANGE;
    cke[1] = 0;
    cke[2] = 0;
    cke[3] = (uint8_t)(1 + point_len);
    cke[4] = (uint8_t)point_len;
    tls12_hash_update(&st->t12, cke, cke_len);
    if (send_record(TLS_CT_HANDSHAKE, cke, cke_len, io) != 0) {
        secure_zero(pms, sizeof pms);
        return fail12(st, TLS_FAIL_PROTO);
    }

    int is384 = st->t12.is384;
    uint32_t hl = tls12_hash_peek(&st->t12, hash);
    int rc = tls12_master(is384, st->h12_ems, pms, pms_len, hash, hl, cr, sr, st->h12_master);
    secure_zero(pms, sizeof pms);
    secure_zero(st->priv, sizeof(st->priv));
    if (rc != 0) return fail12(st, TLS_FAIL_PROTO);

    uint32_t kl = tls12_suite_key_len(st->suite), il = tls12_suite_iv_len(st->suite);
    uint8_t block[2 * 32 + 2 * 12], seed[64];
    memcpy(seed, sr, 32);
    memcpy(seed + 32, cr, 32);
    if (tls12_prf(is384, st->h12_master, TLS12_MASTER_LEN, "key expansion", seed, 64, block, 2 * kl + 2 * il) != 0)
        return fail12(st, TLS_FAIL_PROTO);
    memcpy(st->c_ap_key, block, kl);
    memcpy(st->s_ap_key, block + kl, kl);
    memcpy(st->c_ap_iv, block + 2 * kl, il);
    memcpy(st->s_ap_iv, block + 2 * kl + il, il);
    secure_zero(block, sizeof block);
    st->c_ap_seq = st->s_ap_seq = 0;

    uint8_t ccs[6] = { TLS_CT_CHANGE_CIPHER_SPEC, 0x03, 0x03, 0x00, 0x01, 0x01 };
    if (io->send(ccs, 6, io->user) != 0) return fail12(st, TLS_FAIL_PROTO);
    uint8_t fin[4 + TLS12_VERIFY_LEN] = { TLS_HS_FINISHED, 0, 0, TLS12_VERIFY_LEN };
    if (tls12_prf(is384, st->h12_master, TLS12_MASTER_LEN, "client finished", hash, hl, fin + 4, TLS12_VERIFY_LEN) != 0)
        return fail12(st, TLS_FAIL_PROTO);
    tls12_hash_update(&st->t12, fin, sizeof fin);
    if (send12(st, TLS_CT_HANDSHAKE, fin, sizeof fin, io) != 0) return fail12(st, TLS_FAIL_PROTO);

    st->phase = TLS_PH_RECV_12F;
    st->rec_have = 0;
    st->hs_have = 0;
    return TLS_STEP_AGAIN;
}

static int step12_flight(struct tls_state* st, const struct tls_client_io* io) {
    for (;;) {
        uint32_t p = 0;
        while (st->h12_next != 5 && p + 4 <= st->hs_have) {
            uint8_t t = 0;
            uint32_t bl = 0;
            uint32_t c = parse_hs(st->hs_buf + p, st->hs_have - p, &t, &bl);
            if (c == 0) break;           // partial message: more records
            if (step12_msg(st, t, st->hs_buf + p + 4, bl, c) != 0) return fail12(st, TLS_FAIL_PROTO);
            p += c;
        }
        if (p > 0) {
            for (uint32_t i = p; i < st->hs_have; i++) st->hs_buf[i - p] = st->hs_buf[i];
            st->hs_have -= p;
        }
        if (st->h12_next == 5) {
            if (st->hs_have != 0) return fail12(st, TLS_FAIL_PROTO);   // bytes after ServerHelloDone
            return step12_client_flight(st, io);
        }
        int r = tls_recv_record_st(st, io);
        if (r == 0) return TLS_STEP_AGAIN;
        if (r < 0) return fail12(st, TLS_FAIL_PROTO);
        tls_record v;
        if (tls_record_parse_header(st->rec_buf, 5, &v) != 5 || v.type != TLS_CT_HANDSHAKE ||
            st->rec_pl > sizeof(st->hs_buf) - st->hs_have)
            return fail12(st, TLS_FAIL_PROTO);
        memcpy(st->hs_buf + st->hs_have, st->rec_buf + 5, st->rec_pl);
        st->hs_have += st->rec_pl;
        st->rec_have = 0;
    }
}

// The server's CCS and Finished.
static int step12_finish(struct tls_state* st, const struct tls_client_io* io) {
    int r = tls_recv_record_st(st, io);
    if (r == 0) return TLS_STEP_AGAIN;
    if (r < 0) return fail12(st, TLS_FAIL_PROTO);
    tls_record v;
    if (tls_record_parse_header(st->rec_buf, 5, &v) != 5) return fail12(st, TLS_FAIL_PROTO);
    if (!st->h12_ccs) {
        // Everything else before the CCS is unauthenticated (or a ticket we never asked for).
        if (v.type != TLS_CT_CHANGE_CIPHER_SPEC || st->rec_pl != 1 || st->rec_buf[5] != 0x01)
            return fail12(st, TLS_FAIL_PROTO);
        st->h12_ccs = 1;
        st->rec_have = 0;
        return TLS_STEP_AGAIN;
    }
    uint8_t* pt = dec_pt;
    uint8_t ctype = 0;
    int pl = decrypt12(st, pt, &ctype);
    if (pl < 0) {
        secure_zero(dec_pt, sizeof(dec_pt));
        return fail12(st, pl == -2 ? TLS_FAIL_PROTO : TLS_FAIL_MAC);
    }
    if (ctype == TLS_CT_ALERT) {
        if (pl == 2) st->alert_desc = pt[1];
        secure_zero(dec_pt, sizeof(dec_pt));
        return fail12(st, pl == 2 ? TLS_FAIL_ALERT : TLS_FAIL_PROTO);
    }
    if (ctype != TLS_CT_HANDSHAKE || pl != 4 + TLS12_VERIFY_LEN || pt[0] != TLS_HS_FINISHED ||
        pt[1] != 0 || pt[2] != 0 || pt[3] != TLS12_VERIFY_LEN) {
        secure_zero(dec_pt, sizeof(dec_pt));
        return fail12(st, TLS_FAIL_PROTO);
    }
    uint8_t hash[TLS12_MAX_HASH], want[TLS12_VERIFY_LEN];
    uint32_t hl = tls12_hash_peek(&st->t12, hash);
    if (tls12_prf(st->t12.is384, st->h12_master, TLS12_MASTER_LEN, "server finished", hash, hl, want, TLS12_VERIFY_LEN) != 0) {
        secure_zero(dec_pt, sizeof(dec_pt));
        return fail12(st, TLS_FAIL_PROTO);
    }
    uint8_t diff = 0;
    for (uint32_t i = 0; i < TLS12_VERIFY_LEN; i++) diff |= (uint8_t)(want[i] ^ pt[4 + i]);
    secure_zero(want, sizeof want);
    secure_zero(dec_pt, sizeof(dec_pt));
    if (diff != 0) {
        tls_dbg("[tls] 1.2 server Finished INVALID\n");
        return fail12(st, TLS_FAIL_MAC);
    }
    secure_zero(st->h12_master, sizeof(st->h12_master));   // no resumption: nothing needs it now
    st->rec_have = 0;
    st->req_off = 0;
    if (st->alpn_h2) st->request_len = 0;
    st->phase = TLS_PH_RECV_BODY;
    tls_dbg("[tls] TLS 1.2 up with %s, suite %04x group %04x\n", st->host, st->suite, st->h12_group);
    return TLS_STEP_AGAIN;
}

// A ServerHello without supported_versions: leave the 1.3 path here.
static int enter12(struct tls_state* st, const struct tls_client_io* io, uint32_t hs_bl, uint32_t consumed) {
    struct tls12_sh sh;
    if (hs_bl > sizeof(st->sh_body) ||
        tls12_parse_server_hello(st->hs_buf + 4, hs_bl, st->session_id, st->offer_h2, &sh) != 0) {
        tls_dbg("[tls] 1.2 ServerHello rejected\n");
        return fail12(st, TLS_FAIL_PROTO);
    }
    memcpy(st->sh_body, st->hs_buf + 4, hs_bl);
    st->sh_bl = hs_bl;
    st->suite = sh.suite;
    st->is12 = 1;
    st->h12_ems = sh.ems;
    st->h12_status = sh.status;
    st->alpn_h2 = sh.alpn_h2;
    tls12_hash_init(&st->t12, tls12_suite_is384(sh.suite));
    tls12_hash_update(&st->t12, st->ch, st->ch_len);
    tls12_hash_update(&st->t12, st->hs_buf, consumed);
    for (uint32_t i = consumed; i < st->hs_have; i++) st->hs_buf[i - consumed] = st->hs_buf[i];
    st->hs_have -= consumed;
    st->phase = TLS_PH_RECV_12;
    return step12_flight(st, io);
}

// Advance the client by (at most) one blocking I/O op. Returns TLS_STEP_AGAIN
// when more I/O is required, TLS_STEP_DONE when the full response is in
// st->out/st->out_len, or TLS_STEP_ERR on failure.
//
// STATE MACHINE (review #28 — explicit rejection table for a minimal
// client; anything not listed below is PROTO by construction):
//   SEND_CH -> RECV_SH: one SH message (possibly fragmented across
//     records — reassembled, 4KB cap), exact-consumed, no HRR
//     (magic random rejected), session-id echo + cipher enforced.
//   RECV_SH -> RECV_HS: flight EE, [CERT, CV,] Finished in order, each
//     once (PSK-accepted: EE, Finished). CertificateRequest (client-auth),
//     extra Certificates, or any other type → order violation.
//     Fragmented messages reassembled (16KB cap); trailing bytes rejected.
//   RECV_HS -> RECV_BODY: request sent; app keys live.
//   RECV_BODY: APPDATA appended (overflow-checked); NST consumed+stored;
//     KeyUpdate/unknown post-HS types rejected; plaintext alerts rejected;
//     encrypted close_notify ends cleanly (saw_close=1); EOF with a
//     partial record buffered is fatal truncation (PROTO, no fallback);
//     clean-boundary EOF ends the STREAM (DONE) — message COMPLETENESS
//     still needs close_notify or HTTP framing (tls_response_complete).
//   No 0-RTT/early-data is ever sent. No client certificate exists.
//   TLS 1.2 leaves RECV_SH through enter12 (see step12_flight above).
int tls_state_step(struct tls_state* st, const struct tls_client_io* io) {
    switch (st->phase) {
    case TLS_PH_SEND_CH: {
        // Entropy is mandatory: the private key and hello nonce MUST come
        // from the CPRNG. If it is unavailable we abort — a predictable
        // private key breaks confidentiality outright.
        if (!tls_fill_random(st->priv, 32)) {
            st->fail_reason = TLS_FAIL_RNG;
            return TLS_STEP_ERR;
        }
        st->priv[0] &= 248; st->priv[31] &= 127; st->priv[31] |= 64;
        x25519_public_key(st->pub, st->priv);
        if (!tls_fill_random(st->random, 32)) {
            st->fail_reason = TLS_FAIL_RNG;
            return TLS_STEP_ERR;
        }
        if (!tls_fill_random(st->session_id, 32)) {
            st->fail_reason = TLS_FAIL_RNG;
            return TLS_STEP_ERR;
        }
        tls_set_offer_h2(st->offer_h2);
        st->ch_len = tls_build_client_hello(st->ch, sizeof(st->ch),
                                            st->random, st->session_id,
                                            st->pub, st->host);
        if (st->ch_len == 0) { st->fail_reason = TLS_FAIL_PROTO; return TLS_STEP_ERR; }
        // PSK offer (RFC 8446 §4.2.11): a fresh cached ticket for this host
        // upgrades the CH to carry a pre_shared_key extension (built by the
        // PSK variant, byte-identical base + trailing ext). The binder is
        // computed over the truncated CH (through the binders-length field)
        // and patched in. Offering never weakens the handshake: the server
        // may ignore it (clean fallback to the full flight below) and the
        // ECDHE share is always present (forward secrecy either way).
        // Guards: ticket must be fresh AND small (CH cap is 1024B).
        st->offer_psk = 0; st->psk_accepted = 0;
        // Clock gate (review #31): no resumption offer without a
        // trustworthy clock. With unknown time we can neither enforce the
        // ticket lifetime nor report an honest age (age 0 for a months-old
        // ticket is a lie the server shouldn't have to catch). The kernel
        // passes ms since boot (tick_count * 10); host tls_client_run stamps wall time;
        // the mock stamps a fixed ms. now_ms == 0 (unwired caller) → no
        // offer, full handshake as if no ticket existed.
        if (st->now_ms != 0) {
            const struct tls_ticket_slot* tslot = NULL;
            for (int i = 0; i < TLS_TICKET_SLOTS; i++)
                if (ticket_host_eq(ticket_slots[i].host, st->host) &&
                    ticket_fresh(&ticket_slots[i], st->now_ms) &&
                    ticket_slots[i].ticket_len <= 512) { tslot = &ticket_slots[i]; break; }
            if (tslot) {
                uint8_t psk[32], early[32], bkey[32];
                // Key-schedule failures fail closed to a plain handshake:
                // never offer a PSK derived from zeroed material.
                if (tls_resumption_psk(tslot->res_master, tslot->nonce,
                                       tslot->nonce_len, psk) != 0) {
                    secure_zero(psk, sizeof(psk));
                    secure_zero(early, sizeof(early));
                    secure_zero(bkey, sizeof(bkey));
                    goto no_psk;
                }
                tls_early_secret(psk, 32, early);
                if (tls_psk_binder_key(early, bkey) != 0) {
                    secure_zero(psk, sizeof(psk));
                    secure_zero(early, sizeof(early));
                    secure_zero(bkey, sizeof(bkey));
                    goto no_psk;
                }
                uint32_t age_obf;
                if (st->now_ms != 0 && st->now_ms >= tslot->received_ms)
                    age_obf = (uint32_t)(((st->now_ms - tslot->received_ms) +
                                          tslot->age_add) & 0xFFFFFFFFu);
                else
                    age_obf = tslot->age_add;
                uint8_t zero_binder[32] = {0};
                uint32_t binder_off = 0;
                uint32_t psk_len = tls_build_client_hello_psk(
                    st->ch, sizeof(st->ch), st->random, st->session_id,
                    st->pub, st->host, tslot->ticket, tslot->ticket_len,
                    age_obf, zero_binder, &binder_off);
                if (psk_len != 0 && binder_off + 32 == psk_len &&
                    psk_len > 35 + 4) {
                    // Truncated transcript (RFC 8446 §4.2.11.2, verified
                    // against RFC 8448 §4 vectors): ClientHello1 is the full
                    // handshake message MINUS the trailing binders field
                    // (u16 binders-length + u8 entry-length + binder values
                    // = 35 bytes for our single 32B binder), hashed VERBATIM
                    // with the ORIGINAL 4-byte header — the header length is
                    // NOT adjusted (RFC 8448's 477-octet prefix keeps
                    // `01 00 01 fc` while hashing only 473 body bytes).
                    // (Two earlier revisions hashed an adjusted header and
                    // dropped only 33 bytes; OpenSSL answered
                    // "binder does not verify" — the mock and the Python
                    // evil server shared the same wrong math, so all three
                    // agreed with each other and none with the RFC.)
                    // Shape check: the 3 bytes before the binder values must
                    // be the binders vector framing we emitted (u16 len 33,
                    // u8 entry len 32); anything else falls back to a plain
                    // handshake rather than offering a broken binder.
                    if (!(st->ch[binder_off - 3] == 0x00 &&
                          st->ch[binder_off - 2] == 33 &&
                          st->ch[binder_off - 1] == 32)) {
                        secure_zero(psk, sizeof(psk));
                        secure_zero(early, sizeof(early));
                        secure_zero(bkey, sizeof(bkey));
                        goto no_psk;
                    }
                    uint32_t trunc_hash_len = psk_len - 35;
                    tls_transcript bt;
                    tls_transcript_init(&bt);
                    tls_transcript_update(&bt, st->ch, trunc_hash_len);
                    uint8_t th[32];
                    tls_transcript_final(&bt, th);
                    // Binder = the FULL Finished construction with BaseKey
                    // := binder_key (RFC 8446 §4.2.11.2 "computed in the same
                    // way as the Finished message"): one more Expand-Label
                    // ("finished") before the HMAC — NOT HMAC(bkey) direct
                    // (proven against RFC 8448 §4 vectors: binder_key 69fe
                    // -> expand "finished" -> 5588 -> HMAC -> wire binder).
                    uint8_t binder[32];
                    uint8_t fin_key[32];
                    if (tls_finished_key(bkey, fin_key) != 0) {
                        secure_zero(psk, sizeof(psk));
                        secure_zero(early, sizeof(early));
                        secure_zero(bkey, sizeof(bkey));
                        secure_zero(fin_key, sizeof(fin_key));
                        secure_zero(th, sizeof(th));
                        secure_zero(&bt, sizeof(bt));
                        goto no_psk;
                    }
                    hmac_sha256(fin_key, 32, th, 32, binder);
                    memcpy(st->ch + binder_off, binder, 32);
                    st->ch_len = psk_len;
                    memcpy(st->psk_early, early, 32);
                    st->offer_psk = 1;
                    tls_dbg("[tls] offering PSK for %s (ticket %uB)\n",
                            st->host, tslot->ticket_len);
                    secure_zero(binder, sizeof(binder));
                    secure_zero(fin_key, sizeof(fin_key));
                    secure_zero(th, sizeof(th));
                    secure_zero(&bt, sizeof(bt));
                }
                // else: builder overflow (absurd) — fall through to the
                // plain CH already built above (offer_psk stays 0).
                secure_zero(psk, sizeof(psk));
                secure_zero(early, sizeof(early));
                secure_zero(bkey, sizeof(bkey));
            }
        no_psk:;
        }
        if (send_record(TLS_CT_HANDSHAKE, st->ch, st->ch_len, io) != 0) {
            st->fail_reason = TLS_FAIL_PROTO;
            return TLS_STEP_ERR;
        }
        st->phase = TLS_PH_RECV_SH;
        st->rec_have = 0;
        st->hs_have = 0; // SH reassembly starts empty (hs_buf reused later)
        return TLS_STEP_AGAIN;
    }

    case TLS_PH_RECV_SH: {
        int r = tls_recv_record_st(st, io);
        if (r == 0) return TLS_STEP_AGAIN;
        if (r < 0) { st->fail_reason = TLS_FAIL_PROTO; return TLS_STEP_ERR; }

        tls_record rec_v;
        if (tls_record_parse_header(st->rec_buf, 5 + st->rec_pl, &rec_v) != 5) {
            st->fail_reason = TLS_FAIL_PROTO;
            return TLS_STEP_ERR;
        }
        if (rec_v.type != TLS_CT_HANDSHAKE) { st->fail_reason = TLS_FAIL_PROTO; return TLS_STEP_ERR; }

        // ServerHello reassembly (cryptoholes #7 — RFC 8446 §5.1 permits
        // fragmenting handshake messages across records; the flight path
        // already reassembles, the SH path wrongly required one record).
        // Accumulate payloads; parse when a complete message is present.
        // Cap: a storable SH (4KB body cap below + header).
        if (st->rec_pl > sizeof(st->hs_buf) - st->hs_have) {
            tls_dbg("[tls] ServerHello exceeds reassembly cap\n");
            st->fail_reason = TLS_FAIL_PROTO;
            return TLS_STEP_ERR;
        }
        for (uint32_t i = 0; i < st->rec_pl; i++)
            st->hs_buf[st->hs_have + i] = st->rec_buf[5 + i];
        st->hs_have += st->rec_pl;
        st->rec_have = 0;

        uint8_t hs_t; uint32_t hs_bl;
        uint32_t consumed = parse_hs(st->hs_buf, st->hs_have, &hs_t, &hs_bl);
        if (consumed == 0) return TLS_STEP_AGAIN; // partial: await records
        if (hs_t != TLS_HS_SERVER_HELLO) {
            st->fail_reason = TLS_FAIL_PROTO;
            return TLS_STEP_ERR;
        }
        if (tls12_sh_version(st->hs_buf + 4, hs_bl) == 12)
            return enter12(st, io, hs_bl, consumed);
        // ServerHello fills its record(s) exactly (review 2026-09-10 #11):
        // trailing bytes would be a coalesced second message we would
        // silently drop. Real servers always send SH alone (plaintext,
        // middlebox-compat shape).
        if (consumed != st->hs_have) {
            tls_dbg("[tls] SH record has trailing bytes\n");
            st->fail_reason = TLS_FAIL_PROTO;
            return TLS_STEP_ERR;
        }

        tls_server_hello sh;
        // Length cap BEFORE copy (review 2026-09-10 #1: a >4096B SH body
        // used to truncate the copy but keep the attacker's length — every
        // later user (transcript, parsers) then read OOB past sh_body).
        // Real ServerHellos are ~120B; 4KB is generous headroom, not a cap
        // any legitimate server will notice.
        if (hs_bl > sizeof(st->sh_body)) {
            tls_dbg("[tls] oversize ServerHello (%uB) rejected\n", hs_bl);
            st->fail_reason = TLS_FAIL_PROTO;
            return TLS_STEP_ERR;
        }
        if (tls_parse_server_hello(st->hs_buf + 4, hs_bl,
                                   st->session_id, &sh) != 0) {
            st->fail_reason = TLS_FAIL_PROTO;
            return TLS_STEP_ERR;
        }
        st->suite = sh.cipher_suite;
        st->sh_bl = hs_bl;
        for (uint32_t i = 0; i < hs_bl; i++)
            st->sh_body[i] = st->hs_buf[4 + i];

        // HelloRetryRequest is explicitly unsupported (review #28): our CH
        // is fixed-shape (X25519-only, ChaCha-only), so a server asking us
        // to retry can never succeed — and silently misparsing the HRR
        // random as a real server random would poison every key below.
        // HRR magic (RFC 8446 §4.1.3): CF 21 AD 74 ...
        {
            static const uint8_t hrr_magic[16] = {
                0xCF,0x21,0xAD,0x74,0xE5,0x9A,0x61,0x11,
                0xBE,0x1D,0x8C,0x02,0x1E,0x65,0xB8,0x91 };
            uint8_t diff = 0;
            for (int i = 0; i < 16; i++) diff |= sh.random[i] ^ hrr_magic[i];
            if (diff == 0) {
                tls_dbg("[tls] HelloRetryRequest unsupported\n");
                st->fail_reason = TLS_FAIL_PROTO;
                return TLS_STEP_ERR;
            }
        }

        // ch_len includes the 4-byte handshake header. MUST be uint32_t: a
        // uint8_t truncated mod 256 for long SNI hostnames (CH body > 255B),
        // corrupting the transcript hash and killing the handshake.
        uint32_t ch_body_len = st->ch_len - 4;
        uint8_t transcript_after_sh[32];        {
            tls_transcript snap;
            tls_transcript_init(&snap);
            tls_transcript_update_msg(&snap, TLS_HS_CLIENT_HELLO,
                                      st->ch + 4, ch_body_len);
            tls_transcript_update_msg(&snap, TLS_HS_SERVER_HELLO,
                                      st->sh_body, st->sh_bl);
            tls_transcript_final(&snap, transcript_after_sh);
        }

        uint8_t shared[32];
        // Low-order peer share is rejected INSIDE the primitive (returns 0);
        // no separate caller-side check to forget (cryptoholes P0).
        if (!x25519_shared_secret(shared, st->priv, sh.key_share)) { st->fail_reason = TLS_FAIL_PROTO; return TLS_STEP_ERR; }
        // PSK accept (RFC 8446 §4.2.11): the server echoes pre_shared_key
        // with selected_identity 0 iff it took our offer. Accepted → the
        // handshake runs on the PSK-mixed early secret and the flight skips
        // Certificate/CertificateVerify (auth rides the resumed ticket).
        // Ignored → ZERO early secret exactly as without an offer (the
        // server derived its keys that way; offering changes nothing else —
        // same CH transcript, same ECDHE share).
        st->psk_accepted = 0;
        if (st->offer_psk) {
            int ps = tls_parse_sh_psk(st->sh_body, st->sh_bl);
            if (ps == -2) {
                tls_dbg("[tls] server selected a foreign PSK identity\n");
                st->fail_reason = TLS_FAIL_PROTO;
                return TLS_STEP_ERR;
            }
            if (ps == 0) {
                st->psk_accepted = 1;
                tls_dbg("[tls] resumption accepted by server\n");
            }
        }
        uint8_t early_secret[32];
        if (st->psk_accepted)
            memcpy(early_secret, st->psk_early, 32);
        else
            tls_early_secret(NULL, 0, early_secret);
        uint8_t derived[32];
        // Every expand_label derivation is fallible: abort before any key
        // use, and wipe the ECDHE shared secret + intermediates (they must
        // not linger on the stack past the handshake).
        if (tls_derive_secret(early_secret, derived) != 0) {
            st->fail_reason = TLS_FAIL_PROTO;
            secure_zero(early_secret, sizeof(early_secret));
            secure_zero(derived, sizeof(derived));
            secure_zero(shared, sizeof(shared));
            secure_zero(transcript_after_sh, sizeof(transcript_after_sh));
            return TLS_STEP_ERR;
        }
        tls_handshake_secret(derived, shared, st->hs_secret);
        uint8_t s_hs[32];
        if (tls_traffic_secret(st->hs_secret, "c hs traffic", transcript_after_sh, st->c_hs_secret) != 0 ||
            tls_traffic_secret(st->hs_secret, "s hs traffic", transcript_after_sh, s_hs) != 0 ||
            tls_record_key_len(st->c_hs_secret, st->c_hs_key, suite_key_len(st->suite)) != 0 ||
            tls_record_iv(st->c_hs_secret, st->c_hs_iv) != 0 ||
            tls_record_key_len(s_hs, st->s_hs_key, suite_key_len(st->suite)) != 0 ||
            tls_record_iv(s_hs, st->s_hs_iv) != 0 ||
            tls_finished_key(s_hs, st->s_fin_key) != 0) {
            st->fail_reason = TLS_FAIL_PROTO;
            secure_zero(early_secret, sizeof(early_secret));
            secure_zero(derived, sizeof(derived));
            secure_zero(shared, sizeof(shared));
            secure_zero(s_hs, sizeof(s_hs));
            secure_zero(transcript_after_sh, sizeof(transcript_after_sh));
            return TLS_STEP_ERR;
        }
        secure_zero(early_secret, sizeof(early_secret));
        secure_zero(derived, sizeof(derived));
        secure_zero(shared, sizeof(shared));
        secure_zero(s_hs, sizeof(s_hs));
        secure_zero(transcript_after_sh, sizeof(transcript_after_sh));

        st->phase = TLS_PH_RECV_HS;
        st->rec_have = 0;
        st->hs_have = 0; // flight reassembly starts empty (hs_buf reused)
        return TLS_STEP_AGAIN;
    }

    case TLS_PH_RECV_HS: {
        int r = tls_recv_record_st(st, io);
        if (r == 0) return TLS_STEP_AGAIN;
        if (r < 0) { st->fail_reason = TLS_FAIL_PROTO; return TLS_STEP_ERR; }

        uint8_t* pt = dec_pt;
        uint8_t ctype;
        int pl = tls_decrypt_one(st, st->s_hs_key, st->s_hs_iv,
                                 &st->s_seq, pt, TLS_RECORD_MAX_PAYLOAD, &ctype);
        if (pl < 0) {
            // -2 = PLAINTEXT alert record (outer type ALERT, unencrypted).
            // Post-ServerHello every legitimate record is encrypted: a
            // plaintext alert here is unauthenticated bytes — either a
            // broken peer or an injection — so it is ALWAYS a protocol
            // error, never information (review 2026-09-10 #5).
            // -1 = AEAD decrypt/MAC failure (active tampering or wrong
            // keys, e.g. key-share-swapped flight).
            if (pl == -2) {
                st->fail_reason = TLS_FAIL_PROTO;
            } else {
                st->fail_reason = TLS_FAIL_MAC;
            }
            secure_zero(dec_pt, sizeof(dec_pt));
            return TLS_STEP_ERR;
        }
        if (ctype == TLS_CT_CHANGE_CIPHER_SPEC) {
            st->rec_have = 0;
            secure_zero(dec_pt, sizeof(dec_pt));
            return TLS_STEP_AGAIN;
        }
        if (ctype == TLS_CT_ALERT) {
            // Encrypted alert mid-handshake: body = level(1) + description(1).
            if (pl == 2) { st->alert_desc = pt[1]; st->fail_reason = TLS_FAIL_ALERT; }
            else st->fail_reason = TLS_FAIL_PROTO;
            secure_zero(dec_pt, sizeof(dec_pt));
            return TLS_STEP_ERR;
        }
        if (ctype != TLS_CT_HANDSHAKE) {
            st->fail_reason = TLS_FAIL_PROTO;
            secure_zero(dec_pt, sizeof(dec_pt));
            return TLS_STEP_ERR;
        }

        // Handshake-message reassembly (review #9 — RFC 8446 §5.1 permits
        // fragmenting handshake messages across records; servers do it for
        // large flights, e.g. RSA-4096 chains). Decrypted HANDSHAKE payloads
        // accumulate in hs_buf; complete messages are parsed out below.
        // Anything past TLS_HS_REASSEMBLY_MAX is rejected, not truncated.
        // Narrowing proof (round 4, #9): pl >= 0 by the pl<0 return above;
        // convert once and use the unsigned form everywhere below.
        uint32_t upl = (uint32_t)pl;
        if (st->hs_have + upl > sizeof(st->hs_buf)) {
            tls_dbg("[tls] flight exceeds reassembly cap\n");
            st->fail_reason = TLS_FAIL_PROTO;
            secure_zero(dec_pt, sizeof(dec_pt));
            return TLS_STEP_ERR;
        }
        for (uint32_t i = 0; i < upl; i++) st->hs_buf[st->hs_have + i] = pt[i];
        st->hs_have += upl;
        secure_zero(dec_pt, sizeof(dec_pt));

        uint32_t p = 0;
        while (p + 4 <= st->hs_have) {
            uint8_t t = 0; uint32_t bl = 0;
            uint32_t c = parse_hs(st->hs_buf + p, st->hs_have - p, &t, &bl);
            if (c == 0) break; // partial message at the end: await more
            const uint8_t* body = st->hs_buf + p + 4;
            // RFC 8446 §4.4: the encrypted flight is EXACTLY EncryptedExtensions,
            // Certificate, CertificateVerify, Finished — in that order, each
            // once. Enforce it: an unexpected or repeated message is a protocol
            // violation, not something to tolerate.
            // PSK-accepted abbreviates to EE, Finished (RFC §4.2.11: the
            // server omits Certificate/CertificateVerify — authentication
            // rides the resumed ticket, verified by the Finished MACs).
            {
                static const uint8_t expect_types[4] = {
                    TLS_HS_ENCRYPTED_EXTENSIONS, TLS_HS_CERTIFICATE,
                    TLS_HS_CERTIFICATE_VERIFY, TLS_HS_FINISHED
                };
                uint8_t want;
                if (st->psk_accepted && st->hs_next == 1)
                    want = TLS_HS_FINISHED;
                else if (st->hs_next < 0 || st->hs_next > 3)
                    want = 255; // impossible: force the violation below
                else
                    want = expect_types[st->hs_next];
                if (t != want) {
                    tls_dbg("[tls] flight order violation: got type %u, expected %u\n",
                            t, want);
                    st->fail_reason = TLS_FAIL_PROTO;
                    return TLS_STEP_ERR;
                }
            }
            if (t == TLS_HS_ENCRYPTED_EXTENSIONS) {
                if (bl > sizeof(st->ee_body)) { st->fail_reason = TLS_FAIL_PROTO; return TLS_STEP_ERR; }
                memcpy(st->ee_body, body, bl); st->ee_bl = bl; st->got_ee = 1;
                // Validate what the server selected (review #26/#27): exact
                // framing, no duplicates, ALPN-if-present == "http/1.1".
                // An h2-selecting server would otherwise break the HTTP
                // layer above silently.
                int ee_h2 = 0;
                if (tls_parse_ee_validate_alpn(st->ee_body, st->ee_bl, st->offer_h2, &ee_h2) != 0) {
                    tls_dbg("[tls] EncryptedExtensions rejected\n");
                    st->fail_reason = TLS_FAIL_PROTO; return TLS_STEP_ERR;
                }
                st->alpn_h2 = ee_h2;
                st->hs_next = 1;
            } else if (t == TLS_HS_CERTIFICATE) {
                if (bl > sizeof(st->cert_body)) { st->fail_reason = TLS_FAIL_PROTO; return TLS_STEP_ERR; }
                memcpy(st->cert_body, body, bl); st->cert_bl = bl;
                if (tls_parse_certificate(st->cert_body, st->cert_bl) != 0) {
                    tls_dbg("[tls] Certificate structural parse failed (len=%u)\n",
                            st->cert_bl);
                    st->fail_reason = TLS_FAIL_PROTO; return TLS_STEP_ERR;
                }
                {
                    int staple = 0;
                    const uint8_t* sbytes = 0;
                    uint32_t sblen = 0;
                    if (tls_cert_has_staple(st->cert_body, st->cert_bl,
                                            &staple, &sbytes, &sblen) != 0) {
                        tls_dbg("[tls] Certificate entry framing failed\n");
                        st->fail_reason = TLS_FAIL_PROTO; return TLS_STEP_ERR;
                    }
                    st->got_staple = staple;
                    st->staple_len = 0;
                    if (staple) {
                        // Oversized staples fail closed (same discipline as
                        // every bounded copy here — never truncate crypto
                        // inputs silently).
                        if (sblen == 0 || sblen > sizeof(st->staple)) {
                            tls_dbg("[tls] staple size %u rejected\n", sblen);
                            st->fail_reason = TLS_FAIL_PROTO; return TLS_STEP_ERR;
                        }
                        for (uint32_t i = 0; i < sblen; i++)
                            st->staple[i] = sbytes[i];
                        st->staple_len = sblen;
                        tls_dbg("[tls] OCSP staple present (%uB, validating post-auth)\n",
                                sblen);
                    }
                }
                st->got_cert = 1;
                st->hs_next = 2;
            } else if (t == TLS_HS_CERTIFICATE_VERIFY) {
                if (bl > sizeof(st->cv_body)) { st->fail_reason = TLS_FAIL_PROTO; return TLS_STEP_ERR; }
                memcpy(st->cv_body, body, bl); st->cv_bl = bl;
                if (tls_parse_certificate_verify(st->cv_body, st->cv_bl) != 0) {
                    st->fail_reason = TLS_FAIL_PROTO; return TLS_STEP_ERR;
                }
                st->got_cv = 1;
                st->hs_next = 3;
            } else { // TLS_HS_FINISHED
                if (bl != 32) { st->fail_reason = TLS_FAIL_PROTO; return TLS_STEP_ERR; }
                memcpy(st->fin_body, body, 32); st->fin_bl = 32; st->got_sfin = 1;
                st->hs_next = 4;
            }
            p += c;
        }
        // Compact: drop consumed messages, keep the partial tail (if any)
        // for the next record. Bytes are only ever consumed as complete,
        // order-valid messages — the tail is either empty or an incomplete
        // message prefix.
        if (p > 0) {
            for (uint32_t i = p; i < st->hs_have; i++)
                st->hs_buf[i - p] = st->hs_buf[i];
            st->hs_have -= p;
        }
        st->rec_have = 0;
        if (!st->got_sfin) return TLS_STEP_AGAIN;

        // A complete Finished with bytes still buffered means trailing
        // garbage rode in after it (the old code rejected this at parse;
        // the reassembly buffer must not swallow it silently).
        if (st->hs_have != 0) {
            tls_dbg("[tls] trailing bytes after Finished\n");
            st->fail_reason = TLS_FAIL_PROTO;
            return TLS_STEP_ERR;
        }

        if (!st->got_ee || st->hs_next != 4 ||
            (!st->psk_accepted && (!st->got_cert || !st->got_cv))) {
            st->fail_reason = TLS_FAIL_PROTO;
            return TLS_STEP_ERR;
        }

        // ---- SERVER AUTHENTICATION ----
        // RFC 8446 §4.4.2-4.4.4. Without this the "s" in https is decorative:
        // any MITM can present its own certificate and complete the handshake.
        // Order: chain -> anchor -> hostname, then the CertificateVerify
        // signature (proof-of-possession of the leaf key), then Finished.
        // PSK-accepted skips this whole block: no Certificate/CV arrived,
        // and the Finished MACs (verified below under PSK-mixed keys) are
        // the authentication — only the original ticket holder, verified
        // during the full handshake that issued it, can compute them.
        if (!st->psk_accepted) {
            x509_cert leaf;
            if (auth_chain(st, &leaf) != 0) return TLS_STEP_ERR;
            uint16_t cv_alg;
            const uint8_t* cv_sig;
            uint32_t cv_sig_len;
            if (tls_parse_cv_sig(st->cv_body, st->cv_bl, &cv_alg, &cv_sig, &cv_sig_len) != 0) {
                tls_dbg("[tls] CertificateVerify parse failed (len=%u)\n", st->cv_bl);
                st->fail_reason = TLS_FAIL_CERT;
                st->cert_detail = CV_ERR_PARSE;
                return TLS_STEP_ERR;
            }
            tls_dbg("[tls] leaf key_type=%d sig_alg=%d cv_alg=%04x sig_len=%u\n",
                    leaf.key_type, leaf.sig_alg, cv_alg, cv_sig_len);
            uint8_t cv_content[64 + 33 + 1];
            memset(cv_content, 0x20, 64);
            memcpy(cv_content + 64, "TLS 1.3, server CertificateVerify", 33);
            cv_content[64 + 33] = 0x00;
            uint32_t cv_content_len = 64 + 33 + 1;

            uint8_t tx_through_cert[32];
            transcript_of(st->ch, st->ch_len, st->sh_body, st->sh_bl,
                          st->ee_body, st->ee_bl, st->cert_body, st->cert_bl,
                          NULL, 0, NULL, 0, tx_through_cert);

            // The signed data is content || transcript-hash-through-Certificate
            // (RFC 8446 §4.4.3) — hashed per the signature algorithm below.
            uint8_t signed_data[sizeof(cv_content) + 32];
            memcpy(signed_data, cv_content, cv_content_len);
            memcpy(signed_data + cv_content_len, tx_through_cert, 32);
            uint32_t signed_len = cv_content_len + 32;

            int vr = -2;
            if (cv_alg == 0x0403) {          // ecdsa_secp256r1_sha256
                if (leaf.key_type != X509_KEY_EC_P256) vr = -2;
                else vr = ec_verify(X509_SIG_ECDSA_SHA256,
                                    leaf.ec_point, leaf.ec_point_len,
                                    signed_data, signed_len,
                                    cv_sig, cv_sig_len);
            } else if (cv_alg == 0x0503) {   // ecdsa_secp384r1_sha384
                if (leaf.key_type != X509_KEY_EC_P384) vr = -2;
                else vr = ec_verify(X509_SIG_ECDSA_SHA384,
                                    leaf.ec_point, leaf.ec_point_len,
                                    signed_data, signed_len,
                                    cv_sig, cv_sig_len);
            } else if (cv_alg == 0x0804) {   // rsa_pss_rsae_sha256 (TLS 1.3 mandate)
                if (leaf.key_type != X509_KEY_RSA) vr = -2;
                else {
                    rsa_pub rk;
                    if (rsa_pub_from_x509(&leaf, &rk) != 0) vr = -2;
                    else vr = rsa_verify_pss(&rk, X509_SIG_RSA_SHA256,
                                             signed_data, signed_len,
                                             cv_sig, cv_sig_len);
                }
            } else if (cv_alg == 0x0805) {   // rsa_pss_rsae_sha384
                if (leaf.key_type != X509_KEY_RSA) vr = -2;
                else {
                    rsa_pub rk;
                    if (rsa_pub_from_x509(&leaf, &rk) != 0) vr = -2;
                    else vr = rsa_verify_pss(&rk, X509_SIG_RSA_SHA384,
                                             signed_data, signed_len,
                                             cv_sig, cv_sig_len);
                }
            }
            // NOTE (review 2026-09-10 #4): NO 0x0401 (RSA PKCS#1) case — RFC
            // 8446 §4.4.3 mandates PSS for CertificateVerify. The parse gate
            // above already rejects it; reaching here with 0x0401 keeps
            // vr=-2 (invalid). PKCS#1 stays valid for CHAIN signatures (offer
            // + certverify path), just never for CV.
            if (vr != 0) {
                tls_dbg("[tls] CertificateVerify signature INVALID (alg=%04x)\n",
                        cv_alg);
                st->fail_reason = TLS_FAIL_CERT;
                st->cert_detail = CV_ERR_CHAIN;
                return TLS_STEP_ERR;
            }
            tls_dbg("[tls] certificate chain verified, host matched\n");
            if (auth_pin_staple(st, &leaf) != 0) return TLS_STEP_ERR;
        }

        uint8_t tx_pre_sfin[32];
        transcript_st(st, 0, NULL, tx_pre_sfin);
        if (tls_verify_finished(st->s_fin_key, tx_pre_sfin, st->fin_body) != 0) {
            // A bad server Finished is an authentication failure, not a
            // transport error — flag it so the caller can distinguish it.
            tls_dbg("[tls] server Finished INVALID\n");
            st->fail_reason = TLS_FAIL_MAC;
            secure_zero(tx_pre_sfin, sizeof(tx_pre_sfin));
            return TLS_STEP_ERR;
        }
        secure_zero(tx_pre_sfin, sizeof(tx_pre_sfin));

        uint8_t tx_through_sfin[32];
        transcript_st(st, 1, NULL, tx_through_sfin);

        uint8_t derived2[32], master[32];
        if (tls_derive_secret(st->hs_secret, derived2) != 0) {
            st->fail_reason = TLS_FAIL_PROTO;
            secure_zero(derived2, sizeof(derived2));
            secure_zero(master, sizeof(master));
            secure_zero(tx_through_sfin, sizeof(tx_through_sfin));
            return TLS_STEP_ERR;
        }
        tls_master_secret(derived2, master);
        uint8_t c_ap[32], s_ap[32];
        if (tls_traffic_secret(master, "c ap traffic", tx_through_sfin, c_ap) != 0 ||
            tls_traffic_secret(master, "s ap traffic", tx_through_sfin, s_ap) != 0 ||
            tls_record_key_len(c_ap, st->c_ap_key, suite_key_len(st->suite)) != 0 || tls_record_iv(c_ap, st->c_ap_iv) != 0 ||
            tls_record_key_len(s_ap, st->s_ap_key, suite_key_len(st->suite)) != 0 || tls_record_iv(s_ap, st->s_ap_iv) != 0 ||
            tls_finished_key(st->c_hs_secret, st->c_fin_key) != 0) {
            st->fail_reason = TLS_FAIL_PROTO;
            secure_zero(derived2, sizeof(derived2));
            secure_zero(master, sizeof(master));
            secure_zero(c_ap, sizeof(c_ap));
            secure_zero(s_ap, sizeof(s_ap));
            secure_zero(tx_through_sfin, sizeof(tx_through_sfin));
            return TLS_STEP_ERR;
        }

        uint8_t our_fin[32];
        tls_build_finished(st->c_fin_key, tx_through_sfin, our_fin);

        // Resumption basis (RFC 8446 §7.1): resumption_master =
        // Expand-Label(master, "res master", Transcript-Hash(CH..client
        // Finished), 32). Stashed with the master secret so post-handshake
        // NewSessionTickets can be bound (ticket_store below). The client
        // Finished body is our_fin (fin_msg+4).
        {
            uint8_t tx_both[32];
            transcript_st(st, 1, our_fin, tx_both);
            memcpy(st->master, master, 32); st->have_master = 1;
            if (tls_traffic_secret(master, "res master", tx_both, st->res_master) != 0) {
                st->fail_reason = TLS_FAIL_PROTO;
                secure_zero(tx_both, sizeof(tx_both));
                secure_zero(derived2, sizeof(derived2));
                secure_zero(master, sizeof(master));
                secure_zero(c_ap, sizeof(c_ap));
                secure_zero(s_ap, sizeof(s_ap));
                secure_zero(our_fin, sizeof(our_fin));
                secure_zero(tx_through_sfin, sizeof(tx_through_sfin));
                return TLS_STEP_ERR;
            }
            st->have_res = 1;
            secure_zero(tx_both, sizeof(tx_both));
        }
        secure_zero(derived2, sizeof(derived2));
        secure_zero(master, sizeof(master));
        secure_zero(c_ap, sizeof(c_ap));
        secure_zero(s_ap, sizeof(s_ap));
        secure_zero(tx_through_sfin, sizeof(tx_through_sfin));

        uint8_t ccs[6] = { TLS_CT_CHANGE_CIPHER_SPEC, 0x03, 0x03, 0x00, 0x01, 0x01 };
        if (io->send(ccs, 6, io->user) != 0) return TLS_STEP_ERR;
        uint8_t fin_msg[4 + 32];
        fin_msg[0] = TLS_HS_FINISHED; fin_msg[1] = 0; fin_msg[2] = 0; fin_msg[3] = 32;
        memcpy(fin_msg + 4, our_fin, 32);
        if (send_aead(st->suite, st->c_hs_key, st->c_hs_iv, &st->c_seq,
                      TLS_CT_HANDSHAKE, fin_msg, 36, io) != 0) {
            secure_zero(our_fin, sizeof(our_fin));
            secure_zero(fin_msg, sizeof(fin_msg));
            return TLS_STEP_ERR;
        }
        secure_zero(our_fin, sizeof(our_fin));
        secure_zero(fin_msg, sizeof(fin_msg));

        st->c_ap_seq = 0; st->s_ap_seq = 0;
        st->req_off = 0;
        if (st->alpn_h2) st->request_len = 0;            // HTTP/2: the caller sends frames, not the HTTP/1.1 request
        st->phase = TLS_PH_RECV_BODY;
        return TLS_STEP_AGAIN;
    }

    case TLS_PH_RECV_12:
        return step12_flight(st, io);

    case TLS_PH_RECV_12F:
        return step12_finish(st, io);

    case TLS_PH_RECV_BODY: {
        if (st->req_off < st->request_len) {          // the request is still going out
            uint32_t n = st->request_len - st->req_off;
            if (n > TLS_REQ_CHUNK) n = TLS_REQ_CHUNK;
            if (io->send_space && io->send_space(io->user) < n + 64) return TLS_STEP_AGAIN;
            if (st->is12) {
                if (send12(st, TLS_CT_APPDATA, st->request + st->req_off, n, io) != 0) return TLS_STEP_ERR;
            } else if (send_aead(st->suite, st->c_ap_key, st->c_ap_iv, &st->c_ap_seq, TLS_CT_APPDATA,
                                 st->request + st->req_off, n, io) != 0)
                return TLS_STEP_ERR;
            st->req_off += n;
            return TLS_STEP_AGAIN;
        }
        int r = tls_recv_record_st(st, io);
        if (r == 0) return TLS_STEP_AGAIN;
        if (r < 0) {
            // Transport EOF (cryptoholes #1 — truncation integrity):
            // EOF mid-record (rec_have != 0) is a DEFINITE truncation —
            // an attacker cutting the connection here turns a complete
            // response into a prefix while bytes sit undecryptable.
            // Fatal, no HTTP fallback (same bucket as other PROTO).
            if (st->rec_have != 0) {
                tls_dbg("[tls] EOF mid-record: truncated flight\n");
                st->fail_reason = TLS_FAIL_PROTO;
                st->rec_have = 0;
                return TLS_STEP_ERR;
            }
            // Clean record boundary. We always send Connection: close, so
            // the peer closing after the response IS the normal end of
            // the body — but only HTTP framing (Content-Length, checked
            // by the caller via tls_response_complete) or an
            // authenticated close_notify (saw_close) proves COMPLETENESS.
            // The DONE here means "stream ended", not "message complete".
            st->phase = TLS_PH_DONE;
            return TLS_STEP_DONE;
        }

        uint8_t* pt = dec_pt;
        uint8_t ctype;
        int pl = st->is12 ? decrypt12(st, pt, &ctype)
                          : tls_decrypt_one(st, st->s_ap_key, st->s_ap_iv,
                                            &st->s_ap_seq, pt, TLS_RECORD_MAX_PAYLOAD, &ctype);
        if (pl < 0) {
            // -2 = PLAINTEXT alert record (outer type ALERT, unencrypted).
            // Post-handshake everything legitimate arrives AEAD-sealed: a
            // plaintext alert — EVEN close_notify — is unauthenticated, so
            // an on-path attacker could inject 7 bytes and truncate any
            // response undetectably. It is ALWAYS a protocol error, never a
            // clean DONE (review 2026-09-10 #5 — this contradicted the
            // never-deliver-partial-plaintext rule below).
            // -1 = AEAD decrypt/MAC failure: ACTIVE attack or corruption on
            // the stream — never deliver partial plaintext as if clean.
            if (pl == -2) {
                st->fail_reason = TLS_FAIL_PROTO;
                secure_zero(dec_pt, sizeof(dec_pt));
                return TLS_STEP_ERR;
            }
            st->fail_reason = TLS_FAIL_MAC;
            secure_zero(dec_pt, sizeof(dec_pt));
            return TLS_STEP_ERR;
        }
        if (ctype == TLS_CT_CHANGE_CIPHER_SPEC) {
            // RFC 8446 §5: compat CCS is only legal before the peer's
            // Finished; after the handshake it MUST abort the connection.
            st->fail_reason = TLS_FAIL_PROTO;
            secure_zero(dec_pt, sizeof(dec_pt));
            return TLS_STEP_ERR;
        }
        if (ctype == TLS_CT_HANDSHAKE && st->is12) {
            // We never renegotiate: a HelloRequest may be ignored (RFC 5246
            // §7.4.1.1). There are no tickets either, so nothing else is legal.
            uint32_t hp = 0;
            while (hp + 4 <= (uint32_t)pl && pt[hp] == TLS12_HS_HELLO_REQUEST &&
                   pt[hp + 1] == 0 && pt[hp + 2] == 0 && pt[hp + 3] == 0)
                hp += 4;
            int bad = hp != (uint32_t)pl;
            secure_zero(dec_pt, sizeof(dec_pt));
            if (bad) return fail12(st, TLS_FAIL_PROTO);
            st->rec_have = 0;
            return TLS_STEP_AGAIN;
        }
        if (ctype == TLS_CT_HANDSHAKE) {
            // Post-handshake handshake message: the only legal one here is
            // NewSessionTicket (RFC 8446 §4.6.1). Servers (Cloudflare et al.)
            // routinely send 2 per connection, sometimes BEFORE app data —
            // without this branch the flight dies as PROTO. KeyUpdate and
            // anything else are rejected (cryptoholes #8 — deliberate
            // minimalism, not a protocol judgment: our connections are
            // single short fetches, never near rekey volume, and rejecting
            // unknown post-handshake traffic fail-closed is the safe
            // default; a KeyUpdate-sending peer just sees us abort).
            // Each ticket is bound to this connection's resumption master
            // and cached for a future PSK offer. Malformed tickets are
            // fatal too (RFC §6): silently keeping a corrupt ticket would
            // resume into garbage.
            if (st->is12) {
                // RFC 5077: a TLS 1.2 server may send NewSessionTicket(s)
                // after its Finished. We never resume 1.2, so drop them —
                // but only after exact framing: every message in the record
                // must be a well-formed NewSessionTicket. (Anything else,
                // e.g. a HelloRequest, still aborts: no renegotiation.)
                uint32_t hp = 0;
                while (hp < (uint32_t)pl) {
                    uint8_t t = 0; uint32_t bl2 = 0;
                    uint32_t c = parse_hs(pt + hp, (uint32_t)pl - hp, &t, &bl2);
                    if (c == 0 || t != TLS_HS_NEW_SESSION_TICKET) {
                        tls_dbg("[tls] 1.2 post-handshake msg type %u rejected\n", t);
                        st->fail_reason = TLS_FAIL_PROTO;
                        secure_zero(dec_pt, sizeof(dec_pt));
                        return TLS_STEP_ERR;
                    }
                    hp += c;
                }
                st->rec_have = 0;
                secure_zero(dec_pt, sizeof(dec_pt));
                return TLS_STEP_AGAIN;
            }
            uint32_t hp = 0;
            int saw_nst = 0;
            while (hp < (uint32_t)pl) {
                // Zero-init: parse_hs may return 0 without setting outputs,
                // and t is read in the rejection debug print below. (This
                // also silences -Wmaybe-uninitialized, which surfaced here
                // once unrelated edits moved the optimizer's inlining.)
                uint8_t t = 0; uint32_t bl = 0;
                uint32_t c = parse_hs(pt + hp, (uint32_t)pl - hp, &t, &bl);
                if (c == 0 || t != TLS_HS_NEW_SESSION_TICKET) {
                    tls_dbg("[tls] post-handshake msg type %u rejected\n", t);
                    st->fail_reason = TLS_FAIL_PROTO;
                    secure_zero(dec_pt, sizeof(dec_pt));
                    return TLS_STEP_ERR;
                }
                struct tls_nst nst;
                if (tls_parse_nst(pt + hp + 4, bl, &nst) != 0) {
                    tls_dbg("[tls] malformed ticket rejected\n");
                    st->fail_reason = TLS_FAIL_PROTO;
                    secure_zero(dec_pt, sizeof(dec_pt));
                    return TLS_STEP_ERR;
                }
                if (st->have_res)
                    ticket_store(st->host, nst.ticket, nst.ticket_len,
                                 nst.nonce, nst.nonce_len, st->res_master,
                                 nst.lifetime, nst.age_add, st->now_ms);
                else
                    tls_dbg("[tls] ticket dropped (no resumption state)\n");
                saw_nst = 1;
                hp += c;
            }
            if (!saw_nst) {
                st->fail_reason = TLS_FAIL_PROTO;
                secure_zero(dec_pt, sizeof(dec_pt));
                return TLS_STEP_ERR;
            }
            st->rec_have = 0;
            secure_zero(dec_pt, sizeof(dec_pt));
            return TLS_STEP_AGAIN;
        }
        if (ctype == TLS_CT_ALERT) {
            if (st->is12 && pl == 2 && pt[0] == 1 && pt[1] != 0) {   // 1.2 warnings may be ignored
                st->rec_have = 0;
                secure_zero(dec_pt, sizeof(dec_pt));
                return TLS_STEP_AGAIN;
            }
            if (pl == 2) {
                if (pt[1] == 0) {  // close_notify
                    st->fail_reason = TLS_FAIL_ALERT_CLOSE;
                    st->saw_close = 1; // authenticated stream end (see above)
                    st->phase = TLS_PH_DONE;
                    secure_zero(dec_pt, sizeof(dec_pt));
                    return TLS_STEP_DONE;
                }
                st->alert_desc = pt[1];
                st->fail_reason = TLS_FAIL_ALERT;
            } else {
                st->fail_reason = TLS_FAIL_PROTO;
            }
            secure_zero(dec_pt, sizeof(dec_pt));
            return TLS_STEP_ERR;
        }
        if (ctype == TLS_CT_APPDATA) {
            // Overflow discipline (review #3): NEVER `out_len + pl > cap`
            // (wraps past 4GB after enough app data → heap... stack-buffer
            // overwrite). Subtract instead; out_len <= out_cap is the
            // maintained invariant (every append path checks first).
            // Narrowing proof (round 4, #9): pl >= 0 by the pl<0 return
            // above; convert once, use unsigned below.
            uint32_t upl = (uint32_t)pl;
            if (st->out_len > st->out_cap ||
                upl > st->out_cap - st->out_len) {
                // Page too large for the caller buffer (distinct code, not
                // PROTO: the stream is healthy, the page just doesn't fit —
                // the UI must say "too large", never "certificate").
                st->fail_reason = TLS_FAIL_OVERFLOW;
                st->phase = TLS_PH_DONE;
                secure_zero(dec_pt, sizeof(dec_pt));
                return TLS_STEP_ERR;
            }
            memcpy(st->out + st->out_len, pt, upl);
            st->out_len += upl;
        } else {
            st->fail_reason = TLS_FAIL_PROTO;
            secure_zero(dec_pt, sizeof(dec_pt));
            return TLS_STEP_ERR;
        }
        st->rec_have = 0;
        secure_zero(dec_pt, sizeof(dec_pt));
        return TLS_STEP_AGAIN;
    }

    case TLS_PH_DONE:
        return TLS_STEP_DONE;
    }
    return TLS_STEP_ERR;
}

// Synchronous convenience wrapper (host tests / blocking I/O). Drives the state
// machine to completion. Blocking recv() callers never return 0, so the loop
// terminates at DONE/ERR.
static int g_last_fail_reason = TLS_FAIL_NONE;

int tls_last_fail_reason(void) {
    return g_last_fail_reason;
}

void tls_state_wipe(struct tls_state* st) {
    if (!st) return;
    secure_zero(st->priv, sizeof(st->priv));
    secure_zero(st->ch, sizeof(st->ch));
    secure_zero(st->sh_body, sizeof(st->sh_body));
    secure_zero(st->c_hs_key, sizeof(st->c_hs_key));
    secure_zero(st->c_hs_iv, sizeof(st->c_hs_iv));
    secure_zero(st->s_hs_key, sizeof(st->s_hs_key));
    secure_zero(st->s_hs_iv, sizeof(st->s_hs_iv));
    secure_zero(st->c_hs_secret, sizeof(st->c_hs_secret));
    secure_zero(st->hs_secret, sizeof(st->hs_secret));
    secure_zero(st->s_fin_key, sizeof(st->s_fin_key));
    secure_zero(st->ee_body, sizeof(st->ee_body));
    secure_zero(st->cert_body, sizeof(st->cert_body));
    secure_zero(st->cv_body, sizeof(st->cv_body));
    secure_zero(st->fin_body, sizeof(st->fin_body));
    secure_zero(st->c_ap_key, sizeof(st->c_ap_key));
    secure_zero(st->c_ap_iv, sizeof(st->c_ap_iv));
    secure_zero(st->s_ap_key, sizeof(st->s_ap_key));
    secure_zero(st->s_ap_iv, sizeof(st->s_ap_iv));
    secure_zero(st->c_fin_key, sizeof(st->c_fin_key));
    secure_zero(st->master, sizeof(st->master));
    secure_zero(st->res_master, sizeof(st->res_master));
    secure_zero(st->psk_early, sizeof(st->psk_early));
    secure_zero(st->h12_master, sizeof(st->h12_master));
    secure_zero(st->rec_buf, sizeof(st->rec_buf));
    secure_zero(st->hs_buf, sizeof(st->hs_buf));
    // Static scratch (single-connection contract): may hold plaintext,
    // flight data, or request bytes from the just-finished connection.
    secure_zero(dec_pt, sizeof(dec_pt));
    secure_zero(send_inner, sizeof(send_inner));
    secure_zero(send_ct, sizeof(send_ct));
    st->have_master = st->have_res = 0;
    st->offer_psk = st->psk_accepted = 0;
    st->c_ap_seq = st->s_ap_seq = st->c_seq = st->s_seq = 0;
}

int tls_client_run(const char* host, uint16_t port,
                   const uint8_t* request, uint32_t request_len,
                   uint8_t* out, uint32_t out_cap,
                   const struct tls_client_io* io) {
    struct tls_state st;
    tls_state_init(&st, host, port, request, request_len, out, out_cap);
#ifndef KERNEL
    // Host wall clock for the ticket-age gate (review #31). The kernel
    // passes ms since boot (tick_count * 10) instead (see tls_net.c).
    {
        time_t tt = time(0);
        if (tt > 0) tls_state_set_now_ms(&st, (uint64_t)tt * 1000u);
    }
#endif
    int r;
    do {
        r = tls_state_step(&st, io);
    } while (r == TLS_STEP_AGAIN);
    g_last_fail_reason = st.fail_reason;
    int out_len = (int)st.out_len;
    tls_state_wipe(&st); // stack state must not outlive the call
    if (r == TLS_STEP_DONE) return out_len;
    return -1;
}
