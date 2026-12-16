// DirectSound playback for our Windows side. GameMaker's OpenAL loads dsound.dll dynamically and renders into a
// single DirectSound streaming buffer; this implements the COM interfaces it uses and pumps the buffer to the
// kernel's sound card through /dev/dsp (48 kHz signed 16-bit stereo).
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

#define DS_OK 0
#define DSERR_INVALIDPARAM 0x80070057u
#define DSERR_BUFFERLOST 0x88780096u
#define DSERR_NODRIVER 0x88780078u
#define E_NOTIMPL 0x80004001u
#define E_NOINTERFACE 0x80004002u

#define DSBCAPS_PRIMARYBUFFER 0x00000001u
#define DSBCAPS_GLOBALFOCUS 0x00008000u
#define DSBCAPS_GETCURRENTPOSITION2 0x00010000u
#define DSBCAPS_CTRLPOSITIONNOTIFY 0x00000100u
#define DSBPLAY_LOOPING 0x00000001u

struct dguid { DWORD Data1; WORD Data2, Data3; BYTE Data4[8]; };
typedef struct { WORD wFormatTag, nChannels; DWORD nSamplesPerSec, nAvgBytesPerSec; WORD nBlockAlign, wBitsPerSample, cbSize; } d_waveformatex;
typedef struct { d_waveformatex Format; WORD wValidBitsPerSample; DWORD dwChannelMask; struct dguid SubFormat; } d_waveformatextensible;
typedef struct { DWORD dwSize, dwFlags, dwBufferBytes, dwReserved; const void *lpwfxFormat; struct dguid guid3DAlgorithm; } d_bufferdesc;
typedef struct { DWORD dwSize, dwFlags, dwBufferBytes, dwReserved; const void *lpwfxFormat; struct dguid guid3DAlgorithm; } d_caps;
typedef struct { DWORD dwOffset; HANDLE hEventNotify; } d_positionnotify;

static const struct dguid IID_NOTIFY = { 0xB0210783u, 0x89CD, 0x11D0, { 0xA0, 0x8B, 0x00, 0xA0, 0xC9, 0x06, 0x29, 0x10 } };
static const struct dguid IID_BUFFER = { 0x279AFA85u, 0x4981, 0x11CE, { 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60 } };
static const struct dguid IID_BUFFER8 = { 0x6825A449u, 0x7524, 0x4D82, { 0x92, 0x0F, 0x50, 0xE6, 0xAA, 0x18, 0x4E, 0x8E } };
static const struct dguid IID_DSOUND = { 0x279AFA83u, 0x4981, 0x11CE, { 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60 } };
static const struct dguid IID_DSOUND8 = { 0xC50A7E93u, 0xF395, 0x4834, { 0x9E, 0xF6, 0x7F, 0xAE, 0x7E, 0x48, 0x2D, 0x7F } };
static const struct dguid IID_UNKNOWN = { 0x00000000u, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const struct dguid DS_GUID = { 0x4B1E5A20u, 0xC0DE, 0x4F00, { 0x9A, 0x11, 0x4B, 0x1E, 0x5A, 0x20, 0x00, 0x01 } };

static int guid_eq(const struct dguid *a, const struct dguid *b) { const BYTE *x = (const BYTE*)a, *y = (const BYTE*)b; for (unsigned i = 0; i < sizeof *a; i++) if (x[i] != y[i]) return 0; return 1; }

enum { MAX_BUFS = 16, MAX_NOTIFIES = 128, MAX_OUT = 4800 };
struct ds_buf;

struct ds_notify {
    void **lpVtbl;
    struct ds_buf *b;
};

struct ds_buf {
    void **lpVtbl;                    // must be first: COM object
    struct ds_notify notify;          // QueryInterface(IID_IDirectSoundNotify)
    LONG refs;
    int is_primary;
    BYTE *data;
    DWORD bytes;
    DWORD flags;
    int tag, chans, rate, bits, bps, block, is_float;
    volatile LONG playing;
    int looping;
    uint64_t pos_q16;                 // source frames, 16.16
    DWORD notify_n;
    DWORD notify_off[MAX_NOTIFIES];
    HANDLE notify_ev[MAX_NOTIFIES];
    struct ds_buf *next;
};

struct ds_dev {
    void **lpVtbl;
    LONG refs;
};

static volatile int ds_lock;
static struct ds_buf *ds_bufs;
static int ds_thread_started;
static long dsp_fd = -1;
static int dsp_tried;
static long long ds_last_ns;
static uint64_t ds_ns_acc;

static void lock(void) { k32_spin_lock(&ds_lock); }
static void unlock(void) { k32_spin_unlock(&ds_lock); }

// ---- format -----------------------------------------------------------------------------------------------------------

static void set_fmt(struct ds_buf *b, const void *wfx) {
    if (!wfx) return;
    const d_waveformatex *f = (const d_waveformatex*)wfx;
    b->tag = f->wFormatTag;
    b->chans = f->nChannels ? f->nChannels : 2;
    b->rate = f->nSamplesPerSec ? (int)f->nSamplesPerSec : 48000;
    b->bits = f->wBitsPerSample ? f->wBitsPerSample : 16;
    b->is_float = (f->wFormatTag == 3);
    if (f->wFormatTag == 0xFFFE && f->cbSize >= 22) {
        const d_waveformatextensible *e = (const d_waveformatextensible*)wfx;
        b->is_float = (e->SubFormat.Data1 == 3);
        b->tag = b->is_float ? 3 : 1;
    }
    b->bps = b->bits / 8;
    if (b->bps < 1 || b->bps > 4) b->bps = 2;
    b->block = f->nBlockAlign ? f->nBlockAlign : b->chans * b->bps;
    if (b->block <= 0) b->block = 4;
}

static int16_t read_ch(struct ds_buf *b, uint64_t idx, DWORD base, int ch, int wrap) {
    uint64_t total = b->bytes / b->block;
    if (!total) return 0;
    if (idx >= total) {
        if (!wrap) return 0;
        idx %= total;
    }
    const BYTE *p = b->data + idx * b->block + (DWORD)ch * b->bps;
    if ((DWORD)ch * b->bps + b->bps > b->block) p = b->data + idx * b->block;
    if (b->is_float && b->bps == 4) {
        float v; memcpy(&v, p, 4);
        if (v > 1.0f) v = 1.0f; else if (v < -1.0f) v = -1.0f;
        return (int16_t)(v * 32767.0f);
    }
    switch (b->bps) {
    case 1: return (int16_t)(((int)p[0] - 128) << 8);
    case 2: { int16_t v; memcpy(&v, p, 2); return v; }
    case 3: { int32_t v = (int32_t)p[0] | ((int32_t)p[1] << 8) | ((int32_t)(int8_t)p[2] << 16); return (int16_t)(v >> 8); }
    case 4: { int32_t v; memcpy(&v, p, 4); return (int16_t)(v >> 16); }
    }
    (void)base;
    return 0;
}

static void read_at(struct ds_buf *b, uint64_t pos_q16, int32_t *l, int32_t *r) {
    uint64_t total = b->bytes / b->block;
    if (!total) { *l = *r = 0; return; }
    uint64_t idx = pos_q16 >> 16;
    uint32_t frac = (uint32_t)(pos_q16 & 0xFFFF);
    int16_t l0 = read_ch(b, idx, 0, 0, 1), l1 = read_ch(b, idx + 1, 0, 0, 1);
    int16_t r0 = b->chans > 1 ? read_ch(b, idx, 0, 1, 1) : l0;
    int16_t r1 = b->chans > 1 ? read_ch(b, idx + 1, 0, 1, 1) : l1;
    *l = (int32_t)l0 + (int32_t)(((int64_t)(l1 - l0) * frac) >> 16);
    *r = (int32_t)r0 + (int32_t)(((int64_t)(r1 - r0) * frac) >> 16);
}

static uint64_t total_q16(struct ds_buf *b) {
    uint64_t total = b->block ? b->bytes / b->block : 0;
    return total << 16;
}

static void buf_advance(struct ds_buf *b, uint32_t oframes) {
    uint64_t total = b->bytes / b->block;
    if (!total) { b->playing = 0; return; }
    uint64_t step = ((uint64_t)b->rate << 16) / 48000u;
    uint64_t pos = b->pos_q16 + step * oframes;
    uint64_t lim = total << 16;
    if (pos >= lim) {
        if (b->looping) pos %= lim;
        else { b->pos_q16 = lim; b->playing = 0; return; }
    }
    b->pos_q16 = pos;
}

static void fire_notifies(struct ds_buf *b, DWORD oldb, DWORD newb) {
    DWORD total = b->bytes;
    if (!b->notify_n || !total || oldb == newb) return;
    DWORD dist = newb >= oldb ? newb - oldb : total - oldb + newb;
    if (dist == 0) return;
    for (DWORD i = 0; i < b->notify_n; i++) {
        DWORD off = b->notify_off[i] % total;
        DWORD d = off >= oldb ? off - oldb : total - oldb + off;
        if (d > 0 && d <= dist && b->notify_ev[i]) SetEvent(b->notify_ev[i]);
    }
}

// ---- mixer thread -----------------------------------------------------------------------------------------------------

static DWORD ds_mixer(void *arg) {
    (void)arg;
    int16_t out[MAX_OUT * 2];
    struct { struct ds_buf *b; uint64_t pos; LONG playing; DWORD oldb; } save[MAX_BUFS];
    for (;;) {
        long long now = k32_now_ns(1);
        lock();
        if (dsp_fd < 0 && !dsp_tried) {
            dsp_tried = 1;
            long fd = SC3(LX_open, "/dev/dsp", 1, 0);
            if (fd >= 0) dsp_fd = fd;
        }
        int any = 0;
        for (struct ds_buf *b = ds_bufs; b; b = b->next) if (!b->is_primary && b->playing) { any = 1; break; }
        if (!any) { ds_last_ns = now; ds_ns_acc = 0; unlock(); Sleep(4); continue; }
        if (!ds_last_ns) ds_last_ns = now;
        long long dt = now - ds_last_ns;
        ds_last_ns = now;
        if (dt < 0) dt = 0;
        if (dt > 100000000ll) dt = 100000000ll;
        uint64_t total = ds_ns_acc + (uint64_t)dt;
        uint32_t oframes = (uint32_t)(total * 48000ull / 1000000000ull);
        ds_ns_acc = total - (uint64_t)oframes * 1000000000ull / 48000ull;
        if (oframes > MAX_OUT) oframes = MAX_OUT;
        int32_t accL[MAX_OUT], accR[MAX_OUT];
        for (uint32_t i = 0; i < oframes; i++) accL[i] = accR[i] = 0;
        int ns = 0;
        for (struct ds_buf *b = ds_bufs; b && ns < MAX_BUFS; b = b->next) {
            if (b->is_primary || !b->playing) continue;
            save[ns].b = b; save[ns].pos = b->pos_q16; save[ns].playing = b->playing;
            save[ns].oldb = (DWORD)(((b->pos_q16 >> 16) * (uint32_t)b->block) % (b->bytes ? b->bytes : 1));
            ns++;
            uint64_t lim = total_q16(b);
            for (uint32_t j = 0; j < oframes; j++) {
                if (!b->playing) break;
                int32_t l = 0, r = 0;
                if (lim && b->pos_q16 < lim) read_at(b, b->pos_q16, &l, &r);
                accL[j] += l; accR[j] += r;
                buf_advance(b, 1);
            }
        }
        for (uint32_t i = 0; i < oframes; i++) {
            int32_t l = accL[i], r = accR[i];
            if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
            if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
            out[i * 2] = (int16_t)l; out[i * 2 + 1] = (int16_t)r;
        }
        uint32_t accepted = oframes;
        if (dsp_fd >= 0 && oframes) {
            long ret = SC3(LX_write, dsp_fd, out, oframes * 4);
            accepted = ret > 0 ? (uint32_t)ret / 4 : 0;
        }
        if (accepted < oframes) {
            for (int i = 0; i < ns; i++) {
                struct ds_buf *b = save[i].b;
                b->pos_q16 = save[i].pos; b->playing = save[i].playing;
                if (accepted) buf_advance(b, accepted);
            }
        }
        for (int i = 0; i < ns; i++) {
            struct ds_buf *b = save[i].b;
            DWORD newb = (DWORD)(((b->pos_q16 >> 16) * (uint32_t)b->block) % (b->bytes ? b->bytes : 1));
            fire_notifies(b, save[i].oldb, newb);
        }
        unlock();
        Sleep(4);
    }
    return 0;
}

static void start_mixer(struct ds_buf *b) {
    if (!ds_thread_started) {
        ds_thread_started = 1;
        DWORD tid = 0;
        HANDLE th = CreateThread(0, 0, ds_mixer, 0, 0, &tid);
        (void)th;
    }
    if (!b->notify_n || !b->notify_ev[0]) return;
    for (DWORD i = 0; i < b->notify_n; i++) if ((b->notify_off[i] % (b->bytes ? b->bytes : 1)) == 0 && b->notify_ev[i]) SetEvent(b->notify_ev[i]);
}

// ---- IDirectSoundBuffer -----------------------------------------------------------------------------------------------

static LONG buf_qi(void *self, const struct dguid *riid, void **out);
static LONG buf_addref(void *self);
static LONG buf_release(void *self);
static LONG buf_getcaps(void *self, d_caps *caps);
static LONG buf_getpos(void *self, DWORD *play, DWORD *write);
static LONG buf_getformat(void *self, void *wfx, DWORD size, DWORD *written);
static LONG buf_getvolume(void *self, LONG *v);
static LONG buf_getpan(void *self, LONG *v);
static LONG buf_getfreq(void *self, DWORD *v);
static LONG buf_getstatus(void *self, DWORD *v);
static LONG buf_init(void *self, void *ds, void *wfx);
static LONG buf_lock(void *self, DWORD pos, DWORD n, void **p1, DWORD *c1, void **p2, DWORD *c2, DWORD flags);
static LONG buf_play(void *self, DWORD r1, DWORD r2, DWORD flags);
static LONG buf_setpos(void *self, DWORD pos);
static LONG buf_setformat(void *self, const void *wfx);
static LONG buf_setvolume(void *self, LONG v);
static LONG buf_setpan(void *self, LONG v);
static LONG buf_setfreq(void *self, DWORD v);
static LONG buf_stop(void *self);
static LONG buf_unlock(void *self, void *p1, DWORD c1, void *p2, DWORD c2);
static LONG buf_restore(void *self);

static void *buf_vtbl[] = {
    (void*)buf_qi, (void*)buf_addref, (void*)buf_release,
    (void*)buf_getcaps, (void*)buf_getpos, (void*)buf_getformat, (void*)buf_getvolume, (void*)buf_getpan,
    (void*)buf_getfreq, (void*)buf_getstatus, (void*)buf_init, (void*)buf_lock, (void*)buf_play,
    (void*)buf_setpos, (void*)buf_setformat, (void*)buf_setvolume, (void*)buf_setpan, (void*)buf_setfreq,
    (void*)buf_stop, (void*)buf_unlock, (void*)buf_restore
};

static LONG n_qi(void *self, const struct dguid *riid, void **out);
static LONG n_addref(void *self);
static LONG n_release(void *self);
static LONG n_setpos(void *self, DWORD n, const d_positionnotify *p);
static void *notify_vtbl[] = { (void*)n_qi, (void*)n_addref, (void*)n_release, (void*)n_setpos };

static LONG buf_qi(void *self, const struct dguid *riid, void **out) {
    struct ds_buf *b = (struct ds_buf*)self;
    if (!riid || !out) return DSERR_INVALIDPARAM;
    if (guid_eq(riid, &IID_NOTIFY)) { *out = &b->notify; n_addref(&b->notify); return DS_OK; }
    if (guid_eq(riid, &IID_BUFFER) || guid_eq(riid, &IID_BUFFER8) || guid_eq(riid, &IID_UNKNOWN)) {
        *out = b; buf_addref(b); return DS_OK;
    }
    *out = 0;
    return E_NOINTERFACE;
}
static LONG buf_addref(void *self) { return __sync_add_and_fetch(&((struct ds_buf*)self)->refs, 1); }
static LONG buf_release(void *self) {
    struct ds_buf *b = (struct ds_buf*)self;
    LONG r = __sync_sub_and_fetch(&b->refs, 1);
    if (r <= 0) {
        lock();
        struct ds_buf **pp = &ds_bufs;
        while (*pp && *pp != b) pp = &(*pp)->next;
        if (*pp) *pp = b->next;
        unlock();
        if (b->data) k32_free(b->data);
        k32_free(b);
    }
    return r;
}
static LONG buf_getcaps(void *self, d_caps *caps) {
    struct ds_buf *b = (struct ds_buf*)self;
    if (!caps) return DSERR_INVALIDPARAM;
    caps->dwFlags = b->flags | (b->is_primary ? DSBCAPS_PRIMARYBUFFER : 0);
    caps->dwBufferBytes = b->is_primary ? 0 : b->bytes;
    caps->dwReserved = 0;
    return DS_OK;
}
static LONG buf_getpos(void *self, DWORD *play, DWORD *write) {
    struct ds_buf *b = (struct ds_buf*)self;
    DWORD p = b->bytes ? (DWORD)(((b->pos_q16 >> 16) * (uint32_t)b->block) % b->bytes) : 0;
    if (play) *play = p;
    if (write) *write = p;
    return DS_OK;
}
static LONG buf_getformat(void *self, void *wfx, DWORD size, DWORD *written) {
    struct ds_buf *b = (struct ds_buf*)self;
    if (!wfx || size < sizeof(d_waveformatex)) return DSERR_INVALIDPARAM;
    d_waveformatex f; memset(&f, 0, sizeof f);
    f.wFormatTag = (WORD)b->tag; f.nChannels = (WORD)b->chans; f.nSamplesPerSec = (DWORD)b->rate;
    f.wBitsPerSample = (WORD)b->bits; f.nBlockAlign = (WORD)b->block; f.nAvgBytesPerSec = f.nSamplesPerSec * f.nBlockAlign;
    memcpy(wfx, &f, sizeof f);
    if (written) *written = sizeof f;
    return DS_OK;
}
static LONG buf_getvolume(void *self, LONG *v) { (void)self; if (v) *v = 0; return DS_OK; }
static LONG buf_getpan(void *self, LONG *v) { (void)self; if (v) *v = 0; return DS_OK; }
static LONG buf_getfreq(void *self, DWORD *v) { struct ds_buf *b = (struct ds_buf*)self; if (v) *v = b->rate; return DS_OK; }
static LONG buf_getstatus(void *self, DWORD *v) {
    struct ds_buf *b = (struct ds_buf*)self;
    if (v) *v = (b->playing ? 1u : 0u) | (b->looping ? 4u : 0u);
    return DS_OK;
}
static LONG buf_init(void *self, void *ds, void *wfx) { (void)self; (void)ds; (void)wfx; return DS_OK; }
static LONG buf_lock(void *self, DWORD pos, DWORD n, void **p1, DWORD *c1, void **p2, DWORD *c2, DWORD flags) {
    (void)flags;
    struct ds_buf *b = (struct ds_buf*)self;
    if (b->is_primary || !b->data) return DSERR_INVALIDPARAM;
    if (pos > b->bytes || n > b->bytes) return DSERR_INVALIDPARAM;
    if (pos + n > b->bytes) {
        if (p1) *p1 = b->data + pos;
        if (c1) *c1 = b->bytes - pos;
        if (p2) *p2 = b->data;
        if (c2) *c2 = n - (b->bytes - pos);
    } else {
        if (p1) *p1 = b->data + pos;
        if (c1) *c1 = n;
        if (p2) *p2 = 0;
        if (c2) *c2 = 0;
    }
    return DS_OK;
}
static LONG buf_play(void *self, DWORD r1, DWORD r2, DWORD flags) {
    (void)r1; (void)r2;
    struct ds_buf *b = (struct ds_buf*)self;
    if (b->is_primary) return DS_OK;
    lock();
    b->looping = (flags & DSBPLAY_LOOPING) != 0;
    if (b->pos_q16 >= total_q16(b)) b->pos_q16 = 0;
    b->playing = 1;
    start_mixer(b);
    unlock();
    return DS_OK;
}
static LONG buf_setpos(void *self, DWORD pos) {
    struct ds_buf *b = (struct ds_buf*)self;
    if (b->is_primary) return DS_OK;
    if (pos > b->bytes) pos = 0;
    lock();
    DWORD frame = b->block ? pos / (DWORD)b->block : 0;
    b->pos_q16 = (uint64_t)frame << 16;
    unlock();
    return DS_OK;
}
static LONG buf_setformat(void *self, const void *wfx) {
    struct ds_buf *b = (struct ds_buf*)self;
    if (!wfx) return DSERR_INVALIDPARAM;
    lock();
    set_fmt(b, wfx);
    unlock();
    return DS_OK;
}
static LONG buf_setvolume(void *self, LONG v) { (void)self; (void)v; return DS_OK; }
static LONG buf_setpan(void *self, LONG v) { (void)self; (void)v; return DS_OK; }
static LONG buf_setfreq(void *self, DWORD v) { (void)self; (void)v; return DS_OK; }
static LONG buf_stop(void *self) {
    struct ds_buf *b = (struct ds_buf*)self;
    lock();
    b->playing = 0;
    unlock();
    return DS_OK;
}
static LONG buf_unlock(void *self, void *p1, DWORD c1, void *p2, DWORD c2) { (void)self; (void)p1; (void)c1; (void)p2; (void)c2; return DS_OK; }
static LONG buf_restore(void *self) { (void)self; return DS_OK; }

// ---- IDirectSoundNotify -----------------------------------------------------------------------------------------------

static struct ds_buf *notify_buf(void *self) { return ((struct ds_notify*)self)->b; }
static LONG n_qi(void *self, const struct dguid *riid, void **out) {
    struct ds_buf *b = notify_buf(self);
    if (!riid || !out) return DSERR_INVALIDPARAM;
    if (guid_eq(riid, &IID_NOTIFY)) { *out = self; n_addref(self); return DS_OK; }
    return buf_qi(b, riid, out);
}
static LONG n_addref(void *self) { return __sync_add_and_fetch(&notify_buf(self)->refs, 1); }
static LONG n_release(void *self) { return buf_release(notify_buf(self)); }
static LONG n_setpos(void *self, DWORD n, const d_positionnotify *p) {
    struct ds_buf *b = notify_buf(self);
    if (!p || n > MAX_NOTIFIES) return DSERR_INVALIDPARAM;
    lock();
    b->notify_n = n;
    for (DWORD i = 0; i < n; i++) { b->notify_off[i] = p[i].dwOffset; b->notify_ev[i] = p[i].hEventNotify; }
    unlock();
    return DS_OK;
}

// ---- IDirectSound -----------------------------------------------------------------------------------------------------

static LONG dev_qi(void *self, const struct dguid *riid, void **out);
static LONG dev_addref(void *self);
static LONG dev_release(void *self);
static LONG dev_createbuf(void *self, const d_bufferdesc *desc, void **out, void *outer);
static LONG dev_caps(void *self, void *caps);
static LONG dev_dup(void *self, void *src, void **out);
static LONG dev_coop(void *self, void *hwnd, DWORD level);
static LONG dev_compact(void *self) { (void)self; return DS_OK; }
static LONG dev_getspeaker(void *self, DWORD *cfg);
static LONG dev_setspeaker(void *self, DWORD cfg);
static LONG dev_init(void *self, const struct dguid *g);

static void *dev_vtbl[] = {
    (void*)dev_qi, (void*)dev_addref, (void*)dev_release, (void*)dev_createbuf, (void*)dev_caps,
    (void*)dev_dup, (void*)dev_coop, (void*)dev_compact, (void*)dev_getspeaker, (void*)dev_setspeaker,
    (void*)dev_init
};

static LONG dev_qi(void *self, const struct dguid *riid, void **out) {
    if (!riid || !out) return DSERR_INVALIDPARAM;
    if (guid_eq(riid, &IID_DSOUND) || guid_eq(riid, &IID_DSOUND8) || guid_eq(riid, &IID_UNKNOWN)) {
        *out = self; dev_addref(self); return DS_OK;
    }
    *out = 0;
    return E_NOINTERFACE;
}
static LONG dev_addref(void *self) { return __sync_add_and_fetch(&((struct ds_dev*)self)->refs, 1); }
static LONG dev_release(void *self) {
    struct ds_dev *d = (struct ds_dev*)self;
    LONG r = __sync_sub_and_fetch(&d->refs, 1);
    if (r <= 0) k32_free(d);
    return r;
}
static LONG dev_createbuf(void *self, const d_bufferdesc *desc, void **out, void *outer) {
    (void)self; (void)outer;
    if (!desc || !out) return DSERR_INVALIDPARAM;
    struct ds_buf *b = (struct ds_buf*)k32_alloc(sizeof *b);
    if (!b) return 0x8007000Eu;
    memset(b, 0, sizeof *b);
    b->lpVtbl = buf_vtbl;
    b->notify.lpVtbl = notify_vtbl;
    b->notify.b = b;
    b->refs = 1;
    b->flags = desc->dwFlags;
    b->is_primary = (desc->dwFlags & DSBCAPS_PRIMARYBUFFER) != 0;
    if (desc->lpwfxFormat) set_fmt(b, desc->lpwfxFormat);
    else { b->tag = 1; b->chans = 2; b->rate = 48000; b->bits = 16; b->bps = 2; b->block = 4; b->is_float = 0; }
    if (!b->is_primary) {
        DWORD bytes = desc->dwBufferBytes;
        if (!bytes) bytes = 65536;
        if (bytes > (16u << 20)) bytes = 16u << 20;
        b->data = (BYTE*)k32_alloc(bytes);
        if (!b->data) { k32_free(b); return 0x8007000Eu; }
        memset(b->data, 0, bytes);
        b->bytes = bytes;
    }
    lock();
    b->next = ds_bufs;
    ds_bufs = b;
    unlock();
    *out = b;
    return DS_OK;
}
static LONG dev_caps(void *self, void *caps) {
    (void)self;
    if (!caps) return DSERR_INVALIDPARAM;
    DWORD sz = *(DWORD*)caps;
    if (sz > 96) sz = 96;
    memset(caps, 0, sz);
    *(DWORD*)caps = sz;
    ((DWORD*)caps)[2] = 1;                   // dwPrimaryBuffers
    return DS_OK;
}
static LONG dev_dup(void *self, void *src, void **out) { (void)self; (void)src; if (out) *out = 0; return E_NOTIMPL; }
static LONG dev_coop(void *self, void *hwnd, DWORD level) { (void)self; (void)hwnd; (void)level; return DS_OK; }
static LONG dev_getspeaker(void *self, DWORD *cfg) { (void)self; if (cfg) *cfg = 4; return DS_OK; }   // DSSPEAKER_STEREO
static LONG dev_setspeaker(void *self, DWORD cfg) { (void)self; (void)cfg; return DS_OK; }
static LONG dev_init(void *self, const struct dguid *g) { (void)self; (void)g; return DS_OK; }

// ---- exports ----------------------------------------------------------------------------------------------------------

EXPORT LONG DirectSoundCreate(const struct dguid *guid, void **out, void *outer) {
    (void)guid; (void)outer;
    if (!out) return DSERR_INVALIDPARAM;
    struct ds_dev *d = (struct ds_dev*)k32_alloc(sizeof *d);
    if (!d) return 0x8007000Eu;
    d->lpVtbl = dev_vtbl;
    d->refs = 1;
    *out = d;
    return DS_OK;
}
EXPORT LONG DirectSoundCreate8(const struct dguid *guid, void **out, void *outer) { return DirectSoundCreate(guid, out, outer); }

typedef BOOL (*DSENUMCB_A)(struct dguid*, LPCSTR, LPCSTR, LPVOID);
typedef BOOL (*DSENUMCB_W)(struct dguid*, LPCWSTR, LPCWSTR, LPVOID);
EXPORT LONG DirectSoundEnumerateA(DSENUMCB_A cb, void *ctx) {
    if (cb) cb((struct dguid*)&DS_GUID, "okernel sound", "okernel sound", ctx);
    return DS_OK;
}
EXPORT LONG DirectSoundEnumerateW(DSENUMCB_W cb, void *ctx) {
    static const WCHAR desc[] = { 'o','k','e','r','n','e','l',' ','s','o','u','n','d',0 };
    if (cb) cb((struct dguid*)&DS_GUID, desc, desc, ctx);
    return DS_OK;
}
EXPORT LONG DirectSoundEnumerateExA(DSENUMCB_A cb, void *ctx) { return DirectSoundEnumerateA(cb, ctx); }
EXPORT LONG DirectSoundEnumerateExW(DSENUMCB_W cb, void *ctx) { return DirectSoundEnumerateW(cb, ctx); }

EXPORT LONG DirectSoundCaptureCreate(const struct dguid *guid, void **out, void *outer) { (void)guid; (void)outer; if (out) *out = 0; return DSERR_NODRIVER; }
EXPORT LONG DirectSoundCaptureEnumerateA(void *cb, void *ctx) { (void)cb; (void)ctx; return DS_OK; }
EXPORT LONG DirectSoundCaptureEnumerateW(void *cb, void *ctx) { (void)cb; (void)ctx; return DS_OK; }
