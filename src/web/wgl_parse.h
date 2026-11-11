// wgl_parse.h — internal interface between the GLSL front end (wgl_sl.c: preprocessor + lexer +
// parser -> AST) and the lowering/linking back end (wgl_ir.c). Not installed anywhere else.
#ifndef WEB_WGL_PARSE_H
#define WEB_WGL_PARSE_H

#include "wgl.h"

// ---- types -----------------------------------------------------------------
enum { TB_FLOAT, TB_INT, TB_UINT, TB_BOOL, TB_VOID, TB_STRUCT,
       TB_SAMP2D, TB_SAMP3D, TB_SAMPCUBE, TB_SAMP2DARR,
       TB_SAMP2DSH, TB_SAMPCUBESH, TB_SAMP2DARRSH };
struct gtype {
    uint8_t base;        // TB_*
    uint8_t dim;         // vector size 1..4; matrix rows
    uint8_t cols;        // matrix columns (0 = not a matrix)
    uint8_t prec;        // 0 lowp, 1 mediump, 2 highp (accepted; all math is fp32)
    uint8_t flat;        // "flat" interpolation
    uint8_t is_array;
    uint16_t arrn;       // array element count
    int16_t struct_id;   // TB_STRUCT: index into ast->structs
};
int  gt_same(const struct gtype* a, const struct gtype* b);
int  gt_scalar(const struct gtype* t);
int  gt_vec(const struct gtype* t);
int  gt_mat(const struct gtype* t);
int  gt_ncomp(const struct gtype* t);
int  gt_sampler_target(const struct gtype* t);           // rasterizer texture target class or -1

// ---- AST -------------------------------------------------------------------
enum {
    GN_UNIT, GN_DECL, GN_DECLR, GN_PARAM, GN_FN, GN_STRUCTDEF, GN_FIELD,
    GN_BLOCK, GN_IF, GN_FOR, GN_WHILE, GN_DO, GN_RET, GN_BREAK, GN_CONT,
    GN_DISCARD, GN_SWITCH, GN_CASE, GN_EXPRSTMT, GN_PREC, GN_INVOKE,
    GN_ICONST, GN_FCONST, GN_UCONST, GN_BCONST, GN_IDENT, GN_BIN, GN_UN, GN_ASGN, GN_INCDEC,
    GN_TERN, GN_CALL, GN_INDEX, GN_FIELDSEL, GN_SEQ, GN_INITLIST
};
// multi-char operator codes (>= 128 so they cannot collide with ASCII chars)
enum { OPX_AND = 128, OPX_OR, OPX_XOR, OPX_SHL, OPX_SHR, OPX_LE, OPX_GE, OPX_EQ, OPX_NE,
       OPX_LAND, OPX_LOR, OPX_LXOR, OPX_ADDA, OPX_SUBA, OPX_MULA, OPX_DIVA, OPX_MODA,
       OPX_SHLA, OPX_SHRA, OPX_ANDA, OPX_XORA, OPX_ORA, OPX_INC, OPX_DEC };
struct gnode {
    uint8_t k;
    uint8_t op;
    int line;
    struct gtype t;
    struct gnode *c1, *c2, *c3, *c4;   // semantic children only (BIN rhs, IF then, DECLR init, ...)
    struct gnode* next;                // list chain: stmts/args/declarators/items/params (never a child slot)
    int ival, loc, bind;               // int const / layout location / binding
    int16_t sid;                       // name intern index / struct id (call ctor: op=1)
    double fval;
    const char* name;
};

struct gl_structf { const char* name; struct gtype t; };
struct gl_struct { const char* name; struct gl_structf* f; int n; };
struct gl_fnparam { const char* name; struct gtype t; int qual; };  // 0 in, 1 out, 2 inout
struct gl_fndecl { const char* name; struct gtype ret; struct gl_fnparam* ps; int np; struct gnode* body; int line; };

// io kinds recorded by the parser (stage resolved by the IR: VS/FS)
enum { IO_ATTR = 0, IO_VARY100, IO_IN300, IO_OUT300 };
struct gl_io { char name[64]; struct gtype t; int loc; int kind; };
struct gl_cu { char name[64]; struct gtype t; float fv[4]; int iv[4]; };   // const variables
struct gl_unidecl { char name[64]; struct gtype t; };
struct gl_ubodecl { char name[64]; int binding, sid, named; };

// chunked arenas: nodes/structs/fns live in blocks that NEVER move (held gnode* across nested
// parsing must stay valid — a realloc+memcpy pool corrupted constants under real shaders)
#define GN_ARENA 512
struct gnblock { struct gnblock* next; int n; struct gnode nodes[GN_ARENA]; };
struct gstblock { struct gstblock* next; int n; struct gl_struct structs[16]; };
struct gfblock { struct gfblock* next; int n; struct gl_fndecl fns[16]; };

struct gl_ast {
    int version;                          // 100 or 300
    char log[512];
    int nerrs;
    struct gnblock* pool;                 // node arena (blocks, never moved)
    struct gstblock* sblocks;
    struct gfblock* fblocks;
    int npool;                            // total nodes allocated (stats)
    int nstructs, nfns;                   // totals across the arenas
    struct gnode* unit;
    struct gl_io io[160]; int n_io;
    struct gl_unidecl u[128]; int n_u;
    struct gl_ubodecl ubo[8]; int n_ubo;
    struct gl_cu cvar[64]; int n_cvar;    // const declarations with compile-time values
    int has_fragcolor;                    // 1.00 gl_FragColor/gl_FragData used
    char* strp; int strp_len, strp_cap;   // interned names (owned; AST points into it)
};

struct gl_ast* glsl_parse(const char* src, size_t len, char* log, int logn);
void glsl_ast_free(struct gl_ast* a);
// indexed access into the chunked arenas (i < a->nstructs / a->nfns)
struct gl_struct* glsl_struct(struct gl_ast* a, int i);
struct gl_fndecl* glsl_fn(struct gl_ast* a, int i);
// const-eval (scalar; vectors fill outv/outi with the first components); 0 on failure
int glsl_const_eval(struct gl_ast* a, struct gnode* n, float* outv, int* outi, struct gtype* outt);

#endif
