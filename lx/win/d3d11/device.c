// d3d11.dll: the D3D11 device, immediate context, resources, views, shaders and pipeline states.
#include "d3d.h"

extern void *__u32_client_surface(HWND h, int *w, int *h2, int *stride);

// ---- pixel formats ------------------------------------------------------------------------------------------------------

UINT format_bpp(UINT fmt) {
    switch (fmt) {
    case 1: case 2: case 3: case 4: return 16;
    case 5: case 6: case 7: case 8: return 12;
    case 9: case 10: case 11: case 12: case 13: return 8;
    case 14: case 15: case 16: case 17: case 18: case 19: case 20: case 21: return 8;
    case 22: case 23: case 24: case 25: return 4;
    case 26: case 27: case 28: case 29: case 30: case 31: case 32: return 4;
    case 33: case 34: case 35: case 36: case 37: return 4;
    case 39: case 40: case 41: case 42: case 43: case 44: case 45: case 46: case 47: return 4;
    case 48: case 49: case 50: case 51: case 52: return 2;
    case 53: case 54: case 55: case 56: case 57: case 58: case 59: return 2;
    case 60: case 61: case 62: case 63: case 64: case 65: case 66: return 1;
    case 67: case 68: case 69: return 4;
    case 70: case 71: case 72: return 1;
    case 73: case 74: case 75: return 2;
    case 76: case 77: case 78: return 2;
    case 79: case 80: case 81: return 1;
    case 82: case 83: case 84: return 2;
    case 85: case 86: return 2;
    case 87: case 88: case 89: case 90: case 91: case 92: case 93: return 4;
    case 94: case 95: case 96: return 2;
    case 97: case 98: case 99: return 2;
    default: return 4;
    }
}
int format_is_depth(UINT fmt) {
    return fmt == 39 || fmt == 40 || fmt == 44 || fmt == 45 || fmt == 46 || fmt == 47 || fmt == 18 || fmt == 19 || fmt == 20 || fmt == 21 || fmt == 53 || fmt == 55;
}
int format_is_float(UINT fmt) {
    return fmt == 2 || fmt == 6 || fmt == 10 || fmt == 15 || fmt == 25 || fmt == 34 || fmt == 41 || fmt == 54 || fmt == 57 || fmt == 40 || fmt == 19 || fmt == 16 || fmt == 17 || fmt == 42 || fmt == 43;
}
static int is_srgb(UINT fmt) { return fmt == 29 || fmt == 72 || fmt == 75 || fmt == 78 || fmt == 91 || fmt == 93 || fmt == 99; }
static float srgb_to_lin(float c) { return c; }
static float lin_to_srgb(float c) { return c; }
static float half_to_float(unsigned short h) {
    unsigned s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023;
    float v;
    if (e == 0) v = m * (1.0f / 16777216.0f);
    else if (e == 31) v = m ? __builtin_nanf("") : __builtin_inff();
    else {
        unsigned f = (e + 112) << 23 | (m << 13);
        __builtin_memcpy(&v, &f, 4);
    }
    return s ? -v : v;
}
static unsigned short float_to_half(float f) {
    unsigned x;
    __builtin_memcpy(&x, &f, 4);
    unsigned s = (x >> 16) & 0x8000, e = (x >> 23) & 255, m = x & 0x7FFFFF;
    if (e == 255) return (unsigned short)(s | 0x7C00 | (m ? 0x200 : 0));
    int ne = (int)e - 112;
    if (ne >= 31) return (unsigned short)(s | 0x7C00);
    if (ne <= 0) { if (ne < -10) return (unsigned short)s; m |= 0x800000; m >>= 1 - ne; return (unsigned short)(s | (m >> 13)); }
    return (unsigned short)(s | (ne << 10) | (m >> 13));
}

void format_to_rgba8(UINT fmt, const BYTE *src, float out[4]) {
    out[0] = out[1] = out[2] = 0; out[3] = 1;
    switch (fmt) {
    case 28: case 29: case 30: case 26:
        out[0] = src[0] / 255.0f; out[1] = src[1] / 255.0f; out[2] = src[2] / 255.0f; out[3] = src[3] / 255.0f;
        if (fmt == 29) { out[0] = srgb_to_lin(out[0]); out[1] = srgb_to_lin(out[1]); out[2] = srgb_to_lin(out[2]); }
        break;
    case 87: case 88: case 90: case 91: case 92: case 93:
        out[0] = src[2] / 255.0f; out[1] = src[1] / 255.0f; out[2] = src[0] / 255.0f; out[3] = (fmt == 88 || fmt == 92) ? 1.0f : src[3] / 255.0f;
        if (fmt == 91 || fmt == 93) { out[0] = srgb_to_lin(out[0]); out[1] = srgb_to_lin(out[1]); out[2] = srgb_to_lin(out[2]); }
        break;
    case 2: { const float *f = (const float *)src; out[0] = f[0]; out[1] = f[1]; out[2] = f[2]; out[3] = f[3]; break; }
    case 10: { const unsigned short *h = (const unsigned short *)src; out[0] = half_to_float(h[0]); out[1] = half_to_float(h[1]); out[2] = half_to_float(h[2]); out[3] = half_to_float(h[3]); break; }
    case 11: { const unsigned short *u = (const unsigned short *)src; out[0] = u[0] / 65535.0f; out[1] = u[1] / 65535.0f; out[2] = u[2] / 65535.0f; out[3] = u[3] / 65535.0f; break; }
    case 15: { const float *f = (const float *)src; out[0] = f[0]; out[1] = f[1]; out[2] = 0; out[3] = 1; break; }
    case 16: { const unsigned *u = (const unsigned *)src; out[0] = (float)u[0]; out[1] = (float)u[1]; out[2] = 0; out[3] = 1; break; }
    case 34: { const unsigned short *h = (const unsigned short *)src; out[0] = half_to_float(h[0]); out[1] = half_to_float(h[1]); out[2] = 0; out[3] = 1; break; }
    case 35: { const unsigned short *u = (const unsigned short *)src; out[0] = u[0] / 65535.0f; out[1] = u[1] / 65535.0f; out[2] = 0; out[3] = 1; break; }
    case 41: { float f; __builtin_memcpy(&f, src, 4); out[0] = f; out[1] = 0; out[2] = 0; out[3] = 1; break; }
    case 42: { unsigned u; __builtin_memcpy(&u, src, 4); out[0] = (float)u; out[1] = 0; out[2] = 0; out[3] = 1; break; }
    case 49: out[0] = src[0] / 255.0f; out[1] = src[1] / 255.0f; out[2] = 0; out[3] = 1; break;
    case 50: out[0] = src[0] / 255.0f; out[1] = src[1] / 255.0f; break;
    case 54: { const unsigned short *h = (const unsigned short *)src; out[0] = half_to_float(h[0]); out[1] = 0; out[2] = 0; out[3] = 1; break; }
    case 56: { const unsigned short *u = (const unsigned short *)src; out[0] = u[0] / 65535.0f; out[1] = 0; out[2] = 0; out[3] = 1; break; }
    case 61: out[0] = src[0] / 255.0f; out[1] = 0; out[2] = 0; out[3] = 1; break;
    case 65: out[0] = 0; out[1] = 0; out[2] = 0; out[3] = src[0] / 255.0f; break;
    case 24: { unsigned v; __builtin_memcpy(&v, src, 4); out[0] = (v & 1023) / 1023.0f; out[1] = ((v >> 10) & 1023) / 1023.0f; out[2] = ((v >> 20) & 1023) / 1023.0f; out[3] = ((v >> 30) & 3) / 3.0f; break; }
    case 85: { unsigned short v; __builtin_memcpy(&v, src, 2); out[0] = ((v >> 11) & 31) / 31.0f; out[1] = ((v >> 5) & 63) / 63.0f; out[2] = (v & 31) / 31.0f; out[3] = 1; break; }
    case 86: { unsigned short v; __builtin_memcpy(&v, src, 2); out[0] = ((v >> 10) & 31) / 31.0f; out[1] = ((v >> 5) & 31) / 31.0f; out[2] = (v & 31) / 31.0f; out[3] = (v >> 15) ? 1.0f : 0.0f; break; }
    case 40: { float f; __builtin_memcpy(&f, src, 4); out[0] = f; out[1] = 0; out[2] = 0; out[3] = 1; break; }
    case 45: { unsigned v; __builtin_memcpy(&v, src, 4); out[0] = (v & 0xFFFFFF) / 16777215.0f; out[1] = 0; out[2] = 0; out[3] = 1; break; }
    default:
        out[0] = src[0] / 255.0f; out[1] = src[1] / 255.0f; out[2] = src[2] / 255.0f; out[3] = src[3] / 255.0f;
        break;
    }
}

void format_from_rgba8(UINT fmt, float in[4], BYTE *dst) {
    float c[4] = { in[0], in[1], in[2], in[3] };
    if (fmt == 29 || fmt == 91) { c[0] = lin_to_srgb(c[0]); c[1] = lin_to_srgb(c[1]); c[2] = lin_to_srgb(c[2]); }
    switch (fmt) {
    case 28: case 29: case 30: case 26:
        for (int i = 0; i < 4; i++) { float v = c[i] * 255.0f + 0.5f; if (v < 0) v = 0; if (v > 255) v = 255; dst[i] = (BYTE)(int)v; }
        break;
    case 87: case 88: case 90: case 91: case 92: case 93: {
        BYTE t[4];
        for (int i = 0; i < 4; i++) { float v = c[i] * 255.0f + 0.5f; if (v < 0) v = 0; if (v > 255) v = 255; t[i] = (BYTE)(int)v; }
        dst[0] = t[2]; dst[1] = t[1]; dst[2] = t[0]; dst[3] = (fmt == 88 || fmt == 92) ? 255 : t[3];
        break;
    }
    case 2: { float *f = (float *)dst; f[0] = c[0]; f[1] = c[1]; f[2] = c[2]; f[3] = c[3]; break; }
    case 10: { unsigned short *h = (unsigned short *)dst; for (int i = 0; i < 4; i++) h[i] = float_to_half(c[i]); break; }
    case 11: { unsigned short *u = (unsigned short *)dst; for (int i = 0; i < 4; i++) { float v = c[i] * 65535.0f + 0.5f; if (v < 0) v = 0; if (v > 65535) v = 65535; u[i] = (unsigned short)(int)v; } break; }
    case 15: { float *f = (float *)dst; f[0] = c[0]; f[1] = c[1]; break; }
    case 16: { unsigned *u = (unsigned *)dst; u[0] = (unsigned)c[0]; u[1] = (unsigned)c[1]; break; }
    case 34: { unsigned short *h = (unsigned short *)dst; h[0] = float_to_half(c[0]); h[1] = float_to_half(c[1]); break; }
    case 35: { unsigned short *u = (unsigned short *)dst; for (int i = 0; i < 2; i++) { float v = c[i] * 65535.0f + 0.5f; if (v < 0) v = 0; if (v > 65535) v = 65535; u[i] = (unsigned short)(int)v; } break; }
    case 41: { float f = c[0]; __builtin_memcpy(dst, &f, 4); break; }
    case 42: { unsigned u = (unsigned)c[0]; __builtin_memcpy(dst, &u, 4); break; }
    case 49: for (int i = 0; i < 2; i++) { float v = c[i] * 255.0f + 0.5f; if (v < 0) v = 0; if (v > 255) v = 255; dst[i] = (BYTE)(int)v; } break;
    case 50: for (int i = 0; i < 2; i++) { float v = c[i] * 255.0f + 0.5f; if (v < 0) v = 0; if (v > 255) v = 255; dst[i] = (BYTE)(int)v; } break;
    case 54: { unsigned short h = float_to_half(c[0]); __builtin_memcpy(dst, &h, 2); break; }
    case 56: { float v = c[0] * 65535.0f + 0.5f; if (v < 0) v = 0; if (v > 65535) v = 65535; unsigned short u = (unsigned short)(int)v; __builtin_memcpy(dst, &u, 2); break; }
    case 61: { float v = c[0] * 255.0f + 0.5f; if (v < 0) v = 0; if (v > 255) v = 255; dst[0] = (BYTE)(int)v; break; }
    case 65: { float v = c[3] * 255.0f + 0.5f; if (v < 0) v = 0; if (v > 255) v = 255; dst[0] = (BYTE)(int)v; break; }
    case 24: {
        unsigned r = (unsigned)(c[0] * 1023.0f + 0.5f), g = (unsigned)(c[1] * 1023.0f + 0.5f), b = (unsigned)(c[2] * 1023.0f + 0.5f), a = (unsigned)(c[3] * 3.0f + 0.5f);
        if (r > 1023) r = 1023; if (g > 1023) g = 1023; if (b > 1023) b = 1023; if (a > 3) a = 3;
        unsigned v = r | (g << 10) | (b << 20) | (a << 30);
        __builtin_memcpy(dst, &v, 4);
        break;
    }
    case 85: {
        unsigned r = (unsigned)(c[0] * 31.0f + 0.5f), g = (unsigned)(c[1] * 63.0f + 0.5f), b = (unsigned)(c[2] * 31.0f + 0.5f);
        if (r > 31) r = 31; if (g > 63) g = 63; if (b > 31) b = 31;
        unsigned short v = (unsigned short)((r << 11) | (g << 5) | b);
        __builtin_memcpy(dst, &v, 2);
        break;
    }
    case 86: {
        unsigned r = (unsigned)(c[0] * 31.0f + 0.5f), g = (unsigned)(c[1] * 31.0f + 0.5f), b = (unsigned)(c[2] * 31.0f + 0.5f);
        if (r > 31) r = 31; if (g > 31) g = 31; if (b > 31) b = 31;
        unsigned short v = (unsigned short)((r << 10) | (g << 5) | b | (c[3] >= 0.5f ? 0x8000 : 0));
        __builtin_memcpy(dst, &v, 2);
        break;
    }
    case 40: { float f = c[0]; __builtin_memcpy(dst, &f, 4); break; }
    case 45: {
        unsigned d = (unsigned)(c[0] * 16777215.0f + 0.5f); if (d > 0xFFFFFF) d = 0xFFFFFF;
        unsigned v = d | ((unsigned)(c[1] * 255.0f + 0.5f) << 24);
        __builtin_memcpy(dst, &v, 4);
        break;
    }
    default:
        for (int i = 0; i < 4; i++) { float v = c[i] * 255.0f + 0.5f; if (v < 0) v = 0; if (v > 255) v = 255; dst[i] = (BYTE)(int)v; }
        break;
    }
}
float format_read_depth(UINT fmt, const BYTE *src) {
    if (fmt == 40 || fmt == 39) { float f; __builtin_memcpy(&f, src, 4); return f; }
    if (fmt == 45 || fmt == 44) { unsigned v; __builtin_memcpy(&v, src, 4); return (v & 0xFFFFFF) / 16777215.0f; }
    if (fmt == 55) { unsigned short v; __builtin_memcpy(&v, src, 2); return v / 65535.0f; }
    float f; __builtin_memcpy(&f, src, 4); return f;
}
void format_write_depth(UINT fmt, BYTE *dst, float d) {
    if (d < 0) d = 0; if (d > 1) d = 1;
    if (fmt == 40 || fmt == 39) { __builtin_memcpy(dst, &d, 4); return; }
    if (fmt == 45 || fmt == 44) { unsigned v; __builtin_memcpy(&v, dst, 4); v = (v & 0xFF000000u) | (unsigned)(d * 16777215.0f + 0.5f); __builtin_memcpy(dst, &v, 4); return; }
    if (fmt == 55) { unsigned short v = (unsigned short)(d * 65535.0f + 0.5f); __builtin_memcpy(dst, &v, 2); return; }
    __builtin_memcpy(dst, &d, 4);
}

// ---- object vtables and common methods -----------------------------------------------------------------------------------

#define VT_SLOT(i) ((void *)((struct d3d_iface *)self)->vt[i])

static LONG obj_addref(void *self) { return com_addref(self); }
static LONG obj_release(void *self) { return com_release(self); }

static void child_get_device(void *self, void **out) {
    struct d3d_core *c = ((struct d3d_iface *)self)->core;
    if (!out) return;
    if (c->dev) { *out = &c->dev->i_dev; com_addref(*out); }
    else *out = 0;
}
static HRESULT child_get_priv(void *self, const struct guid *g, UINT *sz, void *d) { (void)self; (void)g; (void)sz; (void)d; return E_FAIL; }
static HRESULT child_set_priv(void *self, const struct guid *g, UINT sz, const void *d) { (void)self; (void)g; (void)sz; (void)d; return S_OK; }
static HRESULT child_set_priv_if(void *self, const struct guid *g, void *u) { (void)self; (void)g; (void)u; return S_OK; }

// ---- texture -------------------------------------------------------------------------------------------------------------

static void texture_destroy(struct d3d_core *c) {
    struct d3d_texture *t = (struct d3d_texture *)c;
    if (t->owns && t->pixels) d3d_free(t->pixels);
    d3d_free(t);
}
static HRESULT tex_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    struct d3d_texture *t = (struct d3d_texture *)((struct d3d_iface *)self)->core;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_ID3D11DeviceChild) || guid_eq(iid, &IID_ID3D11Resource) || guid_eq(iid, &IID_ID3D11Texture2D) || guid_eq(iid, &IID_ID3D11Texture2D1)) {
        *out = &t->i_tex; com_addref(*out); return S_OK;
    }
    if (guid_eq(iid, &IID_IDXGISurface) || guid_eq(iid, &IID_IDXGISurface1) || guid_eq(iid, &IID_IDXGISurface2) || guid_eq(iid, &IID_IDXGIResource) || guid_eq(iid, &IID_IDXGIResource1)) {
        *out = &t->i_surf; com_addref(*out); return S_OK;
    }
    return E_NOINTERFACE;
}
static void tex_get_type(void *self, UINT *dim) { (void)self; if (dim) *dim = 3; }
static void tex_set_evict(void *self, UINT p) { (void)self; (void)p; }
static UINT tex_get_evict(void *self) { (void)self; return 0; }
static void tex_get_desc(void *self, D3D11_TEXTURE2D_DESC *d) {
    struct d3d_texture *t = (struct d3d_texture *)((struct d3d_iface *)self)->core;
    if (d) *d = t->desc;
}
static const void *const tex_vt[] = {
    (const void *)tex_qi, (const void *)obj_addref, (const void *)obj_release,
    (const void *)child_get_device, (const void *)child_get_priv, (const void *)child_set_priv, (const void *)child_set_priv_if,
    (const void *)tex_get_type, (const void *)tex_set_evict, (const void *)tex_get_evict, (const void *)tex_get_desc, (const void *)tex_get_desc
};
static void tex_surf_init(struct d3d_texture *t);

struct d3d_texture *d3d_texture_wrap(struct d3d_device *dev, BYTE *pixels, UINT w, UINT h, UINT format, UINT row_pitch, struct dxgi_swapchain *sc, int index) {
    struct d3d_texture *t = (struct d3d_texture *)d3d_alloc(sizeof *t);
    if (!t) return 0;
    d3d_zero(t, sizeof *t);
    t->core.refs = 1; t->core.kind = OBJ_TEXTURE; t->core.destroy = texture_destroy; t->core.dev = dev;
    t->i_tex.vt = tex_vt; t->i_tex.core = &t->core;
    t->desc.Width = w; t->desc.Height = h; t->desc.MipLevels = 1; t->desc.ArraySize = 1; t->desc.Format = format;
    t->desc.SampleDesc.Count = 1; t->desc.SampleDesc.Quality = 0; t->desc.Usage = D3D11_USAGE_DEFAULT;
    t->desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    t->pixels = pixels; t->data = pixels; t->owns = 0; t->row_pitch = row_pitch; t->slice_pitch = row_pitch * h;
    t->sc = sc; t->sc_index = index;
    tex_surf_init(t);
    return t;
}

static UINT mip_count(UINT w, UINT h) {
    UINT n = 1;
    while (w > 1 || h > 1) { w = w > 1 ? w >> 1 : 1; h = h > 1 ? h >> 1 : 1; n++; }
    return n;
}
static SIZE_T mip_size(UINT w, UINT h, UINT bpp) { return (SIZE_T)w * h * bpp; }
// pointer, row pitch and slice pitch of a subresource
static void tex_subresource(struct d3d_texture *t, UINT sub, BYTE **data, UINT *rowp, UINT *slicep) {
    UINT bpp = format_bpp(t->desc.Format);
    UINT mips = t->desc.MipLevels ? t->desc.MipLevels : 1;
    UINT mip = sub % mips, slice = sub / mips;
    UINT w = t->desc.Width, h = t->desc.Height;
    SIZE_T off = 0;
    for (UINT m = 0; m < mip; m++) { off += mip_size(w, h, bpp); if (w > 1) w >>= 1; if (h > 1) h >>= 1; }
    SIZE_T slice_sz = 0;
    { UINT ww = t->desc.Width, hh = t->desc.Height; for (UINT m = 0; m < mips; m++) { slice_sz += mip_size(ww, hh, bpp); if (ww > 1) ww >>= 1; if (hh > 1) hh >>= 1; } }
    off += (SIZE_T)slice * slice_sz;
    *data = t->pixels + off;
    if (rowp) *rowp = w * bpp;
    if (slicep) *slicep = (UINT)slice_sz;
}

HRESULT d3d11_create_texture2d(struct d3d_device *d, const D3D11_TEXTURE2D_DESC *desc, const D3D11_SUBRESOURCE_DATA *init, struct d3d_texture **out) {
    if (!desc || !out) return E_INVALIDARG;
    *out = 0;
    if (desc->Width == 0 || desc->Height == 0) return E_INVALIDARG;
    UINT bpp = format_bpp(desc->Format);
    UINT mips = desc->MipLevels;
    if (mips == 0) mips = mip_count(desc->Width, desc->Height);
    if (mips == 0) mips = 1;
    UINT slices = desc->ArraySize ? desc->ArraySize : 1;
    SIZE_T slice_sz = 0;
    { UINT w = desc->Width, h = desc->Height; for (UINT m = 0; m < mips; m++) { slice_sz += mip_size(w, h, bpp); if (w > 1) w >>= 1; if (h > 1) h >>= 1; } }
    SIZE_T total = slice_sz * slices;
    struct d3d_texture *t = (struct d3d_texture *)d3d_alloc(sizeof *t);
    if (!t) return E_OUTOFMEMORY;
    d3d_zero(t, sizeof *t);
    t->core.refs = 1; t->core.kind = OBJ_TEXTURE; t->core.destroy = texture_destroy; t->core.dev = d;
    t->i_tex.vt = tex_vt; t->i_tex.core = &t->core;
    t->desc = *desc;
    t->desc.MipLevels = mips;
    t->desc.ArraySize = slices;
    if (t->desc.SampleDesc.Count == 0) t->desc.SampleDesc.Count = 1;
    t->row_pitch = desc->Width * bpp;
    t->slice_pitch = (UINT)slice_sz;
    t->pixels = (BYTE *)d3d_alloc(total ? total : 4);
    if (!t->pixels) { d3d_free(t); return E_OUTOFMEMORY; }
    d3d_zero(t->pixels, total ? total : 4);
    t->data = t->pixels;
    t->owns = 1;
    if (init) {
        for (UINT i = 0; i < mips * slices; i++) {
            if (!init[i].pSysMem) continue;
            BYTE *dst; UINT dpitch;
            tex_subresource(t, i, &dst, &dpitch, 0);
            UINT w = desc->Width, h = desc->Height, m = i % mips;
            for (UINT k = 0; k < m; k++) { if (w > 1) w >>= 1; if (h > 1) h >>= 1; }
            UINT srcpitch = init[i].SysMemPitch ? init[i].SysMemPitch : w * bpp;
            for (UINT y = 0; y < h; y++) d3d_copy(dst + (SIZE_T)y * dpitch, (const BYTE *)init[i].pSysMem + (SIZE_T)y * srcpitch, (SIZE_T)w * bpp);
        }
    }
    tex_surf_init(t);
    *out = t;
    return S_OK;
}

static void tex_surf_init(struct d3d_texture *t) {
    extern const void *const surf_vt[];                 // dxgi.c
    t->i_surf.vt = surf_vt; t->i_surf.core = &t->core;
}

// ---- buffer --------------------------------------------------------------------------------------------------------------

static void buffer_destroy(struct d3d_core *c) {
    struct d3d_buffer *b = (struct d3d_buffer *)c;
    if (b->data) d3d_free(b->data);
    d3d_free(b);
}
static HRESULT buf_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_ID3D11DeviceChild) || guid_eq(iid, &IID_ID3D11Resource) || guid_eq(iid, &IID_ID3D11Buffer)) {
        *out = self; com_addref(self); return S_OK;
    }
    return E_NOINTERFACE;
}
static void buf_get_type(void *self, UINT *dim) { (void)self; if (dim) *dim = 1; }
static void buf_get_desc(void *self, D3D11_BUFFER_DESC *d) {
    struct d3d_buffer *b = (struct d3d_buffer *)((struct d3d_iface *)self)->core;
    if (d) *d = b->desc;
}
static const void *const buf_vt[] = {
    (const void *)buf_qi, (const void *)obj_addref, (const void *)obj_release,
    (const void *)child_get_device, (const void *)child_get_priv, (const void *)child_set_priv, (const void *)child_set_priv_if,
    (const void *)buf_get_type, (const void *)tex_set_evict, (const void *)tex_get_evict, (const void *)buf_get_desc
};

// ---- views ---------------------------------------------------------------------------------------------------------------

static void view_destroy(struct d3d_core *c) { d3d_free(c); }
static HRESULT view_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    struct d3d_view *v = (struct d3d_view *)((struct d3d_iface *)self)->core;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_ID3D11DeviceChild) || guid_eq(iid, &IID_ID3D11View)) { *out = self; com_addref(self); return S_OK; }
    if (v->kind == OBJ_SRV && (guid_eq(iid, &IID_ID3D11ShaderResourceView) || guid_eq(iid, &IID_ID3D11ShaderResourceView1))) { *out = self; com_addref(self); return S_OK; }
    if (v->kind == OBJ_RTV && (guid_eq(iid, &IID_ID3D11RenderTargetView) || guid_eq(iid, &IID_ID3D11RenderTargetView1))) { *out = self; com_addref(self); return S_OK; }
    if (v->kind == OBJ_DSV && guid_eq(iid, &IID_ID3D11DepthStencilView)) { *out = self; com_addref(self); return S_OK; }
    if (v->kind == OBJ_UAV && (guid_eq(iid, &IID_ID3D11UnorderedAccessView) || guid_eq(iid, &IID_ID3D11UnorderedAccessView1))) { *out = self; com_addref(self); return S_OK; }
    return E_NOINTERFACE;
}
static void view_get_resource(void *self, void **out) {
    struct d3d_view *v = (struct d3d_view *)((struct d3d_iface *)self)->core;
    if (!out) return;
    if (v->tex) { *out = &v->tex->i_tex; com_addref(*out); }
    else if (v->buf) { *out = &v->buf->i_buf; com_addref(*out); }
    else *out = 0;
}
static void view_get_desc(void *self, void *out) {
    struct d3d_view *v = (struct d3d_view *)((struct d3d_iface *)self)->core;
    if (!out) return;
    if (v->kind == OBJ_SRV) d3d_copy(out, &v->desc.srv, sizeof(D3D11_SHADER_RESOURCE_VIEW_DESC));
    else if (v->kind == OBJ_RTV) d3d_copy(out, &v->desc.rtv, sizeof(D3D11_RENDER_TARGET_VIEW_DESC));
    else if (v->kind == OBJ_DSV) d3d_copy(out, &v->desc.dsv, sizeof(D3D11_DEPTH_STENCIL_VIEW_DESC));
    else d3d_copy(out, &v->desc.uav, sizeof(D3D11_UNORDERED_ACCESS_VIEW_DESC));
}
static const void *const view_vt[] = {
    (const void *)view_qi, (const void *)obj_addref, (const void *)obj_release,
    (const void *)child_get_device, (const void *)child_get_priv, (const void *)child_set_priv, (const void *)child_set_priv_if,
    (const void *)view_get_resource, (const void *)view_get_desc, (const void *)view_get_desc
};

static HRESULT make_view(struct d3d_device *d, int kind, void *res, const void *desc_in, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (!res) return E_INVALIDARG;
    struct d3d_core *rc = ((struct d3d_iface *)res)->core;
    struct d3d_texture *tex = 0; struct d3d_buffer *buf = 0;
    if (rc->kind == OBJ_TEXTURE) tex = (struct d3d_texture *)rc;
    else if (rc->kind == OBJ_BUFFER) buf = (struct d3d_buffer *)rc;
    else return E_INVALIDARG;
    struct d3d_view *v = (struct d3d_view *)d3d_alloc(sizeof *v);
    if (!v) return E_OUTOFMEMORY;
    d3d_zero(v, sizeof *v);
    v->core.refs = 1; v->core.kind = kind; v->core.destroy = view_destroy; v->core.dev = d;
    v->i_view.vt = view_vt; v->i_view.core = &v->core;
    v->kind = kind; v->tex = tex; v->buf = buf;
    UINT fmt = tex ? tex->desc.Format : (buf ? 0 : 0);
    if (kind == OBJ_SRV) {
        if (desc_in) v->desc.srv = *(const D3D11_SHADER_RESOURCE_VIEW_DESC *)desc_in;
        else { v->desc.srv.Format = fmt; v->desc.srv.ViewDimension = buf ? D3D11_SRV_DIMENSION_BUFFER : D3D11_SRV_DIMENSION_TEXTURE2D; v->desc.srv.tex.MipLevels = 0xFFFFFFFFu; }
        v->mip = 0;
        if (v->desc.srv.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D || v->desc.srv.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY) {
            v->mip = v->desc.srv.tex.MostDetailedMip;
            if (tex) {
                UINT w = tex->desc.Width >> v->mip; if (w < 1) w = 1;
                UINT h = tex->desc.Height >> v->mip; if (h < 1) h = 1;
                v->width = w; v->height = h;
            }
        } else if (tex) { v->width = tex->desc.Width; v->height = tex->desc.Height; }
    } else if (kind == OBJ_RTV) {
        if (desc_in) v->desc.rtv = *(const D3D11_RENDER_TARGET_VIEW_DESC *)desc_in;
        else { v->desc.rtv.Format = fmt; v->desc.rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D; }
        v->mip = v->desc.rtv.tex.MipSlice;
        if (tex) { UINT w = tex->desc.Width >> v->mip; if (w < 1) w = 1; UINT h = tex->desc.Height >> v->mip; if (h < 1) h = 1; v->width = w; v->height = h; }
    } else if (kind == OBJ_DSV) {
        if (desc_in) v->desc.dsv = *(const D3D11_DEPTH_STENCIL_VIEW_DESC *)desc_in;
        else { v->desc.dsv.Format = fmt; v->desc.dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D; }
        v->mip = v->desc.dsv.tex.MipSlice;
        if (tex) { v->width = tex->desc.Width; v->height = tex->desc.Height; }
    } else {
        if (desc_in) v->desc.uav = *(const D3D11_UNORDERED_ACCESS_VIEW_DESC *)desc_in;
        else { v->desc.uav.Format = fmt; v->desc.uav.ViewDimension = buf ? D3D11_UAV_DIMENSION_BUFFER : D3D11_UAV_DIMENSION_TEXTURE2D; }
        if (tex) { v->width = tex->desc.Width; v->height = tex->desc.Height; }
    }
    *out = &v->i_view;
    return S_OK;
}

// ---- shaders -------------------------------------------------------------------------------------------------------------

static void shader_destroy(struct d3d_core *c) {
    struct d3d_shader *s = (struct d3d_shader *)c;
    if (s->parsed) shader_free(s->parsed);
    if (s->code) d3d_free(s->code);
    d3d_free(s);
}
static HRESULT sh_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    struct d3d_shader *s = (struct d3d_shader *)((struct d3d_iface *)self)->core;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_ID3D11DeviceChild)) { *out = self; com_addref(self); return S_OK; }
    const struct guid *want = 0;
    if (s->type == OBJ_VS) want = &IID_ID3D11VertexShader;
    else if (s->type == OBJ_PS) want = &IID_ID3D11PixelShader;
    else if (s->type == OBJ_GS) want = &IID_ID3D11GeometryShader;
    else if (s->type == OBJ_HS) want = &IID_ID3D11HullShader;
    else if (s->type == OBJ_DS) want = &IID_ID3D11DomainShader;
    else if (s->type == OBJ_CS) want = &IID_ID3D11ComputeShader;
    if (want && guid_eq(iid, want)) { *out = self; com_addref(self); return S_OK; }
    return E_NOINTERFACE;
}
static const void *const sh_vt[] = {
    (const void *)sh_qi, (const void *)obj_addref, (const void *)obj_release,
    (const void *)child_get_device, (const void *)child_get_priv, (const void *)child_set_priv, (const void *)child_set_priv_if
};
static const char *shader_kind_name(int type) {
    switch (type) { case OBJ_VS: return "VS"; case OBJ_PS: return "PS"; case OBJ_GS: return "GS"; case OBJ_HS: return "HS"; case OBJ_DS: return "DS"; default: return "CS"; }
}
static HRESULT make_shader(struct d3d_device *d, int type, const void *code, SIZE_T len, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (!code || len < 4) return E_INVALIDARG;
    struct d3d_shader *s = (struct d3d_shader *)d3d_alloc(sizeof *s);
    if (!s) return E_OUTOFMEMORY;
    d3d_zero(s, sizeof *s);
    s->core.refs = 1; s->core.kind = type; s->core.destroy = shader_destroy; s->core.dev = d;
    s->i_sh.vt = sh_vt; s->i_sh.core = &s->core;
    s->type = type; s->size = (UINT)len;
    s->code = (BYTE *)d3d_alloc(len);
    if (!s->code) { d3d_free(s); return E_OUTOFMEMORY; }
    d3d_copy(s->code, code, len);
    int err = 0;
    s->parsed = shader_parse(s->code, (UINT)len, &err);
    *out = &s->i_sh;
    return S_OK;
}

// ---- input layout --------------------------------------------------------------------------------------------------------

static void il_destroy(struct d3d_core *c) {
    struct d3d_input_layout *il = (struct d3d_input_layout *)c;
    if (il->elems) {
        for (UINT i = 0; i < il->count; i++) if (il->elems[i].SemanticName) d3d_free((void *)il->elems[i].SemanticName);
        d3d_free(il->elems);
    }
    if (il->vs_sig) d3d_free(il->vs_sig);
    d3d_free(il);
}
static HRESULT il_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_ID3D11DeviceChild) || guid_eq(iid, &IID_ID3D11InputLayout)) { *out = self; com_addref(self); return S_OK; }
    return E_NOINTERFACE;
}
static const void *const il_vt[] = {
    (const void *)il_qi, (const void *)obj_addref, (const void *)obj_release,
    (const void *)child_get_device, (const void *)child_get_priv, (const void *)child_set_priv, (const void *)child_set_priv_if
};

// ---- states --------------------------------------------------------------------------------------------------------------

static void state_destroy(struct d3d_core *c) { d3d_free(c); }
static HRESULT st_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    struct d3d_core *c = ((struct d3d_iface *)self)->core;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_ID3D11DeviceChild)) { *out = self; com_addref(self); return S_OK; }
    const struct guid *want = 0;
    if (c->kind == OBJ_SAMPLER) want = &IID_ID3D11SamplerState;
    else if (c->kind == OBJ_RASTERIZER) want = &IID_ID3D11RasterizerState;
    else if (c->kind == OBJ_BLEND) want = &IID_ID3D11BlendState;
    else if (c->kind == OBJ_DSS) want = &IID_ID3D11DepthStencilState;
    if (want && guid_eq(iid, want)) { *out = self; com_addref(self); return S_OK; }
    // the "1"/"2" variants: accept as well
    if (c->kind == OBJ_RASTERIZER && (guid_eq(iid, &IID_ID3D11RasterizerState1) || guid_eq(iid, &IID_ID3D11RasterizerState2))) { *out = self; com_addref(self); return S_OK; }
    if (c->kind == OBJ_BLEND && guid_eq(iid, &IID_ID3D11BlendState1)) { *out = self; com_addref(self); return S_OK; }
    return E_NOINTERFACE;
}
static void st_get_desc(void *self, void *out) {
    if (!out) return;
    struct d3d_core *c = ((struct d3d_iface *)self)->core;
    if (c->kind == OBJ_SAMPLER) d3d_copy(out, &((struct d3d_sampler *)c)->desc, sizeof(D3D11_SAMPLER_DESC));
    else if (c->kind == OBJ_RASTERIZER) d3d_copy(out, &((struct d3d_rasterizer *)c)->desc, sizeof(D3D11_RASTERIZER_DESC));
    else if (c->kind == OBJ_BLEND) d3d_copy(out, &((struct d3d_blend *)c)->desc, sizeof(D3D11_BLEND_DESC));
    else if (c->kind == OBJ_DSS) d3d_copy(out, &((struct d3d_dss *)c)->desc, sizeof(D3D11_DEPTH_STENCIL_DESC));
}
static const void *const st_vt[] = {
    (const void *)st_qi, (const void *)obj_addref, (const void *)obj_release,
    (const void *)child_get_device, (const void *)child_get_priv, (const void *)child_set_priv, (const void *)child_set_priv_if,
    (const void *)st_get_desc, (const void *)st_get_desc, (const void *)st_get_desc
};

// ---- queries / class linkage ---------------------------------------------------------------------------------------------

static void query_destroy(struct d3d_core *c) { d3d_free(c); }
static HRESULT q_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_ID3D11DeviceChild) || guid_eq(iid, &IID_ID3D11Asynchronous) || guid_eq(iid, &IID_ID3D11Query) || guid_eq(iid, &IID_ID3D11Predicate) || guid_eq(iid, &IID_ID3D11Query1)) { *out = self; com_addref(self); return S_OK; }
    return E_NOINTERFACE;
}
static UINT q_get_size(void *self) {
    struct d3d_query *q = (struct d3d_query *)((struct d3d_iface *)self)->core;
    switch (q->desc.Query) {
    case D3D11_QUERY_TIMESTAMP: return 8;
    case D3D11_QUERY_TIMESTAMP_DISJOINT: return 16;
    case D3D11_QUERY_PIPELINE_STATISTICS: return 64;
    case D3D11_QUERY_SO_STATISTICS: case D3D11_QUERY_SO_STATISTICS_STREAM0: return 16;
    default: return 4;
    }
}
static void q_get_desc(void *self, D3D11_QUERY_DESC *d) {
    struct d3d_query *q = (struct d3d_query *)((struct d3d_iface *)self)->core;
    if (d) *d = q->desc;
}
static const void *const q_vt[] = {
    (const void *)q_qi, (const void *)obj_addref, (const void *)obj_release,
    (const void *)child_get_device, (const void *)child_get_priv, (const void *)child_set_priv, (const void *)child_set_priv_if,
    (const void *)q_get_size, (const void *)q_get_desc, (const void *)q_get_desc
};

// ---- device --------------------------------------------------------------------------------------------------------------

static HRESULT dev_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_ID3D11Device) || guid_eq(iid, &IID_ID3D11Device1) || guid_eq(iid, &IID_ID3D11Device2) ||
        guid_eq(iid, &IID_ID3D11Device3) || guid_eq(iid, &IID_ID3D11Device4) || guid_eq(iid, &IID_ID3D11Device5)) {
        *out = &d->i_dev; com_addref(*out); return S_OK;
    }
    if (guid_eq(iid, &IID_IDXGIDevice) || guid_eq(iid, &IID_IDXGIDevice1) || guid_eq(iid, &IID_IDXGIDevice2) || guid_eq(iid, &IID_IDXGIDevice3) || guid_eq(iid, &IID_IDXGIDevice4)) {
        *out = &d->i_dxgi; com_addref(*out); return S_OK;
    }
    return E_NOINTERFACE;
}
static LONG dev_addref(void *self) { return com_addref(self); }
static LONG dev_release(void *self) { return com_release(self); }

static HRESULT dev_create_buffer(void *self, const D3D11_BUFFER_DESC *desc, const D3D11_SUBRESOURCE_DATA *init, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    if (!desc || !out) return E_INVALIDARG;
    *out = 0;
    if (desc->ByteWidth == 0) return E_INVALIDARG;
    struct d3d_buffer *b = (struct d3d_buffer *)d3d_alloc(sizeof *b);
    if (!b) return E_OUTOFMEMORY;
    d3d_zero(b, sizeof *b);
    b->core.refs = 1; b->core.kind = OBJ_BUFFER; b->core.destroy = buffer_destroy; b->core.dev = d;
    b->i_buf.vt = buf_vt; b->i_buf.core = &b->core;
    b->desc = *desc;
    b->data = (BYTE *)d3d_alloc(desc->ByteWidth);
    if (!b->data) { d3d_free(b); return E_OUTOFMEMORY; }
    d3d_zero(b->data, desc->ByteWidth);
    if (init && init->pSysMem) d3d_copy(b->data, init->pSysMem, desc->ByteWidth);
    *out = &b->i_buf;
    return S_OK;
}
static HRESULT dev_create_tex2d(void *self, const D3D11_TEXTURE2D_DESC *desc, const D3D11_SUBRESOURCE_DATA *init, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    struct d3d_texture *t = 0;
    HRESULT hr = d3d11_create_texture2d(d, desc, init, &t);
    if (hr != S_OK) return hr;
    *out = &t->i_tex;
    return S_OK;
}
static HRESULT dev_create_tex_nd(void *self, void *desc, void *init, void **out) { (void)self; (void)desc; (void)init; if (out) *out = 0; return E_NOTIMPL; }
static HRESULT dev_create_srv(void *self, void *res, const D3D11_SHADER_RESOURCE_VIEW_DESC *desc, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    HRESULT hr = make_view(d, OBJ_SRV, res, desc, out);
    return hr;
}
static HRESULT dev_create_uav(void *self, void *res, const D3D11_UNORDERED_ACCESS_VIEW_DESC *desc, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    return make_view(d, OBJ_UAV, res, desc, out);
}
static HRESULT dev_create_rtv(void *self, void *res, const D3D11_RENDER_TARGET_VIEW_DESC *desc, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    HRESULT hr = make_view(d, OBJ_RTV, res, desc, out);
    return hr;
}
static HRESULT dev_create_dsv(void *self, void *res, const D3D11_DEPTH_STENCIL_VIEW_DESC *desc, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    return make_view(d, OBJ_DSV, res, desc, out);
}
static HRESULT dev_create_il(void *self, const D3D11_INPUT_ELEMENT_DESC *elems, UINT n, const void *sig, SIZE_T siglen, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    if (!out) return E_INVALIDARG;
    *out = 0;
    struct d3d_input_layout *il = (struct d3d_input_layout *)d3d_alloc(sizeof *il);
    if (!il) return E_OUTOFMEMORY;
    d3d_zero(il, sizeof *il);
    il->core.refs = 1; il->core.kind = OBJ_INPUT_LAYOUT; il->core.destroy = il_destroy; il->core.dev = d;
    il->i_il.vt = il_vt; il->i_il.core = &il->core;
    il->count = n;
    il->elems = (D3D11_INPUT_ELEMENT_DESC *)d3d_alloc(sizeof(D3D11_INPUT_ELEMENT_DESC) * (n ? n : 1));
    for (UINT i = 0; i < n; i++) {
        il->elems[i] = elems[i];
        const char *sn = elems[i].SemanticName ? elems[i].SemanticName : "";
        SIZE_T l = d3d_strlen(sn) + 1;
        char *cp = (char *)d3d_alloc(l);
        d3d_copy(cp, sn, l);
        il->elems[i].SemanticName = cp;
    }
    if (sig && siglen) { il->vs_sig = (BYTE *)d3d_alloc(siglen); d3d_copy(il->vs_sig, sig, siglen); il->vs_sig_size = (UINT)siglen; }
    *out = &il->i_il;
    return S_OK;
}
static HRESULT dev_create_vs(void *self, const void *code, SIZE_T len, void *linkage, void **out) { (void)linkage; return make_shader((struct d3d_device *)((struct d3d_iface *)self)->core, OBJ_VS, code, len, out); }
static HRESULT dev_create_ps(void *self, const void *code, SIZE_T len, void *linkage, void **out) { (void)linkage; return make_shader((struct d3d_device *)((struct d3d_iface *)self)->core, OBJ_PS, code, len, out); }
static HRESULT dev_create_gs(void *self, const void *code, SIZE_T len, void *linkage, void **out) { (void)linkage; return make_shader((struct d3d_device *)((struct d3d_iface *)self)->core, OBJ_GS, code, len, out); }
static HRESULT dev_create_gs_so(void *self, const void *code, SIZE_T len, const void *so, UINT nso, void *linkage, void **out) { (void)so; (void)nso; (void)linkage; return make_shader((struct d3d_device *)((struct d3d_iface *)self)->core, OBJ_GS, code, len, out); }
static HRESULT dev_create_hs(void *self, const void *code, SIZE_T len, void *linkage, void **out) { (void)linkage; return make_shader((struct d3d_device *)((struct d3d_iface *)self)->core, OBJ_HS, code, len, out); }
static HRESULT dev_create_ds(void *self, const void *code, SIZE_T len, void *linkage, void **out) { (void)linkage; return make_shader((struct d3d_device *)((struct d3d_iface *)self)->core, OBJ_DS, code, len, out); }
static HRESULT dev_create_cs(void *self, const void *code, SIZE_T len, void *linkage, void **out) { (void)linkage; return make_shader((struct d3d_device *)((struct d3d_iface *)self)->core, OBJ_CS, code, len, out); }
static HRESULT dev_create_classlinkage(void *self, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    struct d3d_classlinkage *cl = (struct d3d_classlinkage *)d3d_alloc(sizeof *cl);
    if (!cl) return E_OUTOFMEMORY;
    d3d_zero(cl, sizeof *cl);
    cl->core.refs = 1; cl->core.kind = OBJ_CLASSLINKAGE; cl->core.destroy = state_destroy; cl->core.dev = d;
    cl->i_cl.vt = 0; cl->i_cl.core = &cl->core;
    if (out) *out = &cl->i_cl;
    return S_OK;
}
static HRESULT dev_create_blend(void *self, const D3D11_BLEND_DESC *desc, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    if (!desc || !out) return E_INVALIDARG;
    struct d3d_blend *b = (struct d3d_blend *)d3d_alloc(sizeof *b);
    if (!b) return E_OUTOFMEMORY;
    d3d_zero(b, sizeof *b);
    b->core.refs = 1; b->core.kind = OBJ_BLEND; b->core.destroy = state_destroy; b->core.dev = d;
    b->i_st.vt = st_vt; b->i_st.core = &b->core;
    b->desc = *desc;
    *out = &b->i_st;
    return S_OK;
}
static HRESULT dev_create_dss(void *self, const D3D11_DEPTH_STENCIL_DESC *desc, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    if (!desc || !out) return E_INVALIDARG;
    struct d3d_dss *s = (struct d3d_dss *)d3d_alloc(sizeof *s);
    if (!s) return E_OUTOFMEMORY;
    d3d_zero(s, sizeof *s);
    s->core.refs = 1; s->core.kind = OBJ_DSS; s->core.destroy = state_destroy; s->core.dev = d;
    s->i_st.vt = st_vt; s->i_st.core = &s->core;
    s->desc = *desc;
    *out = &s->i_st;
    return S_OK;
}
static HRESULT dev_create_rast(void *self, const D3D11_RASTERIZER_DESC *desc, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    if (!desc || !out) return E_INVALIDARG;
    struct d3d_rasterizer *r = (struct d3d_rasterizer *)d3d_alloc(sizeof *r);
    if (!r) return E_OUTOFMEMORY;
    d3d_zero(r, sizeof *r);
    r->core.refs = 1; r->core.kind = OBJ_RASTERIZER; r->core.destroy = state_destroy; r->core.dev = d;
    r->i_st.vt = st_vt; r->i_st.core = &r->core;
    r->desc = *desc;
    *out = &r->i_st;
    return S_OK;
}
static HRESULT dev_create_sampler(void *self, const D3D11_SAMPLER_DESC *desc, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    if (!desc || !out) return E_INVALIDARG;
    struct d3d_sampler *s = (struct d3d_sampler *)d3d_alloc(sizeof *s);
    if (!s) return E_OUTOFMEMORY;
    d3d_zero(s, sizeof *s);
    s->core.refs = 1; s->core.kind = OBJ_SAMPLER; s->core.destroy = state_destroy; s->core.dev = d;
    s->i_st.vt = st_vt; s->i_st.core = &s->core;
    s->desc = *desc;
    *out = &s->i_st;
    return S_OK;
}
static HRESULT dev_create_query(void *self, const D3D11_QUERY_DESC *desc, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    if (!desc || !out) return E_INVALIDARG;
    struct d3d_query *q = (struct d3d_query *)d3d_alloc(sizeof *q);
    if (!q) return E_OUTOFMEMORY;
    d3d_zero(q, sizeof *q);
    q->core.refs = 1; q->core.kind = OBJ_QUERY; q->core.destroy = query_destroy; q->core.dev = d;
    q->i_q.vt = q_vt; q->i_q.core = &q->core;
    q->desc = *desc;
    *out = &q->i_q;
    return S_OK;
}
static HRESULT dev_notimpl2(void *self, void *a, void *b) { (void)self; (void)a; (void)b; return E_NOTIMPL; }
static HRESULT dev_create_deferred(void *self, UINT flags, void **out) { (void)self; (void)flags; if (out) *out = 0; return E_NOTIMPL; }
static HRESULT dev_open_shared(void *self, HANDLE h, const struct guid *iid, void **out) { (void)self; (void)h; (void)iid; if (out) *out = 0; return E_FAIL; }
static HRESULT dev_check_fmt(void *self, UINT fmt, UINT *sup) {
    (void)self;
    if (!sup) return E_INVALIDARG;
    UINT s = 0;
    if (fmt >= 1 && fmt <= 120) {
        s = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_LOAD | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_MIP |
            D3D11_FORMAT_SUPPORT_CPU_LOCKABLE | D3D11_FORMAT_SUPPORT_BLENDABLE | D3D11_FORMAT_SUPPORT_CAST_WITHIN_BIT_LAYOUT;
        if (!format_is_depth(fmt)) s |= D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_DISPLAY | D3D11_FORMAT_SUPPORT_BUFFER |
                                        D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER | D3D11_FORMAT_SUPPORT_IA_INDEX_BUFFER | D3D11_FORMAT_SUPPORT_MIP_AUTOGEN;
        else s = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_DEPTH_STENCIL | D3D11_FORMAT_SUPPORT_SHADER_LOAD;
    }
    *sup = s;
    return S_OK;
}
static HRESULT dev_check_ms(void *self, UINT fmt, UINT count, UINT *q) {
    (void)self; (void)fmt;
    if (!q) return E_INVALIDARG;
    *q = count == 1 ? 1 : 0;
    return S_OK;
}
static HRESULT dev_check_counter_info(void *self, void *info) { (void)self; if (info) d3d_zero(info, 32); return E_NOTIMPL; }
static HRESULT dev_check_counter(void *self, UINT *type, const char **name, UINT *units, const char **desc, UINT *flags) { (void)self; (void)type; (void)name; (void)units; (void)desc; (void)flags; return E_FAIL; }
static HRESULT dev_check_feature(void *self, UINT feat, void *data, UINT size) {
    (void)self;
    if (!data) return E_INVALIDARG;
    if (feat == D3D11_FEATURE_FORMAT_SUPPORT && size >= sizeof(D3D11_FEATURE_DATA_FORMAT_SUPPORT)) {
        D3D11_FEATURE_DATA_FORMAT_SUPPORT *f = data;
        UINT sup = 0;
        dev_check_fmt(self, f->InFormat, &sup);
        f->OutFormatSupport = sup;
        return S_OK;
    }
    if (feat == D3D11_FEATURE_THREADING && size >= sizeof(D3D11_FEATURE_DATA_THREADING)) { D3D11_FEATURE_DATA_THREADING *t = data; t->DriverConcurrentCreates = FALSE; t->DriverCommandLists = FALSE; return S_OK; }
    if (feat == D3D11_FEATURE_DOUBLES && size >= 4) { *(BOOL *)data = TRUE; return S_OK; }
    d3d_zero(data, size < 256 ? size : 256);
    return S_OK;
}
static HRESULT dev_get_priv(void *self, const struct guid *g, UINT *sz, void *d) { (void)self; (void)g; (void)sz; (void)d; return E_FAIL; }
static HRESULT dev_set_priv(void *self, const struct guid *g, UINT sz, const void *d) { (void)self; (void)g; (void)sz; (void)d; return S_OK; }
static HRESULT dev_set_priv_if(void *self, const struct guid *g, void *u) { (void)self; (void)g; (void)u; return S_OK; }
static UINT dev_get_fl(void *self) { return ((struct d3d_device *)((struct d3d_iface *)self)->core)->feature_level; }
static UINT dev_get_flags(void *self) { return ((struct d3d_device *)((struct d3d_iface *)self)->core)->flags; }
static HRESULT dev_removed_reason(void *self) { (void)self; return S_OK; }
static void dev_get_context(void *self, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    if (out) { *out = &d->ctx->i_ctx; com_addref(*out); }
}
static HRESULT dev_set_exc(void *self, UINT m) { (void)self; (void)m; return S_OK; }
static UINT dev_get_exc(void *self) { (void)self; return 0; }
static HRESULT dev_stub(void *self) { (void)self; return S_OK; }
static void dev_voidstub(void *self) { (void)self; }
static HRESULT dev_create_tex2d1(void *self, const void *desc, const D3D11_SUBRESOURCE_DATA *init, void **out) { return dev_create_tex2d(self, (const D3D11_TEXTURE2D_DESC *)desc, init, out); }
static HRESULT dev_create_tex3d1(void *self, const void *desc, const void *init, void **out) { return dev_create_tex_nd(self, (void *)desc, (void *)init, out); }
static HRESULT dev_create_rast2(void *self, const void *desc, void **out) { return dev_create_rast(self, (const D3D11_RASTERIZER_DESC *)desc, out); }
static HRESULT dev_create_srv1(void *self, void *res, const void *desc, void **out) { return dev_create_srv(self, res, (const D3D11_SHADER_RESOURCE_VIEW_DESC *)desc, out); }
static HRESULT dev_create_uav1(void *self, void *res, const void *desc, void **out) { return dev_create_uav(self, res, (const D3D11_UNORDERED_ACCESS_VIEW_DESC *)desc, out); }
static HRESULT dev_create_rtv1(void *self, void *res, const void *desc, void **out) { return dev_create_rtv(self, res, (const D3D11_RENDER_TARGET_VIEW_DESC *)desc, out); }
static HRESULT dev_create_query1(void *self, const void *desc, void **out) { return dev_create_query(self, (const D3D11_QUERY_DESC *)desc, out); }
static HRESULT dev_write_sub(void *self, void *res, UINT sub, const D3D11_BOX *box, const void *src, UINT rp, UINT dp) { (void)self; (void)res; (void)sub; (void)box; (void)src; (void)rp; (void)dp; return E_NOTIMPL; }
static HRESULT dev_read_sub(void *self, void *dst, UINT rp, UINT res, UINT sub, const D3D11_BOX *box) { (void)self; (void)dst; (void)rp; (void)res; (void)sub; (void)box; return E_NOTIMPL; }
static HRESULT dev_get_tiling(void *self, void *res, UINT sub, void *desc, UINT *n, void *info) { (void)self; (void)res; (void)sub; (void)desc; if (n) *n = 0; (void)info; return E_NOTIMPL; }
static HRESULT dev_register_removed(void *self, HANDLE ev, DWORD *cookie) { (void)self; (void)ev; if (cookie) *cookie = 0; return S_OK; }
static void dev_unregister_removed(void *self, DWORD cookie) { (void)self; (void)cookie; }
static HRESULT dev_open_shared2(void *self, const WCHAR *name, DWORD acc, const struct guid *iid, void **out) { (void)self; (void)name; (void)acc; (void)iid; if (out) *out = 0; return E_FAIL; }

static const void *const dev_vt[] = {
    (const void *)dev_qi, (const void *)dev_addref, (const void *)dev_release,
    (const void *)dev_create_buffer, (const void *)dev_create_tex_nd, (const void *)dev_create_tex2d, (const void *)dev_create_tex_nd,
    (const void *)dev_create_srv, (const void *)dev_create_uav, (const void *)dev_create_rtv, (const void *)dev_create_dsv,
    (const void *)dev_create_il, (const void *)dev_create_vs, (const void *)dev_create_gs, (const void *)dev_create_gs_so,
    (const void *)dev_create_ps, (const void *)dev_create_hs, (const void *)dev_create_ds, (const void *)dev_create_cs,
    (const void *)dev_create_classlinkage, (const void *)dev_create_blend, (const void *)dev_create_dss, (const void *)dev_create_rast,
    (const void *)dev_create_sampler, (const void *)dev_create_query, (const void *)dev_create_query, (const void *)dev_create_query,
    (const void *)dev_create_deferred, (const void *)dev_open_shared, (const void *)dev_check_fmt, (const void *)dev_check_ms,
    (const void *)dev_check_counter_info, (const void *)dev_check_counter, (const void *)dev_check_feature,
    (const void *)dev_get_priv, (const void *)dev_set_priv, (const void *)dev_set_priv_if, (const void *)dev_get_fl, (const void *)dev_get_flags,
    (const void *)dev_removed_reason, (const void *)dev_get_context, (const void *)dev_set_exc, (const void *)dev_get_exc,
    // ID3D11Device1
    (const void *)dev_get_context, (const void *)dev_create_deferred, (const void *)dev_create_blend, (const void *)dev_create_rast,
    (const void *)dev_notimpl2, (const void *)dev_open_shared, (const void *)dev_open_shared2,
    // ID3D11Device2
    (const void *)dev_get_context, (const void *)dev_create_deferred, (const void *)dev_get_tiling, (const void *)dev_check_ms,
    // ID3D11Device3
    (const void *)dev_create_tex2d1, (const void *)dev_create_tex3d1, (const void *)dev_create_rast2, (const void *)dev_create_srv1,
    (const void *)dev_create_uav1, (const void *)dev_create_rtv1, (const void *)dev_create_query1, (const void *)dev_get_context,
    (const void *)dev_create_deferred, (const void *)dev_write_sub, (const void *)dev_read_sub,
    // ID3D11Device4
    (const void *)dev_register_removed, (const void *)dev_unregister_removed,
    // ID3D11Device5
    (const void *)dev_notimpl2, (const void *)dev_notimpl2
};

// ---- immediate context ---------------------------------------------------------------------------------------------------

static void ctx_destroy(struct d3d_core *c) { (void)c; }                 // owned by the device

static HRESULT ctx_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_ID3D11DeviceChild) || guid_eq(iid, &IID_ID3D11DeviceContext) || guid_eq(iid, &IID_ID3D11DeviceContext1) ||
        guid_eq(iid, &IID_ID3D11DeviceContext2) || guid_eq(iid, &IID_ID3D11DeviceContext3) || guid_eq(iid, &IID_ID3D11DeviceContext4)) {
        *out = self; com_addref(self); return S_OK;
    }
    return E_NOINTERFACE;
}
static void ctx_get_device(void *self, void **out) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    if (out) { *out = &c->dev->i_dev; com_addref(*out); }
}
static void ctx_vs_set_cb(void *self, UINT start, UINT n, void *const *pp) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    for (UINT i = 0; i < n && start + i < 14; i++) c->vs_cb[start + i] = pp ? (struct d3d_buffer *)(pp[i] ? ((struct d3d_iface *)pp[i])->core : 0) : 0;
}
static void ctx_ps_set_srv(void *self, UINT start, UINT n, void *const *pp) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    for (UINT i = 0; i < n && start + i < 128; i++) c->ps_srv[start + i] = pp && pp[i] ? (struct d3d_view *)((struct d3d_iface *)pp[i])->core : 0;
}
static void ctx_ps_set_shader(void *self, void *sh, void *const *cls, UINT n) {
    (void)cls; (void)n;
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    c->ps = sh ? (struct d3d_shader *)((struct d3d_iface *)sh)->core : 0;
}
static void ctx_ps_set_samp(void *self, UINT start, UINT n, void *const *pp) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    for (UINT i = 0; i < n && start + i < 16; i++) c->ps_samp[start + i] = pp && pp[i] ? (struct d3d_sampler *)((struct d3d_iface *)pp[i])->core : 0;
}
static void ctx_vs_set_shader(void *self, void *sh, void *const *cls, UINT n) {
    (void)cls; (void)n;
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    c->vs = sh ? (struct d3d_shader *)((struct d3d_iface *)sh)->core : 0;
}
static void ctx_draw_indexed(void *self, UINT icount, UINT start, INT basev) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    d3d_draw(c, 0, icount, 0, basev, start, 1, 1, 0);
}
static void ctx_draw(void *self, UINT vcount, UINT start) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    d3d_draw(c, vcount, 0, start, 0, 0, 0, 1, 0);
}
static HRESULT ctx_map(void *self, void *res, UINT sub, UINT maptype, UINT flags, D3D11_MAPPED_SUBRESOURCE *out) {
    (void)self; (void)maptype; (void)flags;
    if (!res || !out) return E_INVALIDARG;
    struct d3d_core *rc = ((struct d3d_iface *)res)->core;
    if (rc->kind == OBJ_BUFFER) {
        struct d3d_buffer *b = (struct d3d_buffer *)rc;
        out->pData = b->data;
        out->RowPitch = b->desc.ByteWidth;
        out->DepthPitch = b->desc.ByteWidth;
        b->mapped = 1;
        return S_OK;
    }
    if (rc->kind == OBJ_TEXTURE) {
        struct d3d_texture *t = (struct d3d_texture *)rc;
        BYTE *d; UINT rp = 0, sp = 0;
        tex_subresource(t, sub, &d, &rp, &sp);
        out->pData = d; out->RowPitch = rp; out->DepthPitch = sp;
        return S_OK;
    }
    return E_INVALIDARG;
}
static void ctx_unmap(void *self, void *res, UINT sub) {
    (void)self; (void)sub;
    if (!res) return;
    struct d3d_core *rc = ((struct d3d_iface *)res)->core;
    if (rc->kind == OBJ_BUFFER) ((struct d3d_buffer *)rc)->mapped = 0;
}
static void ctx_ps_set_cb(void *self, UINT start, UINT n, void *const *pp) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    for (UINT i = 0; i < n && start + i < 14; i++) c->ps_cb[start + i] = pp && pp[i] ? (struct d3d_buffer *)((struct d3d_iface *)pp[i])->core : 0;
}
static void ctx_ia_set_il(void *self, void *il) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    c->il = il ? (struct d3d_input_layout *)((struct d3d_iface *)il)->core : 0;
}
static void ctx_ia_set_vb(void *self, UINT start, UINT n, void *const *pp, const UINT *strides, const UINT *offsets) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    for (UINT i = 0; i < n && start + i < 32; i++) {
        c->vb[start + i] = pp && pp[i] ? (struct d3d_buffer *)((struct d3d_iface *)pp[i])->core : 0;
        c->vb_stride[start + i] = strides ? strides[i] : 0;
        c->vb_off[start + i] = offsets ? offsets[i] : 0;
    }
    if (start + n > c->nvb) c->nvb = start + n;
}
static void ctx_ia_set_ib(void *self, void *ib, UINT fmt, UINT off) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    c->ib = ib ? (struct d3d_buffer *)((struct d3d_iface *)ib)->core : 0;
    c->ib_format = (fmt == DXGI_FORMAT_R32_UINT) ? 1 : 0;
    c->ib_off = off;
}
static void ctx_draw_indexed_inst(void *self, UINT icount, UINT inst, UINT start, INT basev, UINT startinst) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    d3d_draw(c, 0, icount, 0, basev, start, 1, inst, startinst);
}
static void ctx_draw_inst(void *self, UINT vcount, UINT inst, UINT start, UINT startinst) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    d3d_draw(c, vcount, 0, start, 0, 0, 0, inst, startinst);
}
static void ctx_set_cb(void *self, UINT start, UINT n, void *const *pp) { (void)self; (void)start; (void)n; (void)pp; }
static void ctx_set_shader(void *self, void *sh, void *const *cls, UINT n) { (void)self; (void)sh; (void)cls; (void)n; }
static void ctx_set_srv(void *self, UINT start, UINT n, void *const *pp) { (void)self; (void)start; (void)n; (void)pp; }
static void ctx_set_samp(void *self, UINT start, UINT n, void *const *pp) { (void)self; (void)start; (void)n; (void)pp; }
static void ctx_set_topo(void *self, UINT topo) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    c->topology = topo;
}
static void ctx_vs_set_srv(void *self, UINT start, UINT n, void *const *pp) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    for (UINT i = 0; i < n && start + i < 128; i++) c->vs_srv[start + i] = pp && pp[i] ? (struct d3d_view *)((struct d3d_iface *)pp[i])->core : 0;
}
static void ctx_vs_set_samp(void *self, UINT start, UINT n, void *const *pp) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    for (UINT i = 0; i < n && start + i < 16; i++) c->vs_samp[start + i] = pp && pp[i] ? (struct d3d_sampler *)((struct d3d_iface *)pp[i])->core : 0;
}
static void ctx_begin(void *self, void *async) { (void)self; (void)async; }
static void ctx_end(void *self, void *async) { (void)self; (void)async; }
static HRESULT ctx_get_data(void *self, void *async, void *data, UINT len, UINT flags) {
    (void)self; (void)flags;
    if (!async || !data) return E_INVALIDARG;
    struct d3d_query *q = (struct d3d_query *)((struct d3d_iface *)async)->core;
    UINT sz = q_get_size(async);
    if (len < sz) return E_INVALIDARG;
    d3d_zero(data, sz);
    switch (q->desc.Query) {
    case D3D11_QUERY_EVENT: case D3D11_QUERY_OCCLUSION_PREDICATE: case D3D11_QUERY_SO_OVERFLOW_PREDICATE: *(BOOL *)data = TRUE; break;
    case D3D11_QUERY_OCCLUSION: *(UINT *)data = 0; break;
    case D3D11_QUERY_TIMESTAMP: *(UINT64 *)data = 0; break;
    case D3D11_QUERY_TIMESTAMP_DISJOINT: { D3D11_QUERY_DATA_TIMESTAMP_DISJOINT *d = data; d->Frequency = 1000000000ull; d->Disjoint = FALSE; break; }
    default: break;
    }
    return S_OK;
}
static void ctx_set_pred(void *self, void *pred, BOOL v) { (void)self; (void)pred; (void)v; }
static void ctx_om_set_rt(void *self, UINT n, void *const *pp, void *dsv) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    for (UINT i = 0; i < 8; i++) c->rtv[i] = (pp && i < n && pp[i]) ? (struct d3d_view *)((struct d3d_iface *)pp[i])->core : 0;
    c->dsv = dsv ? (struct d3d_view *)((struct d3d_iface *)dsv)->core : 0;
}
static void ctx_om_set_rt_uav(void *self, UINT n, void *const *pp, void *dsv, UINT ustart, UINT nuav, void *const *uav, const UINT *ic) {
    (void)ustart; (void)nuav; (void)uav; (void)ic;
    ctx_om_set_rt(self, n, pp, dsv);
}
static void ctx_om_set_blend(void *self, void *bs, const FLOAT factor[4], UINT mask) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    c->blend = bs ? (struct d3d_blend *)((struct d3d_iface *)bs)->core : 0;
    if (factor) for (int i = 0; i < 4; i++) c->blend_factor[i] = factor[i];
    c->sample_mask = mask;
}
static void ctx_om_set_dss(void *self, void *ds, UINT ref) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    c->dss = ds ? (struct d3d_dss *)((struct d3d_iface *)ds)->core : 0;
    c->stencil_ref = ref;
}
static void ctx_so_set(void *self, UINT n, void *const *pp, const UINT *off) { (void)self; (void)n; (void)pp; (void)off; }
static void ctx_draw_auto(void *self) { (void)self; }
static void ctx_draw_ind_inst(void *self, void *args, UINT off) { (void)self; (void)args; (void)off; }
static void ctx_dispatch(void *self, UINT x, UINT y, UINT z) { (void)self; (void)x; (void)y; (void)z; }
static void ctx_dispatch_ind(void *self, void *args, UINT off) { (void)self; (void)args; (void)off; }
static void ctx_rs_set(void *self, void *rs) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    c->rast = rs ? (struct d3d_rasterizer *)((struct d3d_iface *)rs)->core : 0;
}
static void ctx_rs_set_vp(void *self, UINT n, const D3D11_VIEWPORT *vp) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    if (n > 16) n = 16;
    c->nvp = n;
    if (vp) for (UINT i = 0; i < n; i++) c->vp[i] = vp[i];
}
static void ctx_rs_set_sc(void *self, UINT n, const D3D11_RECT *r) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    if (n > 16) n = 16;
    c->nsc = n;
    if (r) for (UINT i = 0; i < n; i++) c->sc[i] = r[i];
}
static void ctx_copy_sub(void *self, void *dst, UINT dsub, UINT dx, UINT dy, UINT dz, void *src, UINT ssub, const D3D11_BOX *box) {
    (void)self; (void)dz;
    if (!dst || !src) return;
    struct d3d_core *dc = ((struct d3d_iface *)dst)->core, *sc = ((struct d3d_iface *)src)->core;
    if (dc->kind == OBJ_TEXTURE && sc->kind == OBJ_TEXTURE) {
        struct d3d_texture *dt = (struct d3d_texture *)dc, *st = (struct d3d_texture *)sc;
        BYTE *dp, *sp; UINT drp, srp, dsp_, ssp;
        tex_subresource(dt, dsub, &dp, &drp, &dsp_);
        tex_subresource(st, ssub, &sp, &srp, &ssp);
        UINT bpp = format_bpp(st->desc.Format);
        UINT sw = st->desc.Width, sh = st->desc.Height;
        UINT x0 = 0, y0 = 0, x1 = sw, y1 = sh;
        if (box) { x0 = box->left; y0 = box->top; x1 = box->right; y1 = box->bottom; }
        if (x1 > sw) x1 = sw; if (y1 > sh) y1 = sh;
        for (UINT y = y0; y < y1; y++) {
            UINT ty = dy + (y - y0);
            if (ty >= dt->desc.Height) break;
            d3d_copy(dp + (SIZE_T)ty * drp + (SIZE_T)dx * bpp, sp + (SIZE_T)y * srp + (SIZE_T)x0 * bpp, (SIZE_T)(x1 - x0) * bpp);
        }
    } else if (dc->kind == OBJ_BUFFER && sc->kind == OBJ_BUFFER) {
        struct d3d_buffer *db = (struct d3d_buffer *)dc, *sb = (struct d3d_buffer *)sc;
        UINT n = sb->desc.ByteWidth < db->desc.ByteWidth ? sb->desc.ByteWidth : db->desc.ByteWidth;
        d3d_copy(db->data, sb->data, n);
    }
}
static void ctx_copy_res(void *self, void *dst, void *src) { ctx_copy_sub(self, dst, 0, 0, 0, 0, src, 0, 0); }
static void ctx_update_sub(void *self, void *dst, UINT sub, const D3D11_BOX *box, const void *src, UINT rowpitch, UINT depthpitch) {
    (void)self; (void)depthpitch;
    if (!dst || !src) return;
    struct d3d_core *dc = ((struct d3d_iface *)dst)->core;
    if (dc->kind == OBJ_BUFFER) {
        struct d3d_buffer *b = (struct d3d_buffer *)dc;
        UINT off = box ? box->left : 0;
        UINT n = box ? (box->right - box->left) : b->desc.ByteWidth;
        if (off >= b->desc.ByteWidth) return;
        if (off + n > b->desc.ByteWidth) n = b->desc.ByteWidth - off;
        d3d_copy(b->data + off, src, n);
        return;
    }
    if (dc->kind == OBJ_TEXTURE) {
        struct d3d_texture *t = (struct d3d_texture *)dc;
        BYTE *dp; UINT drp = 0, dsp = 0;
        tex_subresource(t, sub, &dp, &drp, &dsp);
        UINT mip = sub % (t->desc.MipLevels ? t->desc.MipLevels : 1);
        UINT w = t->desc.Width, h = t->desc.Height;
        for (UINT m = 0; m < mip; m++) { if (w > 1) w >>= 1; if (h > 1) h >>= 1; }
        UINT bpp = format_bpp(t->desc.Format);
        UINT x0 = 0, y0 = 0, x1 = w, y1 = h;
        if (box) { x0 = box->left; y0 = box->top; x1 = box->right; y1 = box->bottom; }
        if (x1 > w) x1 = w; if (y1 > h) y1 = h;
        UINT spitch = rowpitch ? rowpitch : w * bpp;
        for (UINT y = y0; y < y1; y++)
            d3d_copy(dp + (SIZE_T)y * drp + (SIZE_T)x0 * bpp, (const BYTE *)src + (SIZE_T)(y - y0) * spitch + (SIZE_T)x0 * bpp, (SIZE_T)(x1 - x0) * bpp);
    }
}
static void ctx_copy_struct_count(void *self, void *dst, UINT off, void *uav) { (void)self; (void)dst; (void)off; (void)uav; }
static void ctx_clear_rtv(void *self, void *rtv, const FLOAT color[4]) {
    (void)self;
    if (!rtv) return;
    struct d3d_view *v = (struct d3d_view *)((struct d3d_iface *)rtv)->core;
    if (!v->tex || !v->tex->data) return;
    struct d3d_texture *t = v->tex;
    UINT fmt = v->desc.rtv.Format ? v->desc.rtv.Format : t->desc.Format;
    UINT bpp = format_bpp(fmt);
    BYTE px[16];
    format_from_rgba8(fmt, (float *)color, px);
    for (UINT y = 0; y < t->desc.Height; y++) {
        BYTE *row = t->data + (SIZE_T)y * t->row_pitch;
        for (UINT x = 0; x < t->desc.Width; x++) d3d_copy(row + (SIZE_T)x * bpp, px, bpp);
    }
}
static void ctx_clear_uav(void *self, void *uav, const UINT c[4]) { (void)self; (void)uav; (void)c; }
static void ctx_clear_uav_f(void *self, void *uav, const FLOAT c[4]) { (void)self; (void)uav; (void)c; }
static void ctx_clear_dsv(void *self, void *dsv, UINT flags, FLOAT depth, UINT8 stencil) {
    (void)self;
    if (!dsv) return;
    struct d3d_view *v = (struct d3d_view *)((struct d3d_iface *)dsv)->core;
    if (!v->tex || !v->tex->data) return;
    struct d3d_texture *t = v->tex;
    UINT fmt = v->desc.dsv.Format ? v->desc.dsv.Format : t->desc.Format;
    UINT bpp = format_bpp(fmt);
    BYTE px[16];
    d3d_zero(px, sizeof px);
    if (flags & 1) format_write_depth(fmt, px, depth);
    if ((flags & 2) && bpp >= 4) px[3] = stencil;
    for (UINT y = 0; y < t->desc.Height; y++) {
        BYTE *row = t->data + (SIZE_T)y * t->row_pitch;
        for (UINT x = 0; x < t->desc.Width; x++) d3d_copy(row + (SIZE_T)x * bpp, px, bpp);
    }
}
static void ctx_gen_mips(void *self, void *srv) { (void)self; (void)srv; }
static void ctx_set_minlod(void *self, void *res, FLOAT l) { (void)self; (void)res; (void)l; }
static FLOAT ctx_get_minlod(void *self, void *res) { (void)self; (void)res; return 0; }
static void ctx_resolve(void *self, void *dst, UINT dsub, void *src, UINT ssub, UINT fmt) { (void)fmt; ctx_copy_sub(self, dst, dsub, 0, 0, 0, src, ssub, 0); }
static void ctx_exec_cmd(void *self, void *cl, BOOL restore) { (void)self; (void)cl; (void)restore; }
static void ctx_get_cb(void *self, int which, UINT start, UINT n, void **pp) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    for (UINT i = 0; i < n && start + i < 14; i++) {
        struct d3d_buffer *b = which ? c->ps_cb[start + i] : c->vs_cb[start + i];
        if (pp) { pp[i] = b ? (void *)&b->i_buf : 0; if (pp[i]) com_addref(pp[i]); }
    }
}
static void ctx_vs_get_cb(void *self, UINT s, UINT n, void **pp) { ctx_get_cb(self, 0, s, n, pp); }
static void ctx_ps_get_cb(void *self, UINT s, UINT n, void **pp) { ctx_get_cb(self, 1, s, n, pp); }
static void ctx_get_srv(void *self, int which, UINT start, UINT n, void **pp) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    for (UINT i = 0; i < n && start + i < 128; i++) {
        struct d3d_view *v = which ? c->ps_srv[start + i] : c->vs_srv[start + i];
        if (pp) { pp[i] = v ? (void *)&v->i_view : 0; if (pp[i]) com_addref(pp[i]); }
    }
}
static void ctx_ps_get_srv(void *self, UINT s, UINT n, void **pp) { ctx_get_srv(self, 1, s, n, pp); }
static void ctx_vs_get_srv(void *self, UINT s, UINT n, void **pp) { ctx_get_srv(self, 0, s, n, pp); }
static void ctx_get_samp(void *self, int which, UINT start, UINT n, void **pp) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    for (UINT i = 0; i < n && start + i < 16; i++) {
        struct d3d_sampler *s = which ? c->ps_samp[start + i] : c->vs_samp[start + i];
        if (pp) { pp[i] = s ? (void *)&s->i_st : 0; if (pp[i]) com_addref(pp[i]); }
    }
}
static void ctx_ps_get_samp(void *self, UINT s, UINT n, void **pp) { ctx_get_samp(self, 1, s, n, pp); }
static void ctx_vs_get_samp(void *self, UINT s, UINT n, void **pp) { ctx_get_samp(self, 0, s, n, pp); }
static void ctx_ps_get_sh(void *self, void **pp, void **cls, UINT *n) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    if (pp) { *pp = c->ps ? (void *)&c->ps->i_sh : 0; if (*pp) com_addref(*pp); }
    if (cls) *cls = 0; if (n) *n = 0;
}
static void ctx_vs_get_sh(void *self, void **pp, void **cls, UINT *n) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    if (pp) { *pp = c->vs ? (void *)&c->vs->i_sh : 0; if (*pp) com_addref(*pp); }
    if (cls) *cls = 0; if (n) *n = 0;
}
static void ctx_ia_get_il(void *self, void **pp) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    if (pp) { *pp = c->il ? (void *)&c->il->i_il : 0; if (*pp) com_addref(*pp); }
}
static void ctx_ia_get_vb(void *self, UINT start, UINT n, void **pp, UINT *strides, UINT *offsets) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    for (UINT i = 0; i < n && start + i < 32; i++) {
        if (pp) { pp[i] = c->vb[start + i] ? (void *)&c->vb[start + i]->i_buf : 0; if (pp[i]) com_addref(pp[i]); }
        if (strides) strides[i] = c->vb_stride[start + i];
        if (offsets) offsets[i] = c->vb_off[start + i];
    }
}
static void ctx_ia_get_ib(void *self, void **pp, UINT *fmt, UINT *off) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    if (pp) { *pp = c->ib ? (void *)&c->ib->i_buf : 0; if (*pp) com_addref(*pp); }
    if (fmt) *fmt = c->ib_format ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
    if (off) *off = c->ib_off;
}
static void ctx_ia_get_topo(void *self, UINT *t) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    if (t) *t = c->topology;
}
static void ctx_om_get_rt(void *self, UINT n, void **pp, void **dsv) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    if (pp) for (UINT i = 0; i < n && i < 8; i++) { pp[i] = c->rtv[i] ? (void *)&c->rtv[i]->i_view : 0; if (pp[i]) com_addref(pp[i]); }
    if (dsv) { *dsv = c->dsv ? (void *)&c->dsv->i_view : 0; if (*dsv) com_addref(*dsv); }
}
static void ctx_om_get_rt_uav(void *self, UINT n, void **pp, void **dsv, UINT *us, UINT nu, void **uav, UINT *ic) {
    (void)us; (void)nu; (void)uav; (void)ic;
    ctx_om_get_rt(self, n, pp, dsv);
}
static void ctx_om_get_blend(void *self, void **pp, FLOAT f[4], UINT *mask) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    if (pp) { *pp = c->blend ? (void *)&c->blend->i_st : 0; if (*pp) com_addref(*pp); }
    if (f) for (int i = 0; i < 4; i++) f[i] = c->blend_factor[i];
    if (mask) *mask = c->sample_mask;
}
static void ctx_om_get_dss(void *self, void **pp, UINT *ref) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    if (pp) { *pp = c->dss ? (void *)&c->dss->i_st : 0; if (*pp) com_addref(*pp); }
    if (ref) *ref = c->stencil_ref;
}
static void ctx_so_get(void *self, UINT n, void **pp) { (void)self; for (UINT i = 0; i < n; i++) if (pp) pp[i] = 0; }
static void ctx_rs_get(void *self, void **pp) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    if (pp) { *pp = c->rast ? (void *)&c->rast->i_st : 0; if (*pp) com_addref(*pp); }
}
static void ctx_rs_get_vp(void *self, UINT *n, D3D11_VIEWPORT *vp) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    if (n) *n = c->nvp;
    if (vp) for (UINT i = 0; i < c->nvp && i < 16; i++) vp[i] = c->vp[i];
}
static void ctx_rs_get_sc(void *self, UINT *n, D3D11_RECT *r) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    if (n) *n = c->nsc;
    if (r) for (UINT i = 0; i < c->nsc && i < 16; i++) r[i] = c->sc[i];
}
static const void *const ctx_vt[];
static void ctx_clear_state(void *self) {
    struct d3d_context *c = (struct d3d_context *)((struct d3d_iface *)self)->core;
    struct d3d_device *d = c->dev;
    d3d_zero(c, sizeof *c);
    c->core.refs = 1; c->core.kind = OBJ_CONTEXT; c->core.destroy = ctx_destroy; c->core.dev = d;
    c->i_ctx.vt = ctx_vt; c->i_ctx.core = &c->core;
    c->dev = d;
}
static void ctx_flush(void *self) { (void)self; }
static void ctx_get_type(void *self, UINT *t) { (void)self; if (t) *t = 0; }
static void ctx_get_flags(void *self, UINT *f) { (void)self; if (f) *f = 0; }
static HRESULT ctx_finish_cmd(void *self, BOOL r, void **out) { (void)self; (void)r; if (out) *out = 0; return E_NOTIMPL; }
static HRESULT ctx_stub(void *self) { (void)self; return S_OK; }
static void ctx_void(void *self) { (void)self; }
static HRESULT ctx_void_stub(void *self) { (void)self; return S_OK; }
static void ctx_discard_res(void *self, void *res) { (void)self; (void)res; }
static void ctx_discard_view(void *self, void *v) { (void)self; (void)v; }
static void ctx_clear_view(void *self, void *v, const FLOAT c[4], void *rects, UINT n) { (void)rects; (void)n; ctx_clear_rtv(self, v, c); }
static void ctx_set_cb1(void *self, UINT s, UINT n, void *const *pp, const UINT *a, const UINT *b) { (void)a; (void)b; ctx_set_cb(self, s, n, pp); }
static void ctx_get_cb1(void *self, UINT s, UINT n, void **pp, UINT *a, UINT *b) { ctx_get_cb(self, 0, s, n, pp); for (UINT i = 0; i < n; i++) { if (a) a[i] = 0; if (b) b[i] = 0; } }
static void ctx_swap_state(void *self, void *st) { (void)self; (void)st; }
static HRESULT ctx_noop8(void *self) { (void)self; return S_OK; }

static const void *const ctx_vt[] = {
    (const void *)ctx_qi, (const void *)obj_addref, (const void *)obj_release,
    (const void *)ctx_get_device, (const void *)child_get_priv, (const void *)child_set_priv, (const void *)child_set_priv_if,
    (const void *)ctx_vs_set_cb, (const void *)ctx_ps_set_srv, (const void *)ctx_ps_set_shader, (const void *)ctx_ps_set_samp, (const void *)ctx_vs_set_shader,
    (const void *)ctx_draw_indexed, (const void *)ctx_draw, (const void *)ctx_map, (const void *)ctx_unmap, (const void *)ctx_ps_set_cb,
    (const void *)ctx_ia_set_il, (const void *)ctx_ia_set_vb, (const void *)ctx_ia_set_ib, (const void *)ctx_draw_indexed_inst, (const void *)ctx_draw_inst,
    (const void *)ctx_set_cb, (const void *)ctx_set_shader, (const void *)ctx_set_topo, (const void *)ctx_vs_set_srv, (const void *)ctx_vs_set_samp,
    (const void *)ctx_begin, (const void *)ctx_end, (const void *)ctx_get_data, (const void *)ctx_set_pred, (const void *)ctx_set_srv, (const void *)ctx_set_samp,
    (const void *)ctx_om_set_rt, (const void *)ctx_om_set_rt_uav, (const void *)ctx_om_set_blend, (const void *)ctx_om_set_dss, (const void *)ctx_so_set,
    (const void *)ctx_draw_auto, (const void *)ctx_draw_ind_inst, (const void *)ctx_draw_ind_inst, (const void *)ctx_dispatch, (const void *)ctx_dispatch_ind,
    (const void *)ctx_rs_set, (const void *)ctx_rs_set_vp, (const void *)ctx_rs_set_sc, (const void *)ctx_copy_sub, (const void *)ctx_copy_res,
    (const void *)ctx_update_sub, (const void *)ctx_copy_struct_count, (const void *)ctx_clear_rtv, (const void *)ctx_clear_uav, (const void *)ctx_clear_uav_f,
    (const void *)ctx_clear_dsv, (const void *)ctx_gen_mips, (const void *)ctx_set_minlod, (const void *)ctx_get_minlod, (const void *)ctx_resolve,
    (const void *)ctx_exec_cmd, (const void *)ctx_set_srv, (const void *)ctx_set_shader, (const void *)ctx_set_samp, (const void *)ctx_set_cb,
    (const void *)ctx_set_srv, (const void *)ctx_set_shader, (const void *)ctx_set_samp, (const void *)ctx_set_cb, (const void *)ctx_set_srv, (const void *)ctx_void,
    (const void *)ctx_set_shader, (const void *)ctx_set_samp, (const void *)ctx_set_cb,
    // getters 72..109
    (const void *)ctx_vs_get_cb, (const void *)ctx_ps_get_srv, (const void *)ctx_ps_get_sh, (const void *)ctx_ps_get_samp, (const void *)ctx_vs_get_sh,
    (const void *)ctx_ps_get_cb, (const void *)ctx_ia_get_il, (const void *)ctx_ia_get_vb, (const void *)ctx_ia_get_ib, (const void *)ctx_vs_get_cb,
    (const void *)ctx_vs_get_sh, (const void *)ctx_ia_get_topo, (const void *)ctx_vs_get_srv, (const void *)ctx_vs_get_samp, (const void *)ctx_void,
    (const void *)ctx_void, (const void *)ctx_void, (const void *)ctx_om_get_rt, (const void *)ctx_om_get_rt_uav, (const void *)ctx_om_get_blend,
    (const void *)ctx_om_get_dss, (const void *)ctx_so_get, (const void *)ctx_rs_get, (const void *)ctx_rs_get_vp, (const void *)ctx_rs_get_sc,
    (const void *)ctx_void, (const void *)ctx_void, (const void *)ctx_void, (const void *)ctx_void, (const void *)ctx_void, (const void *)ctx_void,
    (const void *)ctx_void, (const void *)ctx_void, (const void *)ctx_void, (const void *)ctx_void, (const void *)ctx_void, (const void *)ctx_void, (const void *)ctx_void,
    (const void *)ctx_clear_state, (const void *)ctx_flush, (const void *)ctx_get_type, (const void *)ctx_get_flags, (const void *)ctx_finish_cmd,
    // ID3D11DeviceContext1 (115..133)
    (const void *)ctx_copy_sub, (const void *)ctx_update_sub, (const void *)ctx_discard_res, (const void *)ctx_discard_view,
    (const void *)ctx_set_cb1, (const void *)ctx_set_cb1, (const void *)ctx_set_cb1, (const void *)ctx_set_cb1, (const void *)ctx_set_cb1, (const void *)ctx_set_cb1,
    (const void *)ctx_get_cb1, (const void *)ctx_get_cb1, (const void *)ctx_get_cb1, (const void *)ctx_get_cb1, (const void *)ctx_get_cb1, (const void *)ctx_get_cb1,
    (const void *)ctx_swap_state, (const void *)ctx_clear_view, (const void *)ctx_discard_view,
    // ID3D11DeviceContext2 (134..143)
    (const void *)ctx_noop8, (const void *)ctx_noop8, (const void *)ctx_noop8, (const void *)ctx_noop8, (const void *)ctx_noop8, (const void *)ctx_noop8,
    (const void *)ctx_void_stub, (const void *)ctx_noop8, (const void *)ctx_noop8, (const void *)ctx_noop8,
    // ID3D11DeviceContext3 (144..146)
    (const void *)ctx_noop8, (const void *)ctx_void_stub, (const void *)ctx_noop8,
    // ID3D11DeviceContext4 (147..148)
    (const void *)ctx_noop8, (const void *)ctx_noop8
};

void d3d_context_init(struct d3d_context *c, struct d3d_device *d) {
    d3d_zero(c, sizeof *c);
    c->core.refs = 1; c->core.kind = OBJ_CONTEXT; c->core.destroy = ctx_destroy; c->core.dev = d;
    c->i_ctx.vt = ctx_vt; c->i_ctx.core = &c->core;
    c->dev = d;
    c->topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
}

// ---- device creation -----------------------------------------------------------------------------------------------------

static void device_destroy(struct d3d_core *c) {
    struct d3d_device *d = (struct d3d_device *)c;
    if (d->ctx) d3d_free(d->ctx);
    if (d->adapter) com_release(&d->adapter->i_ad);
    if (d->factory) com_release(&d->factory->i_fac);
    d3d_free(d);
}

EXPORT HRESULT D3D11CreateDevice(void *adapter, UINT driver_type, HMODULE sw, UINT flags, const UINT *levels, UINT nlevels, UINT sdk, void **out_dev, UINT *out_fl, void **out_ctx) {
    (void)driver_type; (void)sw; (void)sdk;
    if (out_dev) *out_dev = 0;
    if (out_ctx) *out_ctx = 0;
    if (out_fl) *out_fl = 0;
    if (!out_dev) return E_INVALIDARG;
    // pick a feature level: 11_0 if offered or no list, otherwise the highest <= 11_0 in the list
    UINT fl = D3D_FEATURE_LEVEL_11_0;
    if (levels && nlevels) {
        int found = 0;
        for (UINT i = 0; i < nlevels; i++) if (levels[i] <= D3D_FEATURE_LEVEL_11_0 && (!found || levels[i] > fl)) { fl = levels[i]; found = 1; }
        if (!found) return E_INVALIDARG;
    }
    struct dxgi_adapter *ad = 0;
    if (adapter) {
        struct d3d_iface *ai = adapter;
        if (ai->core && ai->core->kind == OBJ_ADAPTER) { ad = (struct dxgi_adapter *)ai->core; com_addref(&ad->i_ad); }
    }
    struct dxgi_factory *fac = 0;
    if (!ad) {
        fac = dxgi_factory_create(0);
        ad = dxgi_adapter_create(fac);
    }
    struct d3d_device *d = (struct d3d_device *)d3d_alloc(sizeof *d);
    if (!d) return E_OUTOFMEMORY;
    d3d_zero(d, sizeof *d);
    d->core.refs = 1; d->core.kind = OBJ_DEVICE; d->core.destroy = device_destroy; d->core.dev = d;
    d->i_dev.vt = dev_vt; d->i_dev.core = &d->core;
    extern const void *const dxdev_vt[];
    d->i_dxgi.vt = dxdev_vt; d->i_dxgi.core = &d->core;
    d->feature_level = fl;
    d->flags = flags;
    d->adapter = ad;
    d->factory = fac ? fac : (ad ? ad->factory : 0);
    if (d->factory && !fac) com_addref(&d->factory->i_fac);
    if (fac) com_release(&fac->i_fac);
    d->ctx = (struct d3d_context *)d3d_alloc(sizeof(struct d3d_context));
    if (!d->ctx) { com_release(&d->i_dev); return E_OUTOFMEMORY; }
    d3d_context_init(d->ctx, d);
    *out_dev = &d->i_dev;
    if (out_fl) *out_fl = fl;
    if (out_ctx) { *out_ctx = &d->ctx->i_ctx; com_addref(*out_ctx); }
    return S_OK;
}

EXPORT HRESULT D3D11CreateDeviceAndSwapChain(void *adapter, UINT driver_type, HMODULE sw, UINT flags, const UINT *levels, UINT nlevels, UINT sdk,
                                             const DXGI_SWAP_CHAIN_DESC *desc, void **out_sc, void **out_dev, UINT *out_fl, void **out_ctx) {
    if (out_sc) *out_sc = 0;
    HRESULT hr = D3D11CreateDevice(adapter, driver_type, sw, flags, levels, nlevels, sdk, out_dev, out_fl, out_ctx);
    if (hr != S_OK) return hr;
    if (desc && out_sc) {
        struct dxgi_factory *f = dxgi_factory_create(0);
        if (!f) return E_OUTOFMEMORY;
        HRESULT (*cs)(void *, void *, const DXGI_SWAP_CHAIN_DESC *, void **) = (HRESULT (*)(void *, void *, const DXGI_SWAP_CHAIN_DESC *, void **))((void *const *)f->i_fac.vt)[10];
        hr = cs(&f->i_fac, *out_dev, desc, out_sc);
        com_release(&f->i_fac);
    }
    return hr;
}

EXPORT HRESULT D3D11On12CreateDevice(void *d3d12dev, UINT flags, const void *levels, UINT nlevels, void *const *queues, UINT nqueues, UINT node_mask, void **out_dev, void **out_ctx, UINT *out_fl) {
    (void)d3d12dev; (void)queues; (void)nqueues; (void)node_mask;
    return D3D11CreateDevice(0, 1, 0, flags, (const UINT *)levels, nlevels, D3D11_SDK_VERSION, out_dev, out_fl, out_ctx);
}
