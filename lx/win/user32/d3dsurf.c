// user32: the client pixel surface of a window, for d3d11.dll's swap chain (double-underscore private exports).
#include "u32.h"

// The client area's pixels in the top-level window buffer, and its size. The buffer is BGRX (as GDI expects).
EXPORT void *__u32_client_surface(HWND h, int *w, int *h2, int *stride) {
    struct wnd *win = U_wnd(h);
    if (!win) return 0;
    struct wnd *t = U_top(win);
    if (!t || !t->px) return 0;
    int ox, oy;
    U_origin(win, &ox, &oy);
    if (w) *w = win->cw;
    if (h2) *h2 = win->ch;
    if (stride) *stride = t->stride;
    return (void *)(t->px + (long)oy * t->stride + ox);
}

// Tell the kernel that the client area changed.
EXPORT void __u32_present_client(HWND h) {
    struct wnd *win = U_wnd(h);
    if (!win) return;
    RECT r = { 0, 0, win->cw, win->ch };
    U_present_rect(win, &r);
}
