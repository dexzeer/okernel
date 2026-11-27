#ifndef BW_H
#define BW_H
//
// The Blackwall — the always-on network security layer.
//
// One engine below every consumer (okai, DoH, mplay, fetch), two choke points
// in the stack: bw_rx_frame() at the top of handle_packet() (both the e1000
// and the Wi-Fi adapter funnel there) and the fetch/transport policy hooks.
// It never asks whether to run: only HOW strictly, per network posture.
//
// Postures (tiers):
//   dev      — QEMU user-mode networking (gateway 10.0.2.2): the test harness;
//              everything allowed, still logged.
//   home     — earned: >= 8 successful sessions across >= 4 distinct days on
//              the same (SSID, BSSID) with an unchanged security fingerprint,
//              zero hard alarms, never a portal. Relaxes only LOCAL rules:
//              gateway DNS, plain HTTP. Egress hygiene never relaxes.
//   unknown  — every other network (wired included). DoH only (plain UDP :53
//              refused), plain-HTTP documents refused, ARP/DHCP pinned.
//   public   — open networks and anything that ever showed a captive portal.
//              Unknown-tier rules + permanently barred from trust escalation.
//   hostile  — a hard alarm fired on this connection (gateway ARP changed, TLS
//              downgrade). Runtime only; a fresh lease/session clears it.
//
// Egress hygiene is tier-independent by design: the trust machine can only
// relax how much we trust the LAN itself, never what leaves the machine.
//
// Storage: one flat VFS file ("bw.db") written through to OKPFS1 by the fs
// layer when a disk is present, RAM-only otherwise (live ISO boots start at
// unknown every time — by design).
//
// Everything here is freestanding C: all kernel services (clock, ticks,
// gateway, DB storage, the portal's HTTP probe, DoH state) are injected with
// bw_set_services(), so tests/bw tests can build the file on the host.

#ifdef BW_ENABLED

#include <stdint.h>

#define BW_TIER_DEV     0
#define BW_TIER_HOME    1
#define BW_TIER_UNKNOWN 2
#define BW_TIER_PUBLIC  3
#define BW_TIER_HOSTILE 4

const char* bw_tier_name(int t);
int bw_tier(void);                       // the current posture

// ---- lifecycle ----
void bw_init(void);                      // in-memory state; the DB loads lazily on the first poll
void bw_set_log_sink(void (*fn)(const char* line));   // kernel: serial; tests: stdout (NULL = ring only)
// The services are all mandatory for a wired-up kernel; tests provide fakes.
void bw_set_services(uint32_t (*ticks)(void),          // 100 Hz tick
                     uint32_t (*day_now)(void),        // days since epoch, 0 = clock untrusted
                     const uint8_t* (*gateway_ip)(void),
                     int (*gw_mac)(uint8_t out[6]),    // 1 = resolved
                     int (*db_read)(uint8_t* buf, int cap),
                     int (*db_write)(const uint8_t* d, int len),
                     int (*probe_begin)(const char* host, const char* path),
                     int (*probe_status)(int h),
                     const char* (*probe_body)(int h, int* len),
                     void (*probe_end)(int h),
                     int (*doh_down)(void),            // 1 while DoH is enabled but unreachable
                     int (*rand_fn)(uint8_t* out, int n));  // 1 = random bytes (the CPRNG)
void bw_poll(void);                      // main loop: lazy DB load, flush, the portal state machine

// ---- packet sanity (the RX gate: 1 = pass, 0 = drop) ----
int  bw_rx_frame(const uint8_t* f, uint32_t len);
void bw_tx_frame(const uint8_t* f, uint32_t len);     // audit only: never drops

// ---- events from the stack ----
void bw_note_dhcp(const uint8_t gw_ip[4], int wifi_link);   // lease committed: link class + posture recompute
void bw_link_down(void);                               // the Wi-Fi link went away
int  bw_arp_reply(const uint8_t sender_ip[4], const uint8_t sender_mac[6]);
     // 1 = cache it; 0 = refuse (the gateway's MAC changed — spoof)
void bw_arp_seen(const uint8_t sender_ip[4], const uint8_t sender_mac[6], int for_us_reply);
void bw_icmp_redirect(const uint8_t from_ip[4]);       // type-5 seen (logged; still ignored)
int  bw_dns_answer(int udp, const char* host, uint32_t ip_be);
     // 1 = apply; 0 = drop. DoH answers are recorded; a plain-UDP answer that
     // diverges from one is an alarm, and is dropped when it is outright
     // poison (bogons) — different legit edges (CDN round-robin) flow.
int  bw_plain_dns_ok(void);                            // may a plain UDP :53 query go out now
void bw_dns_refused(void);                             // counts a refused plain-DNS query
void bw_note_tls(const char* host);                    // a host completed a verified TLS handshake
int  bw_fetch_verdict(const char* host, int https, int nav);
     // 0 = allow; 1 = block (TLS downgrade, or a plain-HTTP document off home/dev)

// ---- Wi-Fi trust machine ----
void bw_wifi_attempt(const char* ssid, const uint8_t bssid[6], uint8_t fp, int open);
void bw_wifi_session(const char* ssid, const uint8_t bssid[6], uint8_t fp, int open);
     // keys installed (or an open network joined): counts toward trust
void bw_wifi_deauth(void);                             // the AP ended the connection
int  bw_wifi_mac_for(const char* ssid, uint8_t out[6]);
     // MAC randomization: 1 = use this persistent pseudo-MAC for the SSID
     // (locally administered, generated once, stored in the DB — the same
     // identity every time we meet that network, different per network).
void bw_set_nomacrand(int on);
     // `nomacrand` on the command line: stop handing out pseudo-MACs (the
     // register-write path has only ever been exercised via this feature).

// ---- shell reporting (terse) ----
int bw_status(char* out, int cap);
int bw_log_tail(char* out, int cap);
int bw_tiers(char* out, int cap);
int bw_trust_reset(const char* ssid);                  // "" or 0 = every record; returns records wiped

#endif // BW_ENABLED
#endif // BW_H
