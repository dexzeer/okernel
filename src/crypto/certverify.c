#include "certverify.h"
#include "roots.h"
#include "rsa.h"
#include "ec.h"
#include "sha256.h"
#include "der.h"
#include <string.h>

// Walk the TLS 1.3 Certificate message:
//   certificate_request_context<0..2^8-1>  (1B len + data)
//   certificate_list<0..2^24-1>            (3B len + entries)
// entry = cert_data<1..2^24-1> (3B len + DER) + extensions<0..2^16-1> (2B len)

// Single extra trust slot (test/research hook — see certverify.h).
// Host-only storage: in KERNEL builds the slot doesn't exist at all.
#ifndef KERNEL
static uint8_t g_extra_trusted[32];
static int g_extra_trusted_set = 0;
static int g_extra_distrust_set = 0;
static x509_time g_extra_distrust;
#ifndef KERNEL
// Host tests may also install the mock root's full certificate so its own
// nameConstraints are enforced on the path (views point into the caller's
// DER buffer, which must outlive the test).
static x509_cert g_extra_anchor;
static int g_extra_anchor_set = 0;
#endif
#endif

static int nc_pair_ok(const x509_cert* issuer, const x509_cert* subject);

// ---- Serial blocklist (see certverify.h) ----
struct cert_block {
    uint8_t issuer_hash[32];
    uint8_t serial[TLS_BLOCKLIST_SERIAL_MAX];
    uint32_t serial_len; // 0 = free slot (DER INTEGERs are never empty)
};
static struct cert_block block_slots[TLS_BLOCKLIST_SLOTS];

int tls_blocklist_add(const uint8_t issuer_spki_hash[32],
                      const uint8_t* serial, uint32_t serial_len) {
    if (!issuer_spki_hash || !serial || serial_len == 0 ||
        serial_len > TLS_BLOCKLIST_SERIAL_MAX)
        return -1;
    for (int i = 0; i < TLS_BLOCKLIST_SLOTS; i++) {
        if (block_slots[i].serial_len != 0) continue;
        for (int j = 0; j < 32; j++)
            block_slots[i].issuer_hash[j] = issuer_spki_hash[j];
        for (uint32_t j = 0; j < serial_len; j++)
            block_slots[i].serial[j] = serial[j];
        block_slots[i].serial_len = serial_len;
        return 0;
    }
    return -1; // full
}

void tls_blocklist_clear(void) {
    for (uint32_t i = 0; i < sizeof(block_slots); i++)
        ((uint8_t*)block_slots)[i] = 0;
}

uint32_t tls_blocklist_export(uint8_t* out, uint32_t cap) {
    uint32_t n = 0;
    for (int i = 0; i < TLS_BLOCKLIST_SLOTS; i++)
        if (block_slots[i].serial_len != 0) n++;
    uint32_t need = 8;
    for (int i = 0; i < TLS_BLOCKLIST_SLOTS; i++)
        if (block_slots[i].serial_len != 0)
            need += 32 + 1 + block_slots[i].serial_len;
    if (!out || cap < need) return 0;
    out[0] = 'O'; out[1] = 'K'; out[2] = 'R'; out[3] = 'V'; out[4] = 'K';
    out[5] = '1'; out[6] = 1; out[7] = (uint8_t)n;
    uint32_t p = 8;
    for (int i = 0; i < TLS_BLOCKLIST_SLOTS; i++) {
        if (block_slots[i].serial_len == 0) continue;
        for (int j = 0; j < 32; j++) out[p++] = block_slots[i].issuer_hash[j];
        out[p++] = (uint8_t)block_slots[i].serial_len;
        for (uint32_t j = 0; j < block_slots[i].serial_len; j++)
            out[p++] = block_slots[i].serial[j];
    }
    return p;
}

int tls_blocklist_import(const uint8_t* in, uint32_t len) {
    if (!in || len < 8) return -1;
    if (in[0] != 'O' || in[1] != 'K' || in[2] != 'R' || in[3] != 'V' ||
        in[4] != 'K' || in[5] != '1' || in[6] != 1)
        return -1;
    uint32_t n = in[7];
    if (n > TLS_BLOCKLIST_SLOTS) return -1;
    // Exact-length + per-entry bounds BEFORE touching the store (no
    // partial import on malformed input).
    uint32_t p = 8;
    for (uint32_t i = 0; i < n; i++) {
        if (p + 33 > len) return -1;
        uint32_t sl = in[p + 32];
        if (sl == 0 || sl > TLS_BLOCKLIST_SERIAL_MAX) return -1;
        if (p + 33 + sl > len) return -1;
        p += 33 + sl;
    }
    if (p != len) return -1;
    tls_blocklist_clear();
    p = 8;
    for (uint32_t i = 0; i < n; i++) {
        for (int j = 0; j < 32; j++) block_slots[i].issuer_hash[j] = in[p++];
        uint32_t sl = in[p++];
        for (uint32_t j = 0; j < sl; j++) block_slots[i].serial[j] = in[p++];
        block_slots[i].serial_len = sl;
    }
    return 0;
}

// Numeric DER-INTEGER equality (leading zeros ignored). Mirrors ocsp.c's
// int_eq; kept local to avoid cross-module coupling for 10 lines.
static int serial_eq_num(const uint8_t* a, uint32_t al,
                         const uint8_t* b, uint32_t bl) {
    while (al > 0 && a[0] == 0) { a++; al--; }
    while (bl > 0 && b[0] == 0) { b++; bl--; }
    if (al != bl) return 0;
    if (al == 0) return 0; // empty INTEGER matches nothing (not even empty)
    for (uint32_t i = 0; i < al; i++)
        if (a[i] != b[i]) return 0;
    return 1;
}

// 1 if any in-flight issuer/subject pair hits the blocklist (leaf and
// intermediates with in-flight issuers; roots are unpinned, not listed).
static int cert_revoked(const x509_cert* certs, int ncerts) {
    for (int i = 0; i + 1 < ncerts; i++) {
        uint8_t ihash[32];
        sha256(certs[i+1].spki.p, certs[i+1].spki.len, ihash);
        for (int s = 0; s < TLS_BLOCKLIST_SLOTS; s++) {
            if (block_slots[s].serial_len == 0) continue;
            uint8_t diff = 0;
            for (int j = 0; j < 32; j++)
                diff |= ihash[j] ^ block_slots[s].issuer_hash[j];
            if (diff != 0) continue;
            if (serial_eq_num(certs[i].serial.p, certs[i].serial.len,
                              block_slots[s].serial,
                              block_slots[s].serial_len))
                return 1;
        }
    }
    return 0;
}

// Root whose key `cert` carries: its store index, ROOT_EXTRA for the
// host-test trust slot, or -1.
#define ROOT_EXTRA (-2)
static int spki_root_index(const x509_cert* cert) {
    uint8_t hash[32];
    sha256(cert->spki.p, cert->spki.len, hash);
    for (int i = 0; i < x509_root_count; i++) {
        const uint8_t* rh = x509_roots[i].spki_hash;
        uint8_t diff = 0;
        for (int j = 0; j < 32; j++) diff |= hash[j] ^ rh[j];
        if (diff == 0) return i;
    }
#ifndef KERNEL
    if (g_extra_trusted_set) {
        uint8_t diff = 0;
        for (int j = 0; j < 32; j++) diff |= hash[j] ^ g_extra_trusted[j];
        if (diff == 0) return ROOT_EXTRA;
    }
#endif
    return -1;
}

// Mozilla's partial distrust (roots.h): a chain anchored at root `idx`
// is refused when the leaf was issued after the root's distrust date.
// Several store entries can share a key (re-issued root certificates):
// the key is distrusted if ANY entry carrying it is.
static int root_distrusts(int idx, const x509_cert* leaf) {
#ifndef KERNEL
    if (idx == ROOT_EXTRA)
        return g_extra_distrust_set &&
               x509_time_cmp(&leaf->not_before, &g_extra_distrust) > 0;
#endif
    if (idx < 0) return 0;
    for (int i = 0; i < x509_root_count; i++) {
        const x509_root* r = &x509_roots[i];
        if (!r->has_distrust_after) continue;
        if (i != idx && memcmp(r->spki_hash, x509_roots[idx].spki_hash, 32) != 0)
            continue;
        if (x509_time_cmp(&leaf->not_before, &r->distrust_after) > 0) return 1;
    }
    return 0;
}

#ifndef KERNEL
void cert_verify_trust_extra(const uint8_t* spki, uint32_t spki_len) {
    g_extra_distrust_set = 0;
    g_extra_anchor_set = 0;
    if (!spki) { g_extra_trusted_set = 0; return; }
    sha256(spki, spki_len, g_extra_trusted);
    g_extra_trusted_set = 1;
}

void cert_verify_trust_extra_distrust(const x509_time* after) {
    g_extra_distrust_set = after != 0;
    if (after) g_extra_distrust = *after;
}

// Bind the extra trust slot's own certificate (its nameConstraints become
// part of the path). The DER must stay alive for as long as it is set.
void cert_verify_trust_extra_anchor(const uint8_t* der, uint32_t len) {
    if (!der || len == 0 || x509_parse(der, len, &g_extra_anchor) != 0) {
        g_extra_anchor_set = 0;
        return;
    }
    g_extra_anchor_set = 1;
}
#endif

// Explicit-argument signature verification (shared by the chain walk and
// the OCSP module): verify `sig` over `tbs` with `issuer`'s key under the
// given signature algorithm (chain signatures AND OCSP response
// signatures both use PKCS#1 v1.5 for RSA — never PSS outside CV).
// Signatures that already verified are remembered (SHA-256 of algorithm, issuer SPKI, signed bytes and signature): a page
// opens a handful of connections to the same few hosts, and every handshake would otherwise redo the same leaf and
// intermediate signature checks (an ECDSA P-384 verify is ~26M cycles; the whole handshake ~350M on a 1 GHz-class core).
// Only SUCCESS is cached and only a full digest match hits, so a changed byte anywhere is verified from scratch. The
// per-handshake proofs (CertificateVerify over the transcript, OCSP) never repeat their input, so they are not helped
// and not weakened. The cache is plain memory the kernel owns; nothing outside the process can fill it.
#define SIG_MEMO_N 48
static uint8_t sig_memo[SIG_MEMO_N][32];
static int sig_memo_used, sig_memo_next;

static void sig_memo_digest(uint8_t out[32], int sig_alg, const x509_cert* issuer,
                            const uint8_t* tbs, uint32_t tbs_len, const uint8_t* sig, uint32_t sig_len) {
    sha256_ctx c;
    // The 16-bit algorithm goes in WHOLE: a one-byte key made 0x0403/0x0503
    // (and 0x0401/0x0501) collide, so a cache hit could stand in for a
    // certificate whose outer signatureAlgorithm differed from the one that
    // was actually verified — and skip the raw verifier's per-algorithm
    // checks on the way.
    uint8_t head[10] = { (uint8_t)(sig_alg >> 8), (uint8_t)sig_alg,
                        (uint8_t)(issuer->spki.len >> 8), (uint8_t)issuer->spki.len,
                        (uint8_t)(tbs_len >> 16), (uint8_t)(tbs_len >> 8), (uint8_t)tbs_len,
                        (uint8_t)(sig_len >> 16), (uint8_t)(sig_len >> 8), (uint8_t)sig_len };
    sha256_init(&c);
    sha256_update(&c, head, sizeof head);
    sha256_update(&c, issuer->spki.p, issuer->spki.len);
    sha256_update(&c, tbs, tbs_len);
    sha256_update(&c, sig, sig_len);
    sha256_final(&c, out);
}

static int cert_sig_verify_raw(int sig_alg, const x509_cert* issuer,
                               const uint8_t* tbs, uint32_t tbs_len,
                               const uint8_t* sig, uint32_t sig_len);

int cert_sig_verify(int sig_alg, const x509_cert* issuer,
                    const uint8_t* tbs, uint32_t tbs_len,
                    const uint8_t* sig, uint32_t sig_len) {
    uint8_t d[32];
    if (!issuer->spki.p || issuer->spki.len == 0 || issuer->spki.len > 0xFFFF)
        return cert_sig_verify_raw(sig_alg, issuer, tbs, tbs_len, sig, sig_len);
    sig_memo_digest(d, sig_alg, issuer, tbs, tbs_len, sig, sig_len);
    for (int i = 0; i < sig_memo_used; i++)
        if (memcmp(sig_memo[i], d, 32) == 0) return 0;
    int r = cert_sig_verify_raw(sig_alg, issuer, tbs, tbs_len, sig, sig_len);
    if (r == 0) {
        memcpy(sig_memo[sig_memo_next], d, 32);
        sig_memo_next = (sig_memo_next + 1) % SIG_MEMO_N;
        if (sig_memo_used < SIG_MEMO_N) sig_memo_used++;
    }
    return r;
}

static int cert_sig_verify_raw(int sig_alg, const x509_cert* issuer,
                               const uint8_t* tbs, uint32_t tbs_len,
                               const uint8_t* sig, uint32_t sig_len) {
    if (sig_alg == X509_SIG_RSA_SHA256 || sig_alg == X509_SIG_RSA_SHA384 ||
        sig_alg == X509_SIG_RSA_SHA512) {
        rsa_pub k;
        if (rsa_pub_from_x509(issuer, &k) != 0) return -1;
        return rsa_verify_pkcs1(&k, sig_alg, tbs, tbs_len, sig, sig_len);
    }
    if (sig_alg == X509_SIG_ECDSA_SHA256 || sig_alg == X509_SIG_ECDSA_SHA384) {
        if (issuer->key_type != X509_KEY_EC_P256 &&
            issuer->key_type != X509_KEY_EC_P384) return -1;
        return ec_verify(sig_alg, issuer->ec_point, issuer->ec_point_len,
                         tbs, tbs_len, sig, sig_len);
    }
    return -1;
}

static int verify_sig(const x509_cert* cert, const x509_cert* issuer) {
    return cert_sig_verify(cert->sig_alg, issuer, cert->tbs.p, cert->tbs.len,
                           cert->signature.p, cert->signature.len);
}

// Name-bound anchor (see roots.h): is `cert` issued by a trusted root?
// Root and issuer names must match byte-exactly, key identifiers must
// agree when both are present, the root key must meet the strength floor
// and the signature must verify under it. The root certificate's own
// fields (validity, CA flags, KU) are NOT re-checked: a store root is a
// trust anchor (RFC 5280 6.1.1 d — name + key), and the store holds only
// roots Mozilla trusts for TLS server auth. Several roots may share a name
// (re-keyed roots): every candidate is tried. Returns the root's store
// index, or -1.
static int root_issued(const x509_cert* cert) {
    static x509_cert root;   // static: x509_cert is large (kernel stacks)
    for (int i = 0; i < x509_root_count; i++) {
        const x509_root* r = &x509_roots[i];
        if (!r->subject || r->subject_len != cert->issuer.len ||
            memcmp(r->subject, cert->issuer.p, r->subject_len) != 0)
            continue;
        if (cert->has_aki && r->ski &&
            (cert->aki_len != r->ski_len || memcmp(cert->aki, r->ski, cert->aki_len) != 0))
            continue;
        // Trust anchor = name + key (RFC 5280 6.1.1 d): only the key is
        // parsed; the root's own certificate is not re-validated.
        if (x509_parse_spki(r->spki, r->spki_len, &root) != 0) continue;
        if (root.key_type == X509_KEY_RSA && root.rsa_n_len < 256) continue;
        if (verify_sig(cert, &root) == 0) return i;
    }
    return -1;
}

static int nc_pair_ok(const x509_cert* issuer, const x509_cert* subject);

// Trust-anchor name constraints (review: RFC 5280 6.1.1 — the anchor's own
// nameConstraints are part of the path). The store keeps each root's full
// DER, so parse it once per ACCEPTED chain and apply its subtrees to every
// certificate below it. A root whose DER does not parse is treated as
// unconstrained, which is the behaviour this check replaced.
static int anchor_nc_ok(const x509_cert* anchor, const x509_cert* certs, int n) {
    if (!anchor || !anchor->has_nc) return 0;
    for (int j = 0; j < n && j < CERTVERIFY_MAX_CERTS; j++)
        if (nc_pair_ok(anchor, &certs[j]) != 0) return -1;
    return 0;
}

// The store keeps each root's full DER, so re-parse the anchor for its
// constraints once per ACCEPTED chain (never per candidate).
static int anchor_nc_store(int idx, const x509_cert* certs, int n) {
    static x509_cert anchor;   // static: x509_cert is large (kernel stacks)
#ifndef KERNEL
    if (idx == ROOT_EXTRA)
        return g_extra_anchor_set ? anchor_nc_ok(&g_extra_anchor, certs, n) : 0;
#endif
    if (idx < 0 || idx >= x509_root_count) return 0;
    const x509_root* r = &x509_roots[idx];
    if (!r->cert || r->cert_len == 0) return 0;
    if (x509_parse(r->cert, r->cert_len, &anchor) != 0) return 0;
    return anchor_nc_ok(&anchor, certs, n);
}

int cert_verify(const uint8_t* msg_body, uint32_t msg_len, const char* hostname) {
    // ---- walk the certificate_list into views ----
    if (msg_len < 4) return CV_ERR_NO_CERT;
    uint32_t ctx_len = msg_body[0];
    if (1 + ctx_len + 3 > msg_len) return CV_ERR_PARSE;
    uint32_t p = 1 + ctx_len;
    uint32_t list_len = ((uint32_t)msg_body[p] << 16) |
                        ((uint32_t)msg_body[p+1] << 8) | msg_body[p+2];
    p += 3;
    // Exact framing (review #23, same discipline as tls_parse_certificate).
    if (msg_len - p != list_len) return CV_ERR_PARSE;

    x509_cert certs[CERTVERIFY_MAX_CERTS];
    int ncerts = 0;
    uint32_t e = 0;
    while (e < list_len) {
        if (p + e + 3 > msg_len) return CV_ERR_PARSE;
        uint32_t entry_len = ((uint32_t)msg_body[p+e] << 16) |
                             ((uint32_t)msg_body[p+e+1] << 8) | msg_body[p+e+2];
        e += 3;
        if (entry_len == 0 || p + e + entry_len > msg_len) return CV_ERR_PARSE;
        if (ncerts >= CERTVERIFY_MAX_CERTS) return CV_ERR_CHAIN;  // absurdly deep
        if (x509_parse(msg_body + p + e, entry_len, &certs[ncerts]) != 0)
            return CV_ERR_PARSE;
        ncerts++;
        e += entry_len;
        // per-entry extensions (unused by us)
        if (p + e + 2 > msg_len) return CV_ERR_PARSE;
        uint32_t ext_len = ((uint32_t)msg_body[p+e] << 8) | msg_body[p+e+1];
        e += 2 + ext_len;
        if (e > list_len) return CV_ERR_PARSE;
    }
    if (ncerts == 0) return CV_ERR_NO_CERT;

    // Fail closed without a time source (review 2026-09-10 #2): the
    // build-date placeholder is not a clock. Which code? EXPIRED reads
    // odd ("not expired, just unknown") but it is the fail-closed,
    // no-fallback bucket the caller maps to TLS_FAIL_CERT — and a
    // clockless machine must never render HTTPS as trustworthy.
    if (!x509_time_known()) return CV_ERR_EXPIRED;

    // ---- validity window: the leaf now, each issuer as the walk uses it
    // (an unused extra certificate past the anchor — e.g. an expired
    // cross-signature some servers still append — must not fail the path)
    const x509_time* now = x509_get_now();
    if (x509_time_cmp(now, &certs[0].not_before) < 0) return CV_ERR_NOT_YET;
    if (x509_time_cmp(now, &certs[0].not_after) > 0) return CV_ERR_EXPIRED;

    // ---- hostname (do it first: cheapest rejection) ----
    if (x509_hostname_match(&certs[0], hostname) != 0) return CV_ERR_HOSTNAME;

    // ---- key strength floor (review 2026-09-10 #10): 1024-bit RSA went
    // away a decade ago. Enforce >= 2048 bits (256B modulus) on the leaf
    // here, on every issuer in the walk below. EC P-256/P-384 are fine as
    // parsed (no smaller curves exist in the parser).
    if (certs[0].key_type == X509_KEY_RSA && certs[0].rsa_n_len < 256)
        return CV_ERR_KEYUSE;

    // ---- chain walk ----
    // leaf = certs[0]; each certs[i] is verified with certs[i+1]'s key until
    // either certs[i] is issued by a store root (name-bound anchor, see
    // root_issued: the server need not send the root) or a chain cert's
    // SPKI matches a root key (in-flight anchor; cross-signed roots work
    // naturally: the cross-cert carries the root's KEY). Certificates past
    // the anchor are ignored. ORDER-DEPENDENT by design (cryptoholes #4):
    // no alternate-issuer search — the flight must arrive leaf-first per
    // RFC 8446 §4.4.2 (every compliant server does). Reordering a valid
    // chain fails CLOSED (availability, never auth bypass: we never accept
    // on a partial walk).
    // ---- key usage / EKU on the leaf (review 2026-09-10 #6) ----
    // A clientAuth/codeSigning-only leaf must not terminate a TLS-server
    // chain even if perfectly chained. Absent extensions constrain nothing
    // (legacy certs); present ones are enforced.
    if (certs[0].has_key_usage && !(certs[0].ku[0] & 0x80))
        return CV_ERR_KEYUSE; // digitalSignature (bit 0) required
    if (certs[0].has_eku && !certs[0].eku_server_auth)
        return CV_ERR_KEYUSE; // EKU present without serverAuth

    if (spki_root_index(&certs[0]) != -1) {
        // Pinned/self-rooted leaf (cryptoholes #5 — trust model note):
        // our "roots" are SPKI pins, not CA names. Hostname, validity,
        // key-strength, and KU/EKU were all enforced above; what remains
        // unprovable from the chain alone is KEY POSSESSION (normally
        // established by the TLS CertificateVerify before this runs —
        // cert_verify MUST only be called post-CV, documented contract).
        // Defense in depth: the pinned leaf must ALSO verify as
        // self-signed. A forged leaf carrying a root's PUBLIC key (minted
        // without the root private key) fails here even if CV were ever
        // skipped — only the true root cert (or a root-key-signed leaf,
        // same key) passes. Cross-signed intermediates anchor through
        // the walk below, not here.
        if (verify_sig(&certs[0], &certs[0]) != 0) return CV_ERR_CHAIN;
        if (root_distrusts(spki_root_index(&certs[0]), &certs[0])) return CV_ERR_ROOT;
        // Local revocations apply to pinned leaves too.
        if (cert_revoked(certs, ncerts)) return CV_ERR_REVOKED;
        return CV_OK;
    }

    for (int i = 0; i < ncerts; i++) {
        // Anchored through the root store? certs[i] issued by a trusted
        // root (the usual case: the server did not send the root).
        int ri = root_issued(&certs[i]);
        if (ri >= 0) {
            if (root_distrusts(ri, &certs[0])) return CV_ERR_ROOT;
            for (int a = 1; a <= i; a++)
                for (int b = 0; b < a; b++)
                    if (nc_pair_ok(&certs[a], &certs[b]) != 0) return CV_ERR_CAFLAGS;
            // ... and the anchor's own constraints (it is not in the flight).
            if (anchor_nc_store(ri, certs, i + 1) != 0) return CV_ERR_CAFLAGS;
            if (cert_revoked(certs, ncerts)) return CV_ERR_REVOKED;
            return CV_OK;
        }
        if (i + 1 >= ncerts) break;
        const x509_cert* subject = &certs[i];
        const x509_cert* issuer = &certs[i + 1];
        if (x509_time_cmp(now, &issuer->not_before) < 0) return CV_ERR_NOT_YET;
        if (x509_time_cmp(now, &issuer->not_after) > 0) return CV_ERR_EXPIRED;

        // issuer/subject names must match byte-exactly (same DER encoding)
        if (subject->issuer.len != issuer->subject.len ||
            memcmp(subject->issuer.p, issuer->subject.p, issuer->subject.len) != 0)
            return CV_ERR_CHAIN;

        // issuer must be a CA and respect its path length constraint
        if (!issuer->is_ca) return CV_ERR_CAFLAGS;
        if (issuer->path_len >= 0 && (i) > issuer->path_len)
            return CV_ERR_CAFLAGS;
        // issuer key strength (review #10, same floor as the leaf above)
        if (issuer->key_type == X509_KEY_RSA && issuer->rsa_n_len < 256)
            return CV_ERR_KEYUSE;
        // AKI/SKI key binding (review #10): when the subject carries an
        // AuthorityKeyIdentifier AND the issuer carries a
        // SubjectKeyIdentifier, they MUST be equal — the chain is bound by
        // key, not just by name (kills sibling-key substitution: same
        // subject name, different key). Either side absent constrains
        // nothing (legacy certs predate the extensions).
        if (subject->has_aki && issuer->has_ski) {
            if (subject->aki_len != issuer->ski_len ||
                memcmp(subject->aki, issuer->ski,
                       subject->aki_len) != 0)
                return CV_ERR_CHAIN;
        }
        // issuer key usage / EKU (review #6): a CA that may not sign
        // certs (no keyCertSign) or not for serverAuth (EKU without it)
        // cannot issue this path. Absent = unconstrained.
        if (issuer->has_key_usage && !(issuer->ku[0] & 0x04))
            return CV_ERR_KEYUSE; // keyCertSign (bit 5) required
        if (issuer->has_eku && !issuer->eku_server_auth)
            return CV_ERR_KEYUSE;
        // pathLenConstraint = max # of intermediate CA certs that may follow
        // it on the path to the leaf. certs[i+1] issues certs[i]; the CA
        // certs strictly between issuer and leaf number i (indices 1..i).

        if (verify_sig(subject, issuer) != 0) return CV_ERR_CHAIN;

        // anchored? Name constraints apply before accepting (below).
        int ai = spki_root_index(issuer);
        if (ai != -1) {
            if (root_distrusts(ai, &certs[0])) return CV_ERR_ROOT;
            // issuer is certs[i+1]: its constraints (and every CA above
            // the leaf up to it — enforced pairwise as the walk descended
            // is NOT how RFC does it; constraints accumulate from ALL CAs
            // above each subject) — so check every issuer/subject pair
            // with the subject below the issuer now that the anchor holds.
            for (int a = 1; a <= i + 1; a++) {
                for (int b = 0; b < a; b++) {
                    if (nc_pair_ok(&certs[a], &certs[b]) != 0)
                        return CV_ERR_CAFLAGS;
                }
            }
            // The store root carrying this key may itself be constrained;
            // its certificate is not the in-flight cross-signed copy, so
            // apply its subtrees to the whole path below it too.
            if (anchor_nc_store(ai, certs, i + 1) != 0) return CV_ERR_CAFLAGS;
            // Local revocations are the last gate before accepting.
            if (cert_revoked(certs, ncerts)) return CV_ERR_REVOKED;
            return CV_OK;
        }
    }
    return CV_ERR_ROOT;
}

// ---- NameConstraints enforcement (P2 review round) ----
// Per name TYPE, gated on the issuer constraining that type: every
// subject name of a constrained type must match >= 1 permitted entry
// (when any exist) and no excluded entry. Unconstrained types and
// absent extensions pass silently. Only SAN dNSName/iPAddress names are
// examined (the parser admits only DNS/IPv4 names into the model — any
// other constrained name form fails the parse first, so there is nothing
// left unenforced here); CN is not a SAN and is ignored.
static int ci_byte(uint8_t c) {
    if (c >= 'A' && c <= 'Z') c += 32;
    return c;
}

// DNS constraint match (RFC 5280 §4.2.1.10): "example.com" matches the
// name itself and every subdomain (subject equal, or ending with "." +
// constraint); the leading-dot form ".example.com" matches subdomains
// only (subject ends with the constraint, dot included). Empty constraint
// matches nothing. (The leading-dot form used to fall into the first
// rule and never match anything — an EXCLUDED ".evil.com" subtree was
// silently not enforced.)
static int dns_constrained_match(const uint8_t* sub, uint32_t sl,
                                 const uint8_t* con, uint32_t cl) {
    if (cl == 0 || sl < cl) return 0;
    for (uint32_t i = 0; i < cl; i++)
        if (ci_byte(sub[sl - cl + i]) != ci_byte(con[i])) return 0;
    if (con[0] == '.') return sl > cl;
    if (sl == cl) return 1;
    return sub[sl - cl - 1] == '.';
}

static int nc_pair_ok(const x509_cert* issuer, const x509_cert* subject) {
    if (!issuer->has_nc) return 0;
    // DNS SANs.
    for (int s = 0; s < subject->san_count; s++) {
        const uint8_t* nm = subject->san[s].p;
        uint32_t nl = subject->san[s].len;
        if (issuer->n_exclude_dns > 0 || issuer->n_permit_dns > 0) {
            int permitted = (issuer->n_permit_dns == 0);
            for (int k = 0; k < issuer->n_permit_dns; k++)
                if (dns_constrained_match(nm, nl, issuer->permit_dns[k].p,
                                          issuer->permit_dns[k].len)) {
                    permitted = 1;
                    break;
                }
            if (!permitted) return -1;
            for (int k = 0; k < issuer->n_exclude_dns; k++)
                if (dns_constrained_match(nm, nl, issuer->exclude_dns[k].p,
                                          issuer->exclude_dns[k].len))
                    return -1;
        }
    }
    // IP SANs.
    for (int s = 0; s < subject->ip_san_count; s++) {
        const uint8_t* ip = subject->ip_san[s];
        if (issuer->n_exclude_ip > 0 || issuer->n_permit_ip > 0) {
            int permitted = (issuer->n_permit_ip == 0);
            for (int k = 0; k < issuer->n_permit_ip; k++) {
                int m = 1;
                for (int b = 0; b < 4; b++)
                    if ((ip[b] & issuer->permit_ip[k].mask[b]) !=
                        issuer->permit_ip[k].addr[b]) { m = 0; break; }
                if (m) { permitted = 1; break; }
            }
            if (!permitted) return -1;
            for (int k = 0; k < issuer->n_exclude_ip; k++) {
                int m = 1;
                for (int b = 0; b < 4; b++)
                    if ((ip[b] & issuer->exclude_ip[k].mask[b]) !=
                        issuer->exclude_ip[k].addr[b]) { m = 0; break; }
                if (m) return -1;
            }
        }
    }
    return 0;
}

int cert_leaf(const uint8_t* msg_body, uint32_t msg_len, x509_cert* leaf) {
    if (msg_len < 7) return -1;
    uint32_t ctx_len = msg_body[0];
    uint32_t p = 1 + ctx_len;
    if (p + 3 > msg_len) return -1;
    uint32_t list_len = ((uint32_t)msg_body[p] << 16) |
                        ((uint32_t)msg_body[p+1] << 8) | msg_body[p+2];
    p += 3;                                  // skip certificate_list length
    if (list_len == 0 || msg_len - p != list_len) return -1;
    uint32_t entry_len = ((uint32_t)msg_body[p] << 16) |
                         ((uint32_t)msg_body[p+1] << 8) | msg_body[p+2];
    p += 3;
    if (entry_len == 0 || msg_len - p < entry_len) return -1;
    return x509_parse(msg_body + p, entry_len, leaf);
}

// Step one CertificateEntry (cert DER + extensions), exact bounds. *p is
// the entry start (at the 3-byte cert length); on success *p moves past
// the whole entry. Returns 0/-1.
static int cert_entry_step(const uint8_t* msg, uint32_t msg_len, uint32_t* p) {
    if (*p + 3 > msg_len) return -1;
    uint32_t entry_len = ((uint32_t)msg[*p] << 16) |
                         ((uint32_t)msg[*p+1] << 8) | msg[*p+2];
    *p += 3;
    if (entry_len == 0 || *p + entry_len > msg_len) return -1;
    *p += entry_len;
    if (*p + 2 > msg_len) return -1;
    uint32_t ext_len = ((uint32_t)msg[*p] << 8) | msg[*p+1];
    *p += 2;
    if (*p + ext_len > msg_len) return -1;
    *p += ext_len;
    return 0;
}

int cert_issuer(const uint8_t* msg_body, uint32_t msg_len, x509_cert* issuer) {
    if (msg_len < 7) return -1;
    uint32_t ctx_len = msg_body[0];
    uint32_t p = 1 + ctx_len;
    if (p + 3 > msg_len) return -1;
    uint32_t list_start = p + 3;
    // Skip entry 0 (leaf), parse entry 1 (direct issuer).
    uint32_t q = list_start;
    if (cert_entry_step(msg_body, msg_len, &q) != 0) return -1;
    if (q + 3 > msg_len) return -1;
    uint32_t entry_len = ((uint32_t)msg_body[q] << 16) |
                         ((uint32_t)msg_body[q+1] << 8) | msg_body[q+2];
    q += 3;
    if (entry_len == 0 || q + entry_len > msg_len) return -1;
    return x509_parse(msg_body + q, entry_len, issuer);
}

const char* cert_verify_strerror(int code) {
    switch (code) {
    case CV_OK:            return "ok";
    case CV_ERR_PARSE:     return "malformed certificate";
    case CV_ERR_CHAIN:     return "signature/chain failure";
    case CV_ERR_ROOT:      return "no trusted root";
    case CV_ERR_EXPIRED:   return "certificate expired";
    case CV_ERR_NOT_YET:   return "certificate not yet valid";
    case CV_ERR_HOSTNAME:  return "hostname mismatch";
    case CV_ERR_CAFLAGS:   return "CA flag/constraint violation";
    case CV_ERR_NO_CERT:   return "empty certificate flight";
    case CV_ERR_KEYUSE:    return "key usage or strength violation";
    case CV_ERR_PINCHANGED: return "server key changed since first visit";
    case CV_ERR_OCSP:      return "OCSP staple invalid/stale/revoked";
    case CV_ERR_REVOKED:   return "serial on local blocklist";
    case CV_ERR_PRELOAD:   return "preloaded pin mismatch (possible MITM)";
    default:               return "unknown";
    }
}
