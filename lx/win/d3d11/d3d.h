// Shared definitions of our d3d11.dll: COM plumbing, DXGI/D3D11 types, and the internal objects.
#ifndef D3D_D3D_H
#define D3D_D3D_H
#include "../winbase.h"
#include "iids.h"
#include "formats.h"

typedef unsigned int UINT;
typedef float FLOAT;
typedef int HRESULT;
typedef unsigned short UINT16;
typedef unsigned char UINT8;
typedef struct { LONG left, top, right, bottom; } D3D11_RECT;

#define S_OK ((HRESULT)0)
#define S_FALSE ((HRESULT)1)
#define E_FAIL ((HRESULT)0x80004005)
#define E_NOINTERFACE ((HRESULT)0x80004002)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define E_OUTOFMEMORY ((HRESULT)0x8007000E)
#define E_NOTIMPL ((HRESULT)0x80004001)
#define DXGI_ERROR_INVALID_CALL ((HRESULT)0x887A0001)
#define DXGI_ERROR_NOT_FOUND ((HRESULT)0x887A0002)
#define DXGI_ERROR_UNSUPPORTED ((HRESULT)0x887A0004)
#define DXGI_ERROR_DEVICE_REMOVED ((HRESULT)0x887A0005)
#define DXGI_ERROR_ALREADY_EXISTS ((HRESULT)0x887A0004)

// ---- COM plumbing -------------------------------------------------------------------------------------------------------

struct d3d_core;
struct d3d_iface { const void *vt; struct d3d_core *core; };
struct d3d_core {
    volatile int refs;
    int kind;
    void (*destroy)(struct d3d_core *);
    struct d3d_device *dev;                 // owning device (0 for factory/adapter)
};

struct guid;
static inline int guid_eq(const struct guid *a, const struct guid *b) {
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    for (int i = 0; i < 16; i++) if (x[i] != y[i]) return 0;
    return 1;
}
static const struct guid IID_IUnknown_ = { 0x00000000u, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };

void d3d_log(const char *s);
void d3d_logf(const char *fmt, ...);
void *d3d_alloc(SIZE_T n);
void d3d_free(void *p);
void d3d_zero(void *p, SIZE_T n);
void d3d_copy(void *d, const void *s, SIZE_T n);
SIZE_T d3d_strlen(const char *s);

LONG com_addref(void *self);
LONG com_release(void *self);
LONG com_qi_unknown(void *self, const struct guid *iid, void **out);

// ---- DXGI types ---------------------------------------------------------------------------------------------------------

typedef struct { UINT Numerator, Denominator; } DXGI_RATIONAL;
typedef struct { UINT Count, Quality; } DXGI_SAMPLE_DESC;
typedef struct { UINT Width, Height; DXGI_RATIONAL RefreshRate; UINT Format; UINT ScanlineOrdering, Scaling; } DXGI_MODE_DESC;
typedef struct { DXGI_MODE_DESC BufferDesc; DXGI_SAMPLE_DESC SampleDesc; UINT BufferUsage; UINT BufferCount; HWND OutputWindow; BOOL Windowed; UINT SwapEffect; UINT Flags; } DXGI_SWAP_CHAIN_DESC;
typedef struct { UINT Width, Height; UINT Format; BOOL Stereo; DXGI_SAMPLE_DESC SampleDesc; UINT BufferUsage; UINT BufferCount; UINT Scaling; UINT SwapEffect; UINT AlphaMode; UINT Flags; } DXGI_SWAP_CHAIN_DESC1;
typedef struct { DXGI_RATIONAL RefreshRate; UINT ScanlineOrdering, Scaling; BOOL Windowed; } DXGI_SWAP_CHAIN_FULLSCREEN_DESC;
typedef struct { UINT DirtyRectsCount; void *pDirtyRects; void *pScrollRect; void *pScrollOffset; } DXGI_PRESENT_PARAMETERS;
typedef struct { DWORD LowPart; LONG HighPart; } LUID_;
typedef struct { WCHAR Description[128]; UINT VendorId, DeviceId, SubSysId, Revision; SIZE_T DedicatedVideoMemory, DedicatedSystemMemory, SharedSystemMemory; LUID_ AdapterLuid; } DXGI_ADAPTER_DESC;
typedef struct { WCHAR Description[128]; UINT VendorId, DeviceId, SubSysId, Revision; SIZE_T DedicatedVideoMemory, DedicatedSystemMemory, SharedSystemMemory; LUID_ AdapterLuid; UINT Flags; } DXGI_ADAPTER_DESC1;
typedef struct { WCHAR Description[128]; UINT VendorId, DeviceId, SubSysId, Revision; SIZE_T DedicatedVideoMemory, DedicatedSystemMemory, SharedSystemMemory; LUID_ AdapterLuid; UINT Flags; UINT GraphicsPreemptionGranularity, ComputePreemptionGranularity; } DXGI_ADAPTER_DESC2;
typedef struct { WCHAR DeviceName[32]; LONG left, top, right, bottom; BOOL AttachedToDesktop; UINT Rotation; void *Monitor; } DXGI_OUTPUT_DESC;
typedef struct { UINT Width, Height, Format; DXGI_SAMPLE_DESC SampleDesc; } DXGI_SURFACE_DESC;
typedef struct { INT Pitch; BYTE *pBits; } DXGI_MAPPED_RECT;
typedef struct { UINT PresentCount, PresentRefreshCount, SyncRefreshCount; LARGE_INTEGER SyncQPCTime, SyncGPUTime; } DXGI_FRAME_STATISTICS;

// ---- D3D11 types --------------------------------------------------------------------------------------------------------

typedef struct { UINT ByteWidth; UINT Usage, BindFlags, CPUAccessFlags, MiscFlags, StructureByteStride; } D3D11_BUFFER_DESC;
typedef struct { UINT Width, Height, MipLevels, ArraySize; UINT Format; DXGI_SAMPLE_DESC SampleDesc; UINT Usage, BindFlags, CPUAccessFlags, MiscFlags; } D3D11_TEXTURE2D_DESC;
typedef struct { const void *pSysMem; UINT SysMemPitch, SysMemSlicePitch; } D3D11_SUBRESOURCE_DATA;
typedef struct { void *pData; UINT RowPitch, DepthPitch; } D3D11_MAPPED_SUBRESOURCE;
typedef struct { UINT Width, MipLevels, ArraySize; UINT Format; UINT Usage, BindFlags, CPUAccessFlags, MiscFlags; } D3D11_TEXTURE1D_DESC;
typedef struct { UINT Width, Height, Depth, MipLevels; UINT Format; UINT Usage, BindFlags, CPUAccessFlags, MiscFlags; } D3D11_TEXTURE3D_DESC;
typedef struct { UINT Format; UINT ViewDimension; union { UINT u[4]; struct { UINT FirstElement, NumElements; } buf; struct { UINT MostDetailedMip, MipLevels; } tex; struct { UINT MostDetailedMip, MipLevels, FirstArraySlice, ArraySize; } texarr; struct { UINT FirstElement, NumElements, FirstElement2, NumElements2; } bufe; }; } D3D11_SHADER_RESOURCE_VIEW_DESC;
typedef struct { UINT Format; UINT ViewDimension; union { UINT u[3]; struct { UINT FirstElement, NumElements; } buf; struct { UINT MipSlice; } tex; struct { UINT MipSlice, FirstArraySlice, ArraySize; } texarr; }; } D3D11_RENDER_TARGET_VIEW_DESC;
typedef struct { UINT Format; UINT ViewDimension; UINT Flags; union { UINT u[3]; struct { UINT MipSlice; } tex; struct { UINT MipSlice, FirstArraySlice, ArraySize; } texarr; }; } D3D11_DEPTH_STENCIL_VIEW_DESC;
typedef struct { UINT Format; UINT ViewDimension; union { UINT u[3]; struct { UINT FirstElement, NumElements; } buf; struct { UINT MipSlice; } tex; struct { UINT MipSlice, FirstArraySlice, ArraySize; } texarr; }; } D3D11_UNORDERED_ACCESS_VIEW_DESC;
typedef struct { UINT Filter, AddressU, AddressV, AddressW; FLOAT MipLODBias; UINT MaxAnisotropy; UINT ComparisonFunc; FLOAT BorderColor[4]; FLOAT MinLOD, MaxLOD; } D3D11_SAMPLER_DESC;
typedef struct { UINT FillMode, CullMode; BOOL FrontCounterClockwise; INT DepthBias; FLOAT DepthBiasClamp, SlopeScaledDepthBias; BOOL DepthClipEnable, ScissorEnable, MultisampleEnable, AntialiasedLineEnable; } D3D11_RASTERIZER_DESC;
typedef struct { BOOL BlendEnable; UINT SrcBlend, DestBlend, BlendOp, SrcBlendAlpha, DestBlendAlpha, BlendOpAlpha; UINT8 RenderTargetWriteMask; } D3D11_RENDER_TARGET_BLEND_DESC;
typedef struct { BOOL AlphaToCoverageEnable, IndependentBlendEnable; D3D11_RENDER_TARGET_BLEND_DESC RenderTarget[8]; } D3D11_BLEND_DESC;
typedef struct { UINT StencilFailOp, StencilDepthFailOp, StencilPassOp, StencilFunc; } D3D11_DEPTH_STENCILOP_DESC;
typedef struct { BOOL DepthEnable; UINT DepthWriteMask, DepthFunc; BOOL StencilEnable; UINT8 StencilReadMask, StencilWriteMask; D3D11_DEPTH_STENCILOP_DESC FrontFace, BackFace; } D3D11_DEPTH_STENCIL_DESC;
typedef struct { LPCSTR SemanticName; UINT SemanticIndex, Format, InputSlot, AlignedByteOffset, InputSlotClass, InstanceDataStepRate; } D3D11_INPUT_ELEMENT_DESC;
typedef struct { FLOAT TopLeftX, TopLeftY, Width, Height, MinDepth, MaxDepth; } D3D11_VIEWPORT;
typedef struct { UINT left, top, front, right, bottom, back; } D3D11_BOX;
typedef struct { UINT InFormat; UINT OutFormatSupport; } D3D11_FEATURE_DATA_FORMAT_SUPPORT;
typedef struct { BOOL DriverConcurrentCreates, DriverCommandLists; } D3D11_FEATURE_DATA_THREADING;
typedef struct { UINT Query, MiscFlags; } D3D11_QUERY_DESC;
typedef struct { UINT64 Frequency; BOOL Disjoint; } D3D11_QUERY_DATA_TIMESTAMP_DISJOINT;
typedef struct { UINT64 First; UINT64 Second; } D3D11_QUERY_DATA_PIPELINE_STATISTICS;
typedef struct { UINT64 VertexCount; } D3D11_QUERY_DATA_SO_STATISTICS;
typedef struct { UINT64 NumPrimitivesWritten; UINT64 PrimitivesStorageNeeded; } D3D11_QUERY_DATA_SO_STATISTICS2;

#define D3D11_SDK_VERSION 7
#define D3D_FEATURE_LEVEL_9_1 0x9100
#define D3D_FEATURE_LEVEL_9_2 0x9200
#define D3D_FEATURE_LEVEL_9_3 0x9300
#define D3D_FEATURE_LEVEL_10_0 0xa000
#define D3D_FEATURE_LEVEL_10_1 0xa100
#define D3D_FEATURE_LEVEL_11_0 0xb000
#define D3D_FEATURE_LEVEL_11_1 0xb100

#define D3D11_USAGE_DEFAULT 0
#define D3D11_USAGE_IMMUTABLE 1
#define D3D11_USAGE_DYNAMIC 2
#define D3D11_USAGE_STAGING 3
#define D3D11_CPU_ACCESS_WRITE 0x10000
#define D3D11_CPU_ACCESS_READ 0x20000
#define D3D11_BIND_VERTEX_BUFFER 1
#define D3D11_BIND_INDEX_BUFFER 2
#define D3D11_BIND_CONSTANT_BUFFER 4
#define D3D11_BIND_SHADER_RESOURCE 8
#define D3D11_BIND_STREAM_OUTPUT 0x10
#define D3D11_BIND_RENDER_TARGET 0x20
#define D3D11_BIND_DEPTH_STENCIL 0x40
#define D3D11_BIND_UNORDERED_ACCESS 0x80
#define D3D11_RESOURCE_MISC_GENERATE_MIPS 1
#define D3D11_RESOURCE_MISC_SHARED 2
#define D3D11_RESOURCE_MISC_TEXTURECUBE 4
#define D3D11_RESOURCE_MISC_BUFFER_STRUCTURED 0x40
#define D3D11_RESOURCE_MISC_SHARED_NTHANDLE 0x800
#define D3D11_RESOURCE_MISC_TILE_POOL 0x20000

#define D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED 0
#define D3D11_PRIMITIVE_TOPOLOGY_POINTLIST 1
#define D3D11_PRIMITIVE_TOPOLOGY_LINELIST 2
#define D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP 3
#define D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST 4
#define D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP 5
#define D3D11_PRIMITIVE_TOPOLOGY_LINELIST_ADJ 10
#define D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ 11
#define D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ 12
#define D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ 13

#define D3D11_FILL_WIREFRAME 2
#define D3D11_FILL_SOLID 3
#define D3D11_CULL_NONE 1
#define D3D11_CULL_FRONT 2
#define D3D11_CULL_BACK 3
#define D3D11_COMPARISON_NEVER 1
#define D3D11_COMPARISON_LESS 2
#define D3D11_COMPARISON_EQUAL 3
#define D3D11_COMPARISON_LESS_EQUAL 4
#define D3D11_COMPARISON_GREATER 5
#define D3D11_COMPARISON_NOT_EQUAL 6
#define D3D11_COMPARISON_GREATER_EQUAL 7
#define D3D11_COMPARISON_ALWAYS 8
#define D3D11_DEPTH_WRITE_MASK_ZERO 0
#define D3D11_DEPTH_WRITE_MASK_ALL 1
#define D3D11_STENCIL_OP_KEEP 1
#define D3D11_STENCIL_OP_ZERO 2
#define D3D11_STENCIL_OP_REPLACE 3
#define D3D11_STENCIL_OP_INCR_SAT 4
#define D3D11_STENCIL_OP_DECR_SAT 5
#define D3D11_STENCIL_OP_INVERT 6
#define D3D11_STENCIL_OP_INCR 7
#define D3D11_STENCIL_OP_DECR 8
#define D3D11_BLEND_ZERO 1
#define D3D11_BLEND_ONE 2
#define D3D11_BLEND_SRC_COLOR 3
#define D3D11_BLEND_INV_SRC_COLOR 4
#define D3D11_BLEND_SRC_ALPHA 5
#define D3D11_BLEND_INV_SRC_ALPHA 6
#define D3D11_BLEND_DEST_ALPHA 7
#define D3D11_BLEND_INV_DEST_ALPHA 8
#define D3D11_BLEND_DEST_COLOR 9
#define D3D11_BLEND_INV_DEST_COLOR 10
#define D3D11_BLEND_SRC_ALPHA_SAT 11
#define D3D11_BLEND_BLEND_FACTOR 14
#define D3D11_BLEND_INV_BLEND_FACTOR 15
#define D3D11_BLEND_SRC1_COLOR 16
#define D3D11_BLEND_INV_SRC1_COLOR 17
#define D3D11_BLEND_SRC1_ALPHA 18
#define D3D11_BLEND_INV_SRC1_ALPHA 19
#define D3D11_BLEND_OP_ADD 1
#define D3D11_BLEND_OP_SUBTRACT 2
#define D3D11_BLEND_OP_REV_SUBTRACT 3
#define D3D11_BLEND_OP_MIN 4
#define D3D11_BLEND_OP_MAX 5
#define D3D11_COLOR_WRITE_ENABLE_RED 1
#define D3D11_COLOR_WRITE_ENABLE_GREEN 2
#define D3D11_COLOR_WRITE_ENABLE_BLUE 4
#define D3D11_COLOR_WRITE_ENABLE_ALPHA 8
#define D3D11_COLOR_WRITE_ENABLE_ALL 15
#define D3D11_FILTER_MIN_MAG_MIP_POINT 0
#define D3D11_FILTER_MIN_MAG_POINT_MIP_LINEAR 1
#define D3D11_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT 4
#define D3D11_FILTER_MIN_POINT_MAG_MIP_LINEAR 5
#define D3D11_FILTER_MIN_LINEAR_MAG_MIP_POINT 0x10
#define D3D11_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR 0x11
#define D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT 0x14
#define D3D11_FILTER_MIN_MAG_MIP_LINEAR 0x15
#define D3D11_FILTER_ANISOTROPIC 0x55
#define D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT 0x80
#define D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR 0x95
#define D3D11_FILTER_COMPARISON_ANISOTROPIC 0xd5
#define D3D11_TEXTURE_ADDRESS_WRAP 1
#define D3D11_TEXTURE_ADDRESS_MIRROR 2
#define D3D11_TEXTURE_ADDRESS_CLAMP 3
#define D3D11_TEXTURE_ADDRESS_BORDER 4
#define D3D11_TEXTURE_ADDRESS_MIRROR_ONCE 5
#define D3D11_INPUT_PER_VERTEX_DATA 0
#define D3D11_INPUT_PER_INSTANCE_DATA 1
#define D3D11_SRV_DIMENSION_UNKNOWN 0
#define D3D11_SRV_DIMENSION_BUFFER 1
#define D3D11_SRV_DIMENSION_TEXTURE1D 2
#define D3D11_SRV_DIMENSION_TEXTURE1DARRAY 3
#define D3D11_SRV_DIMENSION_TEXTURE2D 4
#define D3D11_SRV_DIMENSION_TEXTURE2DARRAY 5
#define D3D11_SRV_DIMENSION_TEXTURE2DMS 6
#define D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY 7
#define D3D11_SRV_DIMENSION_TEXTURE3D 8
#define D3D11_SRV_DIMENSION_TEXTURECUBE 9
#define D3D11_RTV_DIMENSION_UNKNOWN 0
#define D3D11_RTV_DIMENSION_BUFFER 1
#define D3D11_RTV_DIMENSION_TEXTURE1D 2
#define D3D11_RTV_DIMENSION_TEXTURE1DARRAY 3
#define D3D11_RTV_DIMENSION_TEXTURE2D 4
#define D3D11_RTV_DIMENSION_TEXTURE2DARRAY 5
#define D3D11_RTV_DIMENSION_TEXTURE2DMS 6
#define D3D11_RTV_DIMENSION_TEXTURE2DMSARRAY 7
#define D3D11_RTV_DIMENSION_TEXTURE3D 8
#define D3D11_DSV_DIMENSION_UNKNOWN 0
#define D3D11_DSV_DIMENSION_TEXTURE1D 2
#define D3D11_DSV_DIMENSION_TEXTURE1DARRAY 3
#define D3D11_DSV_DIMENSION_TEXTURE2D 4
#define D3D11_DSV_DIMENSION_TEXTURE2DARRAY 5
#define D3D11_DSV_DIMENSION_TEXTURE2DMS 6
#define D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY 7
#define D3D11_UAV_DIMENSION_UNKNOWN 0
#define D3D11_UAV_DIMENSION_BUFFER 1
#define D3D11_UAV_DIMENSION_TEXTURE1D 2
#define D3D11_UAV_DIMENSION_TEXTURE2D 4
#define D3D11_UAV_DIMENSION_TEXTURE3D 8
#define D3D11_QUERY_EVENT 0
#define D3D11_QUERY_OCCLUSION 1
#define D3D11_QUERY_TIMESTAMP 2
#define D3D11_QUERY_TIMESTAMP_DISJOINT 3
#define D3D11_QUERY_PIPELINE_STATISTICS 4
#define D3D11_QUERY_OCCLUSION_PREDICATE 5
#define D3D11_QUERY_SO_STATISTICS 6
#define D3D11_QUERY_SO_OVERFLOW_PREDICATE 7
#define D3D11_QUERY_SO_STATISTICS_STREAM0 8
#define D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM0 9
#define D3D11_FEATURE_THREADING 0
#define D3D11_FEATURE_DOUBLES 1
#define D3D11_FEATURE_FORMAT_SUPPORT 2
#define D3D11_FEATURE_MULTISAMPLE_QUALITY_LEVELS 3
#define D3D11_FEATURE_FORMAT_SUPPORT2 4
#define D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS 5
#define D3D11_FEATURE_D3D11_OPTIONS 6
#define D3D11_FEATURE_ARCHITECTURE_INFO 7
#define D3D11_FEATURE_D3D9_OPTIONS 8
#define D3D11_FEATURE_SHADER_MIN_PRECISION_SUPPORT 9
#define D3D11_FEATURE_D3D9_SHADOW_SUPPORT 10
#define D3D11_FEATURE_D3D11_OPTIONS1 11
#define D3D11_FEATURE_D3D9_SIMPLE_INSTANCING_SUPPORT 12
#define D3D11_FEATURE_MARKER_SUPPORT 13
#define D3D11_FEATURE_D3D9_OPTIONS1 14
#define D3D11_FEATURE_D3D11_OPTIONS2 15
#define D3D11_FEATURE_D3D11_OPTIONS3 16
#define D3D11_FEATURE_ARCHITECTURE_INFO 7
#define D3D11_FORMAT_SUPPORT_BUFFER 1
#define D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER 2
#define D3D11_FORMAT_SUPPORT_IA_INDEX_BUFFER 4
#define D3D11_FORMAT_SUPPORT_SO_BUFFER 8
#define D3D11_FORMAT_SUPPORT_TEXTURE1D 0x10
#define D3D11_FORMAT_SUPPORT_TEXTURE2D 0x20
#define D3D11_FORMAT_SUPPORT_TEXTURE3D 0x40
#define D3D11_FORMAT_SUPPORT_TEXTURECUBE 0x80
#define D3D11_FORMAT_SUPPORT_SHADER_LOAD 0x100
#define D3D11_FORMAT_SUPPORT_SHADER_SAMPLE 0x200
#define D3D11_FORMAT_SUPPORT_SHADER_SAMPLE_COMPARISON 0x400
#define D3D11_FORMAT_SUPPORT_SHADER_SAMPLE_MONO_TEXT 0x800
#define D3D11_FORMAT_SUPPORT_MIP 0x1000
#define D3D11_FORMAT_SUPPORT_MIP_AUTOGEN 0x2000
#define D3D11_FORMAT_SUPPORT_RENDER_TARGET 0x4000
#define D3D11_FORMAT_SUPPORT_BLENDABLE 0x8000
#define D3D11_FORMAT_SUPPORT_DEPTH_STENCIL 0x10000
#define D3D11_FORMAT_SUPPORT_CPU_LOCKABLE 0x20000
#define D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE 0x40000
#define D3D11_FORMAT_SUPPORT_DISPLAY 0x80000
#define D3D11_FORMAT_SUPPORT_CAST_WITHIN_BIT_LAYOUT 0x100000
#define D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET 0x200000
#define D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD 0x400000
#define D3D11_FORMAT_SUPPORT_SHADER_GATHER 0x800000
#define D3D11_FORMAT_SUPPORT_BACK_BUFFER_CAST 0x1000000
#define D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW 0x2000000
#define D3D11_FORMAT_SUPPORT_SHADER_GATHER_COMPARISON 0x4000000

// ---- internal objects ---------------------------------------------------------------------------------------------------

enum { OBJ_DEVICE, OBJ_CONTEXT, OBJ_TEXTURE, OBJ_BUFFER, OBJ_SRV, OBJ_RTV, OBJ_DSV, OBJ_UAV, OBJ_VS, OBJ_PS, OBJ_GS, OBJ_HS, OBJ_DS, OBJ_CS,
       OBJ_INPUT_LAYOUT, OBJ_SAMPLER, OBJ_RASTERIZER, OBJ_BLEND, OBJ_DSS, OBJ_QUERY, OBJ_CLASSLINKAGE, OBJ_FACTORY, OBJ_ADAPTER, OBJ_OUTPUT, OBJ_SWAPCHAIN };

struct d3d_device {
    struct d3d_core core;
    struct d3d_iface i_dev;                 // ID3D11Device
    struct d3d_iface i_dxgi;                // IDXGIDevice
    struct d3d_context *ctx;
    UINT feature_level;
    UINT flags;
    struct dxgi_adapter *adapter;
    struct dxgi_factory *factory;
};

struct d3d_texture {
    struct d3d_core core;
    struct d3d_iface i_tex;                 // ID3D11Texture2D
    struct d3d_iface i_surf;                // IDXGISurface2
    D3D11_TEXTURE2D_DESC desc;
    BYTE *data;                             // mip 0, slice 0 (all mips/slices in a contiguous block below)
    BYTE *pixels;                           // base of the allocation (0 when it wraps a swapchain buffer)
    int owns;                               // 1: free pixels on destroy
    UINT row_pitch;                         // bytes per row of mip 0
    UINT slice_pitch;                       // bytes per array slice
    struct dxgi_swapchain *sc;              // swapchain buffer owner
    int sc_index;
};

struct d3d_buffer {
    struct d3d_core core;
    struct d3d_iface i_buf;                 // ID3D11Buffer
    D3D11_BUFFER_DESC desc;
    BYTE *data;
    int mapped;
};

struct d3d_view {
    struct d3d_core core;
    struct d3d_iface i_view;
    int kind;                               // OBJ_SRV / OBJ_RTV / OBJ_DSV / OBJ_UAV
    struct d3d_texture *tex;
    struct d3d_buffer *buf;
    union { D3D11_SHADER_RESOURCE_VIEW_DESC srv; D3D11_RENDER_TARGET_VIEW_DESC rtv; D3D11_DEPTH_STENCIL_VIEW_DESC dsv; D3D11_UNORDERED_ACCESS_VIEW_DESC uav; } desc;
    UINT width, height;                     // of the view (for a 2D mip)
    UINT mip;
};

struct d3d_shader {
    struct d3d_core core;
    struct d3d_iface i_sh;                  // ID3D11VertexShader / PixelShader / ...
    int type;                               // OBJ_VS / OBJ_PS / ...
    BYTE *code;
    UINT size;
    void *parsed;                           // struct shader (shader.c)
};

struct d3d_input_layout {
    struct d3d_core core;
    struct d3d_iface i_il;
    D3D11_INPUT_ELEMENT_DESC *elems;
    UINT count;
    BYTE *vs_sig;                           // copy of the vertex shader input signature
    UINT vs_sig_size;
};

struct d3d_sampler { struct d3d_core core; struct d3d_iface i_st; D3D11_SAMPLER_DESC desc; };
struct d3d_rasterizer { struct d3d_core core; struct d3d_iface i_st; D3D11_RASTERIZER_DESC desc; };
struct d3d_blend { struct d3d_core core; struct d3d_iface i_st; D3D11_BLEND_DESC desc; };
struct d3d_dss { struct d3d_core core; struct d3d_iface i_st; D3D11_DEPTH_STENCIL_DESC desc; };
struct d3d_query { struct d3d_core core; struct d3d_iface i_q; D3D11_QUERY_DESC desc; };
struct d3d_classlinkage { struct d3d_core core; struct d3d_iface i_cl; };

struct d3d_context {
    struct d3d_core core;
    struct d3d_iface i_ctx;                 // ID3D11DeviceContext
    struct d3d_device *dev;
    // pipeline state
    struct d3d_input_layout *il;
    struct d3d_buffer *vb[32]; UINT vb_stride[32], vb_off[32]; UINT nvb;
    struct d3d_buffer *ib; UINT ib_format, ib_off;        // format: 0 = R16_UINT, 1 = R32_UINT
    UINT topology;
    struct d3d_shader *vs, *ps, *gs, *hs, *ds, *cs;
    struct d3d_view *rtv[8]; struct d3d_view *dsv;
    struct d3d_view *ps_srv[128]; struct d3d_view *vs_srv[128];
    struct d3d_sampler *ps_samp[16]; struct d3d_sampler *vs_samp[16];
    struct d3d_buffer *vs_cb[14]; struct d3d_buffer *ps_cb[14];
    struct d3d_blend *blend; FLOAT blend_factor[4]; UINT sample_mask;
    struct d3d_dss *dss; UINT stencil_ref;
    struct d3d_rasterizer *rast;
    D3D11_VIEWPORT vp[16]; UINT nvp;
    D3D11_RECT sc[16]; UINT nsc;
    int scissor_on;
    // statistics
    UINT draws, clears;
};

struct dxgi_factory {
    struct d3d_core core;
    struct d3d_iface i_fac;                 // IDXGIFactory7
    UINT flags;
};
struct dxgi_adapter {
    struct d3d_core core;
    struct d3d_iface i_ad;                  // IDXGIAdapter4
    struct dxgi_factory *factory;
};
struct dxgi_output {
    struct d3d_core core;
    struct d3d_iface i_out;                 // IDXGIOutput6
    struct dxgi_adapter *adapter;
};
struct dxgi_swapchain {
    struct d3d_core core;
    struct d3d_iface i_sc;                  // IDXGISwapChain4
    struct d3d_device *dev;
    HWND hwnd;
    UINT width, height, format, buffer_count;
    BOOL windowed;
    UINT swap_effect, flags, sample_count, sample_quality, scaling, alpha_mode;
    UINT current;                           // current back buffer index
    UINT present_count;
    struct d3d_texture **buffers;           // buffer_count textures wrapping separate pixel buffers
    BYTE *pixels;                           // buffer_count * row_pitch * height
    UINT row_pitch;
    int detached;                           // created with a null window (composition)
};

struct d3d_rect { LONG left, top, right, bottom; };

// ---- helpers across files -----------------------------------------------------------------------------------------------

extern const void *const surf_vt[];
extern const void *const dxdev_vt[];
struct dxgi_factory *dxgi_factory_create(UINT flags);
void d3d_context_init(struct d3d_context *c, struct d3d_device *d);
HRESULT d3d11_create_texture2d(struct d3d_device *d, const D3D11_TEXTURE2D_DESC *desc, const D3D11_SUBRESOURCE_DATA *init, struct d3d_texture **out);
void d3d_draw(struct d3d_context *c, UINT vcount, UINT icount, UINT start_v, INT base_v, UINT start_i, int indexed, UINT instance_count, UINT start_instance);
struct dxgi_adapter *dxgi_adapter_create(struct dxgi_factory *f);
struct dxgi_swapchain *dxgi_swapchain_create(struct d3d_device *dev, HWND hwnd, UINT width, UINT height, UINT format, UINT buffer_count, BOOL windowed, UINT swap_effect, UINT flags, UINT scaling, UINT alpha_mode, UINT sample_count, UINT sample_quality);
void dxgi_swapchain_resize(struct dxgi_swapchain *sc, UINT count, UINT width, UINT height, UINT format, UINT flags);
struct d3d_texture *d3d_texture_wrap(struct d3d_device *dev, BYTE *pixels, UINT w, UINT h, UINT format, UINT row_pitch, struct dxgi_swapchain *sc, int index);

// DXBC shader parsing/interpreter (shader.c)
struct sh_sig_elem {
    char name[32];
    UINT sem_idx, sysval, comp_type, reg, mask;
};
struct shader {
    int type;                               // 0 = pixel, 1 = vertex
    UINT major, minor;
    UINT ntokens;
    UINT *tokens;
    UINT *jump;                             // per-token-offset branch targets
    void *prog;                             // compiled instructions (shader.c)
    UINT nprog;
    UINT fast;                              // 0 generic, 1 GM textured pixel shader, 2 GM colour pixel shader
    UINT temp_count;
    UINT nisgn, nosgn;
    struct sh_sig_elem *isgn, *osgn;
    UINT cb_size[16];                       // constant buffer size in bytes per slot
    UINT max_tex, max_samp;
    UINT max_out_reg;                       // highest output register in OSGN
    int pos_reg;                            // OSGN register holding SV_Position (-1 none)
    int pos_in_reg;                         // ISGN register receiving SV_Position (-1 none)
    UINT target_reg;                        // OSGN register of SV_TARGET 0 (0 default)
};
union sh_val { float f; UINT u; INT i; };
struct sh_vec { union sh_val c[4]; };
struct sh_exec {
    struct sh_vec r[64];                    // temps
    struct sh_vec v[32];                    // inputs
    struct sh_vec o[16];                    // outputs
    int discard;
};
struct shader *shader_parse(const BYTE *code, UINT size, int *err);
void shader_free(struct shader *s);
void shader_exec(struct shader *s, struct sh_exec *e, struct d3d_context *ctx, int stage);
UINT shader_input_sig_size(struct shader *s);
const BYTE *shader_input_sig(struct shader *s);
UINT shader_constant_count(struct shader *s, int stage);
UINT shader_texture_count(struct shader *s, int stage);
UINT shader_sampler_count(struct shader *s, int stage);
const char *shader_semantic_name(struct shader *s, int stage, UINT index);

// pixel format helpers (device.c)
UINT format_bpp(UINT fmt);
int format_is_depth(UINT fmt);
int format_is_float(UINT fmt);
void format_to_rgba8(UINT fmt, const BYTE *src, float out[4]);
void format_from_rgba8(UINT fmt, float in[4], BYTE *dst);
float format_read_depth(UINT fmt, const BYTE *src);
void format_write_depth(UINT fmt, BYTE *dst, float d);

#endif
