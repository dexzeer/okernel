// kernel32 (and the DLLs that map to it): the remaining exports that real programs import — WinINet (offline), winmm timers,
// dbghelp, Media Foundation, RPC uuid helpers, Winsock over the Linux socket syscalls, thread pool, locales, SLists.
#include "k32.h"

extern DWORD GetTickCount(void);
extern DWORD GetLastError(void);
extern DWORD GetCurrentProcessId(void);
extern DWORD GetCurrentThreadId(void);
extern HANDLE CreateEventW(SECURITY_ATTRIBUTES *sa, BOOL manual, BOOL initial, LPCWSTR name);
extern BOOL SetEvent(HANDLE h);
extern BOOL ResetEvent(HANDLE h);
extern HANDLE CreateThread(SECURITY_ATTRIBUTES *sa, SIZE_T stack, DWORD (*fn)(void *), void *param, DWORD flags, DWORD *tid);
extern void ExitThread(DWORD code);
extern BOOL GetVersionExW(OSVERSIONINFOW *v);
extern int CompareStringW(DWORD loc, DWORD flags, LPCWSTR a, int al, LPCWSTR b, int bl);
extern DWORD GetLocaleInfoW(DWORD loc, DWORD type, LPWSTR out, int cap);
extern BOOL SetEndOfFile(HANDLE h);
extern BOOL DeleteFileW(LPCWSTR p);
extern int lstrlenW(LPCWSTR s);
extern void *GetProcessHeap(void);
extern LPVOID HeapAlloc(HANDLE h, DWORD f, SIZE_T n);
extern BOOL HeapFree(HANDLE h, DWORD f, LPVOID p);

#define E_NOTIMPL ((LONG)0x80004001)
#define E_FAIL ((LONG)0x80004005)
#define S_OK ((LONG)0)
static int strcmp_(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (unsigned char)*a - (unsigned char)*b; }

// ---- small kernel32 odds and ends ----------------------------------------------------------------------------------------

EXPORT BOOL EnumSystemLocalesW(BOOL (*cb)(LPWSTR, DWORD), DWORD flags) {
    static WCHAR enus[] = { 'e', 'n', '-', 'U', 'S', 0 };
    (void)flags;
    if (cb) cb(enus, 0);
    return TRUE;
}
EXPORT void FreeLibraryAndExitThread(HMODULE m, DWORD code) { (void)m; ExitThread(code); for (;;) {} }
EXPORT BOOL SystemTimeToTzSpecificLocalTime(const void *tz, const SYSTEMTIME *utc, SYSTEMTIME *local) {
    (void)tz;
    if (!utc || !local) return FALSE;
    *local = *utc;
    return TRUE;
}
EXPORT int CompareStringEx(LPCWSTR locale, DWORD flags, LPCWSTR a, int al, LPCWSTR b, int bl, void *ver, void *res, LPARAM lp) {
    (void)locale; (void)ver; (void)res; (void)lp;
    return CompareStringW(0, flags, a, al, b, bl);
}
EXPORT int GetLocaleInfoEx(LPCWSTR locale, DWORD type, LPWSTR data, int cap) {
    (void)locale;
    if (type == 0x5C || type == 0x0E) {                     // LOCALE_SNAME, LOCALE_SENGLISHDISPLAYNAME
        static const WCHAR enus[] = { 'e', 'n', '-', 'U', 'S', 0 };
        if (data && cap > 0) { int i = 0; for (; i < 5 && i < cap - 1; i++) data[i] = enus[i]; data[i] = 0; }
        return 6;
    }
    return (int)GetLocaleInfoW(0, type, data, cap);
}
EXPORT PVOID DecodePointer(PVOID p) { return p; }
EXPORT BOOL AreFileApisANSI(void) { return TRUE; }
EXPORT DWORD GetCurrentPackageId(DWORD *len, BYTE *buf) { (void)buf; if (len) *len = 0; return 15700; }   // APPMODEL_ERROR_NO_PACKAGE
EXPORT BOOL EnumSystemLocalesEx(BOOL (*cb)(LPWSTR, DWORD, LPARAM), DWORD flags, LPARAM lp, void *reserved) {
    static WCHAR enus[] = { 'e', 'n', '-', 'U', 'S', 0 };
    (void)flags; (void)reserved;
    if (cb) cb(enus, 0, lp);
    return TRUE;
}
EXPORT int GetDateFormatEx(LPCWSTR locale, DWORD flags, const SYSTEMTIME *date, LPCWSTR fmt, LPWSTR out, int cap, LPCWSTR cal) {
    (void)locale; (void)flags; (void)date; (void)fmt; (void)cal;
    if (!out || cap < 10) return 0;
    static const WCHAR s[] = { '1', '/', '1', '/', '2', '0', '2', '6', 0 };
    for (int i = 0; i < 9; i++) out[i] = s[i];
    return 9;
}
EXPORT int GetTimeFormatEx(LPCWSTR locale, DWORD flags, const SYSTEMTIME *time, LPCWSTR fmt, LPWSTR out, int cap) {
    (void)locale; (void)flags; (void)time; (void)fmt;
    if (!out || cap < 9) return 0;
    static const WCHAR s[] = { '1', '2', ':', '0', '0', ':', '0', '0', 0 };
    for (int i = 0; i < 9; i++) out[i] = s[i];
    return 9;
}
EXPORT BOOL IsValidLocaleName(LPCWSTR name) { return name && name[0] ? TRUE : FALSE; }
EXPORT int LCIDToLocaleName(DWORD lcid, LPWSTR name, int cap, DWORD flags) {
    (void)lcid; (void)flags;
    if (!name || cap < 6) return 0;
    static const WCHAR enus[] = { 'e', 'n', '-', 'U', 'S', 0 };
    for (int i = 0; i < 6; i++) name[i] = enus[i];
    return 6;
}
EXPORT DWORD LocaleNameToLCID(LPCWSTR name, DWORD flags) { (void)name; (void)flags; return 0x0409; }
EXPORT PVOID EncodePointer(PVOID p) { return p; }
EXPORT BOOL CreateSymbolicLinkW(LPCWSTR link, LPCWSTR target, DWORD flags) { (void)link; (void)target; (void)flags; set_error(ERROR_NOT_SUPPORTED); return FALSE; }
EXPORT DWORD GetCurrentProcessorNumber(void) { return 0; }
EXPORT void FlushProcessWriteBuffers(void) {}
EXPORT WORD RtlCaptureStackBackTrace(DWORD skip, DWORD n, void **out, DWORD *hash) { (void)skip; (void)n; (void)out; if (hash) *hash = 0; return 0; }

// SLIST: 16-byte header { depth:16 | seq:48, head pointer (16-byte aligned) }
typedef struct { unsigned long long w0, w1; } SLIST_HDR;
static volatile int slist_lock;
static void sl_lock(void) { while (__sync_lock_test_and_set(&slist_lock, 1)) {} }
static void sl_unlock(void) { __sync_lock_test_and_set(&slist_lock, 0); }
EXPORT void InterlockedPushEntrySList(SLIST_HDR *h, void *entry) {
    sl_lock();
    void *old = (void *)(ULONG_PTR)h->w1;
    *(void **)entry = old;
    h->w1 = (unsigned long long)(ULONG_PTR)entry;
    h->w0 += (1ull << 48) | 1ull;
    sl_unlock();
}
EXPORT void *InterlockedPopEntrySList(SLIST_HDR *h) {
    sl_lock();
    void *old = (void *)(ULONG_PTR)h->w1;
    if (old) { h->w1 = (unsigned long long)(ULONG_PTR)*(void **)old; h->w0 = (h->w0 & 0xFFFF000000000000ull) + ((h->w0 & 0xFFFFFFFFFFFFull) - 1); h->w0 += 1ull << 48; }
    sl_unlock();
    return old;
}
EXPORT void *InterlockedFlushSList(SLIST_HDR *h) {
    sl_lock();
    void *old = (void *)(ULONG_PTR)h->w1;
    h->w1 = 0; h->w0 = (h->w0 & 0xFFFF000000000000ull) + (1ull << 48);
    sl_unlock();
    return old;
}

// waitable timers: a kernel32 object whose due time is checked by waits (no helper thread needed)
EXPORT HANDLE CreateWaitableTimerW(SECURITY_ATTRIBUTES *sa, BOOL manual, LPCWSTR name) {
    (void)sa; (void)name;
    struct obj *o; HANDLE h = k32_new_obj(OB_TIMER, &o);
    if (h) { o->manual = manual; o->state = 0; o->due_ns = 0; o->period_ms = 0; }
    return h;
}
EXPORT HANDLE CreateWaitableTimerA(SECURITY_ATTRIBUTES *sa, BOOL manual, LPCSTR name) { (void)name; return CreateWaitableTimerW(sa, manual, 0); }
EXPORT BOOL SetWaitableTimer(HANDLE h, const LARGE_INTEGER *due, LONG period, void *completion, void *arg, BOOL resume) {
    (void)completion; (void)arg; (void)resume;
    struct obj *o = k32_obj(h);
    if (!o || o->type != OB_TIMER) { set_error(ERROR_INVALID_HANDLE); return FALSE; }
    long long now = k32_now_ns(1);
    long long when = now;
    if (due && due->QuadPart < 0) when = now + (-due->QuadPart) * 100;                  // relative, 100 ns units
    else if (due && due->QuadPart > 0) {
        extern void GetSystemTimeAsFileTime(FILETIME *ft);
        FILETIME ft; GetSystemTimeAsFileTime(&ft);
        long long cur = ((long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
        long long delta = due->QuadPart - cur;
        if (delta > 0) when = now + delta * 100;
    }
    o->due_ns = when; o->period_ms = period > 0 ? period : 0; o->state = 0;
    k32_futex_wake(&o->state, 0x7fffffff);
    return TRUE;
}
EXPORT BOOL CancelWaitableTimer(HANDLE h) {
    struct obj *o = k32_obj(h);
    if (o && o->type == OB_TIMER) { o->due_ns = 0; o->state = 0; o->period_ms = 0; }
    return TRUE;
}

typedef struct { DWORD cb, PageFaultCount; SIZE_T PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage, QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage; } PMC;
EXPORT BOOL K32GetProcessMemoryInfo(HANDLE p, PMC *m, DWORD cb) {
    (void)p;
    if (!m) return FALSE;
    memset(m, 0, cb < sizeof *m ? cb : sizeof *m);
    m->cb = cb;
    m->WorkingSetSize = 64u << 20; m->PeakWorkingSetSize = 64u << 20;
    m->PagefileUsage = 64u << 20; m->PeakPagefileUsage = 64u << 20;
    return TRUE;
}
EXPORT DWORD GetFinalPathNameByHandleW(HANDLE h, LPWSTR out, DWORD cap, DWORD flags) {
    (void)h; (void)flags;
    if (out && cap) out[0] = 0;
    set_error(ERROR_INVALID_HANDLE);
    return 0;
}
EXPORT BOOL GetFileInformationByHandleEx(HANDLE h, int cls, void *buf, DWORD size) {
    (void)h;
    if (!buf) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    if (cls == 0) { memset(buf, 0, size < 40 ? size : 40); return TRUE; }                 // FileBasicInfo
    if (cls == 1) {                                                                        // FileStandardInfo: 24 bytes
        if (size < 24) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
        memset(buf, 0, 24);
        *(unsigned long long *)buf = 0xFFFFFFFFFFFFFFFFull;                                 // AllocationSize
        *((unsigned long long *)buf + 1) = 0;                                               // EndOfFile
        *((DWORD *)buf + 4) = 0;                                                            // NumberOfLinks
        *((BYTE *)buf + 20) = 0;                                                            // DeletePending
        *((BYTE *)buf + 21) = 0;                                                            // Directory
        return TRUE;
    }
    memset(buf, 0, size < 64 ? size : 64);
    return TRUE;
}
EXPORT BOOL SetFileInformationByHandle(HANDLE h, int cls, void *buf, DWORD size) {
    (void)size;
    if (cls == 6 && buf) {                                                                  // FileEndOfFileInfo
        LARGE_INTEGER li; li.QuadPart = *(long long *)buf;
        extern BOOL SetFilePointerEx(HANDLE, LARGE_INTEGER, LARGE_INTEGER *, DWORD);
        SetFilePointerEx(h, li, 0, FILE_BEGIN);
        return SetEndOfFile(h);
    }
    if (cls == 4) return TRUE;                                                              // FileDispositionInfo (delete on close)
    return TRUE;
}

// thread pool: work runs on a fresh thread; waits block a thread until the handle is signalled
typedef void (*TP_WORK_CB)(void *inst, void *ctx, void *work);
typedef void (*TP_WAIT_CB)(void *inst, void *ctx, void *wait, DWORD result);
struct tpwork { void *cb, *ctx; };
static DWORD tp_work_thread(void *p) {
    struct tpwork *w = (struct tpwork *)p;
    ((TP_WORK_CB)w->cb)(0, w->ctx, w);
    return 0;
}
EXPORT void *CreateThreadpoolWork(void *cb, void *ctx, void *env) {
    (void)env;
    struct tpwork *w = (struct tpwork *)k32_alloc(sizeof *w);
    if (w) { w->cb = cb; w->ctx = ctx; }
    return w;
}
EXPORT void SubmitThreadpoolWork(void *work) {
    struct tpwork *w = (struct tpwork *)work;
    if (!w) return;
    DWORD tid = 0;
    CreateThread(0, 0, tp_work_thread, w, 0, &tid);
}
EXPORT void WaitForThreadpoolWorkCallbacks(void *work, BOOL cancel) { (void)work; (void)cancel; }
EXPORT void CloseThreadpoolWork(void *work) { k32_free(work); }
EXPORT void FreeLibraryWhenCallbackReturns(void *inst, HMODULE m) { (void)inst; (void)m; }

struct tpwait { void *cb, *ctx; HANDLE h; };
static DWORD tp_wait_thread(void *p) {
    struct tpwait *w = (struct tpwait *)p;
    HANDLE h = w->h;
    if (h) {
        extern DWORD WaitForSingleObject(HANDLE, DWORD);
        WaitForSingleObject(h, INFINITE);
        if (w->cb) ((TP_WAIT_CB)w->cb)(0, w->ctx, w, 0);
    }
    return 0;
}
EXPORT void *CreateThreadpoolWait(void *cb, void *ctx, void *env) {
    (void)env;
    struct tpwait *w = (struct tpwait *)k32_alloc(sizeof *w);
    if (w) { w->cb = cb; w->ctx = ctx; w->h = 0; }
    return w;
}
EXPORT void SetThreadpoolWait(void *wait, HANDLE h, void *timeout) {
    (void)timeout;
    struct tpwait *w = (struct tpwait *)wait;
    if (!w) return;
    w->h = h;
    DWORD tid = 0;
    CreateThread(0, 0, tp_wait_thread, w, 0, &tid);
}
EXPORT void WaitForThreadpoolWaitCallbacks(void *wait, BOOL cancel) { (void)wait; (void)cancel; }
EXPORT void CloseThreadpoolWait(void *wait) { k32_free(wait); }

// ---- RPC uuid -------------------------------------------------------------------------------------------------------------

EXPORT LONG UuidCreate(BYTE *g) {
    extern LONG CoCreateGuid(BYTE *g);
    return CoCreateGuid(g);
}
EXPORT LONG UuidToStringW(const BYTE *g, WCHAR **out) {
    static const WCHAR hex[] = { '0','1','2','3','4','5','6','7','8','9','A','B','C','D','E','F' };
    WCHAR *s = (WCHAR *)k32_alloc(80 * 2);
    if (!s) return 14;
    int k = 0;
    s[k++] = '{';
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) s[k++] = '-';
        s[k++] = hex[g[i] >> 4]; s[k++] = hex[g[i] & 15];
    }
    s[k++] = '}'; s[k] = 0;
    *out = s;
    return 0;
}
EXPORT LONG UuidToStringA(const BYTE *g, char **out) {
    static const char hex[] = "0123456789ABCDEF";
    char *s = (char *)k32_alloc(80);
    if (!s) return 14;
    int k = 0;
    s[k++] = '{';
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) s[k++] = '-';
        s[k++] = hex[g[i] >> 4]; s[k++] = hex[g[i] & 15];
    }
    s[k++] = '}'; s[k] = 0;
    *out = s;
    return 0;
}

// ---- WinINet: every program is offline -------------------------------------------------------------------------------------

EXPORT void *InternetOpenA(LPCSTR agent, DWORD access, LPCSTR proxy, LPCSTR bypass, DWORD flags) {
    (void)agent; (void)access; (void)proxy; (void)bypass; (void)flags;
    return (void *)(ULONG_PTR)0x1E100;
}
EXPORT void *InternetOpenW(LPCWSTR agent, DWORD access, LPCWSTR proxy, LPCWSTR bypass, DWORD flags) {
    (void)agent; (void)access; (void)proxy; (void)bypass; (void)flags;
    return (void *)(ULONG_PTR)0x1E100;
}
EXPORT void *InternetConnectA(void *s, LPCSTR host, WORD port, LPCSTR user, LPCSTR pass, DWORD svc, DWORD flags, DWORD_PTR ctx) {
    (void)s; (void)host; (void)port; (void)user; (void)pass; (void)svc; (void)flags; (void)ctx;
    return (void *)(ULONG_PTR)0x1E101;
}
EXPORT void *InternetConnectW(void *s, LPCWSTR host, WORD port, LPCWSTR user, LPCWSTR pass, DWORD svc, DWORD flags, DWORD_PTR ctx) {
    (void)s; (void)host; (void)port; (void)user; (void)pass; (void)svc; (void)flags; (void)ctx;
    return (void *)(ULONG_PTR)0x1E101;
}
EXPORT void *HttpOpenRequestA(void *c, LPCSTR verb, LPCSTR obj, LPCSTR ver, LPCSTR ref, LPCSTR *accept, DWORD flags, DWORD_PTR ctx) {
    (void)c; (void)verb; (void)obj; (void)ver; (void)ref; (void)accept; (void)flags; (void)ctx;
    return (void *)(ULONG_PTR)0x1E102;
}
EXPORT void *HttpOpenRequestW(void *c, LPCWSTR verb, LPCWSTR obj, LPCWSTR ver, LPCWSTR ref, LPCWSTR *accept, DWORD flags, DWORD_PTR ctx) {
    (void)c; (void)verb; (void)obj; (void)ver; (void)ref; (void)accept; (void)flags; (void)ctx;
    return (void *)(ULONG_PTR)0x1E102;
}
EXPORT BOOL HttpSendRequestA(void *r, LPCSTR hdr, DWORD hlen, LPVOID data, DWORD dlen) {
    (void)r; (void)hdr; (void)hlen; (void)data; (void)dlen;
    set_error(12029);                                       // ERROR_INTERNET_CANNOT_CONNECT
    return FALSE;
}
EXPORT BOOL HttpSendRequestW(void *r, LPCWSTR hdr, DWORD hlen, LPVOID data, DWORD dlen) {
    (void)r; (void)hdr; (void)hlen; (void)data; (void)dlen;
    set_error(12029);
    return FALSE;
}
EXPORT BOOL HttpEndRequestA(void *r, void *buf, DWORD flags, DWORD_PTR ctx) { (void)r; (void)buf; (void)flags; (void)ctx; return FALSE; }
EXPORT BOOL HttpEndRequestW(void *r, void *buf, DWORD flags, DWORD_PTR ctx) { (void)r; (void)buf; (void)flags; (void)ctx; return FALSE; }
EXPORT BOOL InternetReadFile(void *h, LPVOID buf, DWORD n, DWORD *got) { (void)h; (void)buf; (void)n; if (got) *got = 0; return FALSE; }
EXPORT BOOL InternetWriteFile(void *h, LPCVOID buf, DWORD n, DWORD *put) { (void)h; (void)buf; (void)n; if (put) *put = 0; return FALSE; }
EXPORT BOOL InternetCloseHandle(void *h) { (void)h; return TRUE; }
EXPORT BOOL HttpQueryInfoA(void *r, DWORD info, LPVOID buf, DWORD *len, DWORD *idx) { (void)r; (void)info; (void)buf; if (len) *len = 0; if (idx) *idx = 0; return FALSE; }
EXPORT BOOL HttpQueryInfoW(void *r, DWORD info, LPVOID buf, DWORD *len, DWORD *idx) { return HttpQueryInfoA(r, info, buf, len, idx); }
EXPORT BOOL InternetGetConnectedState(DWORD *flags, DWORD res) { (void)res; if (flags) *flags = 0; return FALSE; }
EXPORT BOOL InternetCanonicalizeUrlA(LPCSTR url, LPSTR out, DWORD *len, DWORD flags) {
    (void)flags;
    if (!url || !out || !len) return FALSE;
    DWORD n = 0; while (url[n]) n++;
    if (*len < n + 1) { *len = n + 1; return FALSE; }
    for (DWORD i = 0; i <= n; i++) out[i] = url[i];
    *len = n;
    return TRUE;
}
struct urlcomp { DWORD len; char *scheme, *host, *path, *extra, *user, *pass; WORD port; DWORD scheme_len, host_len, path_len, extra_len, user_len, pass_len; };
EXPORT BOOL InternetCrackUrlA(LPCSTR url, DWORD len, DWORD flags, struct urlcomp *c) {
    (void)flags;
    if (!url || !c) return FALSE;
    if (!len) len = (DWORD)strlen(url);
    memset(c, 0, sizeof *c);
    c->port = 80;
    c->scheme = "http"; c->scheme_len = 4;
    c->host = (char *)url; c->host_len = len;
    return TRUE;
}
EXPORT BOOL InternetCrackUrlW(LPCWSTR url, DWORD len, DWORD flags, void *c) { (void)url; (void)len; (void)flags; if (c) memset(c, 0, 64); return FALSE; }

// ---- winmm: clocks only ---------------------------------------------------------------------------------------------------

EXPORT DWORD timeGetTime(void) { return GetTickCount(); }
EXPORT UINT timeBeginPeriod(UINT p) { (void)p; return 0; }
EXPORT UINT timeEndPeriod(UINT p) { (void)p; return 0; }
typedef struct { UINT wPeriodMin, wPeriodMax; } TIMECAPS;
EXPORT UINT timeGetDevCaps(TIMECAPS *tc, UINT n) { (void)n; if (tc) { tc->wPeriodMin = 1; tc->wPeriodMax = 1000000; } return 0; }
EXPORT UINT joyGetPos(UINT id, void *info) { (void)id; (void)info; return 0xA7; }
EXPORT UINT joyGetPosEx(UINT id, void *info) { (void)id; (void)info; return 0xA7; }
EXPORT DWORD mciSendStringA(LPCSTR cmd, LPSTR ret, UINT retcap, HWND w) { (void)cmd; (void)w; if (ret && retcap) ret[0] = 0; return 266; }
EXPORT DWORD mciSendStringW(LPCWSTR cmd, LPWSTR ret, UINT retcap, HWND w) { (void)cmd; (void)w; if (ret && retcap) ret[0] = 0; return 266; }
EXPORT BOOL mciGetErrorStringA(DWORD err, LPSTR buf, UINT cap) { (void)err; if (buf && cap) buf[0] = 0; return TRUE; }

// ---- dbghelp: crash dumps are not written ---------------------------------------------------------------------------------

EXPORT BOOL SymInitialize(HANDLE p, LPCSTR search, BOOL invade) { (void)p; (void)search; (void)invade; return FALSE; }
EXPORT BOOL SymFromAddr(HANDLE p, unsigned long long addr, unsigned long long *disp, void *sym) { (void)p; (void)addr; (void)disp; (void)sym; return FALSE; }
EXPORT BOOL MiniDumpWriteDump(HANDLE p, DWORD pid, HANDLE file, int type, void *info, void *mem, void *cb) {
    (void)p; (void)pid; (void)file; (void)type; (void)info; (void)mem; (void)cb;
    return FALSE;
}

// ---- Media Foundation: startup succeeds, nothing can be created -------------------------------------------------------------

EXPORT LONG MFStartup(ULONG ver, DWORD flags) { (void)ver; (void)flags; return S_OK; }
EXPORT LONG MFShutdown(void) { return S_OK; }
EXPORT LONG MFCreateMediaType(void **out) { if (out) *out = 0; return E_NOTIMPL; }
EXPORT LONG MFCreateSourceResolver(void **out) { if (out) *out = 0; return E_NOTIMPL; }
EXPORT LONG MFCreateMediaSession(void *cfg, void **out) { (void)cfg; if (out) *out = 0; return E_NOTIMPL; }
EXPORT LONG MFCreateSampleGrabberSinkActivate(void *mt, void *cb, void **out) { (void)mt; (void)cb; if (out) *out = 0; return E_NOTIMPL; }
EXPORT LONG MFCreateAudioRendererActivate(void **out) { if (out) *out = 0; return E_NOTIMPL; }
EXPORT LONG MFGetService(void *obj, const void *guid, const void *iid, void **out) { (void)obj; (void)guid; (void)iid; if (out) *out = 0; return E_NOTIMPL; }
EXPORT LONG MFCreateTopologyNode(int type, void **out) { (void)type; if (out) *out = 0; return E_NOTIMPL; }
EXPORT LONG MFCreateTopology(void **out) { if (out) *out = 0; return E_NOTIMPL; }

// ---- Winsock 2 over the Linux socket syscalls -----------------------------------------------------------------------------

#define LX_socket 41
#define LX_connect 42
#define LX_accept 43
#define LX_sendto 44
#define LX_recvfrom 45
#define LX_shutdown 48
#define LX_bind 49
#define LX_listen 50
#define LX_getsockname 51
#define LX_getpeername 52
#define LX_setsockopt 54
#define LX_getsockopt 55
#define LX_poll 7

#define INVALID_SOCKET ((ULONG_PTR)-1)
#define SOCKET_ERROR (-1)
#define WSAEWOULDBLOCK 10035
#define WSAEINPROGRESS 10036
#define WSAENOTSOCK 10038
#define WSAECONNRESET 10054
#define WSAECONNREFUSED 10061
#define WSAETIMEDOUT 10060
#define WSAHOST_NOT_FOUND 11001

typedef unsigned long long SOCKET_;
static int ws_err(long e) {
    switch (-e) {
    case 4: return 10054; case 11: return WSAEWOULDBLOCK; case 13: return 10013; case 22: return 10022; case 32: return 10040;
    case 88: return WSAENOTSOCK; case 98: return 10048; case 99: return 10049; case 101: return 10051; case 104: return WSAECONNRESET;
    case 110: return WSAETIMEDOUT; case 111: return WSAECONNREFUSED; case 115: return WSAEINPROGRESS; case 9: return 10009;
    default: return 10022;
    }
}
EXPORT int WSAGetLastError(void) { return (int)GetLastError(); }
EXPORT void WSASetLastError(int e) { set_error((DWORD)e); }

typedef struct { WORD wVersion, wHighVersion; unsigned short iMaxSockets, iMaxUdpDg; char *lpVendorInfo; char szDescription[257]; char szSystemStatus[129]; } WSADATA;
EXPORT int WSAStartup(WORD ver, WSADATA *d) {
    if (!d) return 10022;
    memset(d, 0, 408);
    d->wVersion = ver ? ver : 0x0202;
    d->wHighVersion = 0x0202;
    d->iMaxSockets = 0; d->iMaxUdpDg = 0;
    strcpy_(d->szDescription, "KAnarchy Winsock");
    strcpy_(d->szSystemStatus, "Running");
    return 0;
}
EXPORT int WSACleanup(void) { return 0; }
EXPORT SOCKET_ socket(int af, int type, int proto) {
    int t = type;
    if (af == 2) { if (type == 1) t = 1; else if (type == 2) t = 2; else if (type == 3) t = 2; }   // SOCK_STREAM=1, SOCK_DGRAM=2 (Linux)
    long r = SC3(LX_socket, af, t, proto);
    if (r < 0) { set_error((DWORD)ws_err(r)); return INVALID_SOCKET; }
    return (SOCKET_)(unsigned long)r;
}
EXPORT int closesocket(SOCKET_ s) {
    long r = SC1(LX_close, (int)s);
    if (r < 0) { set_error((DWORD)ws_err(r)); return SOCKET_ERROR; }
    return 0;
}
// Windows sockaddr: family(2) port(2, big-endian) addr(4) zero(8) — same as Linux for AF_INET/AF_INET6
EXPORT int bind(SOCKET_ s, const void *addr, int len) {
    long r = SC3(LX_bind, (int)s, addr, len);
    if (r < 0) { set_error((DWORD)ws_err(r)); return SOCKET_ERROR; }
    return 0;
}
EXPORT int connect(SOCKET_ s, const void *addr, int len) {
    long r = SC3(LX_connect, (int)s, addr, len);
    if (r < 0) { set_error((DWORD)ws_err(r)); return SOCKET_ERROR; }
    return 0;
}
EXPORT int listen(SOCKET_ s, int backlog) {
    long r = SC2(LX_listen, (int)s, backlog);
    if (r < 0) { set_error((DWORD)ws_err(r)); return SOCKET_ERROR; }
    return 0;
}
EXPORT SOCKET_ accept(SOCKET_ s, void *addr, int *len) {
    long r = SC3(LX_accept, (int)s, addr, len);
    if (r < 0) { set_error((DWORD)ws_err(r)); return INVALID_SOCKET; }
    return (SOCKET_)(unsigned long)r;
}
EXPORT int getpeername(SOCKET_ s, void *addr, int *len) {
    long r = SC3(LX_getpeername, (int)s, addr, len);
    if (r < 0) { set_error((DWORD)ws_err(r)); return SOCKET_ERROR; }
    return 0;
}
EXPORT int getsockname(SOCKET_ s, void *addr, int *len) {
    long r = SC3(LX_getsockname, (int)s, addr, len);
    if (r < 0) { set_error((DWORD)ws_err(r)); return SOCKET_ERROR; }
    return 0;
}
EXPORT int getsockopt(SOCKET_ s, int level, int opt, char *val, int *len) {
    long r = SC6(LX_getsockopt, (int)s, level, opt, (long)val, (long)len, 0);
    if (r < 0) { set_error((DWORD)ws_err(r)); return SOCKET_ERROR; }
    return 0;
}
EXPORT int setsockopt(SOCKET_ s, int level, int opt, const char *val, int len) {
    long r = SC6(LX_setsockopt, (int)s, level, opt, (long)val, len, 0);
    if (r < 0) { set_error((DWORD)ws_err(r)); return SOCKET_ERROR; }
    return 0;
}
EXPORT int shutdown(SOCKET_ s, int how) {
    long r = SC2(LX_shutdown, (int)s, how);
    if (r < 0) { set_error((DWORD)ws_err(r)); return SOCKET_ERROR; }
    return 0;
}
EXPORT int send(SOCKET_ s, const char *buf, int len, int flags) {
    long r = SC6(LX_sendto, (int)s, (long)buf, len, flags, 0, 0);
    if (r < 0) { set_error((DWORD)ws_err(r)); return SOCKET_ERROR; }
    return (int)r;
}
EXPORT int recv(SOCKET_ s, char *buf, int len, int flags) {
    long r = SC6(LX_recvfrom, (int)s, (long)buf, len, flags, 0, 0);
    if (r < 0) { set_error((DWORD)ws_err(r)); return SOCKET_ERROR; }
    return (int)r;
}
EXPORT int sendto(SOCKET_ s, const char *buf, int len, int flags, const void *to, int tolen) {
    long r = SC6(LX_sendto, (int)s, (long)buf, len, flags, (long)to, tolen);
    if (r < 0) { set_error((DWORD)ws_err(r)); return SOCKET_ERROR; }
    return (int)r;
}
EXPORT int recvfrom(SOCKET_ s, char *buf, int len, int flags, void *from, int *fromlen) {
    long r = SC6(LX_recvfrom, (int)s, (long)buf, len, flags, (long)from, (long)fromlen);
    if (r < 0) { set_error((DWORD)ws_err(r)); return SOCKET_ERROR; }
    return (int)r;
}
EXPORT unsigned long htonl(unsigned long v) { return ((v & 0xFF) << 24) | ((v & 0xFF00) << 8) | ((v >> 8) & 0xFF00) | ((v >> 24) & 0xFF); }
EXPORT unsigned short htons(unsigned short v) { return (unsigned short)((v << 8) | (v >> 8)); }
EXPORT unsigned long ntohl(unsigned long v) { return htonl(v); }
EXPORT unsigned short ntohs(unsigned short v) { return htons(v); }
EXPORT unsigned long inet_addr(const char *s) {
    unsigned long a[4] = { 0, 0, 0, 0 };
    int part = 0;
    for (; *s && part < 4; s++) {
        if (*s == '.') { part++; continue; }
        if (*s < '0' || *s > '9') return 0xFFFFFFFFu;
        a[part] = a[part] * 10 + (unsigned)(*s - '0');
    }
    return a[0] | (a[1] << 8) | (a[2] << 16) | (a[3] << 24);
}
EXPORT char *inet_ntoa(unsigned long a) {
    static char buf[32];
    unsigned char *b = (unsigned char *)&a;
    int k = 0;
    for (int i = 0; i < 4; i++) {
        char d[4]; int n = 0; unsigned v = b[i];
        do { d[n++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (n) buf[k++] = d[--n];
        buf[k++] = i < 3 ? '.' : 0;
    }
    return buf;
}
EXPORT int inet_pton(int af, const char *src, void *dst) {
    if (af != 2) return -1;
    unsigned long a = inet_addr(src);
    if (a == 0xFFFFFFFFu) return 0;
    memcpy(dst, &a, 4);
    return 1;
}
EXPORT const char *inet_ntop(int af, const void *src, char *dst, int size) {
    if (af != 2) return 0;
    char *s = inet_ntoa(*(const unsigned long *)src);
    int n = (int)strlen(s);
    if (n + 1 > size) return 0;
    memcpy(dst, s, (SIZE_T)n + 1);
    return dst;
}
// select over poll: Windows fd_set has a count and 8-byte socket values, timeval has 32-bit fields
struct win_fdset { unsigned int count; SOCKET_ fds[64]; };
struct win_timeval { long sec, usec; };
EXPORT int select(int nfds, struct win_fdset *rd, struct win_fdset *wr, struct win_fdset *ex, struct win_timeval *tv) {
    (void)nfds;
    struct { int fd; short ev, rev; } pfds[192];
    int np = 0, nrd = rd ? (int)rd->count : 0, nwr = wr ? (int)wr->count : 0, nex = ex ? (int)ex->count : 0;
    if (nrd > 64) nrd = 64; if (nwr > 64) nwr = 64; if (nex > 64) nex = 64;
    for (int i = 0; i < nrd; i++) { pfds[np].fd = (int)rd->fds[i]; pfds[np].ev = 1; pfds[np].rev = 0; np++; }      // POLLIN
    for (int i = 0; i < nwr; i++) { pfds[np].fd = (int)wr->fds[i]; pfds[np].ev = 4; pfds[np].rev = 0; np++; }      // POLLOUT
    for (int i = 0; i < nex; i++) { pfds[np].fd = (int)ex->fds[i]; pfds[np].ev = 2; pfds[np].rev = 0; np++; }      // POLLPRI
    struct { long long s, n; } ts = { 0, 0 };
    long long ms = -1;
    if (tv) { ms = (long long)tv->sec * 1000 + tv->usec / 1000; ts.s = ms / 1000; ts.n = (ms % 1000) * 1000000; }
    // Linux poll: struct pollfd { int fd; short events, revents; }; the kernel implements ppoll (271)
    long r = SC4(271, (long)pfds, np, tv ? (long)&ts : 0, 0);
    if (r < 0) { set_error((DWORD)ws_err(r)); return SOCKET_ERROR; }
    int ir = 0, iw = 0, ie = 0;
    for (int i = 0; i < nrd; i++) if (pfds[i].rev & 0x1FF) rd->fds[ir++] = rd->fds[i];
    for (int i = 0; i < nwr; i++) if (pfds[nrd + i].rev & 0x1FF) wr->fds[iw++] = wr->fds[i];
    for (int i = 0; i < nex; i++) if (pfds[nrd + nwr + i].rev & 0x1FF) ex->fds[ie++] = ex->fds[i];
    if (rd) rd->count = (unsigned)ir;
    if (wr) wr->count = (unsigned)iw;
    if (ex) ex->count = (unsigned)ie;
    return ir + iw + ie;
}
EXPORT int ioctlsocket(SOCKET_ s, long cmd, unsigned long *arg) {
    (void)s;
    if (cmd == 0x4004667F) { if (arg) *arg = 1; return 0; }        // FIONREAD
    if (cmd == 0x8004667E) return 0;                                 // FIONBIO
    return 0;
}
EXPORT int __WSAFDIsSet(SOCKET_ s, struct win_fdset *set) {
    if (!set) return 0;
    for (unsigned i = 0; i < set->count && i < 64; i++) if (set->fds[i] == s) return 1;
    return 0;
}
// name resolution: a tiny inet-only resolver (numeric and "localhost")
EXPORT unsigned long gethostbyname(const char *name) { (void)name; return 0; }
EXPORT char *gethostname(char *buf, int len) { if (buf && len > 8) strcpy_(buf, "kanarchy"); return 0; }
struct win_addrinfo { int flags, family, socktype, proto, addrlen; void *addr; char *canon; void *next; };
EXPORT int getaddrinfo(const char *node, const char *svc, const void *hints, struct win_addrinfo **out) {
    (void)svc;
    if (!out) return 10022;
    *out = 0;
    unsigned long ip = 0x0100007Fu;                     // 127.0.0.1
    if (node) {
        if (!strcmp_(node, "localhost")) ip = 0x0100007Fu;
        else ip = inet_addr(node);
        if (ip == 0xFFFFFFFFu) return WSAHOST_NOT_FOUND;
    }
    struct win_addrinfo *ai = (struct win_addrinfo *)k32_alloc(sizeof *ai + 16);
    if (!ai) return 10014;
    memset(ai, 0, sizeof *ai + 16);
    unsigned char *sa = (unsigned char *)(ai + 1);
    sa[0] = 2; sa[1] = 0; sa[2] = 0; sa[3] = 0;
    memcpy(sa + 4, &ip, 4);
    ai->family = 2; ai->socktype = 1; ai->proto = 6; ai->addrlen = 16; ai->addr = sa;
    (void)hints;
    *out = ai;
    return 0;
}
EXPORT void freeaddrinfo(struct win_addrinfo *ai) { while (ai) { struct win_addrinfo *n = (struct win_addrinfo *)ai->next; k32_free(ai); ai = n; } }
EXPORT int getnameinfo(const void *sa, int salen, char *host, int hostlen, char *serv, int servlen, int flags) {
    (void)salen; (void)flags;
    if (host && hostlen > 0) { strcpy_(host, "127.0.0.1"); }
    if (serv && servlen > 0) { serv[0] = 0; }
    (void)sa;
    return 0;
}
EXPORT int WSAAddressToStringA(void *sa, int salen, void *proto, char *out, unsigned long *outlen) {
    (void)sa; (void)salen; (void)proto; (void)out; (void)outlen;
    return 10022;
}
