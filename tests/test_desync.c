// Host unit tests for the desync engine (src/net/desync.c). The engine is pure,
// so this builds it as-is: no services to fake, just synthetic ClientHellos.
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "net/desync.h"

static int fails = 0, checks = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

// Build a TLS record carrying a ClientHello with one SNI host_name. Returns the
// record length; *host_off is the hostname offset. Mirrors the layout produced
// by tls_build_client_hello (record(5) + handshake(4) + body + extensions).
static uint32_t build_ch(const char* host, uint8_t* out, uint32_t* host_off) {
    uint32_t n = 9;                                  // record header + handshake header
    out[n++] = 0x03; out[n++] = 0x03;                // client_version
    for (int i = 0; i < 32; i++) out[n++] = (uint8_t)i;          // random
    out[n++] = 32;                                   // session_id len
    for (int i = 0; i < 32; i++) out[n++] = (uint8_t)(0xA0 + i);
    out[n++] = 0x00; out[n++] = 0x04;                // cipher_suites len
    out[n++] = 0x13; out[n++] = 0x01;
    out[n++] = 0x13; out[n++] = 0x02;
    out[n++] = 0x01; out[n++] = 0x00;                // compression: null
    uint32_t ext_len_pos = n; n += 2;
    uint32_t ext_start = n;
    out[n++] = 0x00; out[n++] = 0x00;                // server_name
    uint32_t sni_len_pos = n; n += 2;
    uint32_t sni_start = n;
    uint32_t hl = (uint32_t)strlen(host);
    out[n++] = (uint8_t)((hl + 3) >> 8); out[n++] = (uint8_t)(hl + 3);
    out[n++] = 0x00;
    out[n++] = (uint8_t)(hl >> 8); out[n++] = (uint8_t)hl;
    *host_off = n;
    for (uint32_t i = 0; i < hl; i++) out[n++] = (uint8_t)host[i];
    uint32_t sni_len = n - sni_start;
    out[sni_len_pos] = (uint8_t)(sni_len >> 8); out[sni_len_pos + 1] = (uint8_t)sni_len;
    out[n++] = 0x00; out[n++] = 0x2b;                // supported_versions
    out[n++] = 0x00; out[n++] = 0x03;
    out[n++] = 0x02; out[n++] = 0x03; out[n++] = 0x04;
    uint32_t ext_len = n - ext_start;
    out[ext_len_pos] = (uint8_t)(ext_len >> 8); out[ext_len_pos + 1] = (uint8_t)ext_len;
    uint32_t hs_len = n - 9;
    out[5] = 0x01;
    out[6] = (uint8_t)(hs_len >> 16); out[7] = (uint8_t)(hs_len >> 8); out[8] = (uint8_t)hs_len;
    out[0] = 0x16; out[1] = 0x03; out[2] = 0x01;
    out[3] = (uint8_t)(hs_len >> 8); out[4] = (uint8_t)hs_len;
    return n;
}

static int contains(const uint8_t* hay, uint32_t n, const char* needle) {
    uint32_t m = (uint32_t)strlen(needle);
    if (m > n) return 0;
    for (uint32_t i = 0; i + m <= n; i++)
        if (!memcmp(hay + i, needle, m)) return 1;
    return 0;
}

// Concatenate the real segments in sequence (off) order. Returns the byte count.
static int reassemble(const uint8_t* src, const struct ds_seg* s, int n, uint8_t* out) {
    int idx[24], m = 0;
    for (int i = 0; i < n; i++) if (!s[i].fake) idx[m++] = i;
    for (int i = 1; i < m; i++) {
        int k = idx[i], j = i - 1;
        while (j >= 0 && s[idx[j]].off > s[k].off) { idx[j + 1] = idx[j]; j--; }
        idx[j + 1] = k;
    }
    uint32_t o = 0;
    for (int i = 0; i < m; i++) {
        memcpy(out + o, src + s[idx[i]].off, s[idx[i]].len);
        o += s[idx[i]].len;
    }
    return (int)o;
}

static int count_fake(const struct ds_seg* s, int n) {
    int k = 0;
    for (int i = 0; i < n; i++) if (s[i].fake) k++;
    return k;
}

static void test_detect(void) {
    uint8_t buf[512]; uint32_t ho = 0;
    uint32_t len = build_ch("example.com", buf, &ho);
    CHECK(ds_is_client_hello(buf, len) == 1);
    CHECK(ds_is_client_hello((const uint8_t*)"GET / HTTP/1.1\r\n", 16) == 0);
    CHECK(ds_is_client_hello(buf, 5) == 0);
    uint8_t bad[512]; memcpy(bad, buf, len); bad[5] = 0x02;
    CHECK(ds_is_client_hello(bad, len) == 0);
}

static void test_sni(void) {
    uint8_t buf[512]; uint32_t ho = 0;
    uint32_t len = build_ch("example.com", buf, &ho);
    uint32_t off = 0, hl = 0;
    CHECK(ds_sni_offset(buf, len, &off, &hl) == 1);
    CHECK(off == ho);
    CHECK(hl == 11);
    CHECK(memcmp(buf + off, "example.com", 11) == 0);
}

static void test_decoy(void) {
    ds_init();
    ds_configure("sni=www.google.com");
    uint32_t fl = 0;
    const uint8_t* f = ds_fake(&fl);
    CHECK(fl > 20);
    CHECK(ds_is_client_hello(f, fl) == 1);
    uint32_t o = 0, h = 0;
    CHECK(ds_sni_offset(f, fl, &o, &h) == 1);
    CHECK(h == 14 && memcmp(f + o, "www.google.com", 14) == 0);
}

static void test_split_sni(void) {
    uint8_t buf[512], out[512]; uint32_t ho = 0;
    uint32_t len = build_ch("example.com", buf, &ho);
    ds_init();
    ds_configure("split pos=sni");
    struct ds_seg seg[24];
    int n = ds_plan(buf, len, seg, 24);
    CHECK(n == 2);
    CHECK(seg[0].off == 0 && seg[0].len == ho);
    CHECK(seg[1].off == ho && seg[1].len == len - ho);
    CHECK(!contains(buf, seg[0].len, "example.com"));   // the first segment hides the SNI
    CHECK(seg[1].flags & 0x08);                          // PSH on the last real
    int m = reassemble(buf, seg, n, out);
    CHECK(m == (int)len && memcmp(out, buf, len) == 0);
}

static void test_multisplit(void) {
    uint8_t buf[512], out[512]; uint32_t ho = 0;
    uint32_t len = build_ch("example.com", buf, &ho);
    ds_init();
    ds_configure("split pos=1,5");                       // two cuts -> three real segments
    struct ds_seg seg[24];
    int n = ds_plan(buf, len, seg, 24);
    CHECK(n == 3);
    CHECK(seg[0].off == 0 && seg[0].len == 1);
    CHECK(seg[1].off == 1 && seg[1].len == 4);
    CHECK(seg[2].off == 5 && seg[2].len == len - 5);
    int m = reassemble(buf, seg, n, out);
    CHECK(m == (int)len && memcmp(out, buf, len) == 0);
}

static void test_midsld(void) {
    uint8_t buf[512], out[512]; uint32_t ho = 0;
    uint32_t len = build_ch("www.youtube.com", buf, &ho);   // SLD "youtube" is 4..11 -> mid 7
    ds_init();
    ds_configure("split pos=1,midsld");
    struct ds_seg seg[24];
    int n = ds_plan(buf, len, seg, 24);
    CHECK(n == 3);
    CHECK(seg[0].len == 1);
    CHECK(seg[2].off == ho + 7);                          // middle of "youtube"
    int m = reassemble(buf, seg, n, out);
    CHECK(m == (int)len && memcmp(out, buf, len) == 0);
}

static void test_disorder(void) {
    uint8_t buf[512], out[512]; uint32_t ho = 0;
    uint32_t len = build_ch("example.com", buf, &ho);
    ds_init();
    ds_configure("split disorder pos=sni");
    struct ds_seg seg[24];
    int n = ds_plan(buf, len, seg, 24);
    CHECK(n == 2);
    CHECK(seg[0].off > seg[1].off);                       // sent out of order
    int m = reassemble(buf, seg, n, out);
    CHECK(m == (int)len && memcmp(out, buf, len) == 0);
}

static void test_fake(void) {
    uint8_t buf[512], out[512]; uint32_t ho = 0;
    uint32_t len = build_ch("example.com", buf, &ho);
    ds_init();
    ds_configure("split fake pos=sni");
    struct ds_seg seg[24];
    int n = ds_plan(buf, len, seg, 24);
    CHECK(n == 3);
    CHECK(seg[0].fake == 1);                              // decoy first
    CHECK(seg[0].seq_delta != 0 || seg[0].badsum || seg[0].ttl);  // server drops it
    CHECK(count_fake(seg, n) == 1);
    int m = reassemble(buf, seg, n, out);                 // decoy excluded
    CHECK(m == (int)len && memcmp(out, buf, len) == 0);

    ds_configure("split fake repeats=4 pos=sni");
    n = ds_plan(buf, len, seg, 24);
    CHECK(count_fake(seg, n) == 4);                       // repeated decoys
    CHECK(n == 4 + 2);
    m = reassemble(buf, seg, n, out);
    CHECK(m == (int)len && memcmp(out, buf, len) == 0);
}

static void test_tspu_preset(void) {
    uint8_t buf[512], out[512]; uint32_t ho = 0;
    uint32_t len = build_ch("www.youtube.com", buf, &ho);
    ds_init();
    ds_configure("tspu");
    char st[192];
    ds_status(st, (int)sizeof st);
    CHECK(strstr(st, "seqovl") && strstr(st, "seqovl 681"));
    CHECK(strstr(st, "repeats 8") && strstr(st, "fooling badsum"));
    CHECK(strstr(st, "ttl 5"));
    CHECK(strstr(st, "www.google.com"));
    struct ds_seg seg[24];
    int n = ds_plan(buf, len, seg, 24);
    CHECK(n == 8 + 2);                                    // 8 decoys, one byte, the overlapped rest
    CHECK(count_fake(seg, n) == 8);
    CHECK(seg[0].ttl == 5);                               // decoy expires before the server
    // Each decoy must be ONE valid ClientHello record covering the whole
    // segment. The TX path sends ds_fake_pad(seg.len) -- never ds_fake().
    uint32_t dl = 0;
    const uint8_t* dec = ds_fake_pad(seg[0].len, &dl);
    CHECK(dl == seg[0].len);
    CHECK(ds_is_client_hello(dec, dl) == 1);
    CHECK((((uint32_t)dec[3] << 8) | dec[4]) == dl - 5);
    // The default decoy is the captured Chrome ClientHello from zapret, not a
    // 2-extension synthetic one: SNI at byte 125, 17 cipher suites.
    uint32_t dho = 0, dhl = 0;
    CHECK(ds_sni_offset(dec, dl, &dho, &dhl) == 1);
    CHECK(dho == 125 && dhl == 14);
    CHECK(dec[43] == 32);                            // 32-byte session_id
    CHECK(((uint32_t)dec[76] << 8 | dec[77]) == 34); // 17 cipher suites
    CHECK(seg[8].off == 0 && seg[8].len == 1 && seg[8].ovl == 0);
    CHECK(seg[9].off == 1 && seg[9].len == len - 1);
    CHECK(seg[9].ovl == 681 && seg[9].seq_delta == -681);
    CHECK(seg[9].flags & 0x08);
    int m = reassemble(buf, seg, n, out);                 // the real stream is unchanged
    CHECK(m == (int)len && memcmp(out, buf, len) == 0);
}

static void test_tspu_overrides(void) {
    uint8_t buf[512]; uint32_t ho = 0;
    uint32_t len = build_ch("www.youtube.com", buf, &ho);
    struct ds_seg seg[24];
    char st[192];

    // A preset token followed by key=value overrides must not depend on
    // whatever profile was active before the command.
    ds_init();
    ds_configure("split");                                // poison the state
    ds_configure("tspu ttl=7");
    ds_status(st, (int)sizeof st);
    CHECK(strstr(st, "seqovl 681") && strstr(st, "repeats 8"));
    CHECK(strstr(st, "ttl 7") && !strstr(st, "ttl 5"));
    CHECK(ds_plan(buf, len, seg, 24) == 8 + 2);
    CHECK(seg[0].ttl == 7);

    ds_init();
    ds_configure("tspu fooling=badseq");
    ds_status(st, (int)sizeof st);
    CHECK(strstr(st, "fooling badseq") && !strstr(st, "fooling badsum"));
    CHECK(ds_plan(buf, len, seg, 24) == 8 + 2);

    ds_init();
    ds_configure("tspu repeats=2");
    ds_status(st, (int)sizeof st);
    CHECK(strstr(st, "repeats 2"));
    CHECK(ds_plan(buf, len, seg, 24) == 2 + 2);
}

static void test_seqovl_decoy(void) {
    uint32_t dl = 0;
    ds_init();
    const uint8_t* d = ds_fake_pad(681, &dl);
    CHECK(dl == 681);                                     // padded to the overlap size
    CHECK(ds_is_client_hello(d, dl) == 1);
    uint32_t o = 0, h = 0;
    CHECK(ds_sni_offset(d, dl, &o, &h) == 1);
    CHECK(h == 14 && memcmp(d + o, "www.google.com", 14) == 0);
    CHECK((((uint32_t)d[3] << 8) | d[4]) == 676);          // record covers the padding
    CHECK(ds_is_client_hello(ds_fake_pad(300, &dl), dl) == 1 && dl == 300);
}

static void test_seqovl_geometry(void) {
    uint8_t buf[512], out[512]; uint32_t ho = 0;
    uint32_t len = build_ch("www.youtube.com", buf, &ho);
    ds_init();
    ds_configure("split,seqovl seqovl=681 pos=1");
    struct ds_seg seg[24];
    int n = ds_plan(buf, len, seg, 24);
    CHECK(n == 2);
    // packet 2 must fit one MSS: N decoy bytes + the real tail
    CHECK(seg[1].ovl + seg[1].len <= 1460);
    // ...and when it cannot, N is clamped rather than the packet splitting
    ds_configure("split,seqovl seqovl=1400 pos=1");
    n = ds_plan(buf, len, seg, 24);
    CHECK(n == 2);
    CHECK(seg[1].ovl + seg[1].len <= 1460);
    CHECK(seg[1].ovl < 1400);
    int m = reassemble(buf, seg, n, out);
    CHECK(m == (int)len && memcmp(out, buf, len) == 0);
}

static void test_default_profile(void) {
    uint8_t buf[512]; uint32_t ho = 0;
    uint32_t len = build_ch("www.youtube.com", buf, &ho);
    struct ds_seg seg[24];

    ds_init();                                            // boot defaults, no bw command
    char st[192];
    ds_status(st, (int)sizeof st);
    CHECK(strstr(st, "on") && strstr(st, "seqovl") && strstr(st, "ttl 5"));
    CHECK(strstr(st, "www.google.com"));
    int n = ds_plan(buf, len, seg, 24);
    CHECK(n == 8 + 2 && seg[n - 1].ovl == 681);           // a bare boot is TSPU-ready
    CHECK(seg[0].ttl == 5);
}

static void test_off_and_nonch(void) {
    uint8_t buf[512]; uint32_t ho = 0;
    uint32_t len = build_ch("example.com", buf, &ho);
    struct ds_seg seg[24];

    ds_init();
    ds_configure("off");
    CHECK(ds_plan(buf, len, seg, 24) == 0);
    ds_configure("on");
    CHECK(ds_plan(buf, len, seg, 24) > 0);

    ds_init();
    CHECK(ds_plan((const uint8_t*)"GET / HTTP/1.1\r\n", 16, seg, 24) == 0);
}

int main(void) {
    test_detect();
    test_sni();
    test_decoy();
    test_split_sni();
    test_multisplit();
    test_midsld();
    test_disorder();
    test_fake();
    test_tspu_preset();
    test_tspu_overrides();
    test_seqovl_decoy();
    test_seqovl_geometry();
    test_default_profile();
    test_off_and_nonch();
    printf("desync tests: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
