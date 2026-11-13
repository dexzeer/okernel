// wgl.h — from-scratch GLES 3.0 / WebGL 2 software implementation (see wgl.c header for the map).
// One header for the engine: resource objects, the shader IR, the context and the entry surface.
// Like wcanvas.c this is a floating-point engine and only ever runs in thread (script) context;
// on the host build <math.h> is available, in the kernel the C names resolve to kmath.
#ifndef WEB_WGL_H
#define WEB_WGL_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef KERNEL
double sqrt(double), fabs(double), floor(double), ceil(double), sin(double), cos(double), tan(double);
double pow(double, double), exp(double), log(double), log2(double), atan2(double, double);
double asin(double), acos(double), atan(double), fmod(double, double), trunc(double), round(double);
void* memset(void*, int, size_t);
void* memcpy(void*, const void*, size_t);
void* memmove(void*, const void*, size_t);
int memcmp(const void*, const void*, size_t);
size_t strlen(const char*);
// the engine writes float math in the C f-suffix names; the kernel libm has the double
// names only, so map the float names onto them (SSE2 doubles; this engine only ever runs
// in thread context)
static inline double exp2(double x) { return pow(2.0, x); }
static inline float sqrtf(float x) { return (float)sqrt((double)x); }
static inline float fabsf(float x) { return (float)fabs((double)x); }
static inline float floorf(float x) { return (float)floor((double)x); }
static inline float ceilf(float x) { return (float)ceil((double)x); }
static inline float fminf(float a, float b) { return a < b ? a : b; }
static inline float fmaxf(float a, float b) { return a > b ? a : b; }
static inline float truncf(float x) { return (float)trunc((double)x); }
static inline float powf(float a, float b) { return (float)pow((double)a, (double)b); }
static inline float expf(float x) { return (float)exp((double)x); }
static inline float logf(float x) { return (float)log((double)x); }
static inline float log2f(float x) { return (float)log2((double)x); }
static inline float exp2f(float x) { return (float)exp2((double)x); }
static inline float sinf(float x) { return (float)sin((double)x); }
static inline float cosf(float x) { return (float)cos((double)x); }
static inline float tanf(float x) { return (float)tan((double)x); }
static inline float atanf(float x) { return (float)atan((double)x); }
static inline float atan2f(float a, float b) { return (float)atan2((double)a, (double)b); }
static inline float asinf(float x) { return (float)asin((double)x); }
static inline float acosf(float x) { return (float)acos((double)x); }
static inline float ldexpf(float x, int e) { return (float)((double)x * exp2((double)e)); }
#else
#include <math.h>
#include <string.h>
#endif

#include "wcommon.h"          // w_malloc/w_free (kmalloc in the kernel, malloc on the host)

// ---------------------------------------------------------------- limits
#define WGL_MAX_VARY      32        // vec4 varying slots
#define WGL_MAX_TEX_UNITS 16
#define WGL_MAX_ATTS      8
#define WGL_MAX_ATTRIBS   16
#define WGL_MAX_LEVELS    13        // 4096
#define WGL_MAX_TEX_DIM   4096
#define WGL_MAX_UNIFORM   4096      // float slots per program
#define WGL_MAX_OPS       65536
#define WGL_MAX_REGS      256       // temps per shader
#define WGL_MAX_UBO       8
#define WGL_MAX_SAMPLES   4

// ---------------------------------------------------------------- formats
enum {                                   // internalformats (sized + compressed)
    WGLF_NONE = 0,
    WGLF_R8, WGLF_R8_SNORM, WGLF_R16F, WGLF_R32F, WGLF_R8I, WGLF_R8UI, WGLF_R16I, WGLF_R16UI, WGLF_R32I, WGLF_R32UI,
    WGLF_RG8, WGLF_RG8_SNORM, WGLF_RG16F, WGLF_RG32F, WGLF_RG8I, WGLF_RG8UI, WGLF_RG16I, WGLF_RG16UI, WGLF_RG32I, WGLF_RG32UI,
    WGLF_RGB8, WGLF_SRGB8, WGLF_RGB565, WGLF_R11F_G11F_B10F, WGLF_RGB9_E5,
    WGLF_RGBA4, WGLF_RGB5_A1, WGLF_RGBA8, WGLF_SRGB8_ALPHA8, WGLF_RGBA16F, WGLF_RGBA32F,
    WGLF_RGBA8I, WGLF_RGBA8UI, WGLF_RGB10_A2, WGLF_RGB10_A2UI, WGLF_RGBA16I, WGLF_RGBA16UI, WGLF_RGBA32I, WGLF_RGBA32UI,
    WGLF_DEPTH_COMPONENT16, WGLF_DEPTH_COMPONENT24, WGLF_DEPTH_COMPONENT32F,
    WGLF_DEPTH24_STENCIL8, WGLF_DEPTH32F_STENCIL8, WGLF_STENCIL_INDEX8,
    WGLF_ETC2_RGB8, WGLF_ETC2_SRGB8, WGLF_ETC2_RGBA8, WGLF_ETC2_SRGB8_ALPHA8,
    WGLF_ETC2_R11, WGLF_ETC2_R11_SNORM, WGLF_ETC2_RG11, WGLF_ETC2_RG11_SNORM,
    WGLF_DXT1, WGLF_DXT3, WGLF_DXT5,
    WGLF_NFMT
};
enum { WGT_UNORM = 0, WGT_SNORM, WGT_FLOAT, WGT_INT, WGT_UINT, WGT_DEPTH, WGT_DEPTHSTEN, WGT_STENCIL };

struct wgl_fmt {
    uint8_t comps;        // components stored
    uint8_t kind;         // WGT_*
    uint8_t blockw, blockh;
    uint8_t bytes;        // per block
    uint8_t srgb;         // sample-time decode to linear
    uint8_t color;        // color-renderable (with the right combination)
    uint8_t depthable, stencilable, filterable;
};
extern const struct wgl_fmt wgl_fmt_tab[WGLF_NFMT];

// ---------------------------------------------------------------- textures
enum { WG_T2D = 0x0DE1, WG_T3D = 0x806F, WG_T2DARR = 0x8C1A, WG_TCUBE = 0x8513 };  // GL_TEXTURE_2D/3D/2D_ARRAY/CUBE_MAP

struct wgl_texlv {                       // one mip level; data holds d layers stacked
    uint8_t* data;
    uint32_t bytes;
    int w, h, d;
};
struct wgl_tex {
    int used;
    uint32_t name;
    int target;
    int immutable;
    int levels;                          // immutable: full chain; mutable: allocated levels (0..max allocated)
    int w, h, d;
    int fmt;
    struct wgl_texlv lv[WGL_MAX_LEVELS];
    // sampler parameters (used when no sampler object is bound to the unit)
    int wrap_s, wrap_t, wrap_r;          // 0x2901 REPEAT, 0x812F CLAMP_TO_EDGE, 0x8370 MIRROR, 0x812D CLAMP_TO_BORDER
    int minf, magf;                      // 0x2600 NEAREST, 0x2601 LINEAR, 0x2700.. mip variants
    float minlod, maxlod;
    int base_level, max_level;
    int cmpmode, cmpfunc;                // 0x8892/0x8893/0x8894, func 0x200..0x20C
    uint8_t swiz[4];                     // channel indices into (r,g,b,a,zero,one): 0..5
    float border[4];
};
struct wgl_sampler {
    int used;
    uint32_t name;
    int wrap_s, wrap_t, wrap_r, minf, magf;
    float minlod, maxlod;
    int base_level, max_level, cmpmode, cmpfunc;
    uint8_t swiz[4];
    float border[4];
};

// ---------------------------------------------------------------- buffers
struct wgl_buf {
    int used;
    uint32_t name;
    uint8_t* data;
    size_t size, cap;
    int usage;
};

// ---------------------------------------------------------------- VAO
struct wgl_vaoatt {
    int enabled;
    int buf;                             // buffer object name, 0 = none
    const uint8_t* ptr;                  // resolved at draw time (buf->data)
    int size, type, norm, integer;       // GL type enums (BYTE..FLOAT, INT/UINT)
    size_t stride, offset;
    int divisor;
    float curf[4];
    int curi[4];
};
struct wgl_vao {
    int used;
    uint32_t name;
    struct wgl_vaoatt at[WGL_MAX_ATTRIBS];
    int ibuf;                            // element buffer bound with the VAO
};

// ---------------------------------------------------------------- renderbuffer / framebuffer
struct wgl_rb {
    int used;
    uint32_t name;
    int fmt, w, h, samples;
    uint8_t* data;                       // samples*N*bytes, sample-major planes
};

struct wgl_att { int kind; int obj; int level, layer; };  // kind 0 none, 1 texture, 2 renderbuffer
struct wgl_fbo {
    int used;
    uint32_t name;
    struct wgl_att c[WGL_MAX_ATTS];
    struct wgl_att depth, stencil;       // either depth, stencil, or depthstencil in .depth
    int colorbuf[WGL_MAX_ATTS];          // draw buffer target per attachment: 1 = drawn (GL_COLOR_ATTACHMENTi)
    int readbuf;                         // 1 + attachment index, or 0x0400/0x0401
    int complete;
};

// ---------------------------------------------------------------- shader IR
// Operand spaces. Float-file storages: WGS_TEMP (temp registers), WGS_UNI (program float
// uniforms, reg = float index), WGS_VARY (varying/attribute slots), WGS_CONST (const pool),
// WGS_UBOF (UBO staging float view), WGS_SPEC (exec-provided). Int-file storages: the same
// spaces are re-read from the int file for int opcodes, EXCEPT int uniforms and UBO int
// members which have their own spaces (WGS_UNII / WGS_UBOI) because they live in different
// buffers than the float views.
enum { WGS_TEMP = 0, WGS_UNI, WGS_VARY, WGS_CONST, WGS_SPEC, WGS_UNII, WGS_UBOF, WGS_UBOI };
// SPEC regs: 0 gl_FragCoord, 1 gl_PointCoord, 2 gl_FrontFacing (float file),
//            3 gl_VertexID, 4 gl_InstanceID (int file).
// idxreg != 255: effective index = reg + ireg[idxreg] * iscale (TEMP: registers, else floats).
typedef struct { uint8_t space; uint8_t swiz; uint16_t reg; uint8_t flags; uint8_t idxreg; uint8_t iscale; uint8_t pad[2]; } gl_opnd;  // flags: 1 abs, 2 neg
typedef struct { uint8_t op; uint8_t wm; gl_opnd d, a, b, c; int32_t imm; } gl_irop;

// opcodes (f = float file, i = int file; operand flags give abs/neg; swiz on operands)
enum {
    OP_MOV = 0, OP_FADD, OP_FSUB, OP_FMUL, OP_FDIV, OP_FRCP, OP_FRSQ, OP_FSQRT, OP_FMIN, OP_FMAX,
    OP_FSTEP, OP_FSMOOTH, OP_FMIX, OP_FMIXI, OP_FCLAMP, OP_FSAT, OP_FFLOOR, OP_FCEIL, OP_FFRACT,
    OP_FMOD, OP_FABS, OP_FNEG, OP_FPOW, OP_FEXP, OP_FLOG, OP_FEXP2, OP_FLOG2, OP_FSIN, OP_FCOS,
    OP_FTAN, OP_FASIN, OP_FACOS, OP_FATAN, OP_FATAN2, OP_FLT, OP_FGT, OP_FLE, OP_FGE, OP_FEQ,
    OP_FNE, OP_FNOT, OP_FDP, OP_FDP2, OP_FDP3, OP_FDP4, OP_FANY, OP_FALL, OP_FCROSS, OP_FNORMI,   // normalize from (x,y,z,w->ignore w? use given comps)
    OP_FREFLECT, OP_FREFRACT, OP_FFACE, OP_F2I, OP_F2U, OP_I2F, OP_U2F, OP_B2F, OP_F2B, OP_I2B,
    OP_IADD, OP_ISUB, OP_IMUL, OP_IDIV, OP_IMOD, OP_IAND, OP_IOR, OP_IXOR, OP_INOT, OP_ISHL,
    OP_ISHR, OP_INEG, OP_ILT, OP_IGT, OP_ILE, OP_IGE, OP_IEQ, OP_INE, OP_UMIN, OP_UMAX,
    OP_IABS, OP_ISIGN, OP_UMUL, OP_UDIV, OP_UCARRY, OP_UBORROW, OP_UEQ, OP_UNE, OP_ULT, OP_UGE,
    OP_UGT, OP_ULE, OP_IMIN, OP_IMAX, OP_ICLAMP, OP_FRND, OP_FTRUNC, OP_FISNAN, OP_FISINF,
    OP_FNOTV, OP_LANE, OP_SETLANE, OP_COLX, OP_SETCOL, OP_DDX, OP_DDY, OP_FWID, OP_DETM, OP_INVM,
    OP_SEL,                                 // select: c lane0 ? b : a   (float file)
    OP_SELI,                                // select: c lane0 ? b : a   (int file)
    OP_SWZ,                                 // generalized swizzle from scattered lanes (c = extra lanes)
    OP_TEX2D, OP_TEX3D, OP_TEXARR, OP_TEXCUBE, OP_TEX2DSH, OP_TEXCUBESH, OP_TEXARRSH,
    OP_TEX2DLOD, OP_TEX3DLOD, OP_TEXARRLOD, OP_TEXCUBELOD, OP_TEX2DBIAS, OP_TEX3DBIAS, OP_TEXARRBIAS, OP_TEXCUBEBIAS,
    OP_TEX2DGRAD, OP_TEX3DGRAD, OP_TEXARRGRAD, OP_TEXCUBEGRAD,
    OP_FETCH2D, OP_FETCH3D, OP_FETCHARR, OP_FETCHCUBE, OP_FETCH2DLOD, OP_FETCHARRLOD,
    OP_TEXSIZE, OP_TEXSIZEI, OP_QUERYLOD,
    OP_JMP, OP_JZ, OP_JNZ, OP_RET, OP_DISCARD,
    OP_NOPS
};

// one compiled stage
struct gl_ir {
    gl_irop* ops;
    int nops, cap;                       // cap = allocated ops
    int nf, ni;                          // float/int temp register count
    float* consts;                       // const pool (floats)
    int nconsts, ccap;
};

struct gl_uboblock {                     // std140 block at link time
    char name[64];
    int binding;                         // uniformBlockBinding index
    int size;                            // bytes
    int used;
};
struct gl_uni {                          // active uniform (default block)
    char name[64];
    int type;                            // GL type enum (FLOAT..SAMPLER_2D...)
    int loc;                             // opaque id handed to JS: index into this table
    int size;                            // array length (>=1)
    int foff, ioff;                      // offset in float/int uniform storage (floats/slots); -1 unused
    int comps;                           // 1..4 (vec size), mats stored as comps=4 arrays of vec4 cols
    int cols, rows;                      // matrix dims
    int stride;                          // floats (or int slots) per array element
    int sampler;                         // 1 if sampler type
};
struct gl_prog {
    struct gl_ir* vir;
    struct gl_ir* fir;
    int linked;
    char log[512];
    struct gl_uni uni[128];
    int nun;
    float udata[WGL_MAX_UNIFORM];        // default-block uniform storage
    int idata[WGL_MAX_UNIFORM];
    int uf_n, ui_n;
    struct gl_uboblock ubo[WGL_MAX_UBO];
    int nubo;
    int ubo_base[WGL_MAX_UBO];           // float offset in udata where each block's std140 bytes land
    int ubo_sized[WGL_MAX_UBO];
    struct gl_ainfo { char name[64]; int type, loc, size; } at[WGL_MAX_ATTRIBS];
    int nat;
    // varying packing: both stages address varyings by slot directly in VARY space; these tables
    // carry the per-slot metadata the rasterizer/exec need
    int vslots;                          // varying slots used
    uint8_t vflat[WGL_MAX_VARY];         // flat interpolation per slot
    float vdef[WGL_MAX_VARY][4];         // default value when the VS does not write a slot
    int fdepth_reg;                      // fragment: gl_FragDepth temp reg (-1 none)
    int writes_fragdepth;                // the fs IR actually stores to it
    int psize_reg, pos_reg;              // vertex: gl_PointSize / gl_Position regs (-1 default last out)
    int color_out[WGL_MAX_ATTS];         // fragment output reg per color attachment
    int ncolor;                          // color outputs used
    int tfcaps[32]; int tf_n;            // transform feedback capture plan (varying slots)
    int tfb_size[4];                     // capture size per varying for TF mode INTERLEAVED (slots)
    int ntf;
};

// exec scratch (see wgl_exec.c)
struct wgl_execs {
    int nl;
    int nf, ni;
    float* fr;
    int*   irr;
    float* var;
    const float* udata;
    const int* idata;
    const float* ubof;
    const int* uboi;
    const float* consts;
    float sp[3][4 * 4];
    int spi[2];
    int disc[4];
    struct wgl_tex* tex[WGL_MAX_TEX_UNITS];
    struct wgl_sampler* samp[WGL_MAX_TEX_UNITS];
    struct gl_prog* p;
};
struct wgl_execs* wgl_exec_new(int nf, int ni, int nl);
void wgl_exec_free(struct wgl_execs* e);
void wgl_vs_run(struct gl_prog* p, struct wgl_execs* e, const float* udata, const int* idata,
                const float* ubof, const int* uboi, float* out_pos, float* out_psize);
void wgl_fs_run(struct gl_prog* p, struct wgl_execs* e, const float* udata, const int* idata,
                const float* ubof, const int* uboi,
                const float* fc, const float* pcd, int frontfacing,
                float* out_color, float* out_depth, int* depth_written, int* any_disc);

// ---------------------------------------------------------------- shaders / programs
struct wgl_shader {
    int used;
    uint32_t name;
    int type;                            // 0x8B31 VERTEX_SHADER, 0x8B30 FRAGMENT_SHADER
    int compiled;
    char* src;
    char log[512];
    struct gl_ir* ir;                    // unused (kept for the interface); IRs live in the program
    void* ast;                           // struct gl_ast* — alive until the shader object dies
};
struct wgl_program {
    int used;
    uint32_t name;
    struct wgl_shader* vs;
    struct wgl_shader* fs;
    struct gl_prog p;
    int valid;                           // validateProgram result
};

// ---------------------------------------------------------------- queries / sync
struct wgl_query {
    int used, active, target, result, ready;
    uint32_t name;
};
struct wgl_sync {
    int used;
    uint32_t name;
};

// ---------------------------------------------------------------- texture sampling (exec <-> wgl_tex.c)
struct wgl_samplereq {
    struct wgl_tex* tex;
    struct wgl_sampler* samp;            // 0 = use the texture's own parameters
    int target;                          // 0 2d, 1 3d, 2 2darray, 3 cube
    int variant;                         // 0 implicit lod, 1 explicit lod, 2 grad, 3 bias,
                                         // 10 fetch, 11 fetch lod, 12 size, 13 querylod
    float coord[4];                      // 2d: xy (z = ref for shadow, w unused); 3d: xyz;
                                         // array: xyz (z layer); cube: xyz (w = ref shadow);
                                         // array shadow: xy coord, z layer, w ref
    float dx[4], dy[4];                  // gradients (implicit lod / grad)
    float lod;                           // explicit lod / bias / fetch lod
    int off[3];                          // texel offset (texelFetch/textureOffset)
    float out[4];                        // result (size: dims in out[0..2])
};
void wgl_tex_sample(struct wgl_samplereq* q);
void wgl_texel_fetch(int fmt, const uint8_t* data, int w, int h, int d, int x, int y, int z, float* out);
void wgl_texel_put(int fmt, uint8_t* p, const float* v);
int  wgl_tex_format_maxlevel(struct wgl_tex* t);   // highest allocated level

// ---------------------------------------------------------------- context
struct wgl_ctx {
    int w, h;
    int alpha, depth_bit, stencil_bit, premul, preserve;
    // default (drawing) framebuffer: RGBA8 color (+depth/stencil); + front publish surface
    uint8_t* cbuf;
    float* dbuf;
    uint8_t* sbuf;
    int dbuf_fmt;                        // WGLF_DEPTH_COMPONENT32F-ish selector: 0 f32, 1 f32 (16/24 unorm scale at clear)
    struct wcv_pub { int dummy; } pub;
    void* out;                           // struct wcv* (opaque here) — publish target
    unsigned out_serial;
    // object tables (name -> object, name 0 reserved)
    struct wgl_tex** tex;     int ntex, tex_cap, tex_next;
    struct wgl_buf** bufs;    int nbufs, bufs_cap, bufs_next;
    struct wgl_vao** vaos;    int nvaos, vaos_cap, vaos_next;
    struct wgl_rb** rbs;      int nrbs, rbs_cap, rbs_next;
    struct wgl_fbo** fbos;    int nfbos, fbos_cap, fbos_next;
    struct wgl_shader** shs;  int nshs, shs_cap, shs_next;
    struct wgl_program** progs; int nprogs, progs_cap, progs_next;
    struct wgl_sampler** samps; int nsamps, samps_cap, samps_next;
    struct wgl_query** qs;   int nqs, qs_cap, qs_next;
    // bindings
    int array_buf, pix_unpack_buf, pix_pack_buf, copy_read_buf, copy_write_buf, tf_buf[4];
    int draw_fbo, read_fbo;
    struct wgl_vao* vao;                 // VAO 0 = default (allocated)
    struct wgl_program* prog;
    struct { struct wgl_tex* tex; struct wgl_sampler* samp; } unit[WGL_MAX_TEX_UNITS];
    int active_tex;                      // glActiveTexture unit index (0..15)
    // transform feedback
    int tf_active, tf_paused, tf_mode, tf_prim;   // mode 0x8E28 SEPARATE_ATTRIBS
    int tf_off[4], tf_ncomp[4];
    // raster state
    int vp[4];                           // x y w h
    float depthrange[2];
    int scissor[4], scissor_on;
    float clearcol[4];
    float cleardepth;
    int clearstencil;
    int cap_blend, cap_depth, cap_stencil, cap_cull, cap_scissor, cap_dither, cap_poloffs, cap_rasd, cap_logic;
    int blend_rgb_s, blend_rgb_d, blend_a_s, blend_a_d, blend_op_rgb, blend_op_a;
    float blend_col[4];
    int depthfunc;
    int stfunc[2], stop_sf[2], stop_dp[2], stop_pp[2];   // front/back; ops face then depth fail/zfail/zpass
    int stmask[2], stref[2], stvalmask[2];
    int cullface, frontface;
    int poloffs_mode; float poloffs[2];
    uint8_t cwmask[4];                   // color writemask (default FB; per-attachment on FBOs below)
    uint8_t fbo_cwmask[WGL_MAX_ATTS][4];
    int depthmask, logicop;
    int primrestart;                     // -1 disabled
    int linewidth_n, psize_min, psize_max;
    int unpack[8];                       // ALIGNMENT, ROW_LENGTH, SKIP_ROWS, SKIP_PIXELS, FLIP_Y, PREMULT, COLORSPACE, IMAGE_HEIGHT
    int pack[4];
    int err;
    unsigned frame_no;
    // readback of TF queries etc
    struct wgl_query* q_any;             // active ANY_SAMPLES / ANY_SAMPLES_CONSERVATIVE
    struct wgl_query* q_time;
    // UBO bindings (per binding index) + per-draw staging
    int ubo_buf[8];
    size_t ubo_off[8];
    float* ubof;                         // staging (int view = same bytes)
    int ubo_cap;
    // exec scratch (reused across draws)
    struct wgl_execs* ex;
    int ex_nf, ex_ni;
    // vertex batch buffer
    float* vb;
    int vb_cap;
};

struct gl_ast;
// internal render-target accessor (rasterizer)
struct ratt {
    int fmt;
    uint8_t* data;
    int w, h, d;
};
int  wgl_lower(struct gl_ast* va, struct gl_ast* fa, struct gl_prog* p, char* log, int logn);
void wgl_prog_free(struct gl_prog* p);
void wgl_rast_resolve(struct wgl_ctx* c, struct wgl_fbo* f, struct wgl_att* a, struct ratt* r, int depth);

// ---------------------------------------------------------------- lifecycle
struct wgl_ctx* wgl_new(int w, int h, int alpha, int depth, int stencil, int premul, int preserve);
void wgl_free(struct wgl_ctx* c);
struct wgl_shader* wgl_new_shader(struct wgl_ctx* c, int type);
void wgl_delete_shader(struct wgl_ctx* c, struct wgl_shader* s);
struct wgl_program* wgl_new_program(struct wgl_ctx* c);
struct wgl_buf* wgl_new_buf(struct wgl_ctx* c);
struct wgl_tex* wgl_new_tex(struct wgl_ctx* c);
struct wgl_rb* wgl_new_rb(struct wgl_ctx* c);
struct wgl_fbo* wgl_new_fbo(struct wgl_ctx* c);
struct wgl_sampler* wgl_new_sampler(struct wgl_ctx* c);
struct wgl_query* wgl_new_query(struct wgl_ctx* c);
struct wgl_vao* wgl_new_vao(struct wgl_ctx* c);
void wgl_buffer_data(struct wgl_ctx* c, struct wgl_buf* b, size_t size, const void* data, int usage);
void wgl_use_program(struct wgl_ctx* c, uint32_t name);
int  wgl_resize(struct wgl_ctx* c, int w, int h);          // reset drawing buffer (canvas element resize)
// composite the drawing buffer into the publish surface (straight ARGB), honouring premul; called
// by the bindings before the painter reads it (also on toDataURL/readPixels-less paths).
void wgl_publish(struct wgl_ctx* c);

// ---------------------------------------------------------------- shader API (entries live in wgl.c, impl in wgl_sl/wgl_ir)
int  wgl_shader_source(struct wgl_ctx* c, struct wgl_shader* s, const char* src, size_t len);
int  wgl_compile_shader(struct wgl_ctx* c, struct wgl_shader* s);
int  wgl_link_program(struct wgl_ctx* c, struct wgl_program* p);

// ---------------------------------------------------------------- draw (wgl.c + wgl_rast.c)
void wgl_clear(struct wgl_ctx* c, unsigned mask);
void wgl_draw_arrays(struct wgl_ctx* c, int mode, int first, int count);
void wgl_draw_internal(struct wgl_ctx* c, int mode, int first, int count, int elements, int type,
                       size_t offset, int icount);
void wgl_assemble(struct wgl_ctx* c, struct gl_prog* p, struct ratt* col, int natt,
                  struct ratt* depth, struct ratt* stencil, const float* vb, int vstride,
                  int vslots, int mode, int count, int first, int elements, int type, size_t offset,
                  const uint8_t* idata8, unsigned restart, int inst);
void wgl_draw_elements(struct wgl_ctx* c, int mode, int count, int type, size_t offset);
void wgl_draw_arrays_inst(struct wgl_ctx* c, int mode, int first, int count, int icount);
void wgl_draw_elements_inst(struct wgl_ctx* c, int mode, int count, int type, size_t offset, int icount);
void wgl_blit(struct wgl_ctx* c, int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1,
              unsigned mask, int filter);
void wgl_read_pixels(struct wgl_ctx* c, int x, int y, int w, int h, int fmt, int type, uint8_t* out);

// object lookup (NULL when the name is not live)
struct wgl_tex*     wgl_tex_of(struct wgl_ctx* c, uint32_t name);
struct wgl_buf*     wgl_buf_of(struct wgl_ctx* c, uint32_t name);
struct wgl_vao*     wgl_vao_of(struct wgl_ctx* c, uint32_t name);
struct wgl_rb*      wgl_rb_of(struct wgl_ctx* c, uint32_t name);
struct wgl_fbo*     wgl_fbo_of(struct wgl_ctx* c, uint32_t name);
struct wgl_shader*  wgl_sh_of(struct wgl_ctx* c, uint32_t name);
struct wgl_program* wgl_prog_of(struct wgl_ctx* c, uint32_t name);
struct wgl_sampler* wgl_samp_of(struct wgl_ctx* c, uint32_t name);
struct wgl_query*   wgl_q_of(struct wgl_ctx* c, uint32_t name);

// ---------------------------------------------------------------- entry surface
void wgl_viewport(struct wgl_ctx* c, int x, int y, int w, int h);
void wgl_scissor(struct wgl_ctx* c, int x, int y, int w, int h);
void wgl_enable(struct wgl_ctx* c, int cap);
void wgl_disable(struct wgl_ctx* c, int cap);
void wgl_clearcolor(struct wgl_ctx* c, float r, float g, float b, float a);
void wgl_cleardepth(struct wgl_ctx* c, float d);
void wgl_clearstencil(struct wgl_ctx* c, int s);
void wgl_blendfunc(struct wgl_ctx* c, int s, int d);
void wgl_blendfuncsep(struct wgl_ctx* c, int srgb, int drgb, int sa, int da);
void wgl_blendcolor(struct wgl_ctx* c, float r, float g, float b, float a);
void wgl_blendequation(struct wgl_ctx* c, int op);
void wgl_blendequationsep(struct wgl_ctx* c, int rgb, int a);
void wgl_depthfunc(struct wgl_ctx* c, int f);
void wgl_depthmask(struct wgl_ctx* c, int m);
void wgl_stencilfunc(struct wgl_ctx* c, int f, int ref, unsigned mask);
void wgl_stencilfuncsep(struct wgl_ctx* c, int face, int f, int ref, unsigned mask);
void wgl_stencilop(struct wgl_ctx* c, int sf, int dpf, int pp);
void wgl_stencilopsep(struct wgl_ctx* c, int face, int sf, int dpf, int pp);
void wgl_stencilmask(struct wgl_ctx* c, unsigned mask);
void wgl_stencilmasksep(struct wgl_ctx* c, int face, unsigned mask);
void wgl_cullface(struct wgl_ctx* c, int m);
void wgl_frontface(struct wgl_ctx* c, int m);
void wgl_colormask(struct wgl_ctx* c, int r, int g, int b, int a);
void wgl_colormaski(struct wgl_ctx* c, int buf, int r, int g, int b, int a);
void wgl_depthrange(struct wgl_ctx* c, float n, float f);
void wgl_polygonoffset(struct wgl_ctx* c, float u, float s);
void wgl_logicop(struct wgl_ctx* c, int op);
void wgl_linewidth(struct wgl_ctx* c, float w);
void wgl_primrestart(struct wgl_ctx* c, unsigned idx);
void wgl_pixelstorei(struct wgl_ctx* c, int pname, int param);
void wgl_activetexture(struct wgl_ctx* c, int unit);
void wgl_bind_texture(struct wgl_ctx* c, int target, uint32_t name);
void wgl_bind_sampler(struct wgl_ctx* c, int unit0, uint32_t name);
void wgl_texparam(struct wgl_ctx* c, struct wgl_tex* t, int pname, int v);
void wgl_texswizzle(struct wgl_ctx* c, struct wgl_tex* t, int pname, int r, int g, int b, int a);
int  wgl_teximage(struct wgl_ctx* c, struct wgl_tex* t, int ifmt, int level, int layer, int w, int h, int d,
                  int fmt, int type, const void* pixels);
int  wgl_texsubimage(struct wgl_ctx* c, struct wgl_tex* t, int level, int layer, int xo, int yo, int zo,
                     int w, int h, int d, int fmt, int type, const void* pixels);
void wgl_genmipmap(struct wgl_ctx* c, struct wgl_tex* t);
void wgl_bind_fbo(struct wgl_ctx* c, int target, uint32_t name);
void wgl_bind_rb(struct wgl_ctx* c, uint32_t name);
int  wgl_rb_storage(struct wgl_ctx* c, struct wgl_rb* rb, int ifmt, int w, int h, int samples);
void wgl_fb_attach(struct wgl_ctx* c, struct wgl_fbo* f, int attachment, int kind, int obj, int level, int layer);
int  wgl_fb_status(struct wgl_ctx* c, struct wgl_fbo* f);
void wgl_bind_buffer(struct wgl_ctx* c, int target, uint32_t name);
void wgl_bind_vao(struct wgl_ctx* c, uint32_t name);
void wgl_vertexattribptr(struct wgl_ctx* c, struct wgl_vao* v, int loc, int size, int type, int norm,
                         int integer, size_t stride, size_t offset);
void wgl_vertexattribdiv(struct wgl_ctx* c, struct wgl_vao* v, int loc, int div);
void wgl_vertexattrib4f(struct wgl_ctx* c, struct wgl_vao* v, int loc, float x, float y, float z, float w);
void wgl_enableattrib(struct wgl_ctx* c, struct wgl_vao* v, int loc, int en);
void wgl_bindubobase(struct wgl_ctx* c, int index, uint32_t buf, size_t off, size_t size);
void wgl_uniform1i(struct wgl_ctx* c, int loc, int v);
void wgl_uniform2i(struct wgl_ctx* c, int loc, int a, int b);
void wgl_uniform3i(struct wgl_ctx* c, int loc, int a, int b, int d);
void wgl_uniform4i(struct wgl_ctx* c, int loc, int a, int b, int d, int e);
void wgl_uniform1f(struct wgl_ctx* c, int loc, float v);
void wgl_uniform2f(struct wgl_ctx* c, int loc, float a, float b);
void wgl_uniform3f(struct wgl_ctx* c, int loc, float a, float b, float d);
void wgl_uniform4f(struct wgl_ctx* c, int loc, float a, float b, float d, float e);
void wgl_uniform1fv(struct wgl_ctx* c, int loc, int n, const float* v);
void wgl_uniform2fv(struct wgl_ctx* c, int loc, int n, const float* v);
void wgl_uniform3fv(struct wgl_ctx* c, int loc, int n, const float* v);
void wgl_uniform4fv(struct wgl_ctx* c, int loc, int n, const float* v);
void wgl_uniform1iv(struct wgl_ctx* c, int loc, int n, const int* v);
void wgl_uniform2iv(struct wgl_ctx* c, int loc, int n, const int* v);
void wgl_uniform3iv(struct wgl_ctx* c, int loc, int n, const int* v);
void wgl_uniform4iv(struct wgl_ctx* c, int loc, int n, const int* v);
void wgl_uniform1uiv(struct wgl_ctx* c, int loc, int n, const unsigned* v);
void wgl_uniform2uiv(struct wgl_ctx* c, int loc, int n, const unsigned* v);
void wgl_uniform3uiv(struct wgl_ctx* c, int loc, int n, const unsigned* v);
void wgl_uniform4uiv(struct wgl_ctx* c, int loc, int n, const unsigned* v);
void wgl_uniformmatrix2fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v);
void wgl_uniformmatrix3fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v);
void wgl_uniformmatrix4fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v);
void wgl_uniformmatrix2x3fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v);
void wgl_uniformmatrix3x2fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v);
void wgl_uniformmatrix2x4fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v);
void wgl_uniformmatrix4x2fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v);
void wgl_uniformmatrix3x4fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v);
void wgl_uniformmatrix4x3fv(struct wgl_ctx* c, int loc, int n, int tr, const float* v);
int  wgl_getunifloc(struct wgl_ctx* c, struct gl_prog* p, const char* name);
int  wgl_getattribloc(struct wgl_ctx* c, struct gl_prog* p, const char* name);
// bridge-facing forms used by the WebGL bindings (wjs_gl.c)
void uniform_set_pub(struct wgl_ctx* c, int loc, int comps, int count, int transpose,
                     const float* v, const int* iv, int isint);
int  wgl_get_parameter_i(struct wgl_ctx* c, int pname);
void wgl_begin_query(struct wgl_ctx* c, struct wgl_query* q, int target);
void wgl_end_query(struct wgl_ctx* c, struct wgl_query* q);
void wgl_read_pixels(struct wgl_ctx* c, int x, int y, int w, int h, int fmt, int type, uint8_t* out);
void wgl_blit(struct wgl_ctx* c, int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1,
              unsigned mask, int filter);
const char* wgl_getstring(int which);
int  wgl_geterror(struct wgl_ctx* c);
void wgl_seterror(struct wgl_ctx* c, int e);
void wgl_flush_finish(struct wgl_ctx* c);
int  wgl_client_wait_sync(struct wgl_ctx* c);
int  wgl_ifmt_from_gl(int glfmt);
float h2f_pub(uint16_t h);
void wgl_tex_genmipmap(struct wgl_tex* t);
int  wgl_tex_upload(struct wgl_tex* t, int ifmt, int level, int layer, int w, int h, int d,
                    int fmt, int type, const uint8_t* src, const int* unpack);

#ifdef __cplusplus
}
#endif
#endif
