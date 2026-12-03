#ifndef DESYNC_H
#define DESYNC_H
//
// The desync engine — zapret-style TCP anti-DPI transforms.
//
// The Blackwall (bw.c) is a defensive posture layer; it never changes what
// leaves the machine. This engine does: it chops the TLS ClientHello flight
// on the wire so a DPI that does not fully reassemble TCP cannot read the
// SNI, while a correct server reassembles the byte stream untouched.
//
// It is a pure, freestanding planner: ds_plan() turns one ClientHello into an
// ordered list of segments (split / reorder / decoy). The TCP TX path
// (network.c) emits them; the TLS layer never sees this.
//
// Methods (bitmask): split, split2 (isolate the hostname between two cuts),
// disorder (send real segments out of order), fake (prepend a decoy the server
// drops: low TTL and/or bad TCP checksum / out-of-window seq), seqovl (the
// multisplit trick: send the real bytes from `pos` with a decoy ClientHello
// overlapping the sequence space *before* them, so a DPI that reassembles by
// sequence parses the decoy's SNI instead of the real one).
//
// Always on by default with the profile that matches a working zapret recipe
// for TSPU (seqovl, pos=1, decoy SNI www.google.com). `bw desync off` or the
// `nodesync` boot token is the escape hatch.

#include <stdint.h>

#define DS_M_SPLIT     0x01
#define DS_M_DISORDER  0x02
#define DS_M_FAKE      0x04
#define DS_M_SPLIT2    0x08
#define DS_M_SEQOVL    0x10

#define DS_F_BADSUM    0x01
#define DS_F_BADSEQ    0x02

enum { DS_POS_FIXED = 0, DS_POS_SNI = 1, DS_POS_HOST = 2 };

// One emission. Real segments (fake == 0) cover [0, len) with no gaps or
// overlaps; a fake is a decoy the server must drop (not part of the stream).
// ovl > 0 prepends that many decoy bytes to this segment's payload and shifts
// its sequence back by the same amount (seqovl): the server trims the prefix as
// already-received, a DPI parses it as the connection's ClientHello.
struct ds_seg {
    uint32_t off;        // offset into the ClientHello payload
    uint16_t len;        // bytes to put in this segment
    uint16_t ovl;        // decoy bytes prepended to the payload (seqovl)
    uint8_t  flags;      // TCP flags (0 = caller's)
    uint8_t  badsum;     // corrupt the TCP checksum (server drops it)
    uint8_t  fake;       // 1 = decoy, excluded from reassembly
    int8_t   ttl;        // 0 = default (64)
    int32_t  seq_delta;  // added to the sequence number (badseq fakes / seqovl)
};

void ds_init(void);
int  ds_enabled(void);
void ds_set_enabled(int on);
int  ds_configure(const char* spec);      // "on" | "off" | "split2,disorder pos=host ttl=3"
int  ds_status(char* out, int cap);

// 1 if p looks like a complete TLS record carrying a ClientHello.
int  ds_is_client_hello(const uint8_t* p, uint32_t len);
// Offset/length of the first SNI hostname (server_name, host_name) in the
// record. 1 = found, 0 = no SNI / malformed.
int  ds_sni_offset(const uint8_t* p, uint32_t len, uint32_t* host_off, uint32_t* host_len);

// Build the wire plan for this payload. Returns the number of segments written
// (0 = no desync: disabled, not a ClientHello, or too large). Fake segments
// (seg.fake) carry a decoy ClientHello, not bytes from p — the TX path must
// send ds_fake_pad(seg.len) for those.
int  ds_plan(const uint8_t* p, uint32_t len, struct ds_seg* out, int cap);

// The decoy ClientHello the fake segments carry (built from the configured
// decoy SNI, e.g. www.google.com). Valid until the config changes.
const uint8_t* ds_fake(uint32_t* len);

// A decoy ClientHello padded to exactly `n` bytes (n <= 1460), for seqovl.
// Its declared record/handshake lengths cover the whole padding, so a DPI that
// parses TLS records stops inside the decoy instead of walking into the real
// ClientHello. Valid until the config changes.
const uint8_t* ds_fake_pad(uint32_t n, uint32_t* len);

#endif
