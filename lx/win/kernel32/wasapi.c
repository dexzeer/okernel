// MMDevice / WASAPI playback (shared mode) for the Windows side: OpenAL Soft's WASAPI backend creates the default
// render endpoint's IAudioClient and streams rendered frames into it; a thread feeds those frames to the kernel's
// sound card through /dev/dsp (48 kHz signed 16-bit stereo).
#include "k32.h"

typedef unsigned long long uint64_t;
typedef long long int64_t;
typedef unsigned int uint32_t;
typedef int int32_t;
typedef short int16_t;
typedef signed char int8_t;

extern HANDLE CreateThread(SECURITY_ATTRIBUTES *sa, SIZE_T stack, DWORD (*fn)(void*), void *param, DWORD flags, DWORD *tid);
extern BOOL SetEvent(HANDLE h);
extern void Sleep(DWORD ms);

#define S_OK 0
#define E_FAIL 0x80004005u
#define E_NOINTERFACE 0x80004002u
#define E_NOTIMPL 0x80004001u
#define E_INVALIDARG 0x80070057u
#define E_OUTOFMEMORY 0x8007000Eu
#define E_NOTFOUND 0x80070490u
#define AUDCLNT_E_UNSUPPORTED_FORMAT 0x88890008u

struct wguid { DWORD Data1; WORD Data2, Data3; BYTE Data4[8]; };
static const struct wguid IID_IUNKNOWN = { 0x00000000u, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const struct wguid IID_MMENUM = { 0xA95664D2u, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } };
static const struct wguid IID_MMDEVICE = { 0xD666063Fu, 0xB81E, 0x4EFC, { 0xAA, 0x87, 0x18, 0x10, 0x35, 0x5E, 0xF0, 0xD0 } };
static const struct wguid IID_MMCOLLECTION = { 0x0BD7A1BEu, 0x7A1A, 0x44DB, { 0x83, 0x97, 0xCC, 0x53, 0x92, 0x38, 0x7B, 0x5D } };
static const struct wguid IID_IAUDIOCLIENT = { 0x1CB9AD4Cu, 0xDBFA, 0x4C32, { 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2 } };
static const struct wguid IID_IAUDIORENDERCLIENT = { 0xF294ACFCu, 0x3146, 0x4483, { 0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2 } };
static const struct wguid IID_IPROPERTYSTORE = { 0x886D8EEBu, 0x8CF2, 0x4446, { 0x8D, 0x02, 0xCD, 0xBA, 0x1D, 0xBD, 0xCF, 0x99 } };
static const unsigned char CLSID_MMENUM_BYTES[16] = { 0x95,0x03,0xDE,0xBC, 0x2F,0xE5, 0x7C,0x46, 0x8E,0x3D, 0xC4,0x57,0x92,0x91,0x69,0x2E };

static int wguid_eq(const void *a, const struct wguid *b) {
    const unsigned char *x = (const unsigned char*)a, *y = (const unsigned char*)b;
    if (!a) return 0;
    for (int i = 0; i < 16; i++) if (x[i] != y[i]) return 0;
    return 1;
}

static int guid_bytes_eq(const void *a, const unsigned char *b) {
    const unsigned char *x = (const unsigned char*)a;
    if (!a) return 0;
    for (int i = 0; i < 16; i++) if (x[i] != b[i]) return 0;
    return 1;
}

enum { MAX_RING = 1 << 18 };
struct audio_client;

struct render_client {
    void **lpVtbl;
    LONG refs;
    struct audio_client *ac;
};

struct audio_client {
    void **lpVtbl;
    LONG refs;
    volatile int started;
    HANDLE event;
    BYTE *ring, *stage;
    uint32_t cap, pad, read_pos, write_pos;
    uint32_t stage_len;
    int rate, chans, bits, bps, block, is_float;
    int thread_started;
    long dsp_fd;
    int dsp_tried;
    struct render_client render;
    volatile int lock;
};

// ---- per-object lock uses the client's lock (interfaces keep a pointer to the client) --------------------------------

static void cli_lock(struct audio_client *ac) { k32_spin_lock(&ac->lock); }
static void cli_unlock(struct audio_client *ac) { k32_spin_unlock(&ac->lock); }

static void fmt_from_wfx(struct audio_client *ac, const void *wfx) {
    if (!wfx) return;
    const WORD *w = (const WORD*)wfx;
    WORD tag = w[0], ch = w[1];
    const DWORD *d = (const DWORD*)((const BYTE*)wfx + 4);
    DWORD rate = d[0];
    WORD block = *(const WORD*)((const BYTE*)wfx + 12);
    WORD bits = *(const WORD*)((const BYTE*)wfx + 14);
    WORD cbsize = *(const WORD*)((const BYTE*)wfx + 16);
    ac->is_float = (tag == 3);
    if (tag == 0xFFFE && cbsize >= 22) {
        const struct wguid *sub = (const struct wguid*)((const BYTE*)wfx + 24);
        ac->is_float = (sub->Data1 == 3);
    }
    ac->rate = rate ? (int)rate : 48000;
    ac->chans = ch ? (int)ch : 2;
    ac->bits = bits ? (int)bits : 16;
    ac->bps = ac->bits / 8;
    if (ac->bps < 1 || ac->bps > 4) ac->bps = 2;
    ac->block = block ? (int)block : ac->chans * ac->bps;
    if (ac->block <= 0) ac->block = 4;
}

static int fmt_is_direct(const struct audio_client *ac) {
    return !ac->is_float && ac->rate == 48000 && ac->chans == 2 && ac->bits == 16;
}

static void put_s16_stereo(const struct audio_client *ac, const BYTE *src, uint32_t n, int16_t *dst) {
    for (uint32_t i = 0; i < n; i++) {
        const BYTE *f = src + (SIZE_T)i * ac->block;
        int32_t l = 0, r = 0;
        if (ac->is_float && ac->bps == 4) {
            float fl, fr; memcpy(&fl, f, 4); memcpy(&fr, f, 4);
            if (ac->chans > 1) memcpy(&fr, f + 4, 4);
            if (fl > 1.0f) fl = 1.0f; else if (fl < -1.0f) fl = -1.0f;
            if (fr > 1.0f) fr = 1.0f; else if (fr < -1.0f) fr = -1.0f;
            l = (int32_t)(fl * 32767.0f); r = (int32_t)(fr * 32767.0f);
        } else {
            switch (ac->bps) {
            case 1: l = ((int)src[0] - 128) << 8; break;
            case 2: { int16_t v; memcpy(&v, f, 2); l = v; break; }
            case 3: { int32_t v = (int32_t)f[0] | ((int32_t)f[1] << 8) | ((int32_t)(int8_t)f[2] << 16); l = v >> 8; break; }
            case 4: { int32_t v; memcpy(&v, f, 4); l = v >> 16; break; }
            }
            if (ac->chans > 1) {
                const BYTE *g = f + ac->bps;
                switch (ac->bps) {
                case 1: r = ((int)g[0] - 128) << 8; break;
                case 2: { int16_t v; memcpy(&v, g, 2); r = v; break; }
                case 3: { int32_t v = (int32_t)g[0] | ((int32_t)g[1] << 8) | ((int32_t)(int8_t)g[2] << 16); r = v >> 8; break; }
                case 4: { int32_t v; memcpy(&v, g, 4); r = v >> 16; break; }
                }
            } else r = l;
        }
        dst[i * 2] = (int16_t)l; dst[i * 2 + 1] = (int16_t)r;
    }
}

static DWORD wasapi_thread(void *arg) {
    struct audio_client *ac = (struct audio_client*)arg;
    int16_t out[2 * 960];
    for (;;) {
        cli_lock(ac);
        if (ac->dsp_fd < 0 && !ac->dsp_tried) {
            ac->dsp_tried = 1;
            long fd = SC3(LX_open, "/dev/dsp", 1, 0);
            if (fd >= 0) ac->dsp_fd = fd;
        }
        // Move whatever the mixer queued into the kernel's DSP queue. The kernel's card consumption paces this
        // (its queue is shallow, so a full queue just stops the transfer); no wall-clock math here, so a main-loop
        // iteration longer than the requested device buffer never drops frames or slows the stream down.
        uint32_t moved = 0;
        while (ac->started && ac->pad && ac->dsp_fd >= 0) {
            uint32_t till_end = ac->cap - ac->read_pos;
            uint32_t chunk = ac->pad < till_end ? ac->pad : till_end;
            const BYTE *src = ac->ring + (SIZE_T)ac->read_pos * ac->block;
            uint32_t accepted = 0;
            if (fmt_is_direct(ac)) {
                long ret = SC3(LX_write, ac->dsp_fd, src, (uint32_t)(chunk * 4));
                accepted = ret > 0 ? (uint32_t)ret / 4 : 0;
            } else {
                if (chunk > 960) chunk = 960;
                put_s16_stereo(ac, src, chunk, out);
                long ret = SC3(LX_write, ac->dsp_fd, out, (uint32_t)(chunk * 4));
                accepted = ret > 0 ? (uint32_t)ret / 4 : 0;
            }
            if (accepted > chunk) accepted = chunk;
            if (!accepted) break;
            ac->read_pos += accepted; if (ac->read_pos >= ac->cap) ac->read_pos = 0;
            ac->pad -= accepted;
            moved += accepted;
            if (accepted < chunk) break;             // kernel queue full
        }
        if (moved && ac->event) SetEvent(ac->event);
        cli_unlock(ac);
        Sleep(4);
    }
    return 0;
}

// ---- IAudioRenderClient -----------------------------------------------------------------------------------------------

static LONG rc_qi(void *self, const struct wguid *riid, void **out);
static LONG rc_addref(void *self);
static LONG rc_release(void *self);
static LONG rc_getbuffer(void *self, uint32_t n, BYTE **data);
static LONG rc_releasebuffer(void *self, uint32_t n, DWORD flags);
static void *rc_vtbl[] = { (void*)rc_qi, (void*)rc_addref, (void*)rc_release, (void*)rc_getbuffer, (void*)rc_releasebuffer };

static LONG rc_qi(void *self, const struct wguid *riid, void **out) {
    struct render_client *rc = (struct render_client*)self;
    if (!out || !riid) return E_INVALIDARG;
    if (wguid_eq(riid, &IID_IAUDIORENDERCLIENT) || wguid_eq(riid, &IID_IUNKNOWN)) { *out = rc; rc_addref(rc); return S_OK; }
    *out = 0; return E_NOINTERFACE;
}
static LONG rc_addref(void *self) { struct render_client *rc = (struct render_client*)self; return __sync_add_and_fetch(&rc->refs, 1); }
static LONG rc_release(void *self) { struct render_client *rc = (struct render_client*)self; LONG r = __sync_sub_and_fetch(&rc->refs, 1); if (r <= 0) { /* owned by client */ } return r; }
static LONG rc_getbuffer(void *self, uint32_t n, BYTE **data) {
    struct render_client *rc = (struct render_client*)self;
    struct audio_client *ac = rc->ac;
    if (!data) return E_INVALIDARG;
    cli_lock(ac);
    if (n > ac->cap - ac->pad) { cli_unlock(ac); return E_INVALIDARG; }
    ac->stage_len = n;
    *data = ac->stage;
    cli_unlock(ac);
    return S_OK;
}
static LONG rc_releasebuffer(void *self, uint32_t n, DWORD flags) {
    (void)flags;
    struct render_client *rc = (struct render_client*)self;
    struct audio_client *ac = rc->ac;
    cli_lock(ac);
    uint32_t room = ac->cap - ac->pad;
    if (n > room) n = room;
    uint32_t first = ac->cap - ac->write_pos;
    if (first > n) first = n;
    if (first) memcpy(ac->ring + (SIZE_T)ac->write_pos * ac->block, ac->stage, (SIZE_T)first * ac->block);
    if (n > first) memcpy(ac->ring, ac->stage + (SIZE_T)first * ac->block, (SIZE_T)(n - first) * ac->block);
    ac->write_pos = (ac->write_pos + n) % ac->cap;
    ac->pad += n;
    cli_unlock(ac);
    return S_OK;
}

// ---- IAudioClient -----------------------------------------------------------------------------------------------------

static LONG ac_qi(void *self, const struct wguid *riid, void **out);
static LONG ac_addref(void *self);
static LONG ac_release(void *self);
static LONG ac_initialize(void *self, int share, DWORD flags, long long dur, long long period, const void *fmt, const void *session);
static LONG ac_getbufsize(void *self, uint32_t *frames);
static LONG ac_getlatency(void *self, long long *lat);
static LONG ac_getpadding(void *self, uint32_t *pad);
static LONG ac_isformatsupported(void *self, int share, const void *fmt, void **closest);
static LONG ac_getmixformat(void *self, void **out);
static LONG ac_getdeviceperiod(void *self, long long *def, long long *minp);
static LONG ac_start(void *self);
static LONG ac_stop(void *self);
static LONG ac_reset(void *self);
static LONG ac_setevent(void *self, HANDLE h);
static LONG ac_getservice(void *self, const struct wguid *riid, void **out);

static void *ac_vtbl[] = {
    (void*)ac_qi, (void*)ac_addref, (void*)ac_release, (void*)ac_initialize, (void*)ac_getbufsize,
    (void*)ac_getlatency, (void*)ac_getpadding, (void*)ac_isformatsupported, (void*)ac_getmixformat,
    (void*)ac_getdeviceperiod, (void*)ac_start, (void*)ac_stop, (void*)ac_reset, (void*)ac_setevent,
    (void*)ac_getservice
};

static LONG ac_qi(void *self, const struct wguid *riid, void **out) {
    struct audio_client *ac = (struct audio_client*)self;
    if (!out || !riid) return E_INVALIDARG;
    if (wguid_eq(riid, &IID_IAUDIOCLIENT) || wguid_eq(riid, &IID_IUNKNOWN)) { *out = ac; ac_addref(ac); return S_OK; }
    *out = 0; return E_NOINTERFACE;
}
static LONG ac_addref(void *self) { return __sync_add_and_fetch(&((struct audio_client*)self)->refs, 1); }
static LONG ac_release(void *self) {
    struct audio_client *ac = (struct audio_client*)self;
    LONG r = __sync_sub_and_fetch(&ac->refs, 1);
    if (r <= 0) {
        // keep thread/buffers alive for the process lifetime if playback was started; games don't churn audio clients
        if (!ac->thread_started) { if (ac->ring) k32_free(ac->ring); if (ac->stage) k32_free(ac->stage); k32_free(ac); }
    }
    return r;
}
static LONG ac_initialize(void *self, int share, DWORD flags, long long dur, long long period, const void *fmt, const void *session) {
    (void)share; (void)flags; (void)period; (void)session;
    struct audio_client *ac = (struct audio_client*)self;
    if (!fmt) return E_INVALIDARG;
    cli_lock(ac);
    fmt_from_wfx(ac, fmt);
    long long frames = dur > 0 ? (dur * ac->rate + 5000000ll) / 10000000ll : 0;
    if (frames < 2400) frames = 2400;               // at least 50 ms: the guest's mixer thread also runs from the desktop loop
    if (frames > MAX_RING) frames = MAX_RING;
    ac->cap = (uint32_t)frames;
    SIZE_T bytes = (SIZE_T)ac->cap * ac->block;
    BYTE *ring = (BYTE*)k32_alloc(bytes), *stage = (BYTE*)k32_alloc(bytes);
    if (!ring || !stage) { if (ring) k32_free(ring); if (stage) k32_free(stage); cli_unlock(ac); return E_OUTOFMEMORY; }
    memset(ring, 0, bytes); memset(stage, 0, bytes);
    if (ac->ring) k32_free(ac->ring);
    if (ac->stage) k32_free(ac->stage);
    ac->ring = ring; ac->stage = stage;
    ac->pad = 0; ac->read_pos = ac->write_pos = 0;
    cli_unlock(ac);
    return S_OK;
}
static LONG ac_getbufsize(void *self, uint32_t *frames) {
    struct audio_client *ac = (struct audio_client*)self;
    if (!frames) return E_INVALIDARG;
    *frames = ac->cap;
    return S_OK;
}
static LONG ac_getlatency(void *self, long long *lat) { (void)self; if (lat) *lat = 0; return S_OK; }
static LONG ac_getpadding(void *self, uint32_t *pad) {
    struct audio_client *ac = (struct audio_client*)self;
    if (!pad) return E_INVALIDARG;
    cli_lock(ac);
    *pad = ac->pad;
    cli_unlock(ac);
    return S_OK;
}
static int fmt_supported(const void *wfx) {
    if (!wfx) return 0;
    const WORD *w = (const WORD*)wfx;
    WORD tag = w[0], ch = w[1];
    DWORD rate = *(const DWORD*)((const BYTE*)wfx + 4);
    WORD bits = *(const WORD*)((const BYTE*)wfx + 14);
    WORD cbsize = *(const WORD*)((const BYTE*)wfx + 16);
    if (ch != 2 || rate != 48000 || bits != 16) return 0;
    if (tag == 1) return 1;
    if (tag == 0xFFFE && cbsize >= 22) {
        const struct wguid *sub = (const struct wguid*)((const BYTE*)wfx + 24);
        return sub->Data1 == 1;                 // KSDATAFORMAT_SUBTYPE_PCM
    }
    return 0;
}
static LONG ac_isformatsupported(void *self, int share, const void *fmt, void **closest) {
    (void)self; (void)share;
    if (closest) *closest = 0;
    return fmt_supported(fmt) ? S_OK : AUDCLNT_E_UNSUPPORTED_FORMAT;
}
static LONG ac_getmixformat(void *self, void **out) {
    (void)self;
    if (!out) return E_INVALIDARG;
    BYTE *p = (BYTE*)k32_alloc(40);
    if (!p) return E_OUTOFMEMORY;
    memset(p, 0, 40);
    WORD *w = (WORD*)p;
    w[0] = 1;                 // WAVE_FORMAT_PCM
    w[1] = 2;                 // channels
    *(DWORD*)(p + 4) = 48000;
    *(DWORD*)(p + 8) = 48000 * 4;
    w[6] = 4;                 // block align
    w[7] = 16;                // bits
    w[8] = 0;                 // cbSize
    *out = p;
    return S_OK;
}
static LONG ac_getdeviceperiod(void *self, long long *def, long long *minp) {
    (void)self;
    if (def) *def = 100000;   // 10 ms in 100 ns units
    if (minp) *minp = 100000;
    return S_OK;
}
static LONG ac_start(void *self) {
    struct audio_client *ac = (struct audio_client*)self;
    cli_lock(ac);
    ac->started = 1;
    if (!ac->thread_started) {
        ac->thread_started = 1;
        DWORD tid = 0;
        CreateThread(0, 0, wasapi_thread, ac, 0, &tid);
    }
    cli_unlock(ac);
    return S_OK;
}
static LONG ac_stop(void *self) { struct audio_client *ac = (struct audio_client*)self; cli_lock(ac); ac->started = 0; cli_unlock(ac); return S_OK; }
static LONG ac_reset(void *self) { struct audio_client *ac = (struct audio_client*)self; cli_lock(ac); ac->pad = 0; ac->read_pos = ac->write_pos = 0; cli_unlock(ac); return S_OK; }
static LONG ac_setevent(void *self, HANDLE h) { struct audio_client *ac = (struct audio_client*)self; cli_lock(ac); ac->event = h; cli_unlock(ac); return S_OK; }
static LONG ac_getservice(void *self, const struct wguid *riid, void **out) {
    struct audio_client *ac = (struct audio_client*)self;
    if (!riid || !out) return E_INVALIDARG;
    if (wguid_eq(riid, &IID_IAUDIORENDERCLIENT)) {
        ac->render.lpVtbl = rc_vtbl;
        ac->render.ac = ac;
        ac->render.refs = 1;
        *out = &ac->render;
        return S_OK;
    }
    *out = 0;
    return E_NOINTERFACE;
}

// ---- IMMDevice / IMMDeviceCollection / IMMDeviceEnumerator / IPropertyStore -----------------------------------------

struct mm_device { void **lpVtbl; LONG refs; };
struct mm_enum { void **lpVtbl; LONG refs; };
struct mm_coll { void **lpVtbl; LONG refs; };
struct mm_props { void **lpVtbl; LONG refs; };

static void *ac_new(void) {
    struct audio_client *ac = (struct audio_client*)k32_alloc(sizeof *ac);
    if (!ac) return 0;
    memset(ac, 0, sizeof *ac);
    ac->lpVtbl = ac_vtbl;
    ac->refs = 1;
    ac->dsp_fd = -1;
    return ac;
}

static LONG dev_qi(void *self, const struct wguid *riid, void **out);
static LONG dev_addref(void *self);
static LONG dev_release(void *self);
static LONG dev_activate(void *self, const struct wguid *riid, DWORD ctx, void *params, void **out);
static LONG dev_openprops(void *self, DWORD access, void **out);
static LONG dev_getid(void *self, void **out);
static LONG dev_getstate(void *self, DWORD *st);
static void *dev_vtbl[] = { (void*)dev_qi, (void*)dev_addref, (void*)dev_release, (void*)dev_activate, (void*)dev_openprops, (void*)dev_getid, (void*)dev_getstate };

static LONG dev_qi(void *self, const struct wguid *riid, void **out) {
    if (!out || !riid) return E_INVALIDARG;
    if (wguid_eq(riid, &IID_MMDEVICE) || wguid_eq(riid, &IID_IUNKNOWN)) { *out = self; dev_addref(self); return S_OK; }
    *out = 0; return E_NOINTERFACE;
}
static LONG dev_addref(void *self) { return __sync_add_and_fetch(&((struct mm_device*)self)->refs, 1); }
static LONG dev_release(void *self) { struct mm_device *d = (struct mm_device*)self; LONG r = __sync_sub_and_fetch(&d->refs, 1); if (r <= 0) k32_free(d); return r; }
static LONG dev_activate(void *self, const struct wguid *riid, DWORD ctx, void *params, void **out) {
    (void)self; (void)ctx; (void)params;
    if (!out || !riid) return E_INVALIDARG;
    if (wguid_eq(riid, &IID_IAUDIOCLIENT)) { *out = ac_new(); return *out ? S_OK : E_OUTOFMEMORY; }
    *out = 0;
    return E_NOINTERFACE;
}

static const WCHAR *propkey_fmt_str = L"okernel";
static LONG props_qi(void *self, const struct wguid *riid, void **out);
static LONG props_addref(void *self);
static LONG props_release(void *self);
static LONG props_getcount(void *self, DWORD *n);
static LONG props_getat(void *self, DWORD i, void *key);
static LONG props_getvalue(void *self, const void *key, void *pv);
static LONG props_setvalue(void *self, const void *key, const void *pv);
static LONG props_commit(void *self);
static void *props_vtbl[] = { (void*)props_qi, (void*)props_addref, (void*)props_release, (void*)props_getcount, (void*)props_getat, (void*)props_getvalue, (void*)props_setvalue, (void*)props_commit };

static LONG props_qi(void *self, const struct wguid *riid, void **out) {
    if (!out || !riid) return E_INVALIDARG;
    if (wguid_eq(riid, &IID_IPROPERTYSTORE) || wguid_eq(riid, &IID_IUNKNOWN)) { *out = self; props_addref(self); return S_OK; }
    *out = 0; return E_NOINTERFACE;
}
static LONG props_addref(void *self) { return __sync_add_and_fetch(&((struct mm_props*)self)->refs, 1); }
static LONG props_release(void *self) { struct mm_props *p = (struct mm_props*)self; LONG r = __sync_sub_and_fetch(&p->refs, 1); if (r <= 0) k32_free(p); return r; }
static LONG props_getcount(void *self, DWORD *n) { (void)self; if (n) *n = 0; return S_OK; }
static LONG props_getat(void *self, DWORD i, void *key) { (void)self; (void)i; (void)key; return E_NOTIMPL; }
static LONG props_getvalue(void *self, const void *key, void *pv) {
    (void)self;
    if (!key || !pv) return E_INVALIDARG;
    const DWORD *k = (const DWORD*)key;         // PROPERTYKEY: fmtid[16], pid at +16
    memset(pv, 0, 32);
    WORD *vt = (WORD*)pv;
    if (k[0] == 0xA45C254Eu && k[4] == 14) {    // DEVPKEY_Device_FriendlyName
        *vt = 31;                               // VT_LPWSTR
        WCHAR *s = (WCHAR*)k32_alloc(32);
        if (!s) return E_OUTOFMEMORY;
        int i = 0; for (const WCHAR *q = L"okernel sound"; *q; q++) s[i++] = *q; s[i] = 0;
        *(WCHAR**)((BYTE*)pv + 8) = s;
        return S_OK;
    }
    if (k[0] == 0x1DA5D803u && k[4] == 4) {     // PKEY_AudioEndpoint_GUID
        *vt = 31;
        WCHAR *s = (WCHAR*)k32_alloc(80);
        if (!s) return E_OUTOFMEMORY;
        int i = 0; for (const WCHAR *q = L"{20000000-0000-4000-9000-000000000001}"; *q; q++) s[i++] = *q; s[i] = 0;
        *(WCHAR**)((BYTE*)pv + 8) = s;
        return S_OK;
    }
    if (k[0] == 0x1DA5D803u && k[4] == 0) {     // PKEY_AudioEndpoint_FormFactor (Speakers = 1)
        *vt = 19;                               // VT_UI4
        *(DWORD*)((BYTE*)pv + 8) = 1;
        return S_OK;
    }
    return E_FAIL;
}
static LONG props_setvalue(void *self, const void *key, const void *pv) { (void)self; (void)key; (void)pv; return E_NOTIMPL; }
static LONG props_commit(void *self) { (void)self; return S_OK; }

static LONG dev_openprops(void *self, DWORD access, void **out) {
    (void)self; (void)access;
    if (!out) return E_INVALIDARG;
    struct mm_props *p = (struct mm_props*)k32_alloc(sizeof *p);
    if (!p) return E_OUTOFMEMORY;
    p->lpVtbl = props_vtbl; p->refs = 1;
    *out = p;
    return S_OK;
}
static LONG dev_getid(void *self, void **out) {
    (void)self;
    if (!out) return E_INVALIDARG;
    WCHAR *s = (WCHAR*)k32_alloc(64);
    if (!s) return E_OUTOFMEMORY;
    int i = 0; for (const WCHAR *q = L"{20000000-0000-4000-9000-000000000001}"; *q; q++) s[i++] = *q; s[i] = 0;
    *out = s;
    return S_OK;
}
static LONG dev_getstate(void *self, DWORD *st) { (void)self; if (st) *st = 1; return S_OK; }

static struct mm_device *new_device(void) {
    struct mm_device *d = (struct mm_device*)k32_alloc(sizeof *d);
    if (!d) return 0;
    d->lpVtbl = dev_vtbl; d->refs = 1;
    return d;
}

static LONG coll_qi(void *self, const struct wguid *riid, void **out);
static LONG coll_addref(void *self);
static LONG coll_release(void *self);
static LONG coll_getcount(void *self, UINT *n);
static LONG coll_item(void *self, UINT i, void **out);
static void *coll_vtbl[] = { (void*)coll_qi, (void*)coll_addref, (void*)coll_release, (void*)coll_getcount, (void*)coll_item };
static LONG coll_qi(void *self, const struct wguid *riid, void **out) {
    if (!out || !riid) return E_INVALIDARG;
    if (wguid_eq(riid, &IID_MMCOLLECTION) || wguid_eq(riid, &IID_IUNKNOWN)) { *out = self; coll_addref(self); return S_OK; }
    *out = 0; return E_NOINTERFACE;
}
static LONG coll_addref(void *self) { return __sync_add_and_fetch(&((struct mm_coll*)self)->refs, 1); }
static LONG coll_release(void *self) { struct mm_coll *c = (struct mm_coll*)self; LONG r = __sync_sub_and_fetch(&c->refs, 1); if (r <= 0) k32_free(c); return r; }
static LONG coll_getcount(void *self, UINT *n) { (void)self; if (n) *n = 1; return S_OK; }
static LONG coll_item(void *self, UINT i, void **out) {
    (void)self;
    if (!out) return E_INVALIDARG;
    if (i != 0) { *out = 0; return E_INVALIDARG; }
    *out = new_device();
    return *out ? S_OK : E_OUTOFMEMORY;
}

static LONG en_qi(void *self, const struct wguid *riid, void **out);
static LONG en_addref(void *self);
static LONG en_release(void *self);
static LONG en_enum(void *self, int flow, DWORD mask, void **out);
static LONG en_default(void *self, int flow, int role, void **out);
static LONG en_getdev(void *self, const WCHAR *id, void **out);
static LONG en_reg(void *self, void *cb) { (void)self; (void)cb; return S_OK; }
static LONG en_unreg(void *self, void *cb) { (void)self; (void)cb; return S_OK; }
static void *en_vtbl[] = { (void*)en_qi, (void*)en_addref, (void*)en_release, (void*)en_enum, (void*)en_default, (void*)en_getdev, (void*)en_reg, (void*)en_unreg };

static LONG en_qi(void *self, const struct wguid *riid, void **out) {
    if (!out || !riid) return E_INVALIDARG;
    if (wguid_eq(riid, &IID_MMENUM) || wguid_eq(riid, &IID_IUNKNOWN)) { *out = self; en_addref(self); return S_OK; }
    *out = 0; return E_NOINTERFACE;
}
static LONG en_addref(void *self) { return __sync_add_and_fetch(&((struct mm_enum*)self)->refs, 1); }
static LONG en_release(void *self) { struct mm_enum *e = (struct mm_enum*)self; LONG r = __sync_sub_and_fetch(&e->refs, 1); if (r <= 0) k32_free(e); return r; }
static LONG en_enum(void *self, int flow, DWORD mask, void **out) {
    (void)self; (void)mask;
    if (!out) return E_INVALIDARG;
    if (flow != 0) { *out = 0; return E_NOTFOUND; }
    struct mm_coll *c = (struct mm_coll*)k32_alloc(sizeof *c);
    if (!c) return E_OUTOFMEMORY;
    c->lpVtbl = coll_vtbl; c->refs = 1;
    *out = c;
    return S_OK;
}
static LONG en_default(void *self, int flow, int role, void **out) {
    (void)self; (void)role;
    if (!out) return E_INVALIDARG;
    if (flow != 0) { *out = 0; return E_NOTFOUND; }
    *out = new_device();
    return *out ? S_OK : E_OUTOFMEMORY;
}
static LONG en_getdev(void *self, const WCHAR *id, void **out) {
    (void)self; (void)id;
    if (!out) return E_INVALIDARG;
    *out = new_device();
    return *out ? S_OK : E_OUTOFMEMORY;
}

void *k32_mmdev_create(const void *iid) {
    if (!wguid_eq(iid, &IID_MMENUM) && !wguid_eq(iid, &IID_IUNKNOWN)) return 0;
    struct mm_enum *e = (struct mm_enum*)k32_alloc(sizeof *e);
    if (!e) return 0;
    e->lpVtbl = en_vtbl; e->refs = 1;
    return e;
}

int k32_is_clsid_mmdev(const void *clsid) { return guid_bytes_eq(clsid, CLSID_MMENUM_BYTES); }
