// user32 (and shell32/dwmapi that map to it): the remaining display, input, shell and DWM entry points.
#include "u32.h"

extern int GetSystemMetrics(int i);
extern void *memset(void *d, int c, SIZE_T n);

static int scr_w(void) { int v = GetSystemMetrics(0); return v > 0 ? v : 1920; }
static int scr_h(void) { int v = GetSystemMetrics(1); return v > 0 ? v : 1080; }

typedef struct { DWORD cbSize; RECT rcMonitor, rcWork; DWORD dwFlags; } MONITORINFO;
typedef struct { DWORD cbSize; RECT rcMonitor, rcWork; DWORD dwFlags; WCHAR szDevice[32]; } MONITORINFOEXW;

EXPORT BOOL GetMonitorInfoW(HANDLE mon, MONITORINFO *mi) {
    (void)mon;
    if (!mi) return FALSE;
    DWORD cb = mi->cbSize;
    memset(mi, 0, cb >= sizeof(MONITORINFOEXW) ? sizeof(MONITORINFOEXW) : sizeof(MONITORINFO));
    mi->cbSize = cb;
    mi->rcMonitor.left = 0; mi->rcMonitor.top = 0; mi->rcMonitor.right = scr_w(); mi->rcMonitor.bottom = scr_h();
    mi->rcWork = mi->rcMonitor;
    mi->dwFlags = 1;                                        // MONITORINFOF_PRIMARY
    if (cb >= sizeof(MONITORINFOEXW)) {
        static const WCHAR dev[] = { '\\', '\\', '.', '\\', 'D', 'I', 'S', 'P', 'L', 'A', 'Y', '1', 0 };
        for (int i = 0; i < 12; i++) ((MONITORINFOEXW *)mi)->szDevice[i] = dev[i];
    }
    return TRUE;
}
EXPORT BOOL GetMonitorInfoA(HANDLE mon, MONITORINFO *mi) { return GetMonitorInfoW(mon, mi); }

static void fill_devinfo(char *name, int nlen, unsigned ver_hi, unsigned ver_lo, unsigned size, unsigned extra, unsigned fields, unsigned bits, unsigned w, unsigned h, unsigned freq) {
    memset(name, 0, (SIZE_T)nlen);
    *(WORD *)(name + nlen - 16) = (WORD)ver_hi;             // dmSpecVersion / dmDriverVersion (relative to the fixed tail)
    *(WORD *)(name + nlen - 14) = (WORD)ver_lo;
    *(WORD *)(name + nlen - 12) = (WORD)size;               // dmSize
    *(WORD *)(name + nlen - 10) = (WORD)extra;              // dmDriverExtra
    *(DWORD *)(name + nlen - 8) = fields;                   // dmFields
    *(DWORD *)(name + nlen - 4) = bits;                     // dmBitsPerPel
    *(DWORD *)(name + nlen) = w;                            // dmPelsWidth
    *(DWORD *)(name + nlen + 4) = h;                        // dmPelsHeight
    *(DWORD *)(name + nlen + 12) = freq;                    // dmDisplayFrequency
}

EXPORT BOOL EnumDisplaySettingsA(LPCSTR dev, DWORD mode, BYTE *dm) {
    (void)dev;
    if (!dm || mode != 0xFFFFFFFFu) return FALSE;
    memset(dm, 0, 156);
    // tail offsets from the end of dmPelsWidth: bits=-8, fields=-12? layout: bits at 104, width 108, height 112, flags 116, freq 120
    *(WORD *)(dm + 32) = 0x0401; *(WORD *)(dm + 34) = 0x0401; *(WORD *)(dm + 36) = 156; *(WORD *)(dm + 38) = 0;
    *(DWORD *)(dm + 40) = 0x1C0000;                         // DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY
    *(DWORD *)(dm + 104) = 32;
    *(DWORD *)(dm + 108) = (DWORD)scr_w();
    *(DWORD *)(dm + 112) = (DWORD)scr_h();
    *(DWORD *)(dm + 120) = 60;
    return TRUE;
}
EXPORT BOOL EnumDisplaySettingsW(LPCWSTR dev, DWORD mode, BYTE *dm) {
    (void)dev;
    if (!dm || mode != 0xFFFFFFFFu) return FALSE;
    memset(dm, 0, 220);
    *(WORD *)(dm + 64) = 0x0401; *(WORD *)(dm + 66) = 0x0401; *(WORD *)(dm + 68) = 220; *(WORD *)(dm + 70) = 0;
    *(DWORD *)(dm + 72) = 0x1C0000;
    *(DWORD *)(dm + 168) = 32;
    *(DWORD *)(dm + 172) = (DWORD)scr_w();
    *(DWORD *)(dm + 176) = (DWORD)scr_h();
    *(DWORD *)(dm + 184) = 60;
    return TRUE;
}
EXPORT BOOL EnumDisplayDevicesW(LPCWSTR dev, DWORD num, void *info, DWORD flags) { (void)dev; (void)num; (void)info; (void)flags; return FALSE; }
EXPORT BOOL EnumDisplayDevicesA(LPCSTR dev, DWORD num, void *info, DWORD flags) { (void)dev; (void)num; (void)info; (void)flags; return FALSE; }
EXPORT void keybd_event(BYTE vk, BYTE scan, DWORD flags, ULONG_PTR extra) { (void)vk; (void)scan; (void)flags; (void)extra; }
EXPORT UINT GetRawInputDeviceList(void *list, UINT *count, UINT size) { (void)list; (void)size; if (count) *count = 0; return 0; }
EXPORT UINT GetRawInputDeviceInfoA(void *dev, UINT cmd, void *data, UINT *size) { (void)dev; (void)cmd; (void)data; if (size) *size = 0; return 0; }
EXPORT UINT GetRawInputDeviceInfoW(void *dev, UINT cmd, void *data, UINT *size) { return GetRawInputDeviceInfoA(dev, cmd, data, size); }

// shell32: known folders under C:\Users\user
EXPORT LONG SHGetFolderPathW(HWND h, int csidl, HANDLE token, DWORD flags, LPWSTR path) {
    (void)h; (void)token; (void)flags;
    const char *p = "C:\\Users\\user";
    int id = csidl & 0xFF;
    if (id == 0x1a) p = "C:\\Users\\user\\AppData\\Roaming";
    else if (id == 0x1c) p = "C:\\Users\\user\\AppData\\Local";
    else if (id == 5) p = "C:\\Users\\user\\Documents";
    if (!path) return (LONG)0x80004005;
    int i = 0;
    for (; p[i]; i++) path[i] = (WCHAR)(unsigned char)p[i];
    path[i] = 0;
    return 0;
}
EXPORT LONG SHGetFolderPathA(HWND h, int csidl, HANDLE token, DWORD flags, LPSTR path) {
    (void)h; (void)token; (void)flags;
    const char *p = "C:\\Users\\user";
    int id = csidl & 0xFF;
    if (id == 0x1a) p = "C:\\Users\\user\\AppData\\Roaming";
    else if (id == 0x1c) p = "C:\\Users\\user\\AppData\\Local";
    else if (id == 5) p = "C:\\Users\\user\\Documents";
    if (!path) return (LONG)0x80004005;
    int i = 0;
    for (; p[i]; i++) path[i] = p[i];
    path[i] = 0;
    return 0;
}

// dwmapi: composition is accepted, timing queries fail
EXPORT LONG DwmGetCompositionTimingInfo(HWND h, void *info) {
    (void)h;
    if (info) {
        UINT cb = *(UINT *)info;
        if (cb > 408) cb = 408;
        if (cb >= 4) memset((BYTE *)info + 4, 0, cb - 4);
    }
    return (LONG)0x80004001;
}
EXPORT LONG DwmGetWindowAttribute(HWND h, DWORD attr, void *out, DWORD size) { (void)h; (void)attr; if (out) memset(out, 0, size); return (LONG)0x80004001; }
EXPORT LONG DwmSetWindowAttribute(HWND h, DWORD attr, const void *in, DWORD size) { (void)h; (void)attr; (void)in; (void)size; return 0; }
EXPORT LONG DwmEnableMMCSS(BOOL enable) { (void)enable; return 0; }
