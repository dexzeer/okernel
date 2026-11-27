// The Blackwall engine; see bw.h. Freestanding: every kernel service is
// injected (bw_set_services), so the host tests build this file as-is.
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "bw.h"

#ifdef BW_ENABLED

// ---- knobs (the trust ladder; `bw trust reset` is the only escape hatch) ----
#define BW_SESS_NEED  8        // successful sessions before a network can become home
#define BW_DAYS_NEED  4        // ...spread over this many distinct days
#define BW_DAY_DECAY  30       // sessions older than this many days stop counting
#define BW_MAX_NETS   24
#define BW_LOGN       64
#define BW_TLS_SEEN   48
#define BW_DNS_OBS    16
#define BW_DEAUTH_WINDOW 600   // ticks (6 s) for the storm counter
#define BW_DEAUTH_LIMIT  8     // deauths inside the window = a storm worth noting

// ------------------------------------------------------------------- logging
static void (*log_fn)(const char* line);

enum { TL_RXLEN, TL_RXIP, TL_RXARP, TL_ARPSPOOF, TL_DNSDIV, TL_ICMPRED, TL_HTTPDOC,
       TL_DNGRADE, TL_PLDNS, TL_DEAUTH, TL_PORTAL, TL_TRUST, TL_INFO, TL_KINDS };
static uint32_t last_log[TL_KINDS];

static struct { uint32_t tick; char text[44]; } nl[BW_LOGN];
static int nl_head, nl_count;

// Append helpers: p chases e, everything clamps.
typedef struct { char* p; char* e; } sb;
static void sb_init(sb* s, char* buf, int cap) { s->p = buf; s->e = buf + cap - 1; *s->p = 0; }
static void sb_raw(sb* s, const char* t) { while (*t && s->p < s->e) *s->p++ = *t++; *s->p = 0; }
static void sb_ch(sb* s, char c) { if (s->p < s->e) *s->p++ = c; *s->p = 0; }
static void sb_u(sb* s, uint32_t v) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) sb_ch(s, t[--n]);
}
static void sb_ip(sb* s, const uint8_t ip[4]) {
    for (int i = 0; i < 4; i++) { if (i) sb_ch(s, '.'); sb_u(s, ip[i]); }
}
static void sb_mac(sb* s, const uint8_t m[6]) {
    static const char h[] = "0123456789abcdef";
    for (int i = 0; i < 6; i++) { if (i) sb_ch(s, ':'); sb_ch(s, h[m[i] >> 4]); sb_ch(s, h[m[i] & 15]); }
}
static uint32_t g_ticks(void);                         // forward: the services block below

static void log_cls(uint32_t cls, const char* text) {
    uint32_t t = g_ticks();
    if (cls != TL_INFO && cls != TL_TRUST && t - last_log[cls] < 500)
        return;                                       // 5 s throttle per class; counters still move
    last_log[cls] = t;
    if (nl_count < BW_LOGN) nl_count++;
    nl[nl_head].tick = t;
    int i = 0;
    while (text[i] && i < (int)sizeof nl[0].text - 1) { nl[nl_head].text[i] = text[i]; i++; }
    nl[nl_head].text[i] = 0;
    nl_head = (nl_head + 1) % BW_LOGN;
    if (log_fn) log_fn(text);
}

// ------------------------------------------------------------------- services
static struct {
    uint32_t (*ticks)(void);
    uint32_t (*day_now)(void);
    const uint8_t* (*gateway_ip)(void);
    int (*gw_mac)(uint8_t out[6]);
    int (*db_read)(uint8_t* buf, int cap);
    int (*db_write)(const uint8_t* d, int len);
    int (*probe_begin)(const char* host, const char* path);
    int (*probe_status)(int h);
    const char* (*probe_body)(int h, int* len);
    void (*probe_end)(int h);
    int (*doh_down)(void);
    int (*rand_fn)(uint8_t* out, int n);
} S;
static uint32_t g_ticks(void) { return S.ticks ? S.ticks() : 0; }
static int inited;

void bw_set_log_sink(void (*fn)(const char* line)) { log_fn = fn; }
void bw_set_services(uint32_t (*ticks)(void), uint32_t (*day_now)(void),
                     const uint8_t* (*gateway_ip)(void), int (*gw_mac)(uint8_t out[6]),
                     int (*db_read)(uint8_t* buf, int cap), int (*db_write)(const uint8_t* d, int len),
                     int (*probe_begin)(const char* host, const char* path),
                     int (*probe_status)(int h), const char* (*probe_body)(int h, int* len),
                     void (*probe_end)(int h), int (*doh_down)(void), int (*rand_fn)(uint8_t* out, int n)) {
    S.ticks = ticks; S.day_now = day_now; S.gateway_ip = gateway_ip; S.gw_mac = gw_mac;
    S.db_read = db_read; S.db_write = db_write;
    S.probe_begin = probe_begin; S.probe_status = probe_status; S.probe_body = probe_body;
    S.probe_end = probe_end; S.doh_down = doh_down; S.rand_fn = rand_fn;
}

// ------------------------------------------------------------------- counters
static struct {
    uint32_t rx_len, rx_ip, rx_arp, tx_short;
    uint32_t arp_spoof, dns_conflict, icmp_redir, dns_refused;
    uint32_t plain_doc, downgrade, deauths;
} C;

// ------------------------------------------------------------------- trust DB
#define NFL_PORTAL 1          // a captive portal was seen here: public forever
#define NFL_EVERPUB 2         // joined as an open network: public forever

struct bw_net {
    uint8_t used;
    char ssid[33];
    uint8_t bssid[6];
    uint8_t fp;              // security fingerprint of the last session (wsta's RSN identity byte)
    uint8_t tier;            // stored trust: BW_TIER_HOME / UNKNOWN / PUBLIC
    uint8_t flags;
    uint8_t sessions;        // qualifying sessions (saturating)
    uint8_t ndays;           // distinct days currently represented in days[]
    uint8_t alarms;          // hard alarms since `bw trust reset`
    uint32_t days[8];        // day stamps of the last 8 distinct days
    uint32_t last_day;
} __attribute__((packed));
static struct bw_net nets[BW_MAX_NETS];
static int nets_count;
static int db_loaded, db_dirty;
static uint32_t last_save;

// Per-SSID randomized MACs (MAC randomization): one stable pseudo-MAC per
// network, so portals and lease tables see a consistent identity per network
// while the burned-in address never leaves the machine for a stranger.
#define BW_MAX_PMACS 16
struct bw_pmac {
    uint8_t used;
    char ssid[33];
    uint8_t mac[6];
} __attribute__((packed));
static struct bw_pmac pmacs[BW_MAX_PMACS];

static struct bw_net* net_find(const char* ssid, const uint8_t bssid[6]) {
    for (int i = 0; i < BW_MAX_NETS; i++)
        if (nets[i].used && !strncmp(nets[i].ssid, ssid, sizeof nets[i].ssid) &&
            !memcmp(nets[i].bssid, bssid, 6)) return &nets[i];
    return 0;
}
static struct bw_net* net_alloc(const char* ssid, const uint8_t bssid[6]) {
    int slot = -1, oldest = 0;
    for (int i = 0; i < BW_MAX_NETS; i++) {
        if (!nets[i].used) { slot = i; break; }
        if (nets[i].last_day < nets[oldest].last_day) oldest = i;
    }
    if (slot < 0) { slot = oldest; nets_count--; }
    memset(&nets[slot], 0, sizeof nets[slot]);
    nets[slot].used = 1;
    strncpy(nets[slot].ssid, ssid, sizeof nets[slot].ssid - 1);
    memcpy(nets[slot].bssid, bssid, 6);
    nets[slot].tier = BW_TIER_UNKNOWN;
    nets[slot].last_day = S.day_now ? S.day_now() : 0;
    nets_count++;
    db_dirty = 1;
    return &nets[slot];
}
static void net_wipe(struct bw_net* n) {
    memset(n, 0, sizeof *n);
    nets_count--;
    db_dirty = 1;
}

// Layout: magic[6] "BWDB2\0", net count, nets (packed 82 B each), pmac count,
// pmacs (packed 40 B each). "BWDB1" files (nets only) still load — pmacs
// regenerate.
#define BW_DB_MAGIC "BWDB2"
#define BW_DB_MAGIC_V1 "BWDB1"
static void db_save(void) {
    if (!S.db_write) { db_dirty = 0; return; }
    static uint8_t buf[8 + BW_MAX_NETS * sizeof(struct bw_net) + 1 + BW_MAX_PMACS * sizeof(struct bw_pmac)];
    int n = 0;
    memcpy(buf, BW_DB_MAGIC "\0", 6); n = 6;
    int nc = 0;
    for (int i = 0; i < BW_MAX_NETS; i++) if (nets[i].used) nc++;
    buf[n++] = (uint8_t)nc;
    for (int i = 0; i < BW_MAX_NETS; i++)
        if (nets[i].used) { memcpy(buf + n, &nets[i], sizeof nets[i]); n += (int)sizeof nets[i]; }
    int pc = 0;
    for (int i = 0; i < BW_MAX_PMACS; i++) if (pmacs[i].used) pc++;
    buf[n++] = (uint8_t)pc;
    for (int i = 0; i < BW_MAX_PMACS; i++)
        if (pmacs[i].used) { memcpy(buf + n, &pmacs[i], sizeof pmacs[i]); n += (int)sizeof pmacs[i]; }
    S.db_write(buf, n);
    db_dirty = 0;
    last_save = g_ticks();
}
static void db_load(void) {
    db_loaded = 1;
    if (!S.db_read) return;
    static uint8_t buf[8 + BW_MAX_NETS * sizeof(struct bw_net) + 1 + BW_MAX_PMACS * sizeof(struct bw_pmac)];
    int n = S.db_read(buf, (int)sizeof buf);
    if (n < 7) return;
    int v1 = !memcmp(buf, BW_DB_MAGIC_V1 "\0", 6);
    int v2 = !memcmp(buf, BW_DB_MAGIC "\0", 6);
    if (!v1 && !v2) return;
    nets_count = 0;
    int off = 7;
    int cnt = buf[6];
    if (cnt > BW_MAX_NETS) return;
    for (int i = 0; i < cnt && off + (int)sizeof nets[i] <= n; i++) {
        memcpy(&nets[i], buf + off, sizeof nets[i]);
        off += (int)sizeof nets[i];
        if (nets[i].used && nets[i].tier >= BW_TIER_HOME && nets[i].tier <= BW_TIER_PUBLIC) nets_count++;
        else memset(&nets[i], 0, sizeof nets[i]);
    }
    if (v2 && off < n) {
        int pc = buf[off++];
        if (pc <= BW_MAX_PMACS)
            for (int i = 0; i < pc && off + (int)sizeof pmacs[i] <= n; i++) {
                memcpy(&pmacs[i], buf + off, sizeof pmacs[i]);
                off += (int)sizeof pmacs[i];
            }
    }
    {
        char b[64]; sb s; sb_init(&s, b, sizeof b);
        sb_raw(&s, "[bw] wall up (db: ");
        sb_u(&s, (uint32_t)nets_count);
        sb_raw(&s, " networks)");
        log_cls(TL_INFO, b);
    }
}

// ------------------------------------------------------------------- link identity + posture
static int have_link, link_wifi, hostile_latch;
static uint8_t link_gw[4];
static char cur_ssid[33];
static uint8_t cur_bssid[6];
static uint8_t cur_fp;
static int cur_open;
static int cur_tier = BW_TIER_UNKNOWN;
static const char* cur_reason = "no link";
static int gw_pinned;
static uint8_t gw_mac_pinned[6];
static uint32_t deauth_first, deauth_count;

// The portal state machine (unknown/public tiers only): DoH dead + plain UDP
// DNS refused smells like a captive portal or a DoH-blocking censor. Plain DNS
// is allowed while suspecting, and a generate_204 probe over plain HTTP
// decides: 204 = just a network without DoH (plain DNS stays allowed), any
// other answer = intercepting = a portal (public, forever).
enum { P_NONE, P_SUSPECT, P_ACTIVE, P_PLAIN };
static int p_state;
static uint32_t p_state_t;
static int p_probe_h = -1;
static int p_tries;
static int portal_allow;          // plain UDP DNS is temporarily allowed

static const char* const probe_host = "connectivitycheck.gstatic.com";
static const char* const probe_path = "/generate_204";

const char* bw_tier_name(int t) {
    switch (t) {
    case BW_TIER_DEV: return "dev";
    case BW_TIER_HOME: return "home";
    case BW_TIER_UNKNOWN: return "unknown";
    case BW_TIER_PUBLIC: return "public";
    default: return "hostile";
    }
}
int bw_tier(void) { return cur_tier; }

// QEMU user-mode networking: gateway 10.0.2.2 whose MAC is slirp's — the
// classic 52:54:00:12:34:56, or newer slirp's 52:55:<gateway IP bytes>. The
// MAC check matters: a real laptop's wired port ships the same static default
// address until DHCP runs, and only slirp answers it with one of those MACs.
// (The pinned MAC arrives via bw_arp_reply, which recomputes.)
static int gw_is_slirp(void) {
    static const uint8_t classic[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
    const uint8_t* g = S.gateway_ip ? S.gateway_ip() : 0;
    if (!g || g[0] != 10 || g[1] != 0 || g[2] != 2 || g[3] != 2 || !gw_pinned) return 0;
    if (!memcmp(gw_mac_pinned, classic, 6)) return 1;
    return gw_mac_pinned[0] == 0x52 && gw_mac_pinned[1] == 0x55 &&
           gw_mac_pinned[2] == g[0] && gw_mac_pinned[3] == g[1] &&
           gw_mac_pinned[4] == g[2] && gw_mac_pinned[5] == g[3];
}

static void portal_reset(void) {
    if (p_state != P_NONE && p_probe_h >= 0 && S.probe_end) { S.probe_end(p_probe_h); p_probe_h = -1; }
    p_state = P_NONE;
    portal_allow = 0;
}

static void recompute_tier(void) {
    if (hostile_latch) { cur_tier = BW_TIER_HOSTILE; cur_reason = "alarm"; return; }
    if (link_wifi && cur_ssid[0]) {
        struct bw_net* r = net_find(cur_ssid, cur_bssid);
        if (cur_open || (r && (r->tier == BW_TIER_PUBLIC || (r->flags & (NFL_PORTAL | NFL_EVERPUB))))) {
            cur_tier = BW_TIER_PUBLIC;
            cur_reason = cur_open ? "open network" : "public record";
        } else if (r && r->tier == BW_TIER_HOME && r->fp == cur_fp && r->alarms == 0) {
            cur_tier = BW_TIER_HOME;
            cur_reason = "earned";
        } else {
            cur_tier = BW_TIER_UNKNOWN;
            cur_reason = r ? "not yet trusted" : "new network";
        }
        return;
    }
    if (gw_is_slirp()) { cur_tier = BW_TIER_DEV; cur_reason = "slirp gateway"; return; }
    cur_tier = BW_TIER_UNKNOWN;
    cur_reason = have_link ? "wired" : "no link";
}

static void hard_alarm(const char* why) {
    hostile_latch = 1;
    if (link_wifi && cur_ssid[0]) {
        struct bw_net* r = net_find(cur_ssid, cur_bssid);
        if (r && r->alarms < 200) { r->alarms++; db_dirty = 1; }
    }
    recompute_tier();
    char b[80]; sb s; sb_init(&s, b, sizeof b);
    sb_raw(&s, "[bw] alarm: ");
    sb_raw(&s, why);
    sb_raw(&s, " — hostile posture");
    log_cls(TL_ARPSPOOF, b);
}

// ------------------------------------------------------------------- lifecycle
void bw_init(void) {
    memset(nets, 0, sizeof nets);
    nets_count = 0;
    memset(pmacs, 0, sizeof pmacs);
    db_loaded = 0;
    db_dirty = 0;
    have_link = link_wifi = hostile_latch = gw_pinned = 0;
    cur_ssid[0] = 0;
    cur_tier = BW_TIER_UNKNOWN;
    cur_reason = "no link";
    memset(&C, 0, sizeof C);
    memset(nl, 0, sizeof nl);
    nl_head = nl_count = 0;
    memset(last_log, 0, sizeof last_log);
    portal_reset();
    inited = 1;
    log_cls(TL_INFO, "[bw] wall up");
}

void bw_poll(void) {
    if (!inited) return;
    if (!db_loaded) db_load();
    if (db_dirty && g_ticks() - last_save > 1500) db_save();

    if (!have_link || cur_tier <= BW_TIER_HOME) { if (p_state != P_NONE) portal_reset(); return; }

    if (p_state == P_NONE) {
        if (S.doh_down && S.doh_down()) {
            p_state = P_SUSPECT;
            p_state_t = g_ticks();
            p_tries = 0;
            portal_allow = 1;
            log_cls(TL_PORTAL, "[bw] DoH unreachable here: plain DNS allowed while checking for a portal");
        }
        return;
    }
    if (p_state == P_SUSPECT) {
        if (p_probe_h < 0) {
            if (g_ticks() - p_state_t < 200) return;          // 2 s grace before probing
            if (!S.probe_begin) return;
            p_probe_h = S.probe_begin(probe_host, probe_path);
            if (p_probe_h < 0) { p_probe_h = -1; return; }    // fetch slots busy: try again next poll
            p_state_t = g_ticks();
            return;
        }
        int st = S.probe_status ? S.probe_status(p_probe_h) : -1;
        if (st == 0) {                                        // FETCH_RUNNING
            if (g_ticks() - p_state_t > 600) {                // 6 s: no answer
                S.probe_end(p_probe_h);
                p_probe_h = -1;
                if (++p_tries >= 2) {
                    portal_allow = 0;
                    p_state = P_NONE;
                    log_cls(TL_PORTAL, "[bw] portal check unanswered: plain DNS refused again");
                } else p_state_t = g_ticks();
            }
            return;
        }
        const char* body = 0;
        int blen = 0;
        if (st == 1 && S.probe_body) body = S.probe_body(p_probe_h, &blen);   // FETCH_DONE
        S.probe_end(p_probe_h);
        p_probe_h = -1;
        if (st == 1 && body && blen > 12 && body[9] == '2' && body[10] == '0' && body[11] == '4') {
            p_state = P_PLAIN;                                 // no portal; DoH is just blocked here
            log_cls(TL_PORTAL, "[bw] no portal: plain DNS stays allowed (DoH blocked on this network)");
            return;
        }
        if (st == 1) {                                         // any other answer = intercepting
            p_state = P_ACTIVE;
            if (cur_ssid[0]) {
                struct bw_net* r = net_find(cur_ssid, cur_bssid);
                if (r) { r->flags |= NFL_PORTAL | NFL_EVERPUB; db_dirty = 1; }
            }
            recompute_tier();
            log_cls(TL_PORTAL, "[bw] captive portal detected: this network is public forever");
            db_save();
            return;
        }
        // failed fetch: retry once, then stand down
        if (++p_tries >= 2) { portal_allow = 0; p_state = P_NONE; }
        else p_state_t = g_ticks();
        return;
    }
    // P_ACTIVE / P_PLAIN hold until the posture or the link changes (portal_reset)
}

// ------------------------------------------------------------------- packet sanity
static uint32_t rd16be(const uint8_t* p) { return ((uint32_t)p[0] << 8) | p[1]; }

int bw_rx_frame(const uint8_t* f, uint32_t len) {
    if (!inited) return 1;
    if (len < 14) { C.rx_len++; log_cls(TL_RXLEN, "[bw] drop: runt ethernet frame"); return 0; }
    if (len > 4096) { C.rx_len++; log_cls(TL_RXLEN, "[bw] drop: oversized frame"); return 0; }
    uint16_t et = (uint16_t)((f[12] << 8) | f[13]);
    if (et == 0x0800) {
        if (len < 34) { C.rx_ip++; log_cls(TL_RXIP, "[bw] drop: short IPv4 frame"); return 0; }
        const uint8_t* ip = f + 14;
        uint32_t ihl = (ip[0] & 15) * 4;
        if ((ip[0] >> 4) != 4 || ihl < 20) { C.rx_ip++; log_cls(TL_RXIP, "[bw] drop: bad IPv4 header"); return 0; }
        uint32_t tot = (uint32_t)(ip[2] << 8) | ip[3];
        uint32_t avail = len - 14;
        if (tot < ihl || tot > avail) { C.rx_ip++; log_cls(TL_RXIP, "[bw] drop: IPv4 length lies"); return 0; }
        if (ip[8] == 0) { C.rx_ip++; log_cls(TL_RXIP, "[bw] drop: TTL 0"); return 0; }
        return 1;
    }
    if (et == 0x0806) {
        if (len < 42) { C.rx_arp++; log_cls(TL_RXARP, "[bw] drop: short ARP frame"); return 0; }
        const uint8_t* a = f + 14;
        if (rd16be(a) != 1 || a[4] != 6 || a[5] != 4) { C.rx_arp++; log_cls(TL_RXARP, "[bw] drop: malformed ARP"); return 0; }
        uint16_t op = (uint16_t)rd16be(a + 6);
        if (op != 1 && op != 2) { C.rx_arp++; log_cls(TL_RXARP, "[bw] drop: ARP opcode not 1/2"); return 0; }
        if (a[8] & 1) { C.rx_arp++; log_cls(TL_RXARP, "[bw] drop: multicast sender MAC in ARP"); return 0; }
        return 1;
    }
    return 1;                                                  // IPv6 and the rest: the stack ignores them
}

void bw_tx_frame(const uint8_t* f, uint32_t len) {
    (void)f;
    if (!inited) return;
    if (len < 14) C.tx_short++;
}

// ------------------------------------------------------------------- stack events
void bw_note_dhcp(const uint8_t gw_ip[4], int wifi_link) {
    if (!inited) return;
    have_link = 1;
    link_wifi = wifi_link;
    memcpy(link_gw, gw_ip, 4);
    gw_pinned = 0;                                             // a new lease re-learns the gateway's MAC
    hostile_latch = 0;
    portal_reset();
    recompute_tier();
    if (cur_tier == BW_TIER_DEV) log_cls(TL_INFO, "[bw] QEMU user-mode network: dev posture");
}

// The link is gone (Wi-Fi down): forget the network, keep the DB.
void bw_link_down(void) {
    if (!inited) return;
    have_link = 0;
    link_wifi = 0;
    cur_ssid[0] = 0;
    cur_open = 0;
    gw_pinned = 0;
    hostile_latch = 0;
    deauth_count = 0;
    recompute_tier();
}

int bw_arp_reply(const uint8_t sender_ip[4], const uint8_t sender_mac[6]) {
    if (!inited || !S.gateway_ip) return 1;
    const uint8_t* gw = S.gateway_ip();
    if (!gw) return 1;
    if (memcmp(sender_ip, gw, 4)) return 1;                    // not about the gateway
    if (!gw_pinned) {
        memcpy(gw_mac_pinned, sender_mac, 6);
        gw_pinned = 1;
        char b[80]; sb s; sb_init(&s, b, sizeof b);
        sb_raw(&s, "[bw] gateway "); sb_ip(&s, gw);
        sb_raw(&s, " at "); sb_mac(&s, sender_mac);
        sb_raw(&s, " pinned");
        log_cls(TL_INFO, b);
        recompute_tier();                                      // may flip us to dev posture (QEMU)
        return 1;
    }
    if (memcmp(sender_mac, gw_mac_pinned, 6)) {
        hard_alarm("gateway ARP identity changed");
        return 0;
    }
    return 1;
}

void bw_arp_seen(const uint8_t sender_ip[4], const uint8_t sender_mac[6], int for_us_reply) {
    if (!inited || for_us_reply || !S.gateway_ip) return;      // replies-for-us are the pin check's job
    const uint8_t* gw = S.gateway_ip();
    if (!gw || memcmp(sender_ip, gw, 4)) return;
    if (gw_pinned && memcmp(sender_mac, gw_mac_pinned, 6))
        hard_alarm("the gateway announced a different MAC");
}

void bw_icmp_redirect(const uint8_t from_ip[4]) {
    if (!inited) return;
    C.icmp_redir++;
    char b[72]; sb s; sb_init(&s, b, sizeof b);
    sb_raw(&s, "[bw] ICMP redirect from "); sb_ip(&s, from_ip);
    sb_raw(&s, " ignored");
    log_cls(TL_ICMPRED, b);
}

// ------------------------------------------------------------------- DNS policy
static struct { uint32_t h; uint32_t ip; uint8_t doh, used; } obs[BW_DNS_OBS];

static uint32_t fnv32(const char* s) {
    uint32_t h = 2166136261u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

int bw_plain_dns_ok(void) {
    if (!inited) return 1;
    if (cur_tier <= BW_TIER_HOME) return 1;
    return portal_allow;
}

void bw_dns_refused(void) {
    if (inited) C.dns_refused++;
}

// A plain-UDP answer that disagrees with a DoH answer for the same name is
// recorded as an alarm — but only outright poison (bogons: zero, loopback,
// RFC1918/link-local/CGNAT) is DROPPED. Different legit answers (CDN
// round-robin, geo edges) must keep flowing; the alarm is the telemetry.
static int ip_is_bogon(uint32_t be) {
    uint8_t a = (uint8_t)(be >> 24), b = (uint8_t)((be >> 16) & 255);
    if (be == 0 || a == 127 || a == 10) return 1;
    if (a == 169 && b == 254) return 1;
    if (a == 172 && b >= 16 && b <= 31) return 1;
    if (a == 192 && b == 168) return 1;
    if (a == 100 && b >= 64 && b <= 127) return 1;
    return 0;
}

int bw_dns_answer(int udp, const char* host, uint32_t ip_be) {
    if (!inited || !host || !host[0]) return 1;
    uint32_t h = fnv32(host);
    int slot = -1;
    for (int i = 0; i < BW_DNS_OBS; i++)
        if (obs[i].used && obs[i].h == h) { slot = i; break; }
    if (slot < 0) {
        if (!udp) {                                            // only DoH answers create entries
            for (int i = 0; i < BW_DNS_OBS; i++) if (!obs[i].used) { slot = i; break; }
            if (slot < 0) {                                    // overwrite the weakest (non-DoH) entry
                for (int i = 0; i < BW_DNS_OBS; i++) if (!obs[i].doh) { slot = i; break; }
                if (slot < 0) slot = 0;
            }
            obs[slot].used = 1; obs[slot].h = h; obs[slot].doh = 1;
        } else return 1;                                       // a plain answer we never cross-checked: apply
    }
    if (!udp) { obs[slot].ip = ip_be; obs[slot].doh = 1; return 1; }
    if (obs[slot].doh && obs[slot].ip != ip_be) {
        C.dns_conflict++;
        char b[128]; sb s; sb_init(&s, b, sizeof b);
        sb_raw(&s, "[bw] alarm: UDP DNS for ");
        while (*host && s.p < s.e - 48) sb_ch(&s, *host++);
        sb_raw(&s, " diverges from DoH");
        if (ip_is_bogon(ip_be)) {
            sb_raw(&s, " (poison) — dropped");
            log_cls(TL_DNSDIV, b);
            return 0;
        }
        log_cls(TL_DNSDIV, b);                                 // different legit edge: let it through
        obs[slot].ip = ip_be;
        return 1;
    }
    obs[slot].ip = ip_be;
    return 1;
}

// ------------------------------------------------------------------- fetch policy
static struct { uint32_t h; uint8_t used; } tls_seen[BW_TLS_SEEN];

void bw_note_tls(const char* host) {
    if (!inited || !host || !host[0]) return;
    uint32_t h = fnv32(host);
    for (int i = 0; i < BW_TLS_SEEN; i++)
        if (tls_seen[i].used && tls_seen[i].h == h) return;
    for (int i = 0; i < BW_TLS_SEEN; i++)
        if (!tls_seen[i].used) { tls_seen[i].used = 1; tls_seen[i].h = h; return; }
    memmove(tls_seen, tls_seen + 1, sizeof tls_seen - sizeof tls_seen[0]);
    tls_seen[BW_TLS_SEEN - 1].used = 1;
    tls_seen[BW_TLS_SEEN - 1].h = h;
}

static int tls_seen_has(const char* host) {
    uint32_t h = fnv32(host);
    for (int i = 0; i < BW_TLS_SEEN; i++)
        if (tls_seen[i].used && tls_seen[i].h == h) return 1;
    return 0;
}

static int probe_exempt(const char* host) {
    return !strncmp(host, probe_host, 40);
}

int bw_fetch_verdict(const char* host, int https, int nav) {
    if (!inited || https || !host || !host[0]) return 0;
    if (probe_exempt(host)) return 0;                          // our own portal probe rides plain HTTP
    if (tls_seen_has(host)) {
        C.downgrade++;
        char b[96]; sb s; sb_init(&s, b, sizeof b);
        sb_raw(&s, "[bw] alarm: ");
        while (*host && s.p < s.e - 44) sb_ch(&s, *host++);
        sb_raw(&s, " spoke TLS earlier — plain HTTP refused");
        log_cls(TL_DNGRADE, b);
        return 1;
    }
    if (nav && cur_tier >= BW_TIER_UNKNOWN && p_state != P_ACTIVE) {
        C.plain_doc++;
        char b[96]; sb s; sb_init(&s, b, sizeof b);
        sb_raw(&s, "[bw] plain HTTP document refused (");
        sb_raw(&s, bw_tier_name(cur_tier));
        sb_raw(&s, ") ");
        while (*host && s.p < s.e) sb_ch(&s, *host++);
        log_cls(TL_HTTPDOC, b);
        return 1;
    }
    return 0;
}

// ------------------------------------------------------------------- Wi-Fi trust machine
static void day_note(struct bw_net* r) {
    uint32_t today = S.day_now ? S.day_now() : 0;
    if (!today) today = (1u << 30) | (g_ticks() / 18000);      // broken RTC: 30-minute uptime buckets
                                                             // (a wrong clock degrades to "needs sustained
                                                             // use", never to "never trusts")
    // drop decayed stamps
    int w = 0;
    for (int i = 0; i < r->ndays; i++)
        if (r->days[i] + BW_DAY_DECAY >= today) r->days[w++] = r->days[i];
    r->ndays = (uint8_t)w;
    for (int i = 0; i < r->ndays; i++)
        if (r->days[i] == today) { r->last_day = today; return; }
    if (r->ndays == 8) { memmove(r->days, r->days + 1, 7 * sizeof(uint32_t)); r->ndays = 7; }
    r->days[r->ndays++] = today;
    r->last_day = today;
}

void bw_wifi_attempt(const char* ssid, const uint8_t bssid[6], uint8_t fp, int open) {
    if (!inited || !ssid || !ssid[0]) return;
    link_wifi = 1;                                             // a Wi-Fi join implies the Wi-Fi link
    strncpy(cur_ssid, ssid, sizeof cur_ssid - 1);
    cur_ssid[sizeof cur_ssid - 1] = 0;
    memcpy(cur_bssid, bssid, 6);
    cur_fp = fp;
    cur_open = open;
    recompute_tier();
}

void bw_wifi_session(const char* ssid, const uint8_t bssid[6], uint8_t fp, int open) {
    if (!inited || !ssid || !ssid[0]) return;
    bw_wifi_attempt(ssid, bssid, fp, open);
    struct bw_net* r = net_find(ssid, bssid);
    if (!r) r = net_alloc(ssid, bssid);

    if (open) {
        r->tier = BW_TIER_PUBLIC;
        r->flags |= NFL_EVERPUB;
        char b[80]; sb s; sb_init(&s, b, sizeof b);
        sb_raw(&s, "[bw] "); sb_raw(&s, ssid);
        sb_raw(&s, " is an open network: public forever");
        log_cls(TL_TRUST, b);
    } else {
        if (r->fp && r->fp != fp) {                            // the AP's security identity changed
            uint8_t old = r->fp;
            int was_home = r->tier == BW_TIER_HOME;
            memset(&r->days, 0, sizeof r->days);
            r->ndays = 0; r->sessions = 0; r->tier = BW_TIER_UNKNOWN;
            if (r->alarms < 200) r->alarms++;
            r->fp = fp;
            char b[96]; sb s; sb_init(&s, b, sizeof b);
            sb_raw(&s, "[bw] alarm: "); sb_raw(&s, ssid);
            sb_raw(&s, " security changed (");
            sb_u(&s, old); sb_raw(&s, "->"); sb_u(&s, fp);
            sb_raw(&s, ")");
            if (was_home) sb_raw(&s, " — home revoked");
            log_cls(TL_TRUST, b);
        } else {
            r->fp = fp;
            if (r->sessions < 200) r->sessions++;
            day_note(r);
            if (r->tier != BW_TIER_HOME && r->alarms == 0 &&
                r->sessions >= BW_SESS_NEED && r->ndays >= BW_DAYS_NEED) {
                r->tier = BW_TIER_HOME;
                char b[80]; sb s; sb_init(&s, b, sizeof b);
                sb_raw(&s, "[bw] trust: "); sb_raw(&s, ssid);
                sb_raw(&s, " -> home (");
                sb_u(&s, r->sessions); sb_raw(&s, " sessions, ");
                sb_u(&s, r->ndays); sb_raw(&s, " days)");
                log_cls(TL_TRUST, b);
            }
        }
    }
    recompute_tier();
    db_dirty = 1;
    db_save();
}

void bw_wifi_deauth(void) {
    if (!inited) return;
    C.deauths++;
    uint32_t t = g_ticks();
    if (t - deauth_first > BW_DEAUTH_WINDOW) { deauth_first = t; deauth_count = 0; }
    if (++deauth_count == BW_DEAUTH_LIMIT) {
        char b[72]; sb s; sb_init(&s, b, sizeof b);
        sb_raw(&s, "[bw] deauth storm on ");
        sb_raw(&s, cur_ssid[0] ? cur_ssid : "?");
        sb_raw(&s, " — the link is being attacked or is failing");
        log_cls(TL_DEAUTH, b);
    }
}

static int no_macrand;                                     // `nomacrand`: the driver opt-out
void bw_set_nomacrand(int on) { no_macrand = on; }         // survives bw_init on purpose (set before net_init)

int bw_wifi_mac_for(const char* ssid, uint8_t out[6]) {
    if (!inited || !ssid || !ssid[0] || no_macrand) return 0;
    int slot = -1;
    for (int i = 0; i < BW_MAX_PMACS; i++)
        if (pmacs[i].used && !strncmp(pmacs[i].ssid, ssid, sizeof pmacs[i].ssid)) { slot = i; break; }
    if (slot < 0) {
        for (int i = 0; i < BW_MAX_PMACS; i++) if (!pmacs[i].used) { slot = i; break; }
        if (slot < 0) slot = (int)(fnv32(ssid) % BW_MAX_PMACS);   // recycle: the same ssid keeps the same slot
        memset(&pmacs[slot], 0, sizeof pmacs[slot]);
        pmacs[slot].used = 1;
        strncpy(pmacs[slot].ssid, ssid, sizeof pmacs[slot].ssid - 1);
        if (S.rand_fn && S.rand_fn(pmacs[slot].mac, 6)) {
            /* CPRNG bytes */
        } else {                                                  // generator not seeded yet: mix what we have
            uint32_t x = fnv32(ssid) ^ (g_ticks() * 2654435761u);
            for (int i = 0; i < 6; i++) { x = x * 1664525u + 1013904223u; pmacs[slot].mac[i] = (uint8_t)(x >> 24); }
        }
        pmacs[slot].mac[0] = (uint8_t)((pmacs[slot].mac[0] & 0xfc) | 0x02);   // locally administered, unicast
        db_dirty = 1;
        db_save();
    }
    memcpy(out, pmacs[slot].mac, 6);
    return 1;
}

// ------------------------------------------------------------------- shell reporting
int bw_status(char* out, int cap) {
    if (!out || cap <= 0) return 0;
    sb s; sb_init(&s, out, cap);
    sb_raw(&s, "blackwall: tier ");
    sb_raw(&s, bw_tier_name(cur_tier));
    sb_raw(&s, " ("); sb_raw(&s, cur_reason); sb_raw(&s, ")\n");
    sb_raw(&s, "link: "); sb_raw(&s, have_link ? (link_wifi ? "wifi" : "ethernet") : "none");
    sb_raw(&s, " gw "); sb_ip(&s, link_gw);
    sb_raw(&s, " plain-dns "); sb_raw(&s, bw_plain_dns_ok() ? "allowed" : "refused");
    sb_raw(&s, " portal "); sb_raw(&s, p_state == P_NONE ? "none" : p_state == P_SUSPECT ? "checking" : p_state == P_ACTIVE ? "portal" : "plain-ok");
    sb_ch(&s, '\n');
    sb_raw(&s, "db: "); sb_u(&s, (uint32_t)nets_count);
    sb_raw(&s, " networks"); sb_raw(&s, db_loaded ? (S.db_write ? ", persisted" : ", ram only") : "");
    sb_ch(&s, '\n');
    sb_raw(&s, "drops: eth "); sb_u(&s, C.rx_len);
    sb_raw(&s, " ip "); sb_u(&s, C.rx_ip);
    sb_raw(&s, " arp "); sb_u(&s, C.rx_arp);
    sb_raw(&s, "\nalarms: spoof "); sb_u(&s, C.arp_spoof);
    sb_raw(&s, " dns-diverge "); sb_u(&s, C.dns_conflict);
    sb_raw(&s, " plain-dns "); sb_u(&s, C.dns_refused);
    sb_raw(&s, " redirect "); sb_u(&s, C.icmp_redir);
    sb_raw(&s, " downgrade "); sb_u(&s, C.downgrade);
    sb_raw(&s, " plain-doc "); sb_u(&s, C.plain_doc);
    sb_raw(&s, " deauth "); sb_u(&s, C.deauths);
    sb_ch(&s, '\n');
    return (int)(s.p - out);
}

int bw_log_tail(char* out, int cap) {
    if (!out || cap <= 0) return 0;
    sb s; sb_init(&s, out, cap);
    sb_raw(&s, "wall log:\n");
    int n = nl_count < 24 ? nl_count : 24;
    for (int i = n; i > 0; i--) {
        int idx = (nl_head - i + BW_LOGN * 4) % BW_LOGN;
        sb_u(&s, nl[idx].tick);
        sb_raw(&s, " ");
        sb_raw(&s, nl[idx].text);
        sb_ch(&s, '\n');
    }
    if (!n) sb_raw(&s, "(empty)\n");
    return (int)(s.p - out);
}

int bw_tiers(char* out, int cap) {
    if (!out || cap <= 0) return 0;
    sb s; sb_init(&s, out, cap);
    sb_raw(&s, "ssid                       bssid            tier    sess days al fl\n");
    int any = 0;
    for (int i = 0; i < BW_MAX_NETS; i++) {
        if (!nets[i].used) continue;
        any = 1;
        char nm[34];
        int k = 0;
        for (const char* p = nets[i].ssid; *p && k < 26; p++) nm[k++] = *p;
        nm[k] = 0;
        sb_raw(&s, nm);
        for (int pad = k; pad < 27; pad++) sb_ch(&s, ' ');
        sb_mac(&s, nets[i].bssid);
        sb_raw(&s, " ");
        const char* t = nets[i].tier == BW_TIER_HOME ? "home  " : nets[i].tier == BW_TIER_PUBLIC ? "public" : "unknow";
        sb_raw(&s, t);
        sb_raw(&s, " ");
        sb_u(&s, nets[i].sessions);
        for (int pad = nets[i].sessions >= 10 ? 1 : 0; pad < 4; pad++) sb_ch(&s, ' ');
        sb_u(&s, nets[i].ndays);
        for (int pad = nets[i].ndays >= 10 ? 1 : 0; pad < 4; pad++) sb_ch(&s, ' ');
        sb_u(&s, nets[i].alarms);
        sb_raw(&s, "  ");
        sb_raw(&s, nets[i].flags & NFL_PORTAL ? "P" : "-");
        sb_raw(&s, nets[i].flags & NFL_EVERPUB ? "O" : "-");
        sb_ch(&s, '\n');
    }
    if (!any) sb_raw(&s, "no networks known\n");
    return (int)(s.p - out);
}

int bw_trust_reset(const char* ssid) {
    if (!inited) return 0;
    int wiped = 0;
    for (int i = 0; i < BW_MAX_NETS; i++) {
        if (!nets[i].used) continue;
        if (ssid && ssid[0] && strncmp(nets[i].ssid, ssid, sizeof nets[i].ssid)) continue;
        net_wipe(&nets[i]);
        wiped++;
    }
    if (wiped) { hostile_latch = 0; recompute_tier(); db_save(); }
    return wiped;
}

#endif // BW_ENABLED
