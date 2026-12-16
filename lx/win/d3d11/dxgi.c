// d3d11.dll: the DXGI side — factory, adapter, output, device (IDXGIDevice), swap chain and surfaces.
#include "d3d.h"

extern void *__u32_client_surface(HWND h, int *w, int *h2, int *stride);
extern void __u32_present_client(HWND h);

static void wstr_copy(WCHAR *d, const char *s) {
    int i = 0;
    for (; s[i] && i < 127; i++) d[i] = (WCHAR)(unsigned char)s[i];
    d[i] = 0;
}

// ---- common DXGI object methods -----------------------------------------------------------------------------------------

static HRESULT dxgi_set_priv(void *self, const struct guid *g, UINT size, const void *data) { (void)self; (void)g; (void)size; (void)data; return S_OK; }
static HRESULT dxgi_set_priv_if(void *self, const struct guid *g, void *unk) { (void)self; (void)g; (void)unk; return S_OK; }
static HRESULT dxgi_get_priv(void *self, const struct guid *g, UINT *size, void *data) { (void)self; (void)g; (void)size; (void)data; return DXGI_ERROR_NOT_FOUND; }

// ---- factory ------------------------------------------------------------------------------------------------------------

static struct dxgi_adapter *adapter_create(struct dxgi_factory *f);
static struct dxgi_output *output_create(struct dxgi_adapter *a);
static struct dxgi_swapchain *swapchain_create(struct d3d_device *dev, HWND hwnd, UINT width, UINT height, UINT format, UINT buffer_count,
                                               BOOL windowed, UINT swap_effect, UINT flags, UINT scaling, UINT alpha_mode, UINT sample_count, UINT sample_quality);

static HRESULT fac_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IDXGIObject) || guid_eq(iid, &IID_IDXGIFactory) || guid_eq(iid, &IID_IDXGIFactory1) ||
        guid_eq(iid, &IID_IDXGIFactory2) || guid_eq(iid, &IID_IDXGIFactory3) || guid_eq(iid, &IID_IDXGIFactory4) || guid_eq(iid, &IID_IDXGIFactory5) ||
        guid_eq(iid, &IID_IDXGIFactory6) || guid_eq(iid, &IID_IDXGIFactory7)) {
        *out = self; com_addref(self); return S_OK;
    }
    return E_NOINTERFACE;
}
static LONG fac_addref(void *self) { return com_addref(self); }
static LONG fac_release(void *self) { return com_release(self); }
static HRESULT fac_get_parent(void *self, const struct guid *iid, void **out) { (void)self; (void)iid; if (out) *out = 0; return E_NOINTERFACE; }
static HRESULT fac_enum_adapters(void *self, UINT i, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    struct dxgi_factory *f = (struct dxgi_factory *)((struct d3d_iface *)self)->core;
    if (i != 0) return DXGI_ERROR_NOT_FOUND;
    struct dxgi_adapter *a = adapter_create(f);
    if (!a) return E_OUTOFMEMORY;
    *out = &a->i_ad;
    return S_OK;
}
static HRESULT fac_enum_adapters1(void *self, UINT i, void **out) { return fac_enum_adapters(self, i, out); }
static HRESULT fac_make_assoc(void *self, HWND h, UINT flags) { (void)self; (void)h; (void)flags; return S_OK; }
static HRESULT fac_get_assoc(void *self, HWND *h) { (void)self; if (h) *h = 0; return S_OK; }
static HRESULT fac_create_swapchain(void *self, void *dev, const DXGI_SWAP_CHAIN_DESC *desc, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (!dev || !desc) return DXGI_ERROR_INVALID_CALL;
    struct d3d_iface *di = dev;
    if (!di->core || di->core->kind != OBJ_DEVICE) return DXGI_ERROR_INVALID_CALL;
    struct d3d_device *d = (struct d3d_device *)di->core;
    UINT w = desc->BufferDesc.Width, h = desc->BufferDesc.Height;
    UINT fmt = desc->BufferDesc.Format;
    if (!fmt) fmt = DXGI_FORMAT_B8G8R8A8_UNORM;
    if (w == 0 || h == 0) {
        int cw = 0, ch = 0;
        if (desc->OutputWindow) __u32_client_surface(desc->OutputWindow, &cw, &ch, 0);
        if (!w) w = cw ? (UINT)cw : 800;
        if (!h) h = ch ? (UINT)ch : 600;
    }
    struct dxgi_swapchain *sc = swapchain_create(d, desc->OutputWindow, w, h, fmt, desc->BufferCount < 1 ? 1 : desc->BufferCount,
                                                 desc->Windowed, desc->SwapEffect, desc->Flags, 0, 0, desc->SampleDesc.Count, desc->SampleDesc.Quality);
    if (!sc) return E_OUTOFMEMORY;
    *out = &sc->i_sc;
    return S_OK;
}
static HRESULT fac_create_software(void *self, HMODULE m, void **out) {
    (void)m;
    if (!out) return E_INVALIDARG;
    struct dxgi_adapter *a = adapter_create((struct dxgi_factory *)self);
    if (!a) return E_OUTOFMEMORY;
    *out = &a->i_ad;
    return S_OK;
}
static HRESULT fac_is_current(void *self) { (void)self; return S_OK; }
static HRESULT fac_stereo_enabled(void *self) { (void)self; return S_FALSE; }
static HRESULT fac_create_for_hwnd(void *self, void *dev, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1 *desc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fs, void *restrict_out, void **out) {
    (void)self; (void)fs; (void)restrict_out;
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (!dev || !desc) return DXGI_ERROR_INVALID_CALL;
    struct d3d_iface *di = dev;
    if (!di->core || di->core->kind != OBJ_DEVICE) return DXGI_ERROR_INVALID_CALL;
    struct d3d_device *d = (struct d3d_device *)di->core;
    UINT w = desc->Width, h = desc->Height;
    UINT fmt = desc->Format ? desc->Format : DXGI_FORMAT_B8G8R8A8_UNORM;
    if (w == 0 || h == 0) {
        int cw = 0, ch = 0;
        if (hwnd) __u32_client_surface(hwnd, &cw, &ch, 0);
        if (!w) w = cw ? (UINT)cw : 800;
        if (!h) h = ch ? (UINT)ch : 600;
    }
    struct dxgi_swapchain *sc = swapchain_create(d, hwnd, w, h, fmt, desc->BufferCount < 1 ? 1 : desc->BufferCount, TRUE,
                                                 desc->SwapEffect, desc->Flags, desc->Scaling, desc->AlphaMode, desc->SampleDesc.Count, desc->SampleDesc.Quality);
    if (!sc) return E_OUTOFMEMORY;
    *out = &sc->i_sc;
    return S_OK;
}
static HRESULT fac_create_for_comp(void *self, void *dev, const DXGI_SWAP_CHAIN_DESC1 *desc, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (!dev || !desc) return DXGI_ERROR_INVALID_CALL;
    struct d3d_iface *di = dev;
    struct d3d_device *d = (struct d3d_device *)di->core;
    UINT w = desc->Width ? desc->Width : 800, h = desc->Height ? desc->Height : 600;
    struct dxgi_swapchain *sc = swapchain_create(d, 0, w, h, desc->Format ? desc->Format : DXGI_FORMAT_B8G8R8A8_UNORM, desc->BufferCount < 1 ? 1 : desc->BufferCount,
                                                 TRUE, desc->SwapEffect, desc->Flags, desc->Scaling, desc->AlphaMode, desc->SampleDesc.Count, desc->SampleDesc.Quality);
    if (!sc) return E_OUTOFMEMORY;
    sc->detached = 1;
    *out = &sc->i_sc;
    return S_OK;
}
static HRESULT fac_shared_luid(void *self, LUID_ *luid) { (void)self; if (luid) { luid->LowPart = 0; luid->HighPart = 0; } return S_OK; }
static HRESULT fac_register_stereo(void *self, HWND w, UINT msg, DWORD *out) { (void)self; (void)w; (void)msg; if (out) *out = 0; return S_OK; }
static HRESULT fac_register_stereo_ev(void *self, DWORD *out) { (void)self; if (out) *out = 0; return S_OK; }
static HRESULT fac_unregister(void *self) { (void)self; return S_OK; }
static HRESULT fac_get_creation_flags(void *self) { return (HRESULT)((struct dxgi_factory *)((struct d3d_iface *)self)->core)->flags; }
static HRESULT fac_enum_by_luid(void *self, const LUID_ *luid, const struct guid *iid, void **out) { (void)luid; return fac_enum_adapters(self, 0, out); }
static HRESULT fac_enum_warp(void *self, const struct guid *iid, void **out) { return fac_enum_adapters(self, 0, out); }
static HRESULT fac_check_feature(void *self, UINT feat, void *data, UINT size) {
    (void)self;
    if (feat == 0 && data && size >= 4) { *(BOOL *)data = FALSE; return S_OK; }        // DXGI_FEATURE_PRESENT_ALLOW_TEARING
    return E_INVALIDARG;
}
static HRESULT fac_enum_by_pref(void *self, UINT pref, UINT i, const struct guid *iid, void **out) { (void)pref; return fac_enum_adapters(self, i, out); }
static HRESULT fac_reg_adapters(void *self, HANDLE ev, DWORD *cookie) { (void)self; (void)ev; if (cookie) *cookie = 0; return S_OK; }
static HRESULT fac_unreg_adapters(void *self, DWORD cookie) { (void)self; (void)cookie; return S_OK; }

static const void *const fac_vt[] = {
    (const void *)fac_qi, (const void *)fac_addref, (const void *)fac_release,
    (const void *)dxgi_set_priv, (const void *)dxgi_set_priv_if, (const void *)dxgi_get_priv, (const void *)fac_get_parent,
    (const void *)fac_enum_adapters, (const void *)fac_make_assoc, (const void *)fac_get_assoc, (const void *)fac_create_swapchain, (const void *)fac_create_software,
    (const void *)fac_enum_adapters1, (const void *)fac_is_current,
    (const void *)fac_stereo_enabled, (const void *)fac_create_for_hwnd, (const void *)fac_create_for_comp, (const void *)fac_shared_luid,
    (const void *)fac_register_stereo, (const void *)fac_register_stereo_ev, (const void *)fac_unregister,
    (const void *)fac_register_stereo, (const void *)fac_register_stereo_ev, (const void *)fac_unregister,
    (const void *)fac_create_for_comp, (const void *)fac_get_creation_flags,
    (const void *)fac_enum_by_luid, (const void *)fac_enum_warp, (const void *)fac_check_feature, (const void *)fac_enum_by_pref,
    (const void *)fac_reg_adapters, (const void *)fac_unreg_adapters
};

static void fac_destroy(struct d3d_core *c) { d3d_free(c); }
struct dxgi_factory *dxgi_factory_create(UINT flags) {
    struct dxgi_factory *f = (struct dxgi_factory *)d3d_alloc(sizeof *f);
    if (!f) return 0;
    d3d_zero(f, sizeof *f);
    f->core.refs = 1; f->core.kind = OBJ_FACTORY; f->core.destroy = fac_destroy;
    f->i_fac.vt = fac_vt; f->i_fac.core = &f->core;
    f->flags = flags;
    return f;
}

// ---- adapter ------------------------------------------------------------------------------------------------------------

static HRESULT ad_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IDXGIObject) || guid_eq(iid, &IID_IDXGIAdapter) || guid_eq(iid, &IID_IDXGIAdapter1) ||
        guid_eq(iid, &IID_IDXGIAdapter2) || guid_eq(iid, &IID_IDXGIAdapter3) || guid_eq(iid, &IID_IDXGIAdapter4)) {
        *out = self; com_addref(self); return S_OK;
    }
    return E_NOINTERFACE;
}
static HRESULT ad_get_parent(void *self, const struct guid *iid, void **out) {
    struct dxgi_adapter *a = (struct dxgi_adapter *)((struct d3d_iface *)self)->core;
    if (a->factory) return fac_qi(&a->factory->i_fac, iid, out);
    if (out) *out = 0;
    return E_NOINTERFACE;
}
static HRESULT ad_enum_outputs(void *self, UINT i, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    struct dxgi_adapter *a = (struct dxgi_adapter *)((struct d3d_iface *)self)->core;
    if (i != 0) return DXGI_ERROR_NOT_FOUND;
    struct dxgi_output *o = output_create(a);
    if (!o) return E_OUTOFMEMORY;
    *out = &o->i_out;
    return S_OK;
}
static void fill_adapter_desc(DXGI_ADAPTER_DESC1 *d) {
    d3d_zero(d, sizeof *d);
    wstr_copy(d->Description, "KAnarchy Software Adapter");
    d->VendorId = 0x1414; d->DeviceId = 0x008c; d->SubSysId = 0; d->Revision = 0;
    d->DedicatedVideoMemory = 256u << 20;
    d->DedicatedSystemMemory = 0;
    d->SharedSystemMemory = 512u << 20;
    d->AdapterLuid.LowPart = 0; d->AdapterLuid.HighPart = 0;
    d->Flags = 0;
}
static HRESULT ad_get_desc(void *self, DXGI_ADAPTER_DESC *d) {
    (void)self;
    if (!d) return E_INVALIDARG;
    DXGI_ADAPTER_DESC1 d1; fill_adapter_desc(&d1);
    d3d_copy(d, &d1, sizeof *d);
    return S_OK;
}
static HRESULT ad_get_desc1(void *self, DXGI_ADAPTER_DESC1 *d) { (void)self; if (!d) return E_INVALIDARG; fill_adapter_desc(d); return S_OK; }
static HRESULT ad_get_desc2(void *self, DXGI_ADAPTER_DESC2 *d) {
    (void)self;
    if (!d) return E_INVALIDARG;
    d3d_zero(d, sizeof *d);
    DXGI_ADAPTER_DESC1 d1; fill_adapter_desc(&d1);
    d3d_copy(d, &d1, sizeof d1);
    return S_OK;
}
static HRESULT ad_get_desc3(void *self, DXGI_ADAPTER_DESC2 *d) { return ad_get_desc2(self, d); }
static HRESULT ad_check_iface(void *self, const struct guid *g, LARGE_INTEGER *umd) { (void)self; (void)g; (void)umd; return DXGI_ERROR_UNSUPPORTED; }
static HRESULT ad_query_vmem(void *self, UINT node, UINT seg, void *info) {
    (void)self; (void)node; (void)seg;
    if (info) { ULONGLONG *p = info; p[0] = 256ull << 20; p[1] = 0; p[2] = 256ull << 20; }
    return S_OK;
}
static HRESULT ad_set_vmem(void *self, UINT node, UINT seg, ULONGLONG res) { (void)self; (void)node; (void)seg; (void)res; return S_OK; }
static HRESULT ad_teardown(void *self, UINT ev, HANDLE *out) { (void)self; (void)ev; if (out) *out = 0; return E_NOTIMPL; }
static HRESULT ad_budget_ev(void *self, HANDLE *out) { (void)self; if (out) *out = 0; return E_NOTIMPL; }

static const void *const ad_vt[] = {
    (const void *)ad_qi, (const void *)fac_addref, (const void *)fac_release,
    (const void *)dxgi_set_priv, (const void *)dxgi_set_priv_if, (const void *)dxgi_get_priv, (const void *)ad_get_parent,
    (const void *)ad_enum_outputs, (const void *)ad_get_desc, (const void *)ad_check_iface, (const void *)ad_get_desc1, (const void *)ad_get_desc2,
    (const void *)ad_teardown, (const void *)fac_unregister, (const void *)ad_query_vmem, (const void *)ad_set_vmem, (const void *)ad_budget_ev, (const void *)fac_unregister,
    (const void *)ad_get_desc3
};
static void ad_destroy(struct d3d_core *c) {
    struct dxgi_adapter *a = (struct dxgi_adapter *)c;
    if (a->factory) com_release(&a->factory->i_fac);
    d3d_free(a);
}
static struct dxgi_adapter *adapter_create(struct dxgi_factory *f) {
    struct dxgi_adapter *a = (struct dxgi_adapter *)d3d_alloc(sizeof *a);
    if (!a) return 0;
    d3d_zero(a, sizeof *a);
    a->core.refs = 1; a->core.kind = OBJ_ADAPTER; a->core.destroy = ad_destroy;
    a->i_ad.vt = ad_vt; a->i_ad.core = &a->core;
    a->factory = f;
    if (f) com_addref(&f->i_fac);
    return a;
}
struct dxgi_adapter *dxgi_adapter_create(struct dxgi_factory *f) { return adapter_create(f); }

// ---- output -------------------------------------------------------------------------------------------------------------

static HRESULT out_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IDXGIObject) || guid_eq(iid, &IID_IDXGIOutput) || guid_eq(iid, &IID_IDXGIOutput1) ||
        guid_eq(iid, &IID_IDXGIOutput2) || guid_eq(iid, &IID_IDXGIOutput3) || guid_eq(iid, &IID_IDXGIOutput4) || guid_eq(iid, &IID_IDXGIOutput5) || guid_eq(iid, &IID_IDXGIOutput6)) {
        *out = self; com_addref(self); return S_OK;
    }
    return E_NOINTERFACE;
}
static HRESULT out_get_parent(void *self, const struct guid *iid, void **out) {
    struct dxgi_output *o = (struct dxgi_output *)((struct d3d_iface *)self)->core;
    if (o->adapter) return ad_qi(&o->adapter->i_ad, iid, out);
    if (out) *out = 0;
    return E_NOINTERFACE;
}
static HRESULT out_get_desc(void *self, DXGI_OUTPUT_DESC *d) {
    (void)self;
    if (!d) return E_INVALIDARG;
    d3d_zero(d, sizeof *d);
    wstr_copy(d->DeviceName, "\\\\.\\DISPLAY1");
    d->right = 1920; d->bottom = 1080;
    d->AttachedToDesktop = TRUE; d->Rotation = 0; d->Monitor = (void *)1;
    return S_OK;
}
static HRESULT out_get_modes(void *self, UINT fmt, UINT flags, UINT *num, DXGI_MODE_DESC *d) {
    (void)self; (void)fmt; (void)flags;
    if (!num) return E_INVALIDARG;
    if (!d) { *num = 1; return S_OK; }
    if (*num < 1) { *num = 1; return S_OK; }
    d3d_zero(d, sizeof *d);
    d->Width = 1920; d->Height = 1080; d->RefreshRate.Numerator = 60; d->RefreshRate.Denominator = 1;
    d->Format = fmt; d->ScanlineOrdering = 1; d->Scaling = 0;
    *num = 1;
    return S_OK;
}
static HRESULT out_find_mode(void *self, const DXGI_MODE_DESC *in, DXGI_MODE_DESC *out, void *dev) {
    (void)self; (void)dev;
    if (!out) return E_INVALIDARG;
    if (in) *out = *in; else d3d_zero(out, sizeof *out);
    if (out->Width == 0) out->Width = 1920;
    if (out->Height == 0) out->Height = 1080;
    return S_OK;
}
static HRESULT out_wait_vblank(void *self) { (void)self; return S_OK; }
static HRESULT out_dup(void *self, void *dev, void **out) { (void)self; (void)dev; if (out) *out = 0; return E_NOTIMPL; }

static const void *const out_vt[] = {
    (const void *)out_qi, (const void *)fac_addref, (const void *)fac_release,
    (const void *)dxgi_set_priv, (const void *)dxgi_set_priv_if, (const void *)dxgi_get_priv, (const void *)out_get_parent,
    (const void *)out_get_desc, (const void *)out_get_modes, (const void *)out_find_mode, (const void *)out_wait_vblank,
    (const void *)fac_unregister, (const void *)fac_unregister, (const void *)fac_unregister, (const void *)fac_unregister,
    (const void *)fac_unregister, (const void *)fac_unregister, (const void *)fac_unregister,
    (const void *)out_get_modes, (const void *)out_find_mode, (const void *)fac_unregister, (const void *)out_dup,
    (const void *)fac_stereo_enabled, (const void *)fac_stereo_enabled, (const void *)fac_stereo_enabled,
    (const void *)fac_stereo_enabled, (const void *)fac_stereo_enabled, (const void *)out_dup, (const void *)fac_unregister, (const void *)fac_stereo_enabled
};
static void out_destroy(struct d3d_core *c) {
    struct dxgi_output *o = (struct dxgi_output *)c;
    if (o->adapter) com_release(&o->adapter->i_ad);
    d3d_free(o);
}
static struct dxgi_output *output_create(struct dxgi_adapter *a) {
    struct dxgi_output *o = (struct dxgi_output *)d3d_alloc(sizeof *o);
    if (!o) return 0;
    d3d_zero(o, sizeof *o);
    o->core.refs = 1; o->core.kind = OBJ_OUTPUT; o->core.destroy = out_destroy;
    o->i_out.vt = out_vt; o->i_out.core = &o->core;
    o->adapter = a;
    if (a) com_addref(&a->i_ad);
    return o;
}

// ---- swap chain ---------------------------------------------------------------------------------------------------------

static HRESULT sc_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IDXGIObject) || guid_eq(iid, &IID_IDXGIDeviceSubObject) || guid_eq(iid, &IID_IDXGISwapChain) ||
        guid_eq(iid, &IID_IDXGISwapChain1) || guid_eq(iid, &IID_IDXGISwapChain2) || guid_eq(iid, &IID_IDXGISwapChain3) || guid_eq(iid, &IID_IDXGISwapChain4)) {
        *out = self; com_addref(self); return S_OK;
    }
    return E_NOINTERFACE;
}
static HRESULT sc_get_parent(void *self, const struct guid *iid, void **out) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    if (sc->dev && sc->dev->factory) return fac_qi(&sc->dev->factory->i_fac, iid, out);
    if (out) *out = 0;
    return E_NOINTERFACE;
}
static HRESULT sc_get_device(void *self, const struct guid *iid, void **out) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    if (!sc->dev) { if (out) *out = 0; return E_FAIL; }
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_ID3D11Device) || guid_eq(iid, &IID_ID3D11Device1) || guid_eq(iid, &IID_ID3D11Device2) ||
        guid_eq(iid, &IID_ID3D11Device3) || guid_eq(iid, &IID_ID3D11Device4) || guid_eq(iid, &IID_ID3D11Device5)) {
        *out = &sc->dev->i_dev; com_addref(*out); return S_OK;
    }
    return E_NOINTERFACE;
}

// convert one source pixel to the window buffer's BGRX word
static UINT pixel_to_bgrx(UINT fmt, const BYTE *p) {
    if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8X8_UNORM || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
        UINT v; d3d_copy(&v, p, 4); return v & 0x00FFFFFFu;
    }
    if (fmt == DXGI_FORMAT_R8G8B8A8_UNORM || fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
        return (UINT)p[2] | ((UINT)p[1] << 8) | ((UINT)p[0] << 16);
    }
    float f[4];
    format_to_rgba8(fmt, p, f);
    UINT r = (UINT)(f[0] * 255.0f + 0.5f), g = (UINT)(f[1] * 255.0f + 0.5f), b = (UINT)(f[2] * 255.0f + 0.5f);
    if (r > 255) r = 255; if (g > 255) g = 255; if (b > 255) b = 255;
    return b | (g << 8) | (r << 16);
}

static void sc_blit(struct dxgi_swapchain *sc) {
    if (!sc->hwnd || sc->detached) return;
    int cw = 0, ch = 0, stride = 0;
    unsigned *dst = (unsigned *)__u32_client_surface(sc->hwnd, &cw, &ch, &stride);
    if (!dst || cw <= 0 || ch <= 0) return;
    struct d3d_texture *tex = sc->buffers[sc->current];
    if (!tex) return;
    UINT sw = sc->width, sh = sc->height, bpp = format_bpp(sc->format);
    if (sw == 0 || sh == 0) return;
    int fmt = (int)sc->format;
    int bgra = fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8X8_UNORM || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || fmt == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
    int rgba = fmt == DXGI_FORMAT_R8G8B8A8_UNORM || fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    if (bgra || rgba) {
        UINT xstep = (sw == (UINT)cw) ? 0 : (UINT)(((unsigned long long)sw << 16) / (UINT)cw);
        UINT ystep = (sh == (UINT)ch) ? 0 : (UINT)(((unsigned long long)sh << 16) / (UINT)ch);
        const BYTE *sbase = tex->data;
        UINT spitch = tex->row_pitch;
        for (int y = 0; y < ch; y++) {
            UINT sy = ystep ? (UINT)(((UINT)y * ystep) >> 16) : (UINT)y;
            if (sy >= sh) sy = sh - 1;
            const BYTE *srow = sbase + (SIZE_T)sy * spitch;
            unsigned *drow = (unsigned *)((char *)dst + (SIZE_T)y * stride * 4);
            if (xstep == 0) {
                if (bgra) {
                    for (int x = 0; x < cw; x++) {
                        UINT v; __builtin_memcpy(&v, srow + (SIZE_T)x * 4, 4);
                        drow[x] = v | 0xFF000000u;
                    }
                } else {
                    for (int x = 0; x < cw; x++) {
                        const BYTE *p = srow + (SIZE_T)x * 4;
                        drow[x] = (UINT)p[2] | ((UINT)p[1] << 8) | ((UINT)p[0] << 16) | 0xFF000000u;
                    }
                }
            } else {
                if (bgra) {
                    for (int x = 0; x < cw; x++) {
                        UINT sx = ((UINT)x * xstep) >> 16;
                        if (sx >= sw) sx = sw - 1;
                        UINT v; __builtin_memcpy(&v, srow + (SIZE_T)sx * 4, 4);
                        drow[x] = v | 0xFF000000u;
                    }
                } else {
                    for (int x = 0; x < cw; x++) {
                        UINT sx = ((UINT)x * xstep) >> 16;
                        if (sx >= sw) sx = sw - 1;
                        const BYTE *p = srow + (SIZE_T)sx * 4;
                        drow[x] = (UINT)p[2] | ((UINT)p[1] << 8) | ((UINT)p[0] << 16) | 0xFF000000u;
                    }
                }
            }
        }
        __u32_present_client(sc->hwnd);
        return;
    }
    for (int y = 0; y < ch; y++) {
        UINT sy = (UINT)((long long)y * sh / ch);
        if (sy >= sh) sy = sh - 1;
        const BYTE *srow = tex->data + (SIZE_T)sy * tex->row_pitch;
        unsigned *drow = (unsigned *)((char *)dst + (SIZE_T)y * stride * 4);
        for (int x = 0; x < cw; x++) {
            UINT sx = (UINT)((long long)x * sw / cw);
            if (sx >= sw) sx = sw - 1;
            drow[x] = pixel_to_bgrx(sc->format, srow + (SIZE_T)sx * bpp) | 0xFF000000u;
        }
    }
    __u32_present_client(sc->hwnd);
}

static HRESULT sc_present(void *self, UINT sync, UINT flags) {
    (void)sync; (void)flags;
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    sc_blit(sc);
    sc->present_count++;
    if (sc->swap_effect >= 3 && sc->buffer_count > 1) sc->current = (sc->current + 1) % sc->buffer_count;
    return S_OK;
}
static HRESULT sc_present1(void *self, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS *params) { (void)params; return sc_present(self, sync, flags); }
static HRESULT sc_get_buffer(void *self, UINT index, const struct guid *iid, void **out) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (index >= sc->buffer_count || !sc->buffers[index]) return DXGI_ERROR_INVALID_CALL;
    struct d3d_texture *t = sc->buffers[index];
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_ID3D11Texture2D) || guid_eq(iid, &IID_ID3D11Texture2D1) || guid_eq(iid, &IID_ID3D11Resource) ||
        guid_eq(iid, &IID_ID3D11DeviceChild)) {
        *out = &t->i_tex; com_addref(*out); return S_OK;
    }
    if (guid_eq(iid, &IID_IDXGISurface) || guid_eq(iid, &IID_IDXGISurface1) || guid_eq(iid, &IID_IDXGISurface2) || guid_eq(iid, &IID_IDXGIResource) || guid_eq(iid, &IID_IDXGIResource1)) {
        *out = &t->i_surf; com_addref(*out); return S_OK;
    }
    return E_NOINTERFACE;
}
static HRESULT sc_set_fs(void *self, BOOL fs, void *target) { (void)target; struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core; sc->windowed = !fs; return S_OK; }
static HRESULT sc_get_fs(void *self, BOOL *fs, void *target) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    if (fs) *fs = !sc->windowed;
    if (target) d3d_zero(target, sizeof(DXGI_MODE_DESC));
    return S_OK;
}
static HRESULT sc_get_desc(void *self, DXGI_SWAP_CHAIN_DESC *d) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    if (!d) return E_INVALIDARG;
    d3d_zero(d, sizeof *d);
    d->BufferDesc.Width = sc->width; d->BufferDesc.Height = sc->height; d->BufferDesc.Format = sc->format;
    d->BufferDesc.RefreshRate.Numerator = 60; d->BufferDesc.RefreshRate.Denominator = 1;
    d->SampleDesc.Count = sc->sample_count ? sc->sample_count : 1; d->SampleDesc.Quality = sc->sample_quality;
    d->BufferUsage = 0x20; d->BufferCount = sc->buffer_count; d->OutputWindow = sc->hwnd; d->Windowed = sc->windowed;
    d->SwapEffect = sc->swap_effect; d->Flags = sc->flags;
    return S_OK;
}
static HRESULT sc_get_desc1(void *self, DXGI_SWAP_CHAIN_DESC1 *d) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    if (!d) return E_INVALIDARG;
    d3d_zero(d, sizeof *d);
    d->Width = sc->width; d->Height = sc->height; d->Format = sc->format;
    d->SampleDesc.Count = sc->sample_count ? sc->sample_count : 1; d->SampleDesc.Quality = sc->sample_quality;
    d->BufferUsage = 0x20; d->BufferCount = sc->buffer_count; d->Scaling = sc->scaling; d->SwapEffect = sc->swap_effect;
    d->AlphaMode = sc->alpha_mode; d->Flags = sc->flags;
    return S_OK;
}
static HRESULT sc_get_fs_desc(void *self, DXGI_SWAP_CHAIN_FULLSCREEN_DESC *d) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    if (!d) return E_INVALIDARG;
    d3d_zero(d, sizeof *d);
    d->RefreshRate.Numerator = 60; d->RefreshRate.Denominator = 1; d->Windowed = sc->windowed;
    return S_OK;
}
static HRESULT sc_get_hwnd(void *self, HWND *h) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    if (h) *h = sc->hwnd;
    return S_OK;
}
static HRESULT sc_resize(void *self, UINT count, UINT w, UINT h, UINT fmt, UINT flags) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    dxgi_swapchain_resize(sc, count, w, h, fmt, flags);
    return S_OK;
}
static HRESULT sc_resize_target(void *self, const DXGI_MODE_DESC *m) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    if (m && m->Width && m->Height) { sc->width = m->Width; sc->height = m->Height; }
    return S_OK;
}
static HRESULT sc_get_output(void *self, void **out) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    if (out) *out = 0;
    if (!sc->dev || !sc->dev->adapter) return DXGI_ERROR_INVALID_CALL;
    struct dxgi_output *o = output_create(sc->dev->adapter);
    if (!o) return E_OUTOFMEMORY;
    if (out) *out = &o->i_out;
    return S_OK;
}
static HRESULT sc_get_frame_stats(void *self, DXGI_FRAME_STATISTICS *s) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    if (s) { d3d_zero(s, sizeof *s); s->PresentCount = sc->present_count; }
    return S_OK;
}
static HRESULT sc_get_last_present(void *self, UINT *n) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    if (n) *n = sc->present_count;
    return S_OK;
}
static HRESULT sc_core_window(void *self, const struct guid *iid, void **out) { (void)self; (void)iid; if (out) *out = 0; return E_NOINTERFACE; }
static HRESULT sc_restrict_out(void *self, void **out) { (void)self; if (out) *out = 0; return S_OK; }
static HRESULT sc_set_bg(void *self, const FLOAT c[4]) { (void)self; (void)c; return S_OK; }
static HRESULT sc_get_bg(void *self, FLOAT c[4]) { (void)self; if (c) { c[0] = c[1] = c[2] = 0; c[3] = 0; } return S_OK; }
static HRESULT sc_set_rot(void *self, UINT rot) { (void)self; (void)rot; return S_OK; }
static HRESULT sc_get_rot(void *self, UINT *rot) { (void)self; if (rot) *rot = 0; return S_OK; }
static HRESULT sc_set_src(void *self, UINT w, UINT h) { (void)self; (void)w; (void)h; return S_OK; }
static HRESULT sc_get_src(void *self, UINT *w, UINT *h) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)((struct d3d_iface *)self)->core;
    if (w) *w = sc->width; if (h) *h = sc->height;
    return S_OK;
}
static HRESULT sc_set_lat(void *self, UINT n) { (void)self; (void)n; return S_OK; }
static HRESULT sc_get_lat(void *self, UINT *n) { (void)self; if (n) *n = 1; return S_OK; }
static HRESULT sc_lat_obj(void *self) { (void)self; return 0; }
static HRESULT sc_set_matrix(void *self, const void *m) { (void)self; (void)m; return S_OK; }
static HRESULT sc_get_matrix(void *self, void *m) { (void)self; if (m) d3d_zero(m, 32); return S_OK; }
static HRESULT sc_cur_index(void *self) { return (HRESULT)((struct dxgi_swapchain *)((struct d3d_iface *)self)->core)->current; }
static HRESULT sc_color_space(void *self, UINT fmt, UINT *sup) { (void)self; (void)fmt; if (sup) *sup = 0; return S_OK; }
static HRESULT sc_set_cs(void *self, UINT cs) { (void)self; (void)cs; return S_OK; }
static HRESULT sc_resize1(void *self, UINT count, UINT w, UINT h, UINT fmt, const void *cso, const UINT *indices) { (void)cso; (void)indices; return sc_resize(self, count, w, h, fmt, 0); }
static HRESULT sc_set_hdr(void *self, UINT meta, const void *data, UINT size) { (void)self; (void)meta; (void)data; (void)size; return E_NOTIMPL; }

static const void *const sc_vt[] = {
    (const void *)sc_qi, (const void *)fac_addref, (const void *)fac_release,
    (const void *)dxgi_set_priv, (const void *)dxgi_set_priv_if, (const void *)dxgi_get_priv, (const void *)sc_get_parent,
    (const void *)sc_get_device, (const void *)sc_present, (const void *)sc_get_buffer, (const void *)sc_set_fs, (const void *)sc_get_fs,
    (const void *)sc_get_desc, (const void *)sc_resize, (const void *)sc_resize_target, (const void *)sc_get_output, (const void *)sc_get_frame_stats, (const void *)sc_get_last_present,
    (const void *)sc_get_desc1, (const void *)sc_get_fs_desc, (const void *)sc_get_hwnd, (const void *)sc_core_window, (const void *)sc_present1,
    (const void *)fac_stereo_enabled, (const void *)sc_restrict_out, (const void *)sc_set_bg, (const void *)sc_get_bg, (const void *)sc_set_rot, (const void *)sc_get_rot,
    (const void *)sc_set_src, (const void *)sc_get_src, (const void *)sc_set_lat, (const void *)sc_get_lat, (const void *)sc_lat_obj, (const void *)sc_set_matrix, (const void *)sc_get_matrix,
    (const void *)sc_cur_index, (const void *)sc_color_space, (const void *)sc_set_cs, (const void *)sc_resize1, (const void *)sc_set_hdr
};

static void sc_free_buffers(struct dxgi_swapchain *sc) {
    if (sc->buffers) {
        for (UINT i = 0; i < sc->buffer_count; i++) if (sc->buffers[i]) com_release(&sc->buffers[i]->i_tex);
        d3d_free(sc->buffers);
        sc->buffers = 0;
    }
    if (sc->pixels) { d3d_free(sc->pixels); sc->pixels = 0; }
}
static void sc_alloc_buffers(struct dxgi_swapchain *sc) {
    sc->row_pitch = sc->width * format_bpp(sc->format);
    SIZE_T total = (SIZE_T)sc->row_pitch * sc->height * sc->buffer_count;
    sc->pixels = (BYTE *)d3d_alloc(total ? total : 16);
    if (sc->pixels) d3d_zero(sc->pixels, total ? total : 16);
    sc->buffers = (struct d3d_texture **)d3d_alloc(sizeof(struct d3d_texture *) * sc->buffer_count);
    for (UINT i = 0; i < sc->buffer_count; i++) {
        sc->buffers[i] = d3d_texture_wrap(sc->dev, sc->pixels + (SIZE_T)i * sc->row_pitch * sc->height, sc->width, sc->height, sc->format, sc->row_pitch, sc, (int)i);
    }
}
static void sc_destroy(struct d3d_core *c) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)c;
    sc_free_buffers(sc);
    if (sc->dev) com_release(&sc->dev->i_dev);
    d3d_free(sc);
}
static struct dxgi_swapchain *swapchain_create(struct d3d_device *dev, HWND hwnd, UINT width, UINT height, UINT format, UINT buffer_count,
                                               BOOL windowed, UINT swap_effect, UINT flags, UINT scaling, UINT alpha_mode, UINT sample_count, UINT sample_quality) {
    struct dxgi_swapchain *sc = (struct dxgi_swapchain *)d3d_alloc(sizeof *sc);
    if (!sc) return 0;
    d3d_zero(sc, sizeof *sc);
    sc->core.refs = 1; sc->core.kind = OBJ_SWAPCHAIN; sc->core.destroy = sc_destroy; sc->core.dev = dev;
    sc->i_sc.vt = sc_vt; sc->i_sc.core = &sc->core;
    sc->dev = dev; if (dev) com_addref(&dev->i_dev);
    sc->hwnd = hwnd; sc->width = width; sc->height = height; sc->format = format; sc->buffer_count = buffer_count;
    sc->windowed = windowed; sc->swap_effect = swap_effect; sc->flags = flags; sc->scaling = scaling; sc->alpha_mode = alpha_mode;
    sc->sample_count = sample_count ? sample_count : 1; sc->sample_quality = sample_quality;
    sc_alloc_buffers(sc);
    return sc;
}
void dxgi_swapchain_resize(struct dxgi_swapchain *sc, UINT count, UINT width, UINT height, UINT format, UINT flags) {
    sc_free_buffers(sc);
    if (count) sc->buffer_count = count;
    if (width) sc->width = width;
    if (height) sc->height = height;
    if (format) sc->format = format;
    sc->flags = flags;
    sc->current = 0;
    sc_alloc_buffers(sc);
}

// ---- IDXGIDevice (lives inside the device) ------------------------------------------------------------------------------

static HRESULT dxdev_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IDXGIDevice) || guid_eq(iid, &IID_IDXGIDevice1) || guid_eq(iid, &IID_IDXGIDevice2) ||
        guid_eq(iid, &IID_IDXGIDevice3) || guid_eq(iid, &IID_IDXGIDevice4)) {
        *out = &d->i_dxgi; com_addref(*out); return S_OK;
    }
    return E_NOINTERFACE;
}
static HRESULT dxdev_get_parent(void *self, const struct guid *iid, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    if (!d->adapter) { if (out) *out = 0; return E_NOINTERFACE; }
    return ad_qi(&d->adapter->i_ad, iid, out);
}
static HRESULT dxdev_get_adapter(void *self, void **out) {
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    if (!out) return E_INVALIDARG;
    if (!d->adapter) { *out = 0; return E_FAIL; }
    *out = &d->adapter->i_ad; com_addref(*out); return S_OK;
}
static HRESULT dxdev_create_surface(void *self, const DXGI_SURFACE_DESC *desc, UINT count, UINT usage, void **out) {
    (void)usage;
    struct d3d_device *d = (struct d3d_device *)((struct d3d_iface *)self)->core;
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (!desc || count < 1) return E_INVALIDARG;
    D3D11_TEXTURE2D_DESC td;
    d3d_zero(&td, sizeof td);
    td.Width = desc->Width; td.Height = desc->Height; td.MipLevels = 1; td.ArraySize = count; td.Format = desc->Format;
    td.SampleDesc = desc->SampleDesc; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    struct d3d_texture *t = 0;
    HRESULT hr = d3d11_create_texture2d(d, &td, 0, &t);
    if (hr != S_OK) return hr;
    *out = &t->i_surf;
    return S_OK;
}
static HRESULT dxdev_residency(void *self, void **res, UINT n, UINT *status) { (void)self; (void)res; if (status) for (UINT i = 0; i < n; i++) status[i] = 1; return S_OK; }
static HRESULT dxdev_set_prio(void *self, INT p) { (void)self; (void)p; return S_OK; }
static HRESULT dxdev_get_prio(void *self, INT *p) { (void)self; if (p) *p = 0; return S_OK; }
static HRESULT dxdev_set_lat(void *self, UINT n) { (void)self; (void)n; return S_OK; }
static HRESULT dxdev_get_lat(void *self, UINT *n) { (void)self; if (n) *n = 1; return S_OK; }
static HRESULT dxdev_offer(void *self, void **res, UINT n, UINT prio, UINT flags) { (void)self; (void)res; (void)n; (void)prio; (void)flags; return S_OK; }
static HRESULT dxdev_reclaim(void *self, void **res, UINT n, BOOL *discarded) { (void)self; (void)res; if (discarded) for (UINT i = 0; i < n; i++) discarded[i] = FALSE; return S_OK; }
static HRESULT dxdev_enqueue(void *self, HANDLE ev) { (void)self; (void)ev; return S_OK; }
static HRESULT dxdev_trim(void *self) { (void)self; return S_OK; }

const void *const dxdev_vt[] = {
    (const void *)dxdev_qi, (const void *)fac_addref, (const void *)fac_release,
    (const void *)dxgi_set_priv, (const void *)dxgi_set_priv_if, (const void *)dxgi_get_priv, (const void *)dxdev_get_parent,
    (const void *)dxdev_get_adapter, (const void *)dxdev_create_surface, (const void *)dxdev_residency, (const void *)dxdev_set_prio, (const void *)dxdev_get_prio,
    (const void *)dxdev_set_lat, (const void *)dxdev_get_lat, (const void *)dxdev_offer, (const void *)dxdev_reclaim, (const void *)dxdev_enqueue, (const void *)dxdev_trim,
    (const void *)dxdev_offer, (const void *)dxdev_reclaim
};

// ---- IDXGISurface (lives inside a texture) ------------------------------------------------------------------------------

static HRESULT surf_qi(void *self, const struct guid *iid, void **out);
static HRESULT surf_get_parent(void *self, const struct guid *iid, void **out) {
    struct d3d_texture *t = (struct d3d_texture *)((struct d3d_iface *)self)->core;
    (void)t;
    if (out) *out = 0;
    (void)iid;
    return E_NOINTERFACE;
}
static HRESULT surf_get_device(void *self, const struct guid *iid, void **out) {
    struct d3d_texture *t = (struct d3d_texture *)((struct d3d_iface *)self)->core;
    if (!t->core.dev) { if (out) *out = 0; return E_FAIL; }
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_ID3D11Device)) { *out = &t->core.dev->i_dev; com_addref(*out); return S_OK; }
    if (guid_eq(iid, &IID_ID3D11Device1)) { *out = &t->core.dev->i_dev; com_addref(*out); return S_OK; }
    if (out) *out = 0;
    return E_NOINTERFACE;
}
static HRESULT surf_get_desc(void *self, DXGI_SURFACE_DESC *d) {
    struct d3d_texture *t = (struct d3d_texture *)((struct d3d_iface *)self)->core;
    if (!d) return E_INVALIDARG;
    d->Width = t->desc.Width; d->Height = t->desc.Height; d->Format = t->desc.Format; d->SampleDesc = t->desc.SampleDesc;
    return S_OK;
}
static HRESULT surf_map(void *self, DXGI_MAPPED_RECT *r, UINT flags) {
    (void)flags;
    struct d3d_texture *t = (struct d3d_texture *)((struct d3d_iface *)self)->core;
    if (!r) return E_INVALIDARG;
    r->Pitch = (INT)t->row_pitch;
    r->pBits = t->data;
    return S_OK;
}
static HRESULT surf_unmap(void *self) { (void)self; return S_OK; }
static HRESULT surf_getdc(void *self, BOOL discard, HDC *dc) { (void)self; (void)discard; if (dc) *dc = 0; return E_NOTIMPL; }
static HRESULT surf_releasedc(void *self, HDC dc, const void *dirty) { (void)self; (void)dc; (void)dirty; return E_NOTIMPL; }
static HRESULT surf_get_resource(void *self, const struct guid *iid, void **out) {
    struct d3d_texture *t = (struct d3d_texture *)((struct d3d_iface *)self)->core;
    if (out) *out = 0;
    if (guid_eq(iid, &IID_ID3D11Texture2D) || guid_eq(iid, &IID_ID3D11Texture2D1) || guid_eq(iid, &IID_ID3D11Resource) || guid_eq(iid, &IID_IUnknown_)) {
        if (out) *out = &t->i_tex;
        com_addref(&t->i_tex);
        return S_OK;
    }
    return E_NOINTERFACE;
}

const void *const surf_vt[] = {
    (const void *)surf_qi, (const void *)fac_addref, (const void *)fac_release,
    (const void *)dxgi_set_priv, (const void *)dxgi_set_priv_if, (const void *)dxgi_get_priv, (const void *)surf_get_parent,
    (const void *)surf_get_device, (const void *)surf_get_desc, (const void *)surf_map, (const void *)surf_unmap, (const void *)surf_getdc, (const void *)surf_releasedc, (const void *)surf_get_resource
};
static HRESULT surf_qi(void *self, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IDXGIObject) || guid_eq(iid, &IID_IDXGISurface) || guid_eq(iid, &IID_IDXGISurface1) ||
        guid_eq(iid, &IID_IDXGISurface2) || guid_eq(iid, &IID_IDXGIResource) || guid_eq(iid, &IID_IDXGIResource1)) {
        *out = self; com_addref(self); return S_OK;
    }
    return E_NOINTERFACE;
}

// ---- exported helpers for dxgi.dll --------------------------------------------------------------------------------------

EXPORT HRESULT __d3d11_CreateDXGIFactory2(UINT flags, const struct guid *iid, void **out);
EXPORT HRESULT __d3d11_CreateDXGIFactory(const struct guid *iid, void **out) { return __d3d11_CreateDXGIFactory2(0, iid, out); }
EXPORT HRESULT __d3d11_CreateDXGIFactory2(UINT flags, const struct guid *iid, void **out) {
    if (!out) return E_INVALIDARG;
    *out = 0;
    struct dxgi_factory *f = dxgi_factory_create(flags);
    if (!f) return E_OUTOFMEMORY;
    HRESULT hr = fac_qi(&f->i_fac, iid, out);
    com_release(&f->i_fac);
    return hr;
}
EXPORT HRESULT __d3d11_DXGIGetDebugInterface1(UINT flags, const struct guid *iid, void **out) {
    (void)flags; (void)iid;
    if (out) *out = 0;
    return E_NOINTERFACE;
}
