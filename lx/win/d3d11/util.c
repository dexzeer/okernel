// d3d11.dll: logging, memory, COM refcounts.
#include "d3d.h"

extern LPVOID HeapAlloc(HANDLE h, DWORD f, SIZE_T n);
extern BOOL HeapFree(HANDLE h, DWORD f, LPVOID p);
extern HANDLE GetProcessHeap(void);

void *d3d_alloc(SIZE_T n) { return HeapAlloc(GetProcessHeap(), 8, n ? n : 1); }
void d3d_free(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }
void d3d_zero(void *p, SIZE_T n) { unsigned char *b = p; while (n--) *b++ = 0; }
void d3d_copy(void *d, const void *s, SIZE_T n) { unsigned char *a = d; const unsigned char *b = s; while (n--) *a++ = *b++; }
SIZE_T d3d_strlen(const char *s) { SIZE_T n = 0; while (s[n]) n++; return n; }

void d3d_log(const char *s) { SC3(LX_write, 1, (long)s, (long)d3d_strlen(s)); }

void d3d_logf(const char *fmt, ...) {
    char buf[512];
    int n = 0;
    const char *p = fmt;
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    while (*p && n < 500) {
        if (*p != '%') { buf[n++] = *p++; continue; }
        p++;
        if (*p == 's') { const char *s = __builtin_va_arg(ap, const char *); if (!s) s = "(null)"; while (*s && n < 500) buf[n++] = *s++; p++; }
        else if (*p == 'd' || *p == 'u' || *p == 'x') {
            unsigned v;
            if (*p == 'd') { int iv = __builtin_va_arg(ap, int); v = iv < 0 ? (unsigned)(-iv) : (unsigned)iv; if (iv < 0 && n < 500) buf[n++] = '-'; }
            else v = __builtin_va_arg(ap, unsigned);
            char d[16]; int k = 0;
            unsigned base = *p == 'x' ? 16 : 10;
            do { unsigned q = v % base; d[k++] = (char)(q < 10 ? '0' + q : 'a' + q - 10); v /= base; } while (v);
            while (k && n < 500) buf[n++] = d[--k];
            p++;
        } else if (*p == '%') { buf[n++] = '%'; p++; }
        else buf[n++] = *p++;
    }
    __builtin_va_end(ap);
    if (n > 0) SC3(LX_write, 1, (long)buf, n);
}

LONG com_addref(void *self) {
    struct d3d_iface *i = self;
    return ++i->core->refs;
}
LONG com_release(void *self) {
    struct d3d_iface *i = self;
    int n = --i->core->refs;
    if (n <= 0 && i->core->destroy) i->core->destroy(i->core);
    return n;
}
LONG com_qi_unknown(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (guid_eq(iid, &IID_IUnknown_)) { *out = self; com_addref(self); return S_OK; }
    return E_NOINTERFACE;
}

BOOL DllMain(HMODULE m, DWORD reason, LPVOID res) { (void)m; (void)reason; (void)res; return TRUE; }
