// test_gl.c — host test for the software GL engine: compiles GLSL ES 3.00 shaders, draws
// primitives through the full pipeline (VS exec, clip, rasterize, FS exec, depth/blend), and
// asserts on pixels. Build: make host-tests (target t_gl).
#include <stdio.h>
#include <stdlib.h>
#include "web/wgl.h"
struct wcv;   // opaque: only the publish-path stubs below touch it

static void* g_alloc_ptr[64];
static int g_alloc_n;
static void* w_malloc_hook(size_t n) { return malloc(n); }
static void w_free_hook(void* p) { free(p); }

// wcanvas publish-path stubs (wgl_publish is not exercised in this test)
int wcv_width(const void* c) { (void)c; return 0; }
int wcv_height(const void* c) { (void)c; return 0; }
int wcv_resize(void* c, int w, int h) { (void)c; (void)w; (void)h; return 1; }
void* wcv_pixels(void* c) { (void)c; return 0; }
unsigned wcv_serial(const void* c) { (void)c; return 0; }
void wcv_touch(void* c) { (void)c; }

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s (line %d)\n", msg, __LINE__); fails++; } else printf("ok: %s\n", msg); } while (0)

static uint32_t px_at(const uint8_t* buf, int w, int x, int y) {
    const uint8_t* p = buf + ((size_t)y * w + x) * 4;
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24);
}

// current drawing buffer readback (RGBA bytes)
static void readback(struct wgl_ctx* c, uint8_t* out) {
    wgl_read_pixels(c, 0, 0, c->w, c->h, 0x1908, 0x1401, out);
}

int main(void) {
    struct wgl_ctx* c = wgl_new(64, 64, 1, 1, 0, 0, 0);
    CHECK(c != 0, "context created");

    // ---- shaders: a vertex shader with a matrix uniform + a fragment shader with a uniform color
    static const char* vs =
        "#version 300 es\n"
        "in vec3 a_pos;\n"
        "uniform mat4 u_mvp;\n"
        "out vec4 v_color;\n"
        "void main() {\n"
        "    gl_Position = u_mvp * vec4(a_pos, 1.0);\n"
        "    v_color = vec4(a_pos * 0.5 + 0.5, 1.0);\n"
        "}\n";
    static const char* fs =
        "#version 300 es\n"
        "precision mediump float;\n"
        "in vec4 v_color;\n"
        "uniform vec4 u_mul;\n"
        "out vec4 o_col;\n"
        "void main() {\n"
        "    o_col = v_color * u_mul;\n"
        "}\n";

    struct wgl_shader* vsh = wgl_new_shader(c, 0x8B31);
    struct wgl_shader* fsh = wgl_new_shader(c, 0x8B30);
    wgl_shader_source(c, vsh, vs, strlen(vs));
    wgl_shader_source(c, fsh, fs, strlen(fs));
    CHECK(wgl_compile_shader(c, vsh), "vertex shader compiles");
    if (!vsh->compiled) printf("  vs log: %s\n", vsh->log);
    CHECK(wgl_compile_shader(c, fsh), "fragment shader compiles");
    if (!fsh->compiled) printf("  fs log: %s\n", fsh->log);

    struct wgl_program* prog = wgl_new_program(c);
    prog->vs = vsh;
    prog->fs = fsh;
    int linked = wgl_link_program(c, prog);
    CHECK(linked, "program links");
    if (!linked) printf("  link log: %s\n", prog->p.log);

    wgl_use_program(c, prog->name);

    // uniforms
    int loc_mvp = wgl_getunifloc(c, &prog->p, "u_mvp");
    int loc_mul = wgl_getunifloc(c, &prog->p, "u_mul");
    CHECK(loc_mvp >= 0, "u_mvp located");
    CHECK(loc_mul >= 0, "u_mul located");
    float ident[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    wgl_uniformmatrix4fv(c, loc_mvp, 1, 0, ident);
    float one[4] = { 1, 1, 1, 1 };
    wgl_uniform4fv(c, loc_mul, 1, one);

    // buffer + VAO
    float verts[9] = {
        -0.8f, -0.8f, 0.0f,
         0.8f, -0.8f, 0.0f,
         0.0f,  0.8f, 0.0f,
    };
    struct wgl_buf* vbo = wgl_new_buf(c);
    wgl_buffer_data(c, vbo, sizeof verts, verts, 0x88E4);
    struct wgl_vao* vao = c->vao;
    wgl_bind_buffer(c, 0x8892, vbo->name);
    wgl_vertexattribptr(c, vao, wgl_getattribloc(c, &prog->p, "a_pos"), 3, 0x1406, 0, 0, 12, 0);

    // clear + draw
    wgl_clearcolor(c, 0.0f, 0.0f, 0.0f, 1.0f);
    wgl_clear(c, 0x00004000);
    wgl_viewport(c, 0, 0, 64, 64);
    wgl_draw_arrays(c, 0x0004, 0, 3);

    uint8_t fb[64 * 64 * 4];
    readback(c, fb);
    uint32_t center = px_at(fb, 64, 32, 20);
    uint32_t corner = px_at(fb, 64, 1, 1);
    printf("  debug: center=%08x corner=%08x\n", center, corner);
    // v_color = vec4(a_pos * 0.5 + 0.5, 1.0); at (32,20) a_pos = (0, -0.359) so the
    // perspective-correct interpolation must give r = 0.5, g = 0.32, b = 0.5 (x255)
    CHECK((center & 255) >= 120 && (center & 255) <= 140 && (center >> 8 & 255) >= 72 &&
              (center >> 8 & 255) <= 92 && (center >> 16 & 255) >= 120 && (center >> 16 & 255) <= 140,
          "triangle center interpolates v_color (r,g,b)");
    CHECK(corner == 0xFF000000u, "corner is the clear color");

    // ---- depth test: draw a far triangle first, then a near one over it
    wgl_enable(c, 0x0B71);
    float zfar[9] = { -0.8f, -0.8f, -0.5f, 0.8f, -0.8f, -0.5f, 0.0f, 0.8f, -0.5f };
    float znear[9] = { -0.4f, -0.4f, 0.5f, 0.4f, -0.4f, 0.5f, 0.0f, 0.2f, 0.5f };
    struct wgl_buf* vb2 = wgl_new_buf(c);
    wgl_buffer_data(c, vb2, sizeof zfar, zfar, 0x88E4);
    wgl_bind_buffer(c, 0x8892, vb2->name);
    wgl_vertexattribptr(c, vao, 0, 3, 0x1406, 0, 0, 12, 0);
    wgl_clear(c, 0x00004100);
    wgl_draw_arrays(c, 0x0004, 0, 3);
    struct wgl_buf* vb3 = wgl_new_buf(c);
    wgl_buffer_data(c, vb3, sizeof znear, znear, 0x88E4);
    wgl_bind_buffer(c, 0x8892, vb2->name);
    wgl_vertexattribptr(c, vao, 0, 3, 0x1406, 0, 0, 12, 0);
    wgl_draw_arrays(c, 0x0004, 0, 3);
    readback(c, fb);
    uint32_t p2 = px_at(fb, 64, 32, 45);
    // (32,45) is inside the near triangle only — red channel from a_pos.x/2+0.5 = 0.5
    CHECK((p2 & 255) > 100, "near triangle passes depth over far");

    // ---- GLSL 100 dialect + discard (alpha test path)
    static const char* vs100 =
        "attribute vec3 a_pos;\n"
        "void main() { gl_Position = vec4(a_pos, 1.0); }\n";
    static const char* fs100 =
        "precision mediump float;\n"
        "varying vec3 v_p;\n"
        "void main() {\n"
        "    if (v_p.x > 0.5) discard;\n"
        "    gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0);\n"
        "}\n";
    static const char* fs100v2 =
        "precision mediump float;\n"
        "varying vec3 v_p;\n"
        "void main() {\n"
        "    if (v_p.x > 0.5) discard;\n"
        "    gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0);\n"
        "}\n";
    // use a variant with varying: rebuild
    static const char* vs100b =
        "attribute vec3 a_pos;\n"
        "varying vec3 v_p;\n"
        "void main() { v_p = a_pos; gl_Position = vec4(a_pos, 1.0); }\n";
    struct wgl_shader* v100 = wgl_new_shader(c, 0x8B31);
    struct wgl_shader* f100 = wgl_new_shader(c, 0x8B30);
    struct wgl_program* p100 = wgl_new_program(c);
    wgl_shader_source(c, v100, vs100b, strlen(vs100b));
    wgl_shader_source(c, f100, fs100, strlen(fs100));
    CHECK(wgl_compile_shader(c, v100), "vs 100 compiles");
    if (!v100->compiled) printf("  log: %s\n", v100->log);
    CHECK(wgl_compile_shader(c, f100), "fs 100 compiles");
    if (!f100->compiled) printf("  log: %s\n", f100->log);
    p100->vs = v100;
    p100->fs = f100;
    CHECK(wgl_link_program(c, p100), "program 100 links");
    if (!p100->p.linked) printf("  link log: %s\n", p100->p.log);
    wgl_use_program(c, p100->name);
    wgl_vertexattribptr(c, vao, wgl_getattribloc(c, &p100->p, "a_pos"), 3, 0x1406, 0, 0, 12, 0);
    wgl_clear(c, 0x00004100);
    wgl_draw_arrays(c, 0x0004, 0, 3);
    readback(c, fb);
    uint32_t pl = px_at(fb, 64, 20, 30);    // left half (x < center): red
    uint32_t pr = px_at(fb, 64, 56, 30);    // a_pos.x = 0.75 > 0.5: discarded -> clear color
    CHECK((pl & 255) > 200 && (pl >> 8 & 255) < 50, "100 dialect: left half red");
    CHECK(pr == 0xFF000000u, "discard kills the right half");

    // preprocessor: #define + #if
    static const char* fpp =
        "#define SCALE 2.0\n"
        "#define MODE 1\n"
        "#if MODE == 1\n"
        "#define TINT vec4(0.0, 0.0, 1.0, 1.0)\n"
        "#else\n"
        "#define TINT vec4(1.0)\n"
        "#endif\n"
        "precision mediump float;\n"
        "void main() { gl_FragColor = TINT * (1.0 / SCALE * SCALE); }\n";
    struct wgl_shader* fpp2 = wgl_new_shader(c, 0x8B30);
    wgl_shader_source(c, fpp2, fpp, strlen(fpp));
    CHECK(wgl_compile_shader(c, fpp2), "preprocessor shader compiles");

    // texture path
    static const char* fstex =
        "#version 300 es\n"
        "precision mediump float;\n"
        "in vec2 v_uv;\n"
        "uniform sampler2D u_tex;\n"
        "out vec4 o;\n"
        "void main() { o = texture(u_tex, v_uv); }\n";
    static const char* vstex =
        "#version 300 es\n"
        "in vec3 a_pos;\n"
        "out vec2 v_uv;\n"
        "void main() { v_uv = a_pos.xy * 0.5 + 0.5; gl_Position = vec4(a_pos, 1.0); }\n";
    struct wgl_shader* vt2 = wgl_new_shader(c, 0x8B31);
    struct wgl_shader* ft2 = wgl_new_shader(c, 0x8B30);
    struct wgl_program* pt2 = wgl_new_program(c);
    wgl_shader_source(c, vt2, vstex, strlen(vstex));
    wgl_shader_source(c, ft2, fstex, strlen(fstex));
    CHECK(wgl_compile_shader(c, vt2), "tex vs compiles");
    CHECK(wgl_compile_shader(c, ft2), "tex fs compiles");
    pt2->vs = vt2;
    pt2->fs = ft2;
    CHECK(wgl_link_program(c, pt2), "tex program links");
    if (!pt2->p.linked) printf("  link log: %s\n", pt2->p.log);
    wgl_use_program(c, pt2->name);
    int utex = wgl_getunifloc(c, &pt2->p, "u_tex");
    CHECK(utex >= 0, "u_tex located");
    wgl_uniform1i(c, utex, 0);
    // 2x2 red/green checker
    uint8_t texdata[16] = { 255,0,0,255, 0,255,0,255, 0,255,0,255, 255,0,0,255 };
    struct wgl_tex* tex = wgl_new_tex(c);
    wgl_teximage(c, tex, 0x8058, 0, 0, 2, 2, 1, 0x1908, 0x1401, texdata);
    wgl_activetexture(c, 0x84C0);
    wgl_bind_texture(c, 0x0DE1, tex->name);
    wgl_texparam(c, tex, 0x2800, 0x2600);   // NEAREST
    wgl_texparam(c, tex, 0x2801, 0x2600);
    float qverts[18] = {
        -1, -1, 0, 1, -1, 0, -1, 1, 0,
        -1, 1, 0, 1, -1, 0, 1, 1, 0,
    };
    struct wgl_buf* vq = wgl_new_buf(c);
    wgl_buffer_data(c, vq, sizeof qverts, qverts, 0x88E4);
    wgl_bind_buffer(c, 0x8892, vq->name);
    wgl_vertexattribptr(c, vao, wgl_getattribloc(c, &pt2->p, "a_pos"), 3, 0x1406, 0, 0, 12, 0);
    wgl_clear(c, 0x00004100);
    wgl_draw_arrays(c, 0x0004, 0, 6);
    readback(c, fb);
    uint32_t tl = px_at(fb, 64, 10, 10);    // uv near (0,0) -> red
    uint32_t br = px_at(fb, 64, 54, 54);    // uv near (1,1) -> red (checker)
    uint32_t tr = px_at(fb, 64, 54, 10);    // uv near (1,0) -> green
    printf("  debugtex: tl=%08x br=%08x tr=%08x\n", tl, br, tr);
    CHECK((tl & 255) > 200 && (tl >> 8 & 255) < 50, "texture sampled red at tl");
    CHECK((br & 255) > 200 && (br >> 8 & 255) < 50, "texture sampled red at br");
    CHECK((tr >> 8 & 255) > 200 && (tr & 255) < 50, "texture sampled green at tr");

    printf(fails ? "\n%d FAILURE(S)\n" : "\nALL PASS\n", fails);
    return fails ? 1 : 0;
    (void)g_alloc_ptr; (void)g_alloc_n; (void)w_malloc_hook; (void)w_free_hook;
}
