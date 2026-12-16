// dxgi.dll: the thin public DXGI entry points, forwarding into d3d11.dll's implementation.
#include "../winbase.h"

typedef int HRESULT;
extern HRESULT __d3d11_CreateDXGIFactory(const void *iid, void **out);
extern HRESULT __d3d11_CreateDXGIFactory2(UINT flags, const void *iid, void **out);
extern HRESULT __d3d11_DXGIGetDebugInterface1(UINT flags, const void *iid, void **out);

EXPORT HRESULT CreateDXGIFactory(const void *iid, void **out) { return __d3d11_CreateDXGIFactory(iid, out); }
EXPORT HRESULT CreateDXGIFactory1(const void *iid, void **out) { return __d3d11_CreateDXGIFactory(iid, out); }
EXPORT HRESULT CreateDXGIFactory2(UINT flags, const void *iid, void **out) { return __d3d11_CreateDXGIFactory2(flags, iid, out); }
EXPORT HRESULT DXGIGetDebugInterface1(UINT flags, const void *iid, void **out) { return __d3d11_DXGIGetDebugInterface1(flags, iid, out); }

BOOL DllMain(HMODULE m, DWORD reason, LPVOID res) { (void)m; (void)reason; (void)res; return TRUE; }
