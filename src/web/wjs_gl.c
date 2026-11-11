// wjs_gl.c — WebGL natives: a context table (like the 2D canvases) whose drawing buffers are
// published into the bound <canvas> element through a struct wcv, and one opcode-dispatch
// native (W.glOp) that the prelude's WebGL2RenderingContext/WebGLRenderingContext classes call.
// Opcodes are shared with the prelude: keep WGLJS_OP_* in sync with O_* in wjs_prelude.js.
#include "wjs_int.h"
#include "wgl.h"
#include "wcanvas.h"

#if defined(KERNEL) && KERNEL
double sqrt(double);
double fabs(double);
double floor(double);
double ceil(double);
#else
#include <math.h>
#include <stdio.h>
#endif

#define GL_MAX 32

struct wgljs {
    struct wgl_ctx* c;
    struct wcv* out;          // publish surface (straight ARGB)
    int node;                 // bound <canvas> element, -1
    unsigned published;
    int published_w, published_h;
};

#define JSX(ctx) ((struct wjs*)ojs_get_opaque(ctx))
#define NATIVE(name) static ojsv name(ojs* ctx, ojsv this_val, int argc, ojsv* argv)
#define UNUSED_THIS (void)this_val

static struct wgljs* find(struct wjs* js, ojs* ctx, int argc, ojsv* argv, int idx) {
    int32_t id = 0;
    if (argc <= idx || ojs_to_int32(ctx, &id, argv[idx]) < 0 || !js->glc || id < 1 || id > GL_MAX) return 0;
    struct wgljs* s = &js->glc[id - 1];
    return s->c ? s : 0;
}

static double num(ojs* ctx, int argc, ojsv* argv, int i, double dflt) {
    double d = dflt;
    if (i < argc && ojs_to_number(ctx, &d, argv[i]) < 0) return dflt;
    if (d != d) return dflt;
    return d;
}
static int ni(ojs* ctx, int argc, ojsv* argv, int i, int dflt) { return (int)num(ctx, argc, argv, i, (double)dflt); }
static unsigned nu(ojs* ctx, int argc, ojsv* argv, int i, unsigned dflt) { return (unsigned)num(ctx, argc, argv, i, (double)dflt); }

static const float* f32(ojs* ctx, ojsv v, size_t* n) {
    size_t bytes = 0;
    uint8_t* p = ojs_bytes(ctx, v, &bytes);
    if (!p) { *n = 0; return 0; }
    *n = bytes / sizeof(float);
    return (const float*)p;
}
static const int* s32(ojs* ctx, ojsv v, size_t* n) {
    size_t bytes = 0;
    uint8_t* p = ojs_bytes(ctx, v, &bytes);
    if (!p) { *n = 0; return 0; }
    *n = bytes / sizeof(int);
    return (const int*)p;
}
static const uint8_t* u8(ojs* ctx, ojsv v, size_t* n) {
    size_t bytes = 0;
    uint8_t* p = ojs_bytes(ctx, v, &bytes);
    if (!p) { *n = 0; return 0; }
    *n = bytes;
    return p;
}

// ---- opcodes (mirror O_* in wjs_prelude.js) -------------------------------------------
enum {
    GJ_SHADERSOURCE = 1, GJ_COMPILE, GJ_GETSHADERLOG, GJ_DELETESHADER,
    GJ_CREATEPROGRAM, GJ_ATTACH, GJ_LINK, GJ_GETPROGLOG, GJ_USEPROGRAM, GJ_DELETEPROG,
    GJ_GENBUFFER, GJ_BINDBUFFER, GJ_BUFFERDATA, GJ_BUFFERSUB, GJ_DELETEBUFFER,
    GJ_CREATEVAO, GJ_BINDVAO, GJ_DELETEVAO,
    GJ_ATTRIBPTR, GJ_ENABLEATTRIB, GJ_DISABLEATTRIB, GJ_ATTRIBDIV, GJ_ATTRIB4F,
    GJ_CREATETEX, GJ_BINDTEX, GJ_ACTIVETEX, GJ_TEXIMAGE2D, GJ_TEXSUB2D, GJ_TEXPARAMI,
    GJ_TEXPARAMF, GJ_GENMIPMAP, GJ_PIXELSTORE, GJ_DELETETEX,
    GJ_CREATEFBO, GJ_BINDFBO, GJ_FBTEX2D, GJ_FBRB, GJ_FBCREATE_RB, GJ_RBSTORE, GJ_CHECKFB, GJ_DELETEFBO,
    GJ_VIEWPORT, GJ_SCISSOR, GJ_ENABLE, GJ_DISABLE, GJ_CLEARCOLOR, GJ_CLEARDEPTH, GJ_CLEARSTENCIL, GJ_CLEAR,
    GJ_DRAWARRAYS, GJ_DRAWELEMENTS, GJ_DRAWARRAYSI, GJ_DRAWELEMENTSI,
    GJ_U1I, GJ_U2I, GJ_U3I, GJ_U4I, GJ_U1F, GJ_U2F, GJ_U3F, GJ_U4F,
    GJ_U1FV, GJ_U2FV, GJ_U3FV, GJ_U4FV, GJ_U1IV, GJ_U2IV, GJ_U3IV, GJ_U4IV,
    GJ_U1UIV, GJ_U2UIV, GJ_U3UIV, GJ_U4UIV,
    GJ_UM2FV, GJ_UM3FV, GJ_UM4FV, GJ_UM23FV, GJ_UM32FV, GJ_UM24FV, GJ_UM42FV, GJ_UM34FV, GJ_UM43FV,
    GJ_GETUNIFORMLOC, GJ_GETATTRIBLOC,
    GJ_BLENDFUNC, GJ_BLENDFUNCSEP, GJ_BLENDCOLOR, GJ_BLENDEQ, GJ_BLENDEQSEP,
    GJ_DEPTHFUNC, GJ_DEPTHMASK, GJ_STENCILFUNC, GJ_STENCILFUNCSEP, GJ_STENCILOP, GJ_STENCILOPSEP,
    GJ_STENCILMASK, GJ_STENCILMASKSEP, GJ_CULLFACE, GJ_FRONTFACE, GJ_COLORMASK, GJ_DEPTHRANGE,
    GJ_POLYGONOFFSET, GJ_LOGICOP, GJ_LINEWIDTH, GJ_PRIMRESTART,
    GJ_READPIXELS, GJ_GETERROR, GJ_CREATEQUERY, GJ_BEGINQ, GJ_ENDQ, GJ_DELETEQ, GJ_GETQUERYPARAM,
    GJ_BINDUBO, GJ_DRAWBUFFERS, GJ_READBUFFER, GJ_BLITFB,
    GJ_CREATESAMPLER, GJ_BINDSAMPLER, GJ_DELETESAMPLER, GJ_TEXSTORAGE2D,
    GJ_FENCESYNC, GJ_CLIENTWAITSYNC, GJ_DELETESYNC,
    GJ_GETSTRING, GJ_GETPARAMETER, GJ_GETACTIVEUNIFORM, GJ_GETACTIVEATTRIB, GJ_GETSHADERSOURCE,
    GJ_CREATESHADER,
    GJ_PROGPARAM,   // (prog, pname) -> ACTIVE_UNIFORMS / ACTIVE_ATTRIBUTES / ACTIVE_UNIFORM_BLOCKS count
};

NATIVE(n_gl_new) {
    struct wjs* js = JSX(ctx);
    UNUSED_THIS;
    if (!js->glc) {
        js->glc = (struct wgljs*)w_malloc(sizeof(struct wgljs) * GL_MAX);
        if (!js->glc) return ojs_int(0);
        memset(js->glc, 0, sizeof(struct wgljs) * GL_MAX);
        for (int i = 0; i < GL_MAX; i++) js->glc[i].node = -1;
    }
    int slot = -1;
    for (int i = 0; i < GL_MAX; i++)
        if (!js->glc[i].c) { slot = i; break; }
    if (slot < 0) return ojs_int(0);
    int w = ni(ctx, argc, argv, 0, 300), h = ni(ctx, argc, argv, 1, 150);
    int alpha = ni(ctx, argc, argv, 2, 1), depth = ni(ctx, argc, argv, 3, 1);
    int stencil = ni(ctx, argc, argv, 4, 0), premul = ni(ctx, argc, argv, 5, 1);
    int preserve = ni(ctx, argc, argv, 6, 0);
    if (w < 1 || h < 1 || (size_t)w * h > 8u * 1024 * 1024) return ojs_int(0);
    struct wgl_ctx* c = wgl_new(w, h, alpha, depth, stencil, premul, preserve);
    if (!c) return ojs_int(0);
    struct wcv* out = wcv_new(w, h);
    if (!out) { wgl_free(c); return ojs_int(0); }
    c->out = out;
    js->glc[slot].c = c;
    js->glc[slot].out = out;
    js->glc[slot].node = -1;
    return ojs_int(slot + 1);
}

NATIVE(n_gl_free) {
    struct wjs* js = JSX(ctx);
    UNUSED_THIS;
    struct wgljs* s = find(js, ctx, argc, argv, 0);
    if (!s) return OJS_UNDEFINED;
    wgl_free(s->c);
    wcv_free(s->out);
    memset(s, 0, sizeof *s);
    s->node = -1;
    return OJS_UNDEFINED;
}

NATIVE(n_gl_resize) {
    struct wjs* js = JSX(ctx);
    UNUSED_THIS;
    struct wgljs* s = find(js, ctx, argc, argv, 0);
    if (!s) return OJS_UNDEFINED;
    int w = ni(ctx, argc, argv, 1, 300), h = ni(ctx, argc, argv, 2, 150);
    if (w >= 1 && h >= 1 && (size_t)w * h <= 8u * 1024 * 1024) {
        wgl_resize(s->c, w, h);
        wcv_resize(s->out, w, h);
    }
    return OJS_UNDEFINED;
}

NATIVE(n_gl_bindnode) {
    struct wjs* js = JSX(ctx);
    UNUSED_THIS;
    struct wgljs* s = find(js, ctx, argc, argv, 0);
    if (!s) return OJS_UNDEFINED;
    int32_t node = -1;
    if (argc > 1 && ojs_to_int32(ctx, &node, argv[1]) < 0) node = -1;
    s->node = node;
    s->published = 0;
    return OJS_UNDEFINED;
}

// the dispatch native: glOp(id, op, ...)
NATIVE(n_gl_op) {
    struct wjs* js = JSX(ctx);
    UNUSED_THIS;
    struct wgljs* gs = find(js, ctx, argc, argv, 0);
    if (!gs) return OJS_NULL;
    struct wgl_ctx* c = gs->c;
    int op = ni(ctx, argc, argv, 1, 0);
    // args start at argv[2]
    int ac = argc - 2;
    ojsv* av = argc > 2 ? argv + 2 : 0;
    (void)ac; (void)av;
    switch (op) {
    case GJ_SHADERSOURCE: {
        struct wgl_shader* s = wgl_sh_of(c, nu(ctx, ac, av, 0, 0));
        size_t len = 0;
        const uint8_t* src = u8(ctx, av[1], &len);
        char* cs = 0;
        if (!src && s) {
            cs = ojs_to_cstring(ctx, av[1], &len);
            src = (const uint8_t*)cs;
        }
        int ok = s && src ? wgl_shader_source(c, s, (const char*)src, len) : 0;
        if (cs) ojs_free_cstring(ctx, cs);
        return ojs_bool(ok);
    }
    case GJ_COMPILE: {
        struct wgl_shader* s = wgl_sh_of(c, nu(ctx, ac, av, 0, 0));
        if (!s) return ojs_bool(0);
        return ojs_bool(wgl_compile_shader(c, s));
    }
    case GJ_GETSHADERLOG: {
        struct wgl_shader* s = wgl_sh_of(c, nu(ctx, ac, av, 0, 0));
        if (!s) return ojs_string_len(ctx, "", 0);
        return ojs_string_len(ctx, s->log, strlen(s->log));
    }
    case GJ_DELETESHADER: {
        struct wgl_shader* s = wgl_sh_of(c, nu(ctx, ac, av, 0, 0));
        if (s) wgl_delete_shader(c, s);
        return OJS_UNDEFINED;
    }
    case GJ_CREATEPROGRAM: {
        struct wgl_program* p = wgl_new_program(c);
        return p ? ojs_number(p->name) : ojs_int(0);
    }
    case GJ_ATTACH: {
        struct wgl_program* p = wgl_prog_of(c, nu(ctx, ac, av, 0, 0));
        struct wgl_shader* s = wgl_sh_of(c, nu(ctx, ac, av, 1, 0));
        if (!p || !s) return OJS_UNDEFINED;
        if (s->type == 0x8B31) p->vs = s; else p->fs = s;
        return OJS_UNDEFINED;
    }
    case GJ_LINK: {
        struct wgl_program* p = wgl_prog_of(c, nu(ctx, ac, av, 0, 0));
        if (!p) return ojs_bool(0);
        return ojs_bool(wgl_link_program(c, p));
    }
    case GJ_GETPROGLOG: {
        struct wgl_program* p = wgl_prog_of(c, nu(ctx, ac, av, 0, 0));
        if (!p) return ojs_string_len(ctx, "", 0);
        return ojs_string_len(ctx, p->p.log, strlen(p->p.log));
    }
    case GJ_USEPROGRAM: wgl_use_program(c, nu(ctx, ac, av, 0, 0)); return OJS_UNDEFINED;
    case GJ_DELETEPROG: {
        struct wgl_program* p = wgl_prog_of(c, nu(ctx, ac, av, 0, 0));
        if (p) { p->used = 0; wgl_prog_free(&p->p); }
        return OJS_UNDEFINED;
    }
    case GJ_GENBUFFER: { struct wgl_buf* b = wgl_new_buf(c); return b ? ojs_number(b->name) : ojs_int(0); }
    case GJ_BINDBUFFER: wgl_bind_buffer(c, ni(ctx, ac, av, 0, 0), nu(ctx, ac, av, 1, 0)); return OJS_UNDEFINED;
    case GJ_BUFFERDATA: {
        struct wgl_buf* b = wgl_buf_of(c, nu(ctx, ac, av, 0, 0));
        if (!b) return OJS_UNDEFINED;
        size_t len = 0;
        const uint8_t* d = u8(ctx, av[1], &len);
        size_t size = (size_t)num(ctx, ac, av, 2, (double)len);
        wgl_buffer_data(c, b, size, d, ni(ctx, ac, av, 3, 0x88E4));
        return OJS_UNDEFINED;
    }
    case GJ_BUFFERSUB: {
        struct wgl_buf* b = wgl_buf_of(c, nu(ctx, ac, av, 0, 0));
        if (!b || !b->data) return OJS_UNDEFINED;
        size_t len = 0;
        const uint8_t* d = u8(ctx, av[1], &len);
        size_t off = (size_t)num(ctx, ac, av, 2, 0);
        if (off + len <= b->size && d) memcpy(b->data + off, d, len);
        return OJS_UNDEFINED;
    }
    case GJ_DELETEBUFFER: { struct wgl_buf* b = wgl_buf_of(c, nu(ctx, ac, av, 0, 0)); if (b) { b->used = 0; w_free(b->data); b->data = 0; b->size = 0; b->cap = 0; } return OJS_UNDEFINED; }
    case GJ_CREATEVAO: { struct wgl_vao* v = wgl_new_vao(c); return v ? ojs_number(v->name) : ojs_int(0); }
    case GJ_BINDVAO: {
        uint32_t name = nu(ctx, ac, av, 0, 0);
        if (name == 0) { c->vao = wgl_vao_of(c, 0); return OJS_UNDEFINED; }
        struct wgl_vao* v = wgl_vao_of(c, name);
        if (v) c->vao = v;
        return OJS_UNDEFINED;
    }
    case GJ_DELETEVAO: { struct wgl_vao* v = wgl_vao_of(c, nu(ctx, ac, av, 0, 0)); if (v) v->used = 0; return OJS_UNDEFINED; }
    case GJ_ATTRIBPTR: {
        struct wgl_vao* v = c->vao;
        if (v) wgl_vertexattribptr(c, v, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 4), ni(ctx, ac, av, 2, 0x1406),
                                   ni(ctx, ac, av, 3, 0), ni(ctx, ac, av, 4, 0), (size_t)num(ctx, ac, av, 5, 0), (size_t)num(ctx, ac, av, 6, 0));
        return OJS_UNDEFINED;
    }
    case GJ_ENABLEATTRIB: if (c->vao) wgl_enableattrib(c, c->vao, ni(ctx, ac, av, 0, 0), 1); return OJS_UNDEFINED;
    case GJ_DISABLEATTRIB: if (c->vao) wgl_enableattrib(c, c->vao, ni(ctx, ac, av, 0, 0), 0); return OJS_UNDEFINED;
    case GJ_ATTRIBDIV: if (c->vao) wgl_vertexattribdiv(c, c->vao, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0)); return OJS_UNDEFINED;
    case GJ_ATTRIB4F: if (c->vao) wgl_vertexattrib4f(c, c->vao, ni(ctx, ac, av, 0, 0), (float)num(ctx, ac, av, 1, 0), (float)num(ctx, ac, av, 2, 0), (float)num(ctx, ac, av, 3, 0), (float)num(ctx, ac, av, 4, 1)); return OJS_UNDEFINED;
    case GJ_CREATETEX: { struct wgl_tex* t = wgl_new_tex(c); return t ? ojs_number(t->name) : ojs_int(0); }
    case GJ_BINDTEX: wgl_bind_texture(c, ni(ctx, ac, av, 0, 0x0DE1), nu(ctx, ac, av, 1, 0)); return OJS_UNDEFINED;
    case GJ_ACTIVETEX: wgl_activetexture(c, ni(ctx, ac, av, 0, 0x84C0)); return OJS_UNDEFINED;
    case GJ_TEXIMAGE2D: {
        struct wgl_tex* t = wgl_tex_of(c, nu(ctx, ac, av, 0, 0));
        if (!t) return ojs_bool(0);
        int ifmt = ni(ctx, ac, av, 1, 0), level = ni(ctx, ac, av, 2, 0);
        int w = ni(ctx, ac, av, 3, 0), h = ni(ctx, ac, av, 4, 0);
        int fmt = ni(ctx, ac, av, 5, 0), type = ni(ctx, ac, av, 6, 0);
        size_t len = 0;
        const uint8_t* d = ac > 7 ? u8(ctx, av[7], &len) : 0;
        // PBO: pixels may be a byte offset into the unpack buffer
        if (!d && c->pix_unpack_buf) {
            struct wgl_buf* pb = wgl_buf_of(c, (uint32_t)c->pix_unpack_buf);
            if (pb) d = pb->data + (size_t)num(ctx, ac, av, 7, 0);
        }
        return ojs_bool(wgl_teximage(c, t, ifmt, level, 0, w, h, 1, fmt, type, d));
    }
    case GJ_TEXSUB2D: {
        struct wgl_tex* t = wgl_tex_of(c, nu(ctx, ac, av, 0, 0));
        if (!t) return ojs_bool(0);
        size_t len = 0;
        const uint8_t* d = u8(ctx, av[6], &len);
        return ojs_bool(wgl_texsubimage(c, t, ni(ctx, ac, av, 1, 0), 0, ni(ctx, ac, av, 2, 0), ni(ctx, ac, av, 3, 0), 0,
                                        ni(ctx, ac, av, 4, 0), ni(ctx, ac, av, 5, 0), 1, ni(ctx, ac, av, 7, 0), ni(ctx, ac, av, 8, 0), d));
    }
    case GJ_TEXPARAMI: {
        struct wgl_tex* t = wgl_tex_of(c, nu(ctx, ac, av, 0, 0));
        if (t) wgl_texparam(c, t, ni(ctx, ac, av, 1, 0), ni(ctx, ac, av, 2, 0));
        return OJS_UNDEFINED;
    }
    case GJ_TEXPARAMF: {
        struct wgl_tex* t = wgl_tex_of(c, nu(ctx, ac, av, 0, 0));
        if (t) wgl_texparam(c, t, ni(ctx, ac, av, 1, 0), (int)num(ctx, ac, av, 2, 0));
        return OJS_UNDEFINED;
    }
    case GJ_GENMIPMAP: { struct wgl_tex* t = wgl_tex_of(c, nu(ctx, ac, av, 0, 0)); if (t) wgl_tex_genmipmap(t); return OJS_UNDEFINED; }
    case GJ_PIXELSTORE: wgl_pixelstorei(c, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0)); return OJS_UNDEFINED;
    case GJ_DELETETEX: { struct wgl_tex* t = wgl_tex_of(c, nu(ctx, ac, av, 0, 0)); if (t) { t->used = 0; for (int l = 0; l < WGL_MAX_LEVELS; l++) { w_free(t->lv[l].data); t->lv[l].data = 0; } } return OJS_UNDEFINED; }
    case GJ_CREATEFBO: { struct wgl_fbo* f = wgl_new_fbo(c); return f ? ojs_number(f->name) : ojs_int(0); }
    case GJ_BINDFBO: wgl_bind_fbo(c, ni(ctx, ac, av, 0, 0x8D40), nu(ctx, ac, av, 1, 0)); return OJS_UNDEFINED;
    case GJ_FBTEX2D: {
        struct wgl_fbo* f = wgl_fbo_of(c, nu(ctx, ac, av, 0, 0));
        struct wgl_tex* t = wgl_tex_of(c, nu(ctx, ac, av, 2, 0));
        if (f) wgl_fb_attach(c, f, ni(ctx, ac, av, 1, 0x8CE0), t ? 1 : 0, t ? (int)t->name : 0, ni(ctx, ac, av, 3, 0), 0);
        return OJS_UNDEFINED;
    }
    case GJ_FBRB: {
        struct wgl_fbo* f = wgl_fbo_of(c, nu(ctx, ac, av, 0, 0));
        struct wgl_rb* rb = wgl_rb_of(c, nu(ctx, ac, av, 2, 0));
        if (f) wgl_fb_attach(c, f, ni(ctx, ac, av, 1, 0x8CE0), rb ? 2 : 0, rb ? (int)rb->name : 0, 0, 0);
        return OJS_UNDEFINED;
    }
    case GJ_FBCREATE_RB: { struct wgl_rb* rb = wgl_new_rb(c); return rb ? ojs_number(rb->name) : ojs_int(0); }
    case GJ_RBSTORE: {
        struct wgl_rb* rb = wgl_rb_of(c, nu(ctx, ac, av, 0, 0));
        if (!rb) return ojs_bool(0);
        return ojs_bool(wgl_rb_storage(c, rb, ni(ctx, ac, av, 1, 0), ni(ctx, ac, av, 2, 0), ni(ctx, ac, av, 3, 0), ni(ctx, ac, av, 4, 1)));
    }
    case GJ_CHECKFB: {
        struct wgl_fbo* f = wgl_fbo_of(c, nu(ctx, ac, av, 0, 0));
        return ojs_int(f ? wgl_fb_status(c, f) : 0);
    }
    case GJ_DELETEFBO: { struct wgl_fbo* f = wgl_fbo_of(c, nu(ctx, ac, av, 0, 0)); if (f) f->used = 0; return OJS_UNDEFINED; }
    case GJ_VIEWPORT: wgl_viewport(c, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0), ni(ctx, ac, av, 2, 0), ni(ctx, ac, av, 3, 0)); return OJS_UNDEFINED;
    case GJ_SCISSOR: wgl_scissor(c, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0), ni(ctx, ac, av, 2, 0), ni(ctx, ac, av, 3, 0)); return OJS_UNDEFINED;
    case GJ_ENABLE: wgl_enable(c, ni(ctx, ac, av, 0, 0)); return OJS_UNDEFINED;
    case GJ_DISABLE: wgl_disable(c, ni(ctx, ac, av, 0, 0)); return OJS_UNDEFINED;
    case GJ_CLEARCOLOR: wgl_clearcolor(c, (float)num(ctx, ac, av, 0, 0), (float)num(ctx, ac, av, 1, 0), (float)num(ctx, ac, av, 2, 0), (float)num(ctx, ac, av, 3, 0)); return OJS_UNDEFINED;
    case GJ_CLEARDEPTH: wgl_cleardepth(c, (float)num(ctx, ac, av, 0, 1)); return OJS_UNDEFINED;
    case GJ_CLEARSTENCIL: wgl_clearstencil(c, ni(ctx, ac, av, 0, 0)); return OJS_UNDEFINED;
    case GJ_CLEAR: wgl_clear(c, nu(ctx, ac, av, 0, 0)); return OJS_UNDEFINED;
    case GJ_DRAWARRAYS: wgl_draw_arrays(c, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0), ni(ctx, ac, av, 2, 0)); return OJS_UNDEFINED;
    case GJ_DRAWELEMENTS: wgl_draw_elements(c, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0), ni(ctx, ac, av, 2, 0), (size_t)num(ctx, ac, av, 3, 0)); return OJS_UNDEFINED;
    case GJ_DRAWARRAYSI: wgl_draw_arrays_inst(c, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0), ni(ctx, ac, av, 2, 0), ni(ctx, ac, av, 3, 1)); return OJS_UNDEFINED;
    case GJ_DRAWELEMENTSI: wgl_draw_elements_inst(c, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0), ni(ctx, ac, av, 2, 0), (size_t)num(ctx, ac, av, 3, 0), ni(ctx, ac, av, 4, 1)); return OJS_UNDEFINED;
    case GJ_U1I: wgl_uniform1i(c, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0)); return OJS_UNDEFINED;
    case GJ_U2I: wgl_uniform2i(c, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0), ni(ctx, ac, av, 2, 0)); return OJS_UNDEFINED;
    case GJ_U3I: wgl_uniform3i(c, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0), ni(ctx, ac, av, 2, 0), ni(ctx, ac, av, 3, 0)); return OJS_UNDEFINED;
    case GJ_U4I: wgl_uniform4i(c, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0), ni(ctx, ac, av, 2, 0), ni(ctx, ac, av, 3, 0), ni(ctx, ac, av, 4, 0)); return OJS_UNDEFINED;
    case GJ_U1F: wgl_uniform1f(c, ni(ctx, ac, av, 0, 0), (float)num(ctx, ac, av, 1, 0)); return OJS_UNDEFINED;
    case GJ_U2F: wgl_uniform2f(c, ni(ctx, ac, av, 0, 0), (float)num(ctx, ac, av, 1, 0), (float)num(ctx, ac, av, 2, 0)); return OJS_UNDEFINED;
    case GJ_U3F: wgl_uniform3f(c, ni(ctx, ac, av, 0, 0), (float)num(ctx, ac, av, 1, 0), (float)num(ctx, ac, av, 2, 0), (float)num(ctx, ac, av, 3, 0)); return OJS_UNDEFINED;
    case GJ_U4F: wgl_uniform4f(c, ni(ctx, ac, av, 0, 0), (float)num(ctx, ac, av, 1, 0), (float)num(ctx, ac, av, 2, 0), (float)num(ctx, ac, av, 3, 0), (float)num(ctx, ac, av, 4, 0)); return OJS_UNDEFINED;
    case GJ_U1FV: case GJ_U2FV: case GJ_U3FV: case GJ_U4FV: {
        size_t n = 0;
        const float* v = f32(ctx, av[1], &n);
        int comps = op - GJ_U1FV + 1;
        if (v) uniform_set_pub(c, ni(ctx, ac, av, 0, 0), comps, (int)(n / comps), 0, v, 0, 0);
        return OJS_UNDEFINED;
    }
    case GJ_U1IV: case GJ_U2IV: case GJ_U3IV: case GJ_U4IV: {
        size_t n = 0;
        const int* v = s32(ctx, av[1], &n);
        int comps = op - GJ_U1IV + 1;
        if (v) uniform_set_pub(c, ni(ctx, ac, av, 0, 0), comps, (int)(n / comps), 0, 0, v, 1);
        return OJS_UNDEFINED;
    }
    case GJ_U1UIV: case GJ_U2UIV: case GJ_U3UIV: case GJ_U4UIV: {
        size_t n = 0;
        const int* v = s32(ctx, av[1], &n);
        int comps = op - GJ_U1UIV + 1;
        if (v) uniform_set_pub(c, ni(ctx, ac, av, 0, 0), comps, (int)(n / comps), 0, 0, v, 1);
        return OJS_UNDEFINED;
    }
    case GJ_UM2FV: case GJ_UM3FV: case GJ_UM4FV: case GJ_UM23FV: case GJ_UM32FV:
    case GJ_UM24FV: case GJ_UM42FV: case GJ_UM34FV: case GJ_UM43FV: {
        size_t n = 0;
        const float* v = f32(ctx, av[2], &n);
        int comps = 0;
        switch (op) {
        case GJ_UM2FV: comps = 4; break;
        case GJ_UM3FV: comps = 9; break;
        case GJ_UM4FV: comps = 16; break;
        case GJ_UM23FV: case GJ_UM32FV: comps = 6; break;
        case GJ_UM24FV: case GJ_UM42FV: comps = 8; break;
        default: comps = 12; break;
        }
        if (v) uniform_set_pub(c, ni(ctx, ac, av, 0, 0), comps, (int)(n / comps), ni(ctx, ac, av, 1, 0), v, 0, 0);
        return OJS_UNDEFINED;
    }
    case GJ_GETUNIFORMLOC: {
        struct wgl_program* p = wgl_prog_of(c, nu(ctx, ac, av, 0, 0));
        size_t len = 0;
        const char* name = "";
        char* cs = ojs_to_cstring(ctx, av[1], &len);
        if (cs) name = (const char*)cs;
        int r = p ? wgl_getunifloc(c, &p->p, name) : -1;
        if (cs) ojs_free_cstring(ctx, cs);
        return r >= 0 ? ojs_number(r) : OJS_NULL;
    }
    case GJ_GETATTRIBLOC: {
        struct wgl_program* p = wgl_prog_of(c, nu(ctx, ac, av, 0, 0));
        size_t len = 0;
        const char* name = "";
        char* cs = ojs_to_cstring(ctx, av[1], &len);
        if (cs) name = (const char*)cs;
        int r = p ? wgl_getattribloc(c, &p->p, name) : -1;
        if (cs) ojs_free_cstring(ctx, cs);
        return ojs_int(r);
    }
    case GJ_BLENDFUNC: wgl_blendfunc(c, ni(ctx, ac, av, 0, 1), ni(ctx, ac, av, 1, 0)); return OJS_UNDEFINED;
    case GJ_BLENDFUNCSEP: wgl_blendfuncsep(c, ni(ctx, ac, av, 0, 1), ni(ctx, ac, av, 1, 0), ni(ctx, ac, av, 2, 1), ni(ctx, ac, av, 3, 0)); return OJS_UNDEFINED;
    case GJ_BLENDCOLOR: wgl_blendcolor(c, (float)num(ctx, ac, av, 0, 0), (float)num(ctx, ac, av, 1, 0), (float)num(ctx, ac, av, 2, 0), (float)num(ctx, ac, av, 3, 0)); return OJS_UNDEFINED;
    case GJ_BLENDEQ: wgl_blendequation(c, ni(ctx, ac, av, 0, 0x8006)); return OJS_UNDEFINED;
    case GJ_BLENDEQSEP: wgl_blendequationsep(c, ni(ctx, ac, av, 0, 0x8006), ni(ctx, ac, av, 1, 0x8006)); return OJS_UNDEFINED;
    case GJ_DEPTHFUNC: wgl_depthfunc(c, ni(ctx, ac, av, 0, 0x201)); return OJS_UNDEFINED;
    case GJ_DEPTHMASK: wgl_depthmask(c, ni(ctx, ac, av, 0, 1)); return OJS_UNDEFINED;
    case GJ_STENCILFUNC: wgl_stencilfunc(c, ni(ctx, ac, av, 0, 0x207), ni(ctx, ac, av, 1, 0), nu(ctx, ac, av, 2, 0xFF)); return OJS_UNDEFINED;
    case GJ_STENCILFUNCSEP: wgl_stencilfuncsep(c, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0x207), ni(ctx, ac, av, 2, 0), nu(ctx, ac, av, 3, 0xFF)); return OJS_UNDEFINED;
    case GJ_STENCILOP: wgl_stencilop(c, ni(ctx, ac, av, 0, 0x1E00), ni(ctx, ac, av, 1, 0x1E00), ni(ctx, ac, av, 2, 0x1E00)); return OJS_UNDEFINED;
    case GJ_STENCILOPSEP: wgl_stencilopsep(c, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0x1E00), ni(ctx, ac, av, 2, 0x1E00), ni(ctx, ac, av, 3, 0x1E00)); return OJS_UNDEFINED;
    case GJ_STENCILMASK: wgl_stencilmask(c, nu(ctx, ac, av, 0, 0xFF)); return OJS_UNDEFINED;
    case GJ_STENCILMASKSEP: wgl_stencilmasksep(c, ni(ctx, ac, av, 0, 0), nu(ctx, ac, av, 1, 0xFF)); return OJS_UNDEFINED;
    case GJ_CULLFACE: wgl_cullface(c, ni(ctx, ac, av, 0, 0x405)); return OJS_UNDEFINED;
    case GJ_FRONTFACE: wgl_frontface(c, ni(ctx, ac, av, 0, 0x901)); return OJS_UNDEFINED;
    case GJ_COLORMASK: wgl_colormask(c, ni(ctx, ac, av, 0, 1), ni(ctx, ac, av, 1, 1), ni(ctx, ac, av, 2, 1), ni(ctx, ac, av, 3, 1)); return OJS_UNDEFINED;
    case GJ_DEPTHRANGE: wgl_depthrange(c, (float)num(ctx, ac, av, 0, 0), (float)num(ctx, ac, av, 1, 1)); return OJS_UNDEFINED;
    case GJ_POLYGONOFFSET: wgl_polygonoffset(c, (float)num(ctx, ac, av, 0, 0), (float)num(ctx, ac, av, 1, 0)); return OJS_UNDEFINED;
    case GJ_LOGICOP: wgl_logicop(c, ni(ctx, ac, av, 0, 0x1503)); return OJS_UNDEFINED;
    case GJ_LINEWIDTH: wgl_linewidth(c, (float)num(ctx, ac, av, 0, 1)); return OJS_UNDEFINED;
    case GJ_PRIMRESTART: wgl_primrestart(c, nu(ctx, ac, av, 0, 0)); return OJS_UNDEFINED;
    case GJ_READPIXELS: {
        int x = ni(ctx, ac, av, 0, 0), y = ni(ctx, ac, av, 1, 0), w = ni(ctx, ac, av, 2, 0), h = ni(ctx, ac, av, 3, 0);
        size_t len = 0;
        uint8_t* d = (uint8_t*)ojs_bytes(ctx, av[6], &len);
        if (d) wgl_read_pixels(c, x, y, w, h, ni(ctx, ac, av, 4, 0x1908), ni(ctx, ac, av, 5, 0x1401), d);
        return OJS_UNDEFINED;
    }
    case GJ_GETERROR: return ojs_int(wgl_geterror(c));
    case GJ_CREATEQUERY: { struct wgl_query* q = wgl_new_query(c); return q ? ojs_number(q->name) : ojs_int(0); }
    case GJ_BEGINQ: { struct wgl_query* q = wgl_q_of(c, nu(ctx, ac, av, 0, 0)); if (q) wgl_begin_query(c, q, ni(ctx, ac, av, 1, 0)); return OJS_UNDEFINED; }
    case GJ_ENDQ: { struct wgl_query* q = wgl_q_of(c, nu(ctx, ac, av, 0, 0)); if (q) wgl_end_query(c, q); return OJS_UNDEFINED; }
    case GJ_DELETEQ: { struct wgl_query* q = wgl_q_of(c, nu(ctx, ac, av, 0, 0)); if (q) q->used = 0; return OJS_UNDEFINED; }
    case GJ_GETQUERYPARAM: {
        struct wgl_query* q = wgl_q_of(c, nu(ctx, ac, av, 0, 0));
        if (!q) return OJS_NULL;
        return q->ready ? ojs_bool(q->result != 0) : OJS_NULL;
    }
    case GJ_BINDUBO: wgl_bindubobase(c, ni(ctx, ac, av, 0, 0), nu(ctx, ac, av, 1, 0), (size_t)num(ctx, ac, av, 2, 0), (size_t)num(ctx, ac, av, 3, 0)); return OJS_UNDEFINED;
    case GJ_DRAWBUFFERS: {
        struct wgl_fbo* f = wgl_fbo_of(c, (uint32_t)c->draw_fbo);
        if (f) for (int i = 0; i < ac && i < WGL_MAX_ATTS; i++) f->colorbuf[i] = ni(ctx, ac, av, i, 0) != 0;
        return OJS_UNDEFINED;
    }
    case GJ_READBUFFER: {
        struct wgl_fbo* f = wgl_fbo_of(c, (uint32_t)c->read_fbo);
        if (f) f->readbuf = ni(ctx, ac, av, 0, 0);
        return OJS_UNDEFINED;
    }
    case GJ_BLITFB:
        wgl_blit(c, ni(ctx, ac, av, 0, 0), ni(ctx, ac, av, 1, 0), ni(ctx, ac, av, 2, 0), ni(ctx, ac, av, 3, 0),
                 ni(ctx, ac, av, 4, 0), ni(ctx, ac, av, 5, 0), ni(ctx, ac, av, 6, 0), ni(ctx, ac, av, 7, 0),
                 nu(ctx, ac, av, 8, 0), ni(ctx, ac, av, 9, 0x2600));
        return OJS_UNDEFINED;
    case GJ_CREATESAMPLER: { struct wgl_sampler* s = wgl_new_sampler(c); return s ? ojs_number(s->name) : ojs_int(0); }
    case GJ_BINDSAMPLER: wgl_bind_sampler(c, ni(ctx, ac, av, 0, 0), nu(ctx, ac, av, 1, 0)); return OJS_UNDEFINED;
    case GJ_DELETESAMPLER: { struct wgl_sampler* s = wgl_samp_of(c, nu(ctx, ac, av, 0, 0)); if (s) s->used = 0; return OJS_UNDEFINED; }
    case GJ_TEXSTORAGE2D: {
        struct wgl_tex* t = wgl_tex_of(c, nu(ctx, ac, av, 0, 0));
        if (!t) return ojs_bool(0);
        int wf = wgl_ifmt_from_gl(ni(ctx, ac, av, 1, 0));
        if (!wf) return ojs_bool(0);
        int levels = ni(ctx, ac, av, 2, 1), w = ni(ctx, ac, av, 3, 0), h = ni(ctx, ac, av, 4, 0);
        const struct wgl_fmt* fm = &wgl_fmt_tab[wf];
        int ok = 1;
        t->immutable = 1;
        t->levels = levels;
        t->fmt = wf;
        for (int l = 0; l < levels && ok; l++) {
            int lw = w >> l ? (w >> l) : 1, lh = h >> l ? (h >> l) : 1;
            size_t bytes = (size_t)((lw + fm->blockw - 1) / fm->blockw) * ((lh + fm->blockh - 1) / fm->blockh) * fm->bytes;
            if (t->lv[l].bytes < bytes || !t->lv[l].data) {
                w_free(t->lv[l].data);
                t->lv[l].data = (uint8_t*)w_malloc(bytes);
                if (!t->lv[l].data) { ok = 0; break; }
            }
            t->lv[l].w = lw;
            t->lv[l].h = lh;
            t->lv[l].d = 1;
            t->lv[l].bytes = (uint32_t)bytes;
            memset(t->lv[l].data, 0, bytes);
        }
        return ojs_bool(ok);
    }
    case GJ_FENCESYNC: return ojs_number(1);   // syncs are trivially signaled
    case GJ_CLIENTWAITSYNC: return ojs_int(0x911D);   // ALREADY_SIGNALED
    case GJ_DELETESYNC: return OJS_UNDEFINED;
    case GJ_GETSTRING: return ojs_string_len(ctx, "", 0);   // (strings handled in JS)
    case GJ_GETPARAMETER: return ojs_int(wgl_get_parameter_i(c, ni(ctx, ac, av, 0, 0)));
    case GJ_GETACTIVEUNIFORM: {
        struct wgl_program* p = wgl_prog_of(c, nu(ctx, ac, av, 0, 0));
        int idx = ni(ctx, ac, av, 1, 0);
        if (!p || idx < 0 || idx >= p->p.nun) return OJS_NULL;
        // packed "name|type|size" (the prelude splits it)
        char pk[96];
        int k = 0;
        const char* nm2 = p->p.uni[idx].name;
        while (nm2[k] && k < 80) { pk[k] = nm2[k]; k++; }
        pk[k++] = '|';
        int v2 = p->p.uni[idx].type, di = 0;
        char nb[16]; nb[15] = 0; di = 15;
        do { nb[--di] = (char)('0' + v2 % 10); v2 /= 10; } while (v2);
        for (int q = di; q < 15; q++) pk[k++] = nb[q];
        pk[k++] = '|';
        v2 = p->p.uni[idx].size; di = 15;
        do { nb[--di] = (char)('0' + v2 % 10); v2 /= 10; } while (v2);
        for (int q = di; q < 15; q++) pk[k++] = nb[q];
        pk[k] = 0;
        return ojs_string_len(ctx, pk, (size_t)k);
    }
    case GJ_GETACTIVEATTRIB: {
        struct wgl_program* p = wgl_prog_of(c, nu(ctx, ac, av, 0, 0));
        int idx = ni(ctx, ac, av, 1, 0);
        if (!p || idx < 0 || idx >= p->p.nat) return OJS_NULL;
        char pk[96];
        int k = 0;
        const char* nm2 = p->p.at[idx].name;
        while (nm2[k] && k < 80) { pk[k] = nm2[k]; k++; }
        pk[k++] = '|';
        int v2 = p->p.at[idx].type, di = 0;
        char nb[16]; nb[15] = 0; di = 15;
        do { nb[--di] = (char)('0' + v2 % 10); v2 /= 10; } while (v2);
        for (int q = di; q < 15; q++) pk[k++] = nb[q];
        pk[k++] = '|';
        v2 = p->p.at[idx].size; di = 15;
        do { nb[--di] = (char)('0' + v2 % 10); v2 /= 10; } while (v2);
        for (int q = di; q < 15; q++) pk[k++] = nb[q];
        pk[k] = 0;
        return ojs_string_len(ctx, pk, (size_t)k);
    }
    case GJ_PROGPARAM: {
        struct wgl_program* p = wgl_prog_of(c, nu(ctx, ac, av, 0, 0));
        if (!p || !p->p.linked) return ojs_int(0);
        int pn2 = ni(ctx, ac, av, 1, 0);
        if (pn2 == 0x8B86) return ojs_int(p->p.nun);         // ACTIVE_UNIFORMS
        if (pn2 == 0x8B89) return ojs_int(p->p.nat);         // ACTIVE_ATTRIBUTES
        if (pn2 == 0x8A3D) return ojs_int(p->p.nubo);        // ACTIVE_UNIFORM_BLOCKS
        return ojs_int(0);
    }
    case GJ_GETSHADERSOURCE: {
        struct wgl_shader* s = wgl_sh_of(c, nu(ctx, ac, av, 0, 0));
        if (!s || !s->src) return OJS_NULL;
        return ojs_string_len(ctx, s->src, strlen(s->src));
    }
    case GJ_CREATESHADER: {
        struct wgl_shader* s = wgl_new_shader(c, ni(ctx, ac, av, 0, 0x8B31));
        return s ? ojs_number(s->name) : ojs_int(0);
    }
    }
    return OJS_NULL;
}

static const struct ojs_func_entry gl_funcs[] = {
    { "glNew", n_gl_new, 7 }, { "glFree", n_gl_free, 1 }, { "glResize", n_gl_resize, 3 },
    { "glBindNode", n_gl_bindnode, 2 }, { "glOp", n_gl_op, 2 },
};

void wjs_gl_install(struct wjs* js, ojsv natives) {
    ojs_set_functions(js->J, natives, gl_funcs, (int)(sizeof gl_funcs / sizeof gl_funcs[0]));
}

void wjs_gl_free(struct wjs* js) {
    if (!js->glc) return;
    for (int i = 0; i < GL_MAX; i++) {
        if (js->glc[i].c) { wgl_free(js->glc[i].c); js->glc[i].c = 0; }
        if (js->glc[i].out) { wcv_free(js->glc[i].out); js->glc[i].out = 0; }
    }
    w_free(js->glc);
    js->glc = 0;
}

// publish GL drawing buffers into their bound canvas elements (called with the media poll)
int wjs_gl_poll(struct wjs* js, struct wjs_rect* out, int max, int* n) {
    int relayout = 0;
    if (!js || js->dead || !js->glc || !js->doc) return 0;
    for (int i = 0; i < GL_MAX; i++) {
        struct wgljs* s = &js->glc[i];
        if (!s->c || s->node < 0) continue;
        wgl_publish(s->c);
        unsigned ser = wcv_serial(s->out);
        int w = wcv_width(s->out), h = wcv_height(s->out);
        if (ser == s->published && w == s->published_w && h == s->published_h) continue;
        s->published = ser;
        s->published_w = w;
        s->published_h = h;
        if (wdoc_canvas_set(js->doc, s->node, wcv_pixels(s->out), w, h)) { relayout = 1; continue; }
        int dx, dy, dw, dh, fixed;
        if (!wdoc_video_dest(js->doc, s->node, &dx, &dy, &dw, &dh, &fixed) || dw <= 0 || dh <= 0) continue;
        if (*n < max) { out[*n].x = dx; out[*n].y = dy; out[*n].w = dw; out[*n].h = dh; out[*n].fixed = fixed; (*n)++; }
    }
    return relayout;
}
