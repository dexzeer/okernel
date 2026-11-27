// Host unit tests for the blackwall engine (src/bw.c, built with -DBW_ENABLED).
// Every kernel service is a fake; see bw.h for the injection contract.
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "bw.h"

static int fails = 0, checks = 0;
#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

// ---- fakes ----------------------------------------------------------------
static uint32_t fk_ticks;
static uint32_t fk_day;
static uint8_t fk_gw[4] = {192, 168, 1, 1};
static uint8_t fk_mac[6] = {0x00, 0x1b, 0x21, 0xaa, 0xbb, 0xcc};
static uint8_t db_buf[8192];
static int db_len = -1;                       // -1 = no file
static int fk_doh_down;
static int fk_probe_status;
static const char* fk_probe_body;
static const char* probe_host_seen;
static char probe_path_seen[64];
static int probe_calls;

static uint32_t f_ticks(void) { return fk_ticks; }
static uint32_t f_day(void) { return fk_day; }
static const uint8_t* f_gw(void) { return fk_gw; }
static int f_gw_mac(uint8_t out[6]) { memcpy(out, fk_mac, 6); return 1; }
static int f_db_read(uint8_t* buf, int cap) {
    if (db_len < 0) return -1;
    int n = db_len < cap ? db_len : cap;
    memcpy(buf, db_buf, (size_t)n);
    return n;
}
static int f_db_write(const uint8_t* d, int len) {
    if (len > (int)sizeof db_buf) return -1;
    memcpy(db_buf, d, (size_t)len);
    db_len = len;
    return len;
}
static int f_probe_begin(const char* host, const char* path) {
    probe_calls++;
    probe_host_seen = host;
    snprintf(probe_path_seen, sizeof probe_path_seen, "%s", path);
    return 77;                                 // a fake handle
}
static int f_probe_status(int h) { (void)h; return fk_probe_status; }
static const char* f_probe_body(int h, int* len) { (void)h; *len = (int)strlen(fk_probe_body); return fk_probe_body; }
static void f_probe_end(int h) { (void)h; }
static int f_doh_down(void) { return fk_doh_down; }
static uint32_t fk_rand;
static int f_rand(uint8_t* out, int n) {
    for (int i = 0; i < n; i++) { fk_rand = fk_rand * 1664525u + 1013904223u; out[i] = (uint8_t)(fk_rand >> 16); }
    return 1;
}

static const uint8_t SLIRP_MAC[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
static const uint8_t SLIRP_GW[4] = {10, 0, 2, 2};
static const uint8_t BSSID[6] = {0xaa, 0x22, 0x33, 0x44, 0x55, 0x66};

static void services_install(void) {
    bw_set_services(f_ticks, f_day, f_gw, f_gw_mac, f_db_read, f_db_write,
                    f_probe_begin, f_probe_status, f_probe_body, f_probe_end, f_doh_down, f_rand);
}
static void fresh(void) {                    // a clean wall, no db
    db_len = -1;
    fk_doh_down = 0;
    fk_probe_status = 0;
    fk_probe_body = 0;
    probe_calls = 0;
    fk_ticks = 1000;
    fk_day = 20000;
    bw_init();
    bw_poll();
}

// ---- frame builders ---------------------------------------------------------
static int eth_arp(uint8_t* f, uint16_t opcode, const uint8_t smac[6]) {
    memset(f, 0, 42);
    for (int i = 0; i < 6; i++) { f[i] = 0xff; f[6 + i] = smac[i]; }
    f[12] = 0x08; f[13] = 0x06;
    f[14] = 0x00; f[15] = 0x01;              // hw type ethernet
    f[16] = 0x08; f[17] = 0x00;              // proto IPv4
    f[18] = 6; f[19] = 4;
    f[20] = (uint8_t)(opcode >> 8); f[21] = (uint8_t)opcode;
    memcpy(f + 22, smac, 6);
    f[28] = 192; f[29] = 168; f[30] = 1; f[31] = 9;
    return 42;
}
static int eth_ip(uint8_t* f, int ihl, int version, int ttl, int total, int framelen) {
    memset(f, 0, (size_t)framelen);
    for (int i = 0; i < 6; i++) { f[i] = 0xff; f[6 + i] = 0x02; }
    f[12] = 0x08; f[13] = 0x00;
    f[14] = (uint8_t)((version << 4) | ihl);
    f[16] = (uint8_t)(total >> 8); f[17] = (uint8_t)total;
    f[22] = (uint8_t)ttl;
    f[23] = 6;                                // TCP
    return framelen;
}

// ---- tests ------------------------------------------------------------------
static void test_sanity(void) {
    uint8_t f[64];
    const uint8_t smac[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
    fresh();                                                           // the wall must be live to vet frames
    CHECK(bw_rx_frame(f, 10) == 0);                                    // runt
    CHECK(bw_rx_frame(f, 5000) == 0);                                  // oversized

    eth_arp(f, 1, smac);
    CHECK(bw_rx_frame(f, 42) == 1);                                    // a well-formed ARP request
    eth_arp(f, 3, smac);
    CHECK(bw_rx_frame(f, 42) == 0);                                    // opcode 3 does not exist
    eth_arp(f, 1, smac);
    f[22] = 0x03;                                                      // multicast sender MAC: spoof tell
    CHECK(bw_rx_frame(f, 42) == 0);
    eth_arp(f, 1, smac);
    f[14] = 0x00; f[15] = 0x02;                                        // hw type != ethernet
    CHECK(bw_rx_frame(f, 42) == 0);

    eth_ip(f, 5, 4, 64, 40, 54);
    CHECK(bw_rx_frame(f, 54) == 1);                                    // a sane TCP/IPv4 frame
    eth_ip(f, 5, 6, 64, 40, 54);
    CHECK(bw_rx_frame(f, 54) == 0);                                    // not IPv4
    eth_ip(f, 4, 4, 64, 40, 54);
    CHECK(bw_rx_frame(f, 54) == 0);                                    // IHL < 5
    eth_ip(f, 5, 4, 64, 400, 54);
    CHECK(bw_rx_frame(f, 54) == 0);                                    // total_length past the frame
    eth_ip(f, 5, 4, 64, 10, 54);
    CHECK(bw_rx_frame(f, 54) == 0);                                    // total_length before the header
    eth_ip(f, 5, 4, 0, 40, 54);
    CHECK(bw_rx_frame(f, 54) == 0);                                    // TTL 0

    bw_tx_frame(f, 10);                                                // audit-only: no crash, no verdict
}

static void test_dev_posture(void) {                                   // QEMU slirp
    memcpy(fk_gw, SLIRP_GW, 4);
    memcpy(fk_mac, SLIRP_MAC, 6);
    fresh();
    CHECK(bw_tier() == BW_TIER_UNKNOWN);                               // before the gateway answers ARP
    CHECK(bw_arp_reply(SLIRP_GW, SLIRP_MAC) == 1);                     // pins the gateway
    CHECK(bw_tier() == BW_TIER_DEV);
    CHECK(bw_plain_dns_ok() == 1);                                     // dev lets everything through
    CHECK(bw_fetch_verdict("example.org", 0, 1) == 0);                 // plain HTTP doc fine in dev

    // and a real wired LAN with the same static default but a real MAC: unknown
    memcpy(fk_mac, (uint8_t[]){0x00, 0x1b, 0x21, 0x11, 0x22, 0x33}, 6);
    fresh();
    CHECK(bw_arp_reply(SLIRP_GW, fk_mac) == 1);                        // pins the real gateway MAC
    CHECK(bw_tier() == BW_TIER_UNKNOWN);                               // MAC says this is not slirp
    CHECK(bw_plain_dns_ok() == 0);

    // modern slirp derives the gateway MAC from the gateway IP: 52:55:<ip>
    memcpy(fk_mac, (uint8_t[]){0x52, 0x55, 0x0a, 0x00, 0x02, 0x02}, 6);
    fresh();
    CHECK(bw_arp_reply(SLIRP_GW, fk_mac) == 1);
    CHECK(bw_tier() == BW_TIER_DEV);
    CHECK(bw_plain_dns_ok() == 1);
}

static void test_unknown_posture(void) {
    memcpy(fk_gw, (uint8_t[]){192, 168, 1, 1}, 4);
    memcpy(fk_mac, (uint8_t[]){0x00, 0x1b, 0x21, 0x11, 0x22, 0x33}, 6);
    fresh();
    bw_note_dhcp(fk_gw, 0);
    CHECK(bw_tier() == BW_TIER_UNKNOWN);
    CHECK(bw_plain_dns_ok() == 0);                                     // DoH only off home/dev
    CHECK(bw_fetch_verdict("some-site.test", 1, 1) == 0);              // https always passes
    CHECK(bw_fetch_verdict("some-site.test", 0, 1) == 1);              // plain HTTP document refused
    CHECK(bw_fetch_verdict("some-site.test", 0, 0) == 0);              // plain HTTP subresource: not the wall's call here
}

static void test_downgrade(void) {
    memcpy(fk_gw, (uint8_t[]){192, 168, 1, 1}, 4);
    fresh();
    bw_note_tls("bank.test");
    CHECK(bw_fetch_verdict("bank.test", 1, 1) == 0);
    CHECK(bw_fetch_verdict("bank.test", 0, 0) == 1);                   // spoke TLS before: plain HTTP refused
    CHECK(bw_fetch_verdict("other.test", 0, 0) == 0);                  // never-TLS host: not a downgrade
    CHECK(bw_arp_reply(fk_gw, fk_mac) == 1);
    CHECK(bw_fetch_verdict("bank.test", 0, 1) == 1);                   // still refused with the link up
}

static void test_trust_ladder(void) {
    memcpy(fk_gw, (uint8_t[]){192, 168, 1, 1}, 4);
    fresh();
    for (int i = 0; i < 7; i++) {                                      // 7 sessions across 7 days: not yet
        fk_day = 20000 + i;
        bw_wifi_session("HomeNet", BSSID, 0x83, 0);
        CHECK(bw_tier() == BW_TIER_UNKNOWN);
    }
    fk_day = 20007;
    bw_wifi_session("HomeNet", BSSID, 0x83, 0);                        // the 8th session, 8th day: home
    CHECK(bw_tier() == BW_TIER_HOME);
    CHECK(bw_plain_dns_ok() == 1);                                     // home relaxes local rules only

    // the AP's security identity changes: trust reset, home revoked
    fk_day = 20010;
    bw_wifi_session("HomeNet", BSSID, 0x84, 0);
    CHECK(bw_tier() == BW_TIER_UNKNOWN);
    char st[256];
    bw_status(st, sizeof st);
    CHECK(strstr(st, "hostile") == 0);                                 // fingerprint change is a reset, not a MITM alarm
    char tr[512];
    bw_tiers(tr, sizeof tr);
    CHECK(strstr(tr, "HomeNet") != 0);

    // zero alarms is a precondition: one hard alarm blocks escalation
    CHECK(bw_arp_reply(fk_gw, fk_mac) == 1);                           // pin the real gateway first
    CHECK(bw_arp_reply(fk_gw, (uint8_t[]){0x00, 0x1b, 0x21, 0x99, 0x99, 0x99}) == 0);   // gateway MAC changed: refused
    CHECK(bw_tier() == BW_TIER_HOSTILE);
    CHECK(bw_trust_reset("HomeNet") == 1);
    CHECK(bw_tier() == BW_TIER_UNKNOWN);                               // the operator reset clears the latch too
}

static void test_open_and_decay(void) {
    memcpy(fk_gw, (uint8_t[]){192, 168, 1, 1}, 4);
    fresh();
    bw_wifi_session("Cafe", BSSID, 0, 1);                              // an open join
    CHECK(bw_tier() == BW_TIER_PUBLIC);
    fk_day = 20500;
    bw_wifi_session("Cafe", BSSID, 0, 1);
    CHECK(bw_tier() == BW_TIER_PUBLIC);                                // open networks never escalate

    // decay: sessions older than 30 days stop counting toward the day gate
    fresh();
    for (int i = 0; i < 7; i++) { fk_day = 20000 + i; bw_wifi_session("Old", BSSID, 0x83, 0); }
    fk_day = 20045;
    bw_wifi_session("Old", BSSID, 0x83, 0);                            // 8th session, but 45 days later
    CHECK(bw_tier() == BW_TIER_UNKNOWN);                               // the old days decayed: day gate fails
}

static void test_arp_pinning(void) {
    memcpy(fk_gw, (uint8_t[]){192, 168, 1, 1}, 4);
    fresh();
    bw_note_dhcp(fk_gw, 0);
    CHECK(bw_arp_reply(fk_gw, fk_mac) == 1);                           // first reply pins
    CHECK(bw_arp_reply(fk_gw, fk_mac) == 1);                           // same MAC: fine
    CHECK(bw_arp_reply(fk_gw, (uint8_t[]){0x00, 0x1b, 0x21, 0xde, 0xad, 0x01}) == 0);   // spoof refused
    CHECK(bw_tier() == BW_TIER_HOSTILE);
    bw_arp_seen(fk_gw, (uint8_t[]){0x00, 0x1b, 0x21, 0xde, 0xad, 0x02}, 0);   // a second impostor: alarm only
    bw_arp_seen((uint8_t[]){192, 168, 1, 50}, fk_mac, 0);              // a neighbour announcing itself: nothing
    bw_note_dhcp(fk_gw, 0);                                            // a new lease clears the latch
    CHECK(bw_tier() == BW_TIER_UNKNOWN);
}

static void test_dns_divergence(void) {
    fresh();
    CHECK(bw_dns_answer(0, "x.test", 0x01020304) == 1);                // DoH answer recorded
    CHECK(bw_dns_answer(1, "x.test", 0x08080808) == 1);                // different legit edge: allowed, alarmed
    CHECK(bw_dns_answer(1, "x.test", 0x7f000001) == 0);                // loopback poison: dropped
    CHECK(bw_dns_answer(1, "x.test", 0x00000000) == 0);                // 0.0.0.0 poison: dropped
    CHECK(bw_dns_answer(1, "y.test", 0x08080808) == 1);                // never seen over DoH: apply
    CHECK(bw_dns_answer(1, "x.test", 0x01020304) == 1);                // matching: fine
}

static void test_db_roundtrip(void) {
    memcpy(fk_gw, (uint8_t[]){192, 168, 1, 1}, 4);
    fresh();
    for (int i = 0; i < 8; i++) { fk_day = 21000 + i; bw_wifi_session("Persist", BSSID, 0x83, 0); }
    CHECK(bw_tier() == BW_TIER_HOME);
    CHECK(db_len > 7);                                                 // the DB went through the store
    CHECK(memcmp(db_buf, "BWDB2", 5) == 0);

    // new boot: the "file" db_write left is still in db_buf (db_len >= 0)
    fk_ticks = 5000;
    fk_doh_down = 0;
    bw_init();
    bw_poll();                                                         // lazy load
    CHECK(bw_tier() == BW_TIER_UNKNOWN);
    bw_wifi_attempt("Persist", BSSID, 0x83, 0);
    CHECK(bw_tier() == BW_TIER_HOME);                                  // trust survived the reboot
}

static void test_portal(void) {
    memcpy(fk_gw, (uint8_t[]){192, 168, 1, 1}, 4);
    fresh();
    bw_note_dhcp(fk_gw, 0);
    CHECK(bw_arp_reply(fk_gw, fk_mac) == 1);
    bw_wifi_session("HotelWifi", BSSID, 0x83, 0);                      // unknown tier
    fk_ticks = 20000;
    fk_doh_down = 1;                                                   // DoH enabled but dead
    bw_poll();
    CHECK(bw_plain_dns_ok() == 1);                                     // suspecting a portal: plain DNS allowed
    fk_ticks = 20250;
    bw_poll();
    CHECK(probe_calls == 1);                                           // the 204 probe went out
    CHECK(probe_host_seen && strcmp(probe_host_seen, "connectivitycheck.gstatic.com") == 0);
    CHECK(strcmp(probe_path_seen, "/generate_204") == 0);
    CHECK(bw_fetch_verdict("connectivitycheck.gstatic.com", 0, 1) == 0);   // the probe itself is exempt
    fk_probe_status = 1;
    fk_probe_body = "HTTP/1.1 204 No Content\r\n\r\n";
    bw_poll();
    CHECK(bw_plain_dns_ok() == 1);                                     // no portal: plain DNS stays allowed

    // now a hijacking portal
    fresh();
    bw_note_dhcp(fk_gw, 0);
    bw_wifi_session("HotelWifi", BSSID, 0x83, 0);
    fk_ticks = 20000;
    fk_doh_down = 1;
    bw_poll();
    fk_ticks = 20250;
    bw_poll();
    fk_probe_status = 1;
    fk_probe_body = "HTTP/1.1 302 Found\r\nLocation: https://portal/\r\n\r\n";
    bw_poll();
    CHECK(bw_tier() == BW_TIER_PUBLIC);                                // a portal makes the network public
    char tr[512];
    bw_tiers(tr, sizeof tr);
    CHECK(strstr(tr, "P") != 0);                                       // flagged with the portal bit
    fk_doh_down = 0;
    fk_ticks = 20300;
    bw_poll();
    CHECK(bw_tier() == BW_TIER_PUBLIC);                                // forever
}

static void test_deauth_and_misc(void) {
    fresh();
    for (int i = 0; i < 10; i++) bw_wifi_deauth();
    char lg[1024];
    bw_log_tail(lg, sizeof lg);
    CHECK(strstr(lg, "deauth storm") != 0);
    bw_icmp_redirect((uint8_t[]){192, 168, 1, 1});
    char st[400];
    bw_status(st, sizeof st);
    CHECK(strstr(st, "redirect 1") != 0);
    CHECK(strstr(st, "tier unknown") != 0);
    CHECK(bw_trust_reset("") >= 0);
}

static void test_mac_randomization(void) {
    memcpy(fk_gw, (uint8_t[]){192, 168, 1, 1}, 4);
    fresh();
    uint8_t m1[6], m2[6], m3[6];
    CHECK(bw_wifi_mac_for("MyWifi", m1) == 1);
    CHECK((m1[0] & 0x03) == 0x02);                                     // locally administered, unicast
    CHECK(bw_wifi_mac_for("MyWifi", m2) == 1);
    CHECK(memcmp(m1, m2, 6) == 0);                                     // the same identity every time
    CHECK(bw_wifi_mac_for("OtherNet", m3) == 1);
    CHECK(memcmp(m1, m3, 6) != 0);                                     // a different identity per network

    // new boot: the "file" db_write left is still in db_buf (db_len >= 0)
    fk_rand = 999;                                                     // a different generator state must not matter
    fk_ticks = 5000;
    bw_init();
    bw_poll();                                                         // lazy load (BWDB2: nets + pmacs)
    uint8_t m4[6];
    CHECK(bw_wifi_mac_for("MyWifi", m4) == 1);
    CHECK(memcmp(m1, m4, 6) == 0);                                     // the pseudo-MAC survived the reboot

    bw_set_nomacrand(1);                                               // the command-line opt-out
    uint8_t m5[6];
    CHECK(bw_wifi_mac_for("BrandNew", m5) == 0);
    bw_set_nomacrand(0);
    CHECK(bw_wifi_mac_for("BrandNew", m5) == 1);
}

int main(void) {
    services_install();
    test_sanity();
    test_dev_posture();
    test_unknown_posture();
    test_downgrade();
    test_trust_ladder();
    test_open_and_decay();
    test_arp_pinning();
    test_dns_divergence();
    test_db_roundtrip();
    test_portal();
    test_deauth_and_misc();
    test_mac_randomization();
    printf("bw tests: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
