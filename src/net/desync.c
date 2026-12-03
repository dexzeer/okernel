// The desync engine; see desync.h. Pure and freestanding: no kernel services,
// so tests/test_desync.c builds this file as-is on the host.
//
// Modeled on the zapret recipes that actually beat Russia's TSPU: a decoy
// ClientHello (benign SNI) repeated a few times with a bad sequence number,
// then the real ClientHello split at byte 1 and mid-SLD and sent out of order.
// Plain split alone does not fool a stateful DPI.
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "desync.h"
#include "ds_pattern.h"

#define DS_MAX_POS      4
#define DS_MAX_REPEATS  16
#define DS_POS_MIDSLD   0xFFFE   // split at the middle of the second-level domain

static struct {
    uint8_t enabled;
    uint8_t methods;
    uint8_t pos_kind;
    uint8_t fooling;
    uint8_t fake_ttl;
    uint8_t fake_len;
    uint8_t repeats;
    uint16_t pos, pos2;
    uint16_t seqovl;                 // decoy bytes overlapping before the split
    uint16_t pos_list[DS_MAX_POS];
    uint8_t npos;
    char fake_sni[40];
} cfg;

static int inited;
static int pending_enabled = -1;     // a pre-init `nodesync` must survive ds_init

// Decoy ClientHello cache (rebuilt when the decoy SNI changes).
static uint8_t fake_buf[512];
static uint32_t fake_len_cached;
static int fake_valid;
static int ovl_valid;               // padded seqovl decoy cache (see ds_fake_pad)

// The profile that actually beats TSPU on this line, copied from the zapret
// config that works here (general (ALT11).bat, list-google rule):
//
//   --dpi-desync=fake,multisplit --dpi-desync-split-pos=1
//   --dpi-desync-split-seqovl=681 --dpi-desync-repeats=8
//   --dpi-desync-fooling=ts
//   --dpi-desync-split-seqovl-pattern=<ch www.google.com>
//   --dpi-desync-fake-tls=<same ch>
//
// So: 8 decoy ClientHellos first, then one real byte at seq S, then the rest
// sent from seq S+1-681 with 681 decoy bytes in front. A correct server trims
// the prefix (already-received sequence space) and reassembles the real
// ClientHello; a DPI that reassembles by sequence parses the decoy record and
// latches SNI=www.google.com for the flow.
//
// zapret drops the decoys with a bad TCP timestamp. This kernel's SYN does not
// negotiate timestamps, so a TSopt decoy would be *accepted* by the server and
// corrupt the stream. We use badsum plus a short decoy TTL instead: the DPI is
// close to the client and still parses the decoy SNI, but the packet expires
// before reaching the real server. TTL matters in practice - a NAT on the path
// recomputes TCP checksums and makes badsum-only decoys valid again.
static void parse_pos_list(char* val);

static void apply_tspu(void) {
    cfg.enabled = 1;
    cfg.methods = DS_M_SPLIT | DS_M_SEQOVL | DS_M_FAKE;
    cfg.fooling = DS_F_BADSUM;
    cfg.repeats = 8;
    cfg.fake_ttl = 5;                 // verified on the censored line via ICS/NAT
    cfg.fake_len = 0;
    cfg.pos = 1;
    cfg.pos2 = 0;
    cfg.seqovl = 681;
    cfg.pos_kind = DS_POS_FIXED;
    cfg.npos = 0;
    strcpy(cfg.fake_sni, "www.google.com");
    fake_valid = 0;
    ovl_valid = 0;
}

static void cfg_defaults(void) {
    cfg.enabled = 1;                 // always on; the escape hatch is `bw desync off`
    cfg.pos_kind = DS_POS_SNI;
    cfg.pos = 1;
    cfg.npos = 0;
    memset(cfg.pos_list, 0, sizeof cfg.pos_list);
    apply_tspu();                    // boot straight into the working profile
}

void ds_init(void) {
    cfg_defaults();
    if (pending_enabled >= 0) cfg.enabled = (uint8_t)pending_enabled;
    inited = 1;
}

int ds_enabled(void) { return cfg.enabled; }
void ds_set_enabled(int on) {
    cfg.enabled = on ? 1 : 0;
    if (!inited) pending_enabled = on ? 1 : 0;   // the boot cmdline runs before net_init
}

// ---- tiny string builder ------------------------------------------------------
typedef struct { char* p; char* e; } sb;
static void sb_init(sb* s, char* buf, int cap) { s->p = buf; s->e = buf + cap - 1; *s->p = 0; }
static void sb_raw(sb* s, const char* t) { while (*t && s->p < s->e) *s->p++ = *t++; *s->p = 0; }
static void sb_ch(sb* s, char c) { if (s->p < s->e) *s->p++ = c; *s->p = 0; }
static void sb_u(sb* s, uint32_t v) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) sb_ch(s, t[--n]);
}

static int tok_eq(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == 0 && *b == 0;
}

static int parse_u32(const char* s, uint32_t* out) {
    if (!s || !*s) return 0;
    uint32_t v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 0;
        v = v * 10 + (uint32_t)(*s - '0');
        if (v > 65535) return 0;
    }
    *out = v;
    return 1;
}

static void parse_pos_list(char* val) {
    cfg.npos = 0;
    cfg.pos_kind = DS_POS_FIXED;
    while (*val && cfg.npos < DS_MAX_POS) {
        char* c = val;
        while (*c && *c != ',') c++;
        char save = *c; *c = 0;
        if (tok_eq(val, "midsld")) cfg.pos_list[cfg.npos++] = DS_POS_MIDSLD;
        else { uint32_t v; if (parse_u32(val, &v)) cfg.pos_list[cfg.npos++] = (uint16_t)v; }
        if (!save) break;
        val = c + 1;
    }
}

int ds_configure(const char* spec) {
    if (!spec) return -1;
    if (tok_eq(spec, "on"))  { cfg_defaults(); cfg.enabled = 1; return 0; }
    if (tok_eq(spec, "off")) { cfg.enabled = 0; return 0; }
    if (tok_eq(spec, "tspu")) {          // the recipe that beats TSPU on this line
        apply_tspu();
        return 0;
    }
    if (tok_eq(spec, "split")) {         // the safe profile
        cfg.methods = DS_M_SPLIT;
        cfg.pos_kind = DS_POS_SNI;
        cfg.npos = 0;
        return 0;
    }
    if (tok_eq(spec, "seqovl")) {        // multisplit + sequence overlap only
        cfg.methods = DS_M_SPLIT | DS_M_SEQOVL;
        cfg.pos_kind = DS_POS_FIXED;
        cfg.npos = 0;
        cfg.pos = 1;
        if (!cfg.seqovl) cfg.seqovl = 681;
        return 0;
    }

    char buf[200];
    int n = 0;
    while (spec[n] && n < (int)sizeof buf - 1) { buf[n] = spec[n]; n++; }
    buf[n] = 0;

    uint8_t new_methods = 0; int have_methods = 0;
    uint8_t new_fooling = 0; int have_fooling = 0;
    int have_repeats = 0;

    char* p = buf;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        char* tok = p;
        while (*p && *p != ' ') p++;
        if (*p) *p++ = 0;

        char* eq = 0;
        for (char* q = tok; *q; q++) if (*q == '=') { eq = q; break; }
        if (eq) {
            *eq = 0;
            const char* key = tok;
            char* val = eq + 1;
            if (tok_eq(key, "pos")) {
                if (tok_eq(val, "sni")) { cfg.pos_kind = DS_POS_SNI; cfg.npos = 0; }
                else if (tok_eq(val, "host")) { cfg.pos_kind = DS_POS_HOST; cfg.npos = 0; }
                else parse_pos_list(val);
            } else if (tok_eq(key, "split2pos")) {
                uint32_t v; if (parse_u32(val, &v)) cfg.pos2 = (uint16_t)v;
            } else if (tok_eq(key, "ttl")) {
                uint32_t v; if (parse_u32(val, &v) && v <= 255) cfg.fake_ttl = (uint8_t)v;
            } else if (tok_eq(key, "fake_len")) {
                uint32_t v; if (parse_u32(val, &v) && v) cfg.fake_len = (uint8_t)(v > 255 ? 255 : v);
            } else if (tok_eq(key, "repeats")) {
                uint32_t v; if (parse_u32(val, &v) && v >= 1) { cfg.repeats = (uint8_t)(v > DS_MAX_REPEATS ? DS_MAX_REPEATS : v); have_repeats = 1; }
            } else if (tok_eq(key, "sni")) {
                int k = 0;
                while (val[k] && k < (int)sizeof cfg.fake_sni - 1) { cfg.fake_sni[k] = val[k]; k++; }
                cfg.fake_sni[k] = 0;
                fake_valid = 0;
                ovl_valid = 0;
            } else if (tok_eq(key, "seqovl")) {
                uint32_t v; if (parse_u32(val, &v)) cfg.seqovl = (uint16_t)(v > 1400 ? 1400 : v);
            } else if (tok_eq(key, "fooling")) {
                have_fooling = 1;
                char* v = val;
                while (*v) {
                    char* c = v;
                    while (*c && *c != ',') c++;
                    char save = *c; *c = 0;
                    if (tok_eq(v, "badsum")) new_fooling |= DS_F_BADSUM;
                    else if (tok_eq(v, "badseq")) new_fooling |= DS_F_BADSEQ;
                    if (!save) break;
                    v = c + 1;
                }
            }
        } else {
            // A preset may be followed by overrides: `tspu ttl=5` means
            // "start from the ALT11 profile, then change the TTL".
            if (tok_eq(tok, "tspu")) { apply_tspu(); continue; }
            char* v = tok;
            while (*v) {
                char* c = v;
                while (*c && *c != ',') c++;
                char save = *c; *c = 0;
                if (tok_eq(v, "split")) { new_methods |= DS_M_SPLIT; have_methods = 1; }
                else if (tok_eq(v, "split2")) { new_methods |= DS_M_SPLIT2; have_methods = 1; }
                else if (tok_eq(v, "disorder")) { new_methods |= DS_M_DISORDER; have_methods = 1; }
                else if (tok_eq(v, "fake")) { new_methods |= DS_M_FAKE; have_methods = 1; }
                else if (tok_eq(v, "seqovl")) { new_methods |= DS_M_SEQOVL; have_methods = 1; }
                else if (tok_eq(v, "on")) cfg.enabled = 1;
                else if (tok_eq(v, "off")) cfg.enabled = 0;
                if (!save) break;
                v = c + 1;
            }
        }
    }
    if (have_methods) {
        cfg.methods = new_methods;
        // A method list describes a fresh profile: don't silently inherit the
        // TSPU preset's 11 decoys / badseq from an earlier command.
        if (!have_repeats) cfg.repeats = 1;
        if (!have_fooling) cfg.fooling = 0;
    }
    if (have_fooling) cfg.fooling = new_fooling;
    return 0;
}

int ds_status(char* out, int cap) {
    if (!out || cap <= 0) return 0;
    sb s; sb_init(&s, out, cap);
    sb_raw(&s, "desync: ");
    sb_raw(&s, cfg.enabled ? "on" : "off");
    sb_raw(&s, " methods ");
    if (!cfg.methods) sb_raw(&s, "none");
    else {
        int first = 1;
        if (cfg.methods & DS_M_SPLIT) { sb_raw(&s, "split"); first = 0; }
        if (cfg.methods & DS_M_SPLIT2) { if (!first) sb_ch(&s, ','); sb_raw(&s, "split2"); first = 0; }
        if (cfg.methods & DS_M_DISORDER) { if (!first) sb_ch(&s, ','); sb_raw(&s, "disorder"); first = 0; }
        if (cfg.methods & DS_M_FAKE) { if (!first) sb_ch(&s, ','); sb_raw(&s, "fake"); first = 0; }
        if (cfg.methods & DS_M_SEQOVL) { if (!first) sb_ch(&s, ','); sb_raw(&s, "seqovl"); first = 0; }
    }
    sb_raw(&s, " pos ");
    if (cfg.pos_kind == DS_POS_SNI) sb_raw(&s, "sni");
    else if (cfg.pos_kind == DS_POS_HOST) sb_raw(&s, "host");
    else {
        for (int i = 0; i < cfg.npos; i++) {
            if (i) sb_ch(&s, ',');
            if (cfg.pos_list[i] == DS_POS_MIDSLD) sb_raw(&s, "midsld");
            else sb_u(&s, cfg.pos_list[i]);
        }
        if (!cfg.npos) { sb_u(&s, cfg.pos); }
    }
    if (cfg.methods & DS_M_SEQOVL) { sb_raw(&s, " seqovl "); sb_u(&s, cfg.seqovl); }
    if (cfg.methods & DS_M_FAKE) {
        sb_raw(&s, " repeats "); sb_u(&s, cfg.repeats);
        if (cfg.fake_ttl) { sb_raw(&s, " ttl "); sb_u(&s, cfg.fake_ttl); }
        if (cfg.fooling & DS_F_BADSUM) sb_raw(&s, " fooling badsum");
        if (cfg.fooling & DS_F_BADSEQ) sb_raw(&s, " fooling badseq");
    }
    if (cfg.methods & (DS_M_FAKE | DS_M_SEQOVL)) { sb_raw(&s, " sni "); sb_raw(&s, cfg.fake_sni); }
    sb_ch(&s, '\n');
    return (int)(s.p - out);
}

// ---- ClientHello parsing ------------------------------------------------------
static uint32_t rd16(const uint8_t* p) { return ((uint32_t)p[0] << 8) | p[1]; }

int ds_is_client_hello(const uint8_t* p, uint32_t len) {
    if (!p || len < 9) return 0;
    if (p[0] != 0x16) return 0;                 // TLS handshake record
    if (p[1] != 0x03) return 0;                 // TLS major version
    if (p[5] != 0x01) return 0;                 // ClientHello
    uint32_t rlen = rd16(p + 3);
    if (rlen < 4 || rlen + 5 > len) return 0;
    return 1;
}

// Walk the ClientHello body to the first server_name (host_name) entry. The
// layout mirrors tls_build_client_hello (src/crypto/tls_handshake.c:290-354).
int ds_sni_offset(const uint8_t* p, uint32_t len, uint32_t* host_off, uint32_t* host_len) {
    if (!p || len < 13 || p[0] != 0x16 || p[5] != 0x01) return 0;
    uint32_t q = 9;                             // record(5) + handshake header(4)
    if (q + 2 > len) return 0;
    q += 2;                                     // client_version
    if (q + 32 > len) return 0;
    q += 32;                                    // random
    if (q + 1 > len) return 0;
    uint32_t sid = p[q]; q += 1;
    if (q + sid > len) return 0;
    q += sid;
    if (q + 2 > len) return 0;
    uint32_t cs = rd16(p + q); q += 2;
    if (q + cs > len) return 0;
    q += cs;
    if (q + 1 > len) return 0;
    uint32_t comp = p[q]; q += 1;
    if (q + comp > len) return 0;
    q += comp;
    if (q + 2 > len) return 0;
    uint32_t ext_total = rd16(p + q); q += 2;
    uint32_t ext_end = q + ext_total;
    if (ext_end > len) ext_end = len;

    while (q + 4 <= ext_end) {
        uint32_t etype = rd16(p + q);
        uint32_t elen = rd16(p + q + 2);
        q += 4;
        if (q + elen > ext_end) break;
        if (etype == 0x0000) {                  // server_name
            uint32_t r = q, re = q + elen;
            if (r + 2 > re) break;
            uint32_t list_len = rd16(p + r); r += 2;
            if (list_len > re - r) list_len = re - r;
            uint32_t lend = r + list_len;
            if (r + 3 > lend) break;
            uint32_t ntype = p[r]; r += 1;
            uint32_t nlen = rd16(p + r); r += 2;
            if (ntype != 0) break;              // not host_name
            if (r + nlen > lend) break;
            if (host_off) *host_off = r;
            if (host_len) *host_len = nlen;
            return 1;
        }
        q += elen;
    }
    return 0;
}

// ---- decoy ClientHello --------------------------------------------------------
static uint32_t frng = 0x2545F491u;
static uint8_t rnd8(void) { frng = frng * 1664525u + 1013904223u; return (uint8_t)(frng >> 24); }

static uint32_t build_fake_ch(uint8_t* out, uint32_t cap, const char* sni, uint32_t total) {
    if (cap < 256) return 0;
    uint32_t n = 9;
    out[n++] = 0x03; out[n++] = 0x03;                 // client_version
    for (int i = 0; i < 32; i++) out[n++] = rnd8();   // random
    out[n++] = 32;                                    // session_id
    for (int i = 0; i < 32; i++) out[n++] = rnd8();
    out[n++] = 0x00; out[n++] = 0x04;                 // cipher_suites
    out[n++] = 0x13; out[n++] = 0x01;
    out[n++] = 0x13; out[n++] = 0x02;
    out[n++] = 0x01; out[n++] = 0x00;                 // compression: null
    uint32_t ext_len_pos = n; n += 2;
    uint32_t ext_start = n;
    // server_name
    out[n++] = 0x00; out[n++] = 0x00;
    uint32_t sni_len_pos = n; n += 2;
    uint32_t sni_start = n;
    uint32_t hl = (uint32_t)strlen(sni);
    out[n++] = (uint8_t)((hl + 3) >> 8); out[n++] = (uint8_t)(hl + 3);
    out[n++] = 0x00;
    out[n++] = (uint8_t)(hl >> 8); out[n++] = (uint8_t)hl;
    for (uint32_t i = 0; i < hl; i++) out[n++] = (uint8_t)sni[i];
    uint32_t sni_len = n - sni_start;
    out[sni_len_pos] = (uint8_t)(sni_len >> 8); out[sni_len_pos + 1] = (uint8_t)sni_len;
    // supported_versions
    out[n++] = 0x00; out[n++] = 0x2b;
    out[n++] = 0x00; out[n++] = 0x03;
    out[n++] = 0x02; out[n++] = 0x03; out[n++] = 0x04;
    // padding extension: grow the record to `total` bytes so a DPI parsing
    // records consumes the whole overlap instead of reaching the real bytes.
    if (total > n + 4 && n + 4 < cap) {
        uint32_t pad = total - n - 4;
        if (pad > cap - n - 4) pad = cap - n - 4;
        out[n++] = 0x00; out[n++] = 0x15;
        out[n++] = (uint8_t)(pad >> 8); out[n++] = (uint8_t)pad;
        for (uint32_t i = 0; i < pad; i++) out[n++] = 0;
    }
    uint32_t ext_len = n - ext_start;
    out[ext_len_pos] = (uint8_t)(ext_len >> 8); out[ext_len_pos + 1] = (uint8_t)ext_len;
    uint32_t hs_len = n - 9;
    out[5] = 0x01;
    out[6] = (uint8_t)(hs_len >> 16); out[7] = (uint8_t)(hs_len >> 8); out[8] = (uint8_t)hs_len;
    out[0] = 0x16; out[1] = 0x03; out[2] = 0x01;
    out[3] = (uint8_t)((hs_len + 4) >> 8); out[4] = (uint8_t)(hs_len + 4);  // record len = handshake hdr + body
    return n;
}

const uint8_t* ds_fake(uint32_t* len) {
    // Replay the exact captured Chrome ClientHello used by zapret rather than
    // a synthetic one: a DPI that fingerprints the cipher/extension list must
    // see a plausible browser hello.
    if (tok_eq(cfg.fake_sni, "www.google.com")) {
        if (len) *len = (uint32_t)sizeof ds_pattern_ch;
        return ds_pattern_ch;
    }
    if (!fake_valid) {
        fake_len_cached = build_fake_ch(fake_buf, (uint32_t)sizeof fake_buf, cfg.fake_sni, 0);
        fake_valid = 1;
    }
    if (len) *len = fake_len_cached;
    return fake_buf;
}

// seqovl decoy: the same ClientHello padded out to exactly n bytes. Cached
// separately from the plain decoy because the two are used by different methods.
static uint8_t ovl_buf[1460];
static uint32_t ovl_len_cached;
static uint32_t ovl_n_cached;

const uint8_t* ds_fake_pad(uint32_t n, uint32_t* len) {
    if (n == sizeof ds_pattern_ch && tok_eq(cfg.fake_sni, "www.google.com")) {
        if (len) *len = (uint32_t)sizeof ds_pattern_ch;
        return ds_pattern_ch;
    }
    if (n > sizeof ovl_buf) n = (uint32_t)sizeof ovl_buf;
    if (n < 64) n = 64;
    if (!ovl_valid || ovl_n_cached != n) {
        ovl_len_cached = build_fake_ch(ovl_buf, (uint32_t)sizeof ovl_buf, cfg.fake_sni, n);
        ovl_n_cached = n;
        ovl_valid = 1;
    }
    if (len) *len = ovl_len_cached;
    return ovl_buf;
}

// Split offset for one pos entry; MIDSLD resolves to the middle of the SLD.
static uint32_t resolve_pos(uint16_t v, const uint8_t* p, uint32_t len) {
    if (v != DS_POS_MIDSLD) return v;
    uint32_t ho = 0, hl = 0;
    if (!ds_sni_offset(p, len, &ho, &hl) || hl < 3) return len / 2;
    int last = -1, prev = -1;
    for (uint32_t i = 0; i < hl; i++) if (p[ho + i] == '.') { prev = last; last = (int)i; }
    if (last <= 0 || prev < 0) return ho + hl / 2;
    uint32_t s = ho + (uint32_t)prev + 1;         // start of the SLD label
    uint32_t e = ho + (uint32_t)last;             // the dot before the TLD
    return s + (e - s) / 2;
}

// ---- plan builder -------------------------------------------------------------
int ds_plan(const uint8_t* p, uint32_t len, struct ds_seg* out, int cap) {
    if (!cfg.enabled || !p || !out || cap < 1) return 0;
    if (!ds_is_client_hello(p, len)) return 0;
    if (len > 1460) return 0;                   // never more than one MSS

    // seqovl: decoy ClientHellos, then one real byte at seq S, then everything
    // else from S+pos-N with N decoy bytes in front. The decoy prefix lands in
    // sequence space the server has already passed, so it is trimmed; the DPI
    // sees it first.
    if (cfg.methods & DS_M_SEQOVL) {
        uint32_t pos = cfg.pos;
        if (pos < 1 || pos >= len) pos = 1;
        uint32_t N = cfg.seqovl ? cfg.seqovl : 681;
        if (N + (len - pos) > 1460) N = 1460 - (len - pos);   // one packet
        if (N < 1) N = 1;

        // The decoy is the same padded ClientHello as the overlap pattern.
        uint32_t flen = 0;
        int reps = 0;
        if (cfg.methods & DS_M_FAKE) {
            if (ds_fake_pad(N, &flen) && flen) reps = cfg.repeats ? cfg.repeats : 1;
        }
        if (cap < reps + 2) return 0;
        int n = 0;
        for (int r = 0; r < reps; r++) {
            struct ds_seg f;
            memset(&f, 0, sizeof f);
            f.len = (uint16_t)flen;
            f.fake = 1;
            f.flags = 0x18;
            f.ttl = cfg.fake_ttl ? (int8_t)cfg.fake_ttl : 0;
            if (cfg.fooling & DS_F_BADSUM) f.badsum = 1;      // server drops it, DPI parses it
            else f.seq_delta = 0x100000;                       // out of window: DPI may ignore it
            out[n++] = f;
        }
        out[n++] = (struct ds_seg){ .off = 0, .len = (uint16_t)pos, .flags = 0x10 };
        out[n++] = (struct ds_seg){ .off = pos, .len = (uint16_t)(len - pos), .flags = 0x18,
                                    .ovl = (uint16_t)N, .seq_delta = -(int32_t)N };
        return n;
    }

    int want_split  = (cfg.methods & (DS_M_SPLIT | DS_M_SPLIT2)) != 0;

    // Resolve the cut offsets (sorted, deduped, in [1, len-1]).
    uint32_t cut[DS_MAX_POS];
    int nc = 0;
    if (cfg.pos_kind == DS_POS_FIXED && cfg.npos) {
        for (int i = 0; i < cfg.npos; i++) {
            uint32_t v = resolve_pos(cfg.pos_list[i], p, len);
            if (v < 1 || v >= len) continue;
            int j = nc;
            while (j > 0 && cut[j - 1] > v) { cut[j] = cut[j - 1]; j--; }
            if (j > 0 && cut[j - 1] == v) continue;
            cut[j] = v; nc++;
        }
    } else if (cfg.pos_kind == DS_POS_FIXED) {
        uint32_t v = cfg.pos;
        if (v < 1 || v >= len) v = len / 2;
        if (v >= 1 && v < len) cut[nc++] = v;
    } else {
        uint32_t ho = 0, hl = 0;
        uint32_t v = len / 2;
        if (ds_sni_offset(p, len, &ho, &hl)) v = (cfg.pos_kind == DS_POS_HOST) ? ho + hl : ho;
        if (v < 1 || v >= len) v = len / 2;
        cut[nc++] = v;
    }
    if (nc > 2) nc = 2;                         // 3 real segments max (fast-retransmit safety)

    struct ds_seg real[3];
    int nreal = 0;
    if (!want_split) {
        real[nreal++] = (struct ds_seg){ .off = 0, .len = (uint16_t)len };
    } else {
        uint32_t prev = 0;
        for (int i = 0; i < nc; i++) {
            real[nreal++] = (struct ds_seg){ .off = prev, .len = (uint16_t)(cut[i] - prev) };
            prev = cut[i];
        }
        real[nreal++] = (struct ds_seg){ .off = prev, .len = (uint16_t)(len - prev) };
    }
    for (int i = 0; i < nreal; i++) real[i].flags = (i == nreal - 1) ? 0x18 : 0x10;  // PSH on the last real

    int want_fake = (cfg.methods & DS_M_FAKE) != 0;
    uint32_t flen = 0;
    if (want_fake) { ds_fake(&flen); if (!flen) want_fake = 0; }
    int reps = want_fake ? (cfg.repeats ? cfg.repeats : 1) : 0;
    int need = nreal + reps;
    if (cap < need) return 0;                   // never emit a partial plan

    int n = 0;
    for (int r = 0; r < reps; r++) {            // decoy first, repeated
        struct ds_seg f;
        memset(&f, 0, sizeof f);
        f.off = 0;
        f.len = (uint16_t)flen;
        f.fake = 1;
        f.flags = 0x18;
        f.ttl = cfg.fake_ttl ? (int8_t)cfg.fake_ttl : 0;
        if (cfg.fooling & DS_F_BADSUM) f.badsum = 1;       // server drops it (silent)
        else f.seq_delta = 0x100000;                        // default: valid checksum, out of window
        out[n++] = f;
    }
    if (cfg.methods & DS_M_DISORDER) {
        for (int i = nreal - 1; i >= 0; i--) out[n++] = real[i];
    } else {
        for (int i = 0; i < nreal; i++) out[n++] = real[i];
    }
    return n;
}
