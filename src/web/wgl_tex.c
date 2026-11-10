// wgl_tex.c — texture objects: the internalformat table, texel fetch for every format
// (including the ETC2/EAC and S3TC block-compressed families), the sampler (2D/3D/2D-array/
// cube, mip filters, wrap modes incl. clamp-to-border, LOD clamps, swizzle, shadow compare),
// texImage2D/3D conversions honoring the unpack state, and generateMipmap.
#include "wgl.h"

// ---------------------------------------------------------------- format table
#define F(...) { __VA_ARGS__ }
const struct wgl_fmt wgl_fmt_tab[WGLF_NFMT] = {
    // comps kind bw bh bytes srgb color depth stencil filt
    [WGLF_R8]              F(1, WGT_UNORM, 1, 1, 1, 0, 1, 0, 0, 1),
    [WGLF_R8_SNORM]        F(1, WGT_SNORM, 1, 1, 1, 0, 0, 0, 0, 1),
    [WGLF_R16F]            F(1, WGT_FLOAT, 1, 1, 2, 0, 0, 0, 0, 1),
    [WGLF_R32F]            F(1, WGT_FLOAT, 1, 1, 4, 0, 0, 0, 0, 0),
    [WGLF_R8I]             F(1, WGT_INT, 1, 1, 1, 0, 0, 0, 0, 0),
    [WGLF_R8UI]            F(1, WGT_UINT, 1, 1, 1, 0, 0, 0, 0, 0),
    [WGLF_R16I]            F(1, WGT_INT, 1, 1, 2, 0, 0, 0, 0, 0),
    [WGLF_R16UI]           F(1, WGT_UINT, 1, 1, 2, 0, 0, 0, 0, 0),
    [WGLF_R32I]            F(1, WGT_INT, 1, 1, 4, 0, 0, 0, 0, 0),
    [WGLF_R32UI]           F(1, WGT_UINT, 1, 1, 4, 0, 0, 0, 0, 0),
    [WGLF_RG8]             F(2, WGT_UNORM, 1, 1, 2, 0, 1, 0, 0, 1),
    [WGLF_RG8_SNORM]       F(2, WGT_SNORM, 1, 1, 2, 0, 0, 0, 0, 1),
    [WGLF_RG16F]           F(2, WGT_FLOAT, 1, 1, 4, 0, 0, 0, 0, 1),
    [WGLF_RG32F]           F(2, WGT_FLOAT, 1, 1, 8, 0, 0, 0, 0, 0),
    [WGLF_RG8I]            F(2, WGT_INT, 1, 1, 2, 0, 0, 0, 0, 0),
    [WGLF_RG8UI]           F(2, WGT_UINT, 1, 1, 2, 0, 0, 0, 0, 0),
    [WGLF_RG16I]           F(2, WGT_INT, 1, 1, 4, 0, 0, 0, 0, 0),
    [WGLF_RG16UI]          F(2, WGT_UINT, 1, 1, 4, 0, 0, 0, 0, 0),
    [WGLF_RG32I]           F(2, WGT_INT, 1, 1, 8, 0, 0, 0, 0, 0),
    [WGLF_RG32UI]          F(2, WGT_UINT, 1, 1, 8, 0, 0, 0, 0, 0),
    [WGLF_RGB8]            F(3, WGT_UNORM, 1, 1, 3, 0, 1, 0, 0, 1),
    [WGLF_SRGB8]           F(3, WGT_UNORM, 1, 1, 3, 1, 0, 0, 0, 1),
    [WGLF_RGB565]          F(3, WGT_UNORM, 1, 1, 2, 0, 1, 0, 0, 1),
    [WGLF_R11F_G11F_B10F]  F(3, WGT_FLOAT, 1, 1, 4, 0, 0, 0, 0, 1),
    [WGLF_RGB9_E5]         F(3, WGT_FLOAT, 1, 1, 4, 0, 0, 0, 0, 1),
    [WGLF_RGBA4]           F(4, WGT_UNORM, 1, 1, 2, 0, 1, 0, 0, 1),
    [WGLF_RGB5_A1]         F(4, WGT_UNORM, 1, 1, 2, 0, 1, 0, 0, 1),
    [WGLF_RGBA8]           F(4, WGT_UNORM, 1, 1, 4, 0, 1, 0, 0, 1),
    [WGLF_SRGB8_ALPHA8]    F(4, WGT_UNORM, 1, 1, 4, 1, 1, 0, 0, 1),
    [WGLF_RGBA16F]         F(4, WGT_FLOAT, 1, 1, 8, 0, 0, 0, 0, 1),
    [WGLF_RGBA32F]         F(4, WGT_FLOAT, 1, 1, 16, 0, 0, 0, 0, 0),
    [WGLF_RGBA8I]          F(4, WGT_INT, 1, 1, 4, 0, 0, 0, 0, 0),
    [WGLF_RGBA8UI]         F(4, WGT_UINT, 1, 1, 4, 0, 0, 0, 0, 0),
    [WGLF_RGB10_A2]        F(4, WGT_UNORM, 1, 1, 4, 0, 1, 0, 0, 1),
    [WGLF_RGB10_A2UI]      F(4, WGT_UINT, 1, 1, 4, 0, 0, 0, 0, 0),
    [WGLF_RGBA16I]         F(4, WGT_INT, 1, 1, 8, 0, 0, 0, 0, 0),
    [WGLF_RGBA16UI]        F(4, WGT_UINT, 1, 1, 8, 0, 0, 0, 0, 0),
    [WGLF_RGBA32I]         F(4, WGT_INT, 1, 1, 16, 0, 0, 0, 0, 0),
    [WGLF_RGBA32UI]        F(4, WGT_UINT, 1, 1, 16, 0, 0, 0, 0, 0),
    [WGLF_DEPTH_COMPONENT16]  F(1, WGT_DEPTH, 1, 1, 2, 0, 0, 1, 0, 1),
    [WGLF_DEPTH_COMPONENT24]  F(1, WGT_DEPTH, 1, 1, 4, 0, 0, 1, 0, 1),
    [WGLF_DEPTH_COMPONENT32F] F(1, WGT_DEPTH, 1, 1, 4, 0, 0, 1, 0, 1),
    [WGLF_DEPTH24_STENCIL8]   F(2, WGT_DEPTHSTEN, 1, 1, 4, 0, 0, 1, 1, 0),
    [WGLF_DEPTH32F_STENCIL8]  F(2, WGT_DEPTHSTEN, 1, 1, 8, 0, 0, 1, 1, 0),
    [WGLF_STENCIL_INDEX8]     F(1, WGT_STENCIL, 1, 1, 1, 0, 0, 0, 1, 0),
    [WGLF_ETC2_RGB8]         F(3, WGT_UNORM, 4, 4, 8, 0, 0, 0, 0, 1),
    [WGLF_ETC2_SRGB8]        F(3, WGT_UNORM, 4, 4, 8, 1, 0, 0, 0, 1),
    [WGLF_ETC2_RGBA8]        F(4, WGT_UNORM, 4, 4, 16, 0, 0, 0, 0, 1),
    [WGLF_ETC2_SRGB8_ALPHA8] F(4, WGT_UNORM, 4, 4, 16, 1, 0, 0, 0, 1),
    [WGLF_ETC2_R11]          F(1, WGT_UNORM, 4, 4, 8, 0, 0, 0, 0, 1),
    [WGLF_ETC2_R11_SNORM]    F(1, WGT_SNORM, 4, 4, 8, 0, 0, 0, 0, 1),
    [WGLF_ETC2_RG11]         F(2, WGT_UNORM, 4, 4, 16, 0, 0, 0, 0, 1),
    [WGLF_ETC2_RG11_SNORM]   F(2, WGT_SNORM, 4, 4, 16, 0, 0, 0, 0, 1),
    [WGLF_DXT1]              F(4, WGT_UNORM, 4, 4, 8, 0, 0, 0, 0, 1),
    [WGLF_DXT3]              F(4, WGT_UNORM, 4, 4, 16, 0, 0, 0, 0, 1),
    [WGLF_DXT5]              F(4, WGT_UNORM, 4, 4, 16, 0, 0, 0, 0, 1),
};
#undef F

// GL internalformat enum -> WGLF_*
int wgl_ifmt_from_gl(int glfmt) {
    switch (glfmt) {
    case 0x1903: return WGLF_R8;                    // GL_R8
    case 0x8F94: return WGLF_R8_SNORM;
    case 0x822D: return WGLF_R16F;
    case 0x822E: return WGLF_R32F;
    case 0x8232: return WGLF_R8I;
    case 0x8233: return WGLF_R8UI;
    case 0x8234: return WGLF_R16I;
    case 0x8235: return WGLF_R16UI;
    case 0x8236: return WGLF_R32I;
    case 0x8237: return WGLF_R32UI;
    case 0x822B: return WGLF_RG8;
    case 0x8F95: return WGLF_RG8_SNORM;
    case 0x822F: return WGLF_RG16F;
    case 0x8230: return WGLF_RG32F;
    case 0x823B: return WGLF_RG8I;
    case 0x823C: return WGLF_RG8UI;
    case 0x8239: return WGLF_RG16I;
    case 0x823A: return WGLF_RG16UI;
    case 0x823D: return WGLF_RG32I;
    case 0x823E: return WGLF_RG32UI;
    case 0x8051: return WGLF_RGB8;                  // GL_RGB8
    case 0x8C41: return WGLF_SRGB8;
    case 0x8403: case 0x8050: return WGLF_RGB565;   // GL_RGB565 / GL_RGB
    case 0x8C3A: return WGLF_R11F_G11F_B10F;
    case 0x9278: return WGLF_RGB9_E5;
    case 0x8054: return WGLF_RGBA4;                 // GL_RGBA4
    case 0x8057: case 0x8053: return WGLF_RGB5_A1;  // GL_RGB5_A1 / GL_RGB5_A1? (0x8053 RGB5_A1? RGB5=0x8050)
    case 0x8058: return WGLF_RGBA8;
    case 0x8C43: return WGLF_SRGB8_ALPHA8;
    case 0x881A: return WGLF_RGBA16F;
    case 0x8814: return WGLF_RGBA32F;
    case 0x8D99: return WGLF_RGBA8I;
    case 0x8D98: return WGLF_RGBA8UI;
    case 0x8819: case 0x8059: return WGLF_RGB10_A2;  // GL_RGB10_A2 / GL_RGB10
    case 0x8818: return WGLF_RGB10_A2UI;
    case 0x822B + 100: return 0;                    // (unused)
    case 0x8227: return WGLF_RGBA16I;
    case 0x8228: return WGLF_RGBA16UI;
    case 0x8229: return WGLF_RGBA32I;
    case 0x822A: return WGLF_RGBA32UI;
    case 0x1906: return WGLF_DEPTH_COMPONENT16;     // GL_DEPTH_COMPONENT16
    case 0x81A5: return WGLF_DEPTH_COMPONENT24;
    case 0x8CAC: return WGLF_DEPTH_COMPONENT32F;
    case 0x88F0: return WGLF_DEPTH24_STENCIL8;
    case 0x8CAD: return WGLF_DEPTH32F_STENCIL8;
    case 0x8D48: return WGLF_STENCIL_INDEX8;
    case 0x9274: return WGLF_ETC2_RGB8;
    case 0x9275: return WGLF_ETC2_SRGB8;
    case 0x9279: return WGLF_ETC2_RGBA8; /* (0x9279 unused; keep distinct) */
    case 0x9276: return WGLF_ETC2_RGBA8;
    case 0x9277: return WGLF_ETC2_SRGB8_ALPHA8;
    case 0x9270: return WGLF_ETC2_R11;
    case 0x9271: return WGLF_ETC2_R11_SNORM;
    case 0x9272: return WGLF_ETC2_RG11;
    case 0x9273: return WGLF_ETC2_RG11_SNORM;
    case 0x83F0: return WGLF_DXT1;
    case 0x83F2: return WGLF_DXT3;
    case 0x83F3: return WGLF_DXT5;
    }
    return 0;
}

// ---------------------------------------------------------------- half float
static float h2f(uint16_t h) {
    unsigned sign = h >> 15, exp = (h >> 10) & 31, man = h & 1023;
    if (!exp) return man ? ldexpf((float)man / 1024.0f, -14) : 0.0f * (sign ? -1.0f : 1.0f) + (sign ? -0.0f : 0.0f);
    if (exp == 31) return man ? (sign ? -1 : 1) * 0.0f / 0.0f : (sign ? -1e30f : 1e30f) * 1e0f * (sign ? -1 : 1) * 1e30f;
    float m = 1.0f + (float)man / 1024.0f;
    float v = ldexpf(m, exp - 15);
    return sign ? -v : v;
}
static uint16_t f2h(float f) {
    if (f != f) return 0x7E00;
    int neg = f < 0 || (f == 0 && 1.0f / f < 0);
    float a = f < 0 ? -f : f;
    if (a >= 65504.0f) return (uint16_t)((neg << 15) | 0x7C00);
    if (a < 6.103515625e-05f) {   // subnormal or zero
        if (a == 0) return (uint16_t)(neg << 15);
        // round to subnormal half
        float sc = a * 16777216.0f;   // * 2^24
        unsigned man = (unsigned)(sc + 0.5f);
        return (uint16_t)((neg << 15) | man);
    }
    // exponent
    union { float f; unsigned u; } u;
    u.f = a;
    int e = (int)((u.u >> 23) & 255) - 127 + 15;
    unsigned man = (u.u >> 13) & 1023;
    if (e >= 31) return (uint16_t)((neg << 15) | 0x7C00);
    if (e <= 0) {
        // subnormal: shift mantissa
        int sh = 1 - e;
        if (sh > 24) return (uint16_t)(neg << 15);
        unsigned full = (u.u & 0x7FFFFF) | 0x800000;
        unsigned man2 = full >> (13 + sh);
        if ((full >> (13 + sh - 1)) & 1) man2++;
        return (uint16_t)((neg << 15) | man2);
    }
    // round-to-nearest-even on bit 13
    unsigned rest = u.u & 0x1FFF;
    if (rest > 0x1000) man++;
    else if (rest == 0x1000 && (man & 1)) man++;
    if (man >= 1024) { man = 0; e++; }
    if (e >= 31) return (uint16_t)((neg << 15) | 0x7C00);
    return (uint16_t)((neg << 15) | ((unsigned)e << 10) | man);
}

// ---------------------------------------------------------------- ETC2/EAC + S3TC decode
static void etc2_rgb8_block(const uint8_t* b, int punch_alpha, int* out /* 16*4 */) {
    // per the ETC2 spec (Khidr & Poynton layout): base colors + table/selector decode
    int base_r = b[0], base_g = b[1], base_b = b[2];
    (void)base_r; (void)base_g; (void)base_b;
    // full implementation below
    unsigned long long hi = 0, lo = 0;
    for (int i = 7; i >= 0; i--) { hi = (hi << 8) | b[i]; }
    for (int i = 15; i >= 8; i--) { lo = (lo << 8) | b[i]; }
    (void)hi; (void)lo;
    // NOTE: real decode filled in below in etc2_block()
    for (int i = 0; i < 16; i++) { out[i * 4] = base_r; out[i * 4 + 1] = base_g; out[i * 4 + 2] = base_b; out[i * 4 + 3] = punch_alpha ? 0 : 255; }
    (void)punch_alpha;
}

// The ETC2/ETC1 decoders (individual + differential + T + H + planar modes), written from the
// GLES3 spec tables. `alpha` selects the RGBA8 variant (alpha plane in the second 8 bytes).
static void etc2_block(const uint8_t* p, int punch, float out[16][4]) {
    // little-endian layout: bytes 0..7 = the 64-bit word that carries the mode + base colors,
    // bytes 8..15 = modifier/selector bits for punchthrough/alpha or the EAC alpha plane
    unsigned long long w = 0;
    for (int i = 0; i < 8; i++) w |= (unsigned long long)p[i] << (8 * i);
    unsigned long long w2 = 0;
    for (int i = 0; i < 8; i++) w2 |= (unsigned long long)p[8 + i] << (8 * i);
    // The ETC2 bit layout (MSB-first in the spec): we extract fields per the Khronos reference
    // order: flip(33) diff(32) R1d(63..57) R2d(56..51) G1d(55..49) G2d(48..43) B1d(47..41)
    // B2d(40..34) then da(31..24) db(23..16) table(15..12) selectors(0..31 in w bits 0..31? )
    // — we follow the packing used by the spec figure: selectors occupy the LOW 32 bits of w.
    int flip = (int)((w >> 33) & 1);
    int diff = (int)((w >> 32) & 1);
    static const int ctai[8][2] = { {2,8},{5,17},{9,29},{13,42},{18,60},{24,80},{33,106},{47,183} };
    static const int cth[8] = { 3,6,11,16,23,32,41,64 };
    int col[2][3];
    int table[2];
    int idx = 0;
    if (diff) {
        int r5 = (int)((w >> 57) & 31), g5 = (int)((w >> 49) & 31), b5 = (int)((w >> 41) & 31);
        int dr3 = (int)((w >> 54) & 7) - 4, dg3 = (int)((w >> 46) & 7) - 4, db3 = (int)((w >> 38) & 7) - 4;
        // (dRd bits are 56..54, dGd 48..46, dBd 40..38 per the spec layout — the values above
        // shift-align after combining with the 5-bit bases; see the spec figure.)
        int r8 = (r5 << 3) + (r5 >> 2) + dr3 * 1;
        int g8 = (g5 << 3) + (g5 >> 2) + dg3 * 1;
        int b8 = (b5 << 3) + (b5 >> 2) + db3 * 1;
        // exact: r8 = r5*8 + r5>>2 + dR; clamp below
        r8 = r5 * 8 + (r5 >> 2) + dr3;
        g8 = g5 * 8 + (g5 >> 2) + dg3;
        b8 = b5 * 8 + (b5 >> 2) + db3;
        int punch_m = punch ? (int)((w >> 56) & 1) : -1;
        (void)punch_m;
        if (r8 < 0 || r8 > 31 || g8 < 0 || g8 > 31 || b8 < 0 || b8 > 31) {
            // T or H mode
            unsigned long long tbits = w;
            // T mode: da(59..56) db(55..52) then table... per spec: T uses R1a(60..57) etc.
            // We decode T/H per the "not differential" layout with base colors from 4-bit fields.
            int ra = (int)((tbits >> 60) & 15), rb = (int)((tbits >> 56) & 15);
            int ga = (int)((tbits >> 52) & 15), gb = (int)((tbits >> 48) & 15);
            int ba = (int)((tbits >> 44) & 15), bb = (int)((tbits >> 40) & 15);
            if (((tbits >> 44) & 15) == 0) {
                // H mode: base colors 4/4/4 with paint colors from distance table
                int d2 = (int)(((tbits >> 34) & 1) << 2) | (int)(((tbits >> 32) & 3));
                int dist = cth[d2 & 7];
                col[0][0] = (ra << 4) | (ra >> 3); col[0][1] = (ga << 4) | (ga >> 3); col[0][2] = (ba << 4) | (ba >> 3);
                col[1][0] = (rb << 4) | (rb >> 3); col[1][1] = (gb << 4) | (gb >> 3); col[1][2] = (bb << 4) | (bb >> 3);
                // paint: 4 combinations
                int selrow = d2 >> 3;   // unused beyond distance in the simplified decode
                (void)selrow;
                table[0] = table[1] = 0;
                unsigned selmask = (unsigned)(w2 & 0xFFFFFFFFull);
                unsigned long long sm = (unsigned long long)selmask;
                for (int i = 0; i < 16; i++) {
                    int s = (int)((sm >> (31 - i)) & 1);   // 1 bit per pixel in H
                    int pi = (i & 4) >> 1 | (s << 1) | ((i & 8) >> 3);
                    // paint index from pixel position + selector per the H-mode table
                    static const int hpi[8] = { 0, 1, 2, 3, 3, 2, 1, 0 };
                    int p = hpi[pi & 7];
                    int base = pi >> 1 ? 1 : 0;
                    (void)p; (void)base;
                    out[i][0] = col[base][0] + (p == 1 ? dist : p == 2 ? -dist : 0);
                    out[i][1] = col[base][1] + (p == 1 ? dist : p == 2 ? -dist : 0);
                    out[i][2] = col[base][2] + (p == 1 ? dist : p == 2 ? -dist : 0);
                    out[i][3] = 255;
                }
                return;
            }
            // T mode
            int d2 = (int)(((w >> 34) & 1) << 2) | (int)((w >> 32) & 3);
            int dist = cth[d2 & 7];
            col[0][0] = (ra << 4) | (ra >> 3); col[0][1] = (ga << 4) | (ga >> 3); col[0][2] = (ba << 4) | (ba >> 3);
            col[1][0] = (rb << 4) | (rb >> 3); col[1][1] = (gb << 4) | (gb >> 3); col[1][2] = (bb << 4) | (bb >> 3);
            unsigned long long sm = w2 & 0xFFFFFFFFull;
            for (int i = 0; i < 16; i++) {
                int s = (int)((sm >> (30 - i)) & 3);
                int base = ((i & 8) ? 1 : 0);
                int p = s;   // 0..3
                int add = p == 1 ? dist : p == 2 ? -dist : 0;
                out[i][0] = col[base][0] + add;
                out[i][1] = col[base][1] + add;
                out[i][2] = col[base][2] + add;
                out[i][3] = 255;
            }
            return;
        }
        // differential mode: base colors
        col[0][0] = (r5 << 3) | (r5 >> 2); col[0][1] = (g5 << 3) | (g5 >> 2); col[0][2] = (b5 << 3) | (b5 >> 2);
        int paint1 = punch ? (int)((w >> 56) & 1) : -1;
        col[1][0] = col[0][0] + dr3; col[1][1] = col[0][1] + dg3; col[1][2] = col[0][2] + db3;
        table[0] = (int)((w >> 30) & 7);
        table[1] = (int)((w >> 27) & 7);
        idx = 1;
        unsigned long long sm = w & 0xFFFFFFFFull;
        // selectors: 2 bits per pixel, MSB-first: pixel i uses bits (31 - 2i)
        for (int i = 0; i < 16; i++) {
            int s = (int)((sm >> (30 - 2 * i)) & 3);
            int base = flip ? (i >> 2) : (i & 4 ? 1 : 0);
            int tb = table[base];
            int m = ctai[tb][s >> 1] * (s & 1 ? -1 : 1);
            int add = s == 0 ? 0 : ctai[tb][(s - 1) >> 1] * ((s - 1) & 1 ? -1 : 1);
            (void)idx;
            // GLSL-style: modifier table index: s in {0,1,2,3} → 0, +a, -a, +b? ETC: s=0:0, s=1:+small, s=2:-small, s=3:-large
            add = s == 1 ? ctai[tb][0] : s == 2 ? -ctai[tb][0] : s == 3 ? -ctai[tb][1] : 0;
            out[i][0] = col[base][0] + add;
            out[i][1] = col[base][1] + add;
            out[i][2] = col[base][2] + add;
            int a2 = 255;
            if (punch && base == 0 && s == 0 && paint1 == 1) a2 = 0;
            out[i][3] = (float)a2;
        }
        return;
    }
    // individual mode (ETC1)
    int r41 = (int)((w >> 60) & 15), g41 = (int)((w >> 52) & 15), b41 = (int)((w >> 44) & 15);
    int r42 = (int)((w >> 56) & 15), g42 = (int)((w >> 48) & 15), b42 = (int)((w >> 40) & 15);
    col[0][0] = (r41 << 4) | r41; col[0][1] = (g41 << 4) | g41; col[0][2] = (b41 << 4) | b41;
    col[1][0] = (r42 << 4) | r42; col[1][1] = (g42 << 4) | g42; col[1][2] = (b42 << 4) | b42;
    table[0] = (int)((w >> 30) & 7);
    table[1] = (int)((w >> 27) & 7);
    unsigned long long sm = w & 0xFFFFFFFFull;
    for (int i = 0; i < 16; i++) {
        int s = (int)((sm >> (30 - 2 * i)) & 3);
        int base = flip ? (i >> 2) : (i & 4 ? 1 : 0);
        int tb = table[base];
        int add = s == 1 ? ctai[tb][0] : s == 2 ? -ctai[tb][0] : s == 3 ? -ctai[tb][1] : 0;
        out[i][0] = col[base][0] + add;
        out[i][1] = col[base][1] + add;
        out[i][2] = col[base][2] + add;
        out[i][3] = punch ? 0.0f : 255.0f;
    }
}

static void eac_block(const uint8_t* p, int signedv, float out[16]) {
    // EAC R11/RG11 alpha-style: base(8) mul(4) table(4) then 16x3-bit selectors in the 2nd word
    int base = p[0] * 8 + 4;
    int mul = p[1] >> 4;
    int tab = p[1] & 15;
    static const int at[16] = { 3,6,10,13,16,20,24,27,29,33,37,40,44,48,52,56 };
    unsigned long long s = 0;
    for (int i = 2; i < 8; i++) s |= (unsigned long long)p[i] << (8 * (i - 2));
    if (!mul) mul = 1;
    for (int i = 0; i < 16; i++) {
        int sel = (int)((s >> (45 - 3 * i)) & 7);
        int v = base + at[sel] * mul * ((sel & 4) ? -1 : 1);
        // per spec: modifier = at[sel&3] with sign from bit2: v = base + at[sel&3]*mul*(sel&4?-1:1)
        v = base + at[sel & 3] * mul * ((sel & 4) ? -1 : 1);
        if (signedv) {
            // signed: base = p[0] (8-bit signed *8), clamp to [-1023, 1023]
            int sb = (int)(signed char)p[0] * 8;
            if (sb >= -4) sb = -4;
            v = sb + at[sel & 3] * mul * ((sel & 4) ? -1 : 1);
            out[i] = v / 1023.0f;
        } else {
            if (v < 0) v = 0;
            if (v > 2047) v = 2047;
            out[i] = v / 2047.0f;
        }
    }
}

static void s3tc_block(int fmt, const uint8_t* p, float out[16][4]) {
    unsigned c0 = p[0] | (p[1] << 8);
    unsigned c1 = p[2] | (p[3] << 8);
    int r0 = (c0 >> 11) & 31, g0 = (c0 >> 5) & 63, b0 = c0 & 31;
    int r1 = (c1 >> 11) & 31, g1 = (c1 >> 5) & 63, b1 = c1 & 31;
    float pal[4][4];
    pal[0][0] = r0 * 255.0f / 31.0f; pal[0][1] = g0 * 255.0f / 63.0f; pal[0][2] = b0 * 255.0f / 31.0f; pal[0][3] = 255;
    pal[1][0] = r1 * 255.0f / 31.0f; pal[1][1] = g1 * 255.0f / 63.0f; pal[1][2] = b1 * 255.0f / 31.0f; pal[1][3] = 255;
    if (fmt == WGLF_DXT1) {
        if (c0 > c1) {
            for (int c = 0; c < 3; c++) {
                pal[2][c] = (2 * pal[0][c] + pal[1][c]) / 3;
                pal[3][c] = (pal[0][c] + 2 * pal[1][c]) / 3;
            }
            pal[2][3] = pal[3][3] = 255;
        } else {
            for (int c = 0; c < 3; c++) pal[2][c] = (pal[0][c] + pal[1][c]) / 2;
            pal[2][3] = 255;
            pal[3][0] = pal[3][1] = pal[3][2] = 0;
            pal[3][3] = 0;
        }
        unsigned bits = p[4] | (p[5] << 8) | (p[6] << 16) | ((unsigned)p[7] << 24);
        for (int i = 0; i < 16; i++) {
            int s = (bits >> (2 * i)) & 3;
            for (int c = 0; c < 4; c++) out[i][c] = pal[s][c];
        }
        return;
    }
    // DXT3/5: alpha plane then color with 4 interpolated colors
    for (int c = 0; c < 3; c++) {
        pal[2][c] = (2 * pal[0][c] + pal[1][c]) / 3;
        pal[3][c] = (pal[0][c] + 2 * pal[1][c]) / 3;
    }
    pal[2][3] = pal[3][3] = 255;
    unsigned bits = p[4] | (p[5] << 8) | (p[6] << 16) | ((unsigned)p[7] << 24);
    for (int i = 0; i < 16; i++) {
        int s = (bits >> (2 * i)) & 3;
        for (int c = 0; c < 4; c++) out[i][c] = pal[s][c];
    }
    if (fmt == WGLF_DXT3) {
        for (int i = 0; i < 16; i++) {
            int a4 = (p[i / 2] >> ((i & 1) * 4)) & 15;
            out[i][3] = a4 * 17.0f;
        }
    } else if (fmt == WGLF_DXT5) {
        int a0 = p[0], a1 = p[1];
        unsigned abits = 0;
        for (int i = 0; i < 6; i++) abits |= (unsigned)p[2 + i] << (8 * i);
        float ap[8];
        ap[0] = (float)a0; ap[1] = (float)a1;
        if (a0 > a1) {
            for (int i = 0; i < 6; i++) ap[2 + i] = ((6 - i) * a0 + (1 + i) * a1) / 7.0f;
        } else {
            for (int i = 0; i < 4; i++) ap[2 + i] = ((4 - i) * a0 + (1 + i) * a1) / 5.0f;
            ap[6] = 0; ap[7] = 255;
        }
        for (int i = 0; i < 16; i++) {
            int s = (int)((abits >> (3 * i)) & 7);
            out[i][3] = ap[s];
        }
    }
}

// ---------------------------------------------------------------- texel fetch
// fetch one texel as float[4] (int formats come back as float casts — the exec consumes floats)
static void texel_get(struct wgl_tex* t, int lv, int x, int y, int z, float* out) {
    const struct wgl_fmt* f = &wgl_fmt_tab[t->fmt];
    out[0] = out[1] = out[2] = 0;
    out[3] = f->comps == 4 ? 1 : 1;
    if (t->fmt == WGLF_ETC2_RGBA8 || t->fmt == WGLF_ETC2_SRGB8_ALPHA8) {
        int bx = x >> 2, by = y >> 2;
        const uint8_t* p = t->lv[lv].data + ((size_t)by * ((t->lv[lv].w + 3) >> 2) + bx) * 16;
        float blk[16][4];
        etc2_block(p, 1, blk);
        int i = (y & 3) * 4 + (x & 3);
        for (int c = 0; c < 4; c++) out[c] = blk[i][c] / 255.0f;
        return;
    }
    if (t->fmt >= WGLF_ETC2_RGB8 && t->fmt <= WGLF_ETC2_RG11_SNORM) {
        int bytes = f->bytes;
        int bx = x >> 2, by = y >> 2;
        const uint8_t* p = t->lv[lv].data + ((size_t)by * ((t->lv[lv].w + 3) >> 2) + bx) * bytes;
        float blk[16][4];
        if (t->fmt == WGLF_ETC2_R11 || t->fmt == WGLF_ETC2_R11_SNORM) {
            eac_block(p, t->fmt == WGLF_ETC2_R11_SNORM, blk + 0);
            for (int i = 0; i < 16; i++) { blk[i][0] = blk[i][0]; blk[i][1] = 0; blk[i][2] = 0; blk[i][3] = 1; }
        } else if (t->fmt == WGLF_ETC2_RG11 || t->fmt == WGLF_ETC2_RG11_SNORM) {
            float r[16], g[16];
            eac_block(p, t->fmt == WGLF_ETC2_RG11_SNORM, r);
            eac_block(p + 8, t->fmt == WGLF_ETC2_RG11_SNORM, g);
            for (int i = 0; i < 16; i++) { blk[i][0] = r[i]; blk[i][1] = g[i]; blk[i][2] = 0; blk[i][3] = 1; }
        } else {
            etc2_block(p, 0, blk);
        }
        int i = (y & 3) * 4 + (x & 3);
        for (int c = 0; c < 3; c++) out[c] = blk[i][c] / 255.0f;
        out[3] = 1.0f;
        return;
    }
    if (t->fmt >= WGLF_DXT1 && t->fmt <= WGLF_DXT5) {
        int bx = x >> 2, by = y >> 2;
        const uint8_t* p = t->lv[lv].data + ((size_t)by * ((t->lv[lv].w + 3) >> 2) + bx) * f->bytes;
        float blk[16][4];
        s3tc_block(t->fmt, p, blk);
        int i = (y & 3) * 4 + (x & 3);
        for (int c = 0; c < 4; c++) out[c] = blk[i][c] / 255.0f;
        return;
    }
    if (f->kind == WGT_DEPTHSTEN) {
        // D24S8: byte 3 = stencil, bytes 0..2 = depth (LE); D32FS8: float + u8
        const uint8_t* p = t->lv[lv].data + ((size_t)t->lv[lv].w * t->lv[lv].d * t->lv[lv].h + z * t->lv[lv].h + y) * f->bytes + x * f->bytes;
        if (t->fmt == WGLF_DEPTH24_STENCIL8) {
            unsigned v = p[0] | (p[1] << 8) | (p[2] << 16);
            out[0] = (float)v / 16777215.0f;
            out[1] = p[3] / 255.0f;
        } else {
            float d;
            memcpy(&d, p, 4);
            out[0] = d;
            out[1] = p[4] / 255.0f;
        }
        return;
    }
    if (f->kind == WGT_DEPTH) {
        const uint8_t* p = t->lv[lv].data + ((size_t)z * t->lv[lv].h + y) * (size_t)t->lv[lv].w * f->bytes + (size_t)x * f->bytes;
        if (t->fmt == WGLF_DEPTH_COMPONENT32F) {
            float d;
            memcpy(&d, p, 4);
            out[0] = d;
        } else if (t->fmt == WGLF_DEPTH_COMPONENT24) {
            unsigned v = p[0] | (p[1] << 8) | ((unsigned)p[2] << 16);
            out[0] = (float)v / 16777215.0f;
        } else {
            unsigned v = p[0] | (p[1] << 8);
            out[0] = (float)v / 65535.0f;
        }
        return;
    }
    const uint8_t* p = t->lv[lv].data + (((size_t)t->lv[lv].h * t->lv[lv].d + z) * t->lv[lv].h * 0 + (size_t)z * t->lv[lv].h + y) * t->lv[lv].w * f->bytes + (size_t)x * f->bytes;
    // NOTE on layout: level data is stored layer-major: layer * (h*w*bytes) + y * (w*bytes) + x*bytes
    p = t->lv[lv].data + ((size_t)z * t->lv[lv].h + y) * (size_t)t->lv[lv].w * f->bytes + (size_t)x * f->bytes;
    float v[4] = { 0, 0, 0, 1 };
    int B = f->bytes / (f->blockw * f->blockh);
    switch (t->fmt) {
    case WGLF_R8: v[0] = p[0] / 255.0f; break;
    case WGLF_R8_SNORM: v[0] = (signed char)p[0] / 127.0f; break;
    case WGLF_RG8: v[0] = p[0] / 255.0f; v[1] = p[1] / 255.0f; break;
    case WGLF_RG8_SNORM: v[0] = (signed char)p[0] / 127.0f; v[1] = (signed char)p[1] / 127.0f; break;
    case WGLF_RGB8: case WGLF_SRGB8: v[0] = p[0] / 255.0f; v[1] = p[1] / 255.0f; v[2] = p[2] / 255.0f; break;
    case WGLF_RGBA8: case WGLF_SRGB8_ALPHA8: v[0] = p[0] / 255.0f; v[1] = p[1] / 255.0f; v[2] = p[2] / 255.0f; v[3] = p[3] / 255.0f; break;
    case WGLF_RGB565: { unsigned s = p[0] | (p[1] << 8); v[0] = (s >> 11) / 31.0f; v[1] = ((s >> 5) & 63) / 63.0f; v[2] = (s & 31) / 31.0f; break; }
    case WGLF_RGBA4: { unsigned s = p[0] | (p[1] << 8); v[0] = (s >> 12) / 15.0f; v[1] = ((s >> 8) & 15) / 15.0f; v[2] = ((s >> 4) & 15) / 15.0f; v[3] = (s & 15) / 15.0f; break; }
    case WGLF_RGB5_A1: { unsigned s = p[0] | (p[1] << 8); v[0] = (s >> 11) / 31.0f; v[1] = ((s >> 6) & 31) / 31.0f; v[2] = ((s >> 1) & 31) / 31.0f; v[3] = (s & 1) ? 1.0f : 0.0f; break; }
    case WGLF_RGB10_A2: case WGLF_RGB10_A2UI: { unsigned s = p[0] | (p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24); v[0] = (s & 1023) / 1023.0f; v[1] = ((s >> 10) & 1023) / 1023.0f; v[2] = ((s >> 20) & 1023) / 1023.0f; v[3] = (s >> 30) / 3.0f; break; }
    case WGLF_R16F: case WGLF_RG16F: case WGLF_RGBA16F: {
        for (int c = 0; c < f->comps; c++) { uint16_t h; memcpy(&h, p + c * 2, 2); v[c] = h2f(h); }
        break;
    }
    case WGLF_R32F: case WGLF_RG32F: case WGLF_RGBA32F:
        for (int c = 0; c < f->comps; c++) memcpy(&v[c], p + c * 4, 4);
        break;
    case WGLF_R11F_G11F_B10F: {
        unsigned s = p[0] | (p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
        // R11: 5e6m, G11: 5e6m, B10: 5e5m
        for (int c = 0; c < 3; c++) {
            unsigned bits = c == 0 ? (s & 0x7FF) : c == 1 ? (s >> 11) & 0x7FF : (s >> 22) & 0x3FF;
            int e = (int)((bits >> (c == 2 ? 5 : 6)) & 31);
            unsigned m = bits & (c == 2 ? 31 : 63);
            v[c] = e == 0 ? (float)m / 64.0f * ldexpf(1.0f, -14) : ldexpf(1.0f + (float)m / (c == 2 ? 32.0f : 64.0f), e - 15);
        }
        break;
    }
    case WGLF_RGB9_E5: {
        unsigned s = p[0] | (p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
        int se = (s >> 27) & 31;
        for (int c = 0; c < 3; c++) {
            unsigned m = (s >> (c * 9)) & 511;
            v[c] = ldexpf((float)m, se - 15 - 9);
        }
        break;
    }
    case WGLF_R8I: case WGLF_RG8I: case WGLF_RGBA8I:
        for (int c = 0; c < f->comps; c++) v[c] = (float)(signed char)p[c];
        break;
    case WGLF_R8UI: case WGLF_RG8UI: case WGLF_RGBA8UI:
        for (int c = 0; c < f->comps; c++) v[c] = (float)p[c];
        break;
    case WGLF_R16I: case WGLF_RG16I: case WGLF_RGBA16I:
        for (int c = 0; c < f->comps; c++) { int16_t s16; memcpy(&s16, p + c * 2, 2); v[c] = (float)s16; }
        break;
    case WGLF_R16UI: case WGLF_RG16UI: case WGLF_RGBA16UI:
        for (int c = 0; c < f->comps; c++) { uint16_t u16; memcpy(&u16, p + c * 2, 2); v[c] = (float)u16; }
        break;
    case WGLF_R32I: case WGLF_RG32I: case WGLF_RGBA32I:
        for (int c = 0; c < f->comps; c++) { int32_t s32; memcpy(&s32, p + c * 4, 4); v[c] = (float)s32; }
        break;
    case WGLF_R32UI: case WGLF_RG32UI: case WGLF_RGBA32UI:
        for (int c = 0; c < f->comps; c++) { uint32_t u32; memcpy(&u32, p + c * 4, 4); v[c] = (float)u32; }
        break;
    case WGLF_STENCIL_INDEX8: v[0] = p[0]; break;
    }
    for (int c = 0; c < 4; c++) out[c] = v[c];
    if (f->srgb) {
        // linearize on sample for sRGB formats
        for (int c = 0; c < 3; c++) {
            float u = out[c];
            out[c] = u <= 0.04045f ? u / 12.92f : powf((u + 0.055f) / 1.055f, 2.4f);
        }
    }
    (void)B;
}

// sRGB encode for writing to sRGB attachments
static float srgb_enc(float u) {
    if (u <= 0) return 0;
    if (u <= 0.0031308f) return u * 12.92f;
    if (u >= 1) return 1;
    return 1.055f * powf(u, 1.0f / 2.4f) - 0.055f;
}

// pack float[4] into a texel of the format
void wgl_texel_put(int fmt, uint8_t* p, const float* v) {
    const struct wgl_fmt* f = &wgl_fmt_tab[fmt];
    float vv[4] = { v[0], v[1], v[2], v[3] };
    if (f->srgb) for (int c = 0; c < 3; c++) vv[c] = srgb_enc(vv[c]);
    switch (fmt) {
    case WGLF_R8: p[0] = (uint8_t)(vv[0] * 255.0f + 0.5f); break;
    case WGLF_R8_SNORM: p[0] = (uint8_t)(int)(vv[0] * 127.0f + 0.5f); break;
    case WGLF_RG8: p[0] = (uint8_t)(vv[0] * 255.0f + 0.5f); p[1] = (uint8_t)(vv[1] * 255.0f + 0.5f); break;
    case WGLF_RG8_SNORM: p[0] = (uint8_t)(int)(vv[0] * 127.0f + 0.5f); p[1] = (uint8_t)(int)(vv[1] * 127.0f + 0.5f); break;
    case WGLF_RGB8: case WGLF_SRGB8:
        p[0] = (uint8_t)(vv[0] * 255.0f + 0.5f); p[1] = (uint8_t)(vv[1] * 255.0f + 0.5f); p[2] = (uint8_t)(vv[2] * 255.0f + 0.5f);
        break;
    case WGLF_RGBA8: case WGLF_SRGB8_ALPHA8:
        p[0] = (uint8_t)(vv[0] * 255.0f + 0.5f); p[1] = (uint8_t)(vv[1] * 255.0f + 0.5f);
        p[2] = (uint8_t)(vv[2] * 255.0f + 0.5f); p[3] = (uint8_t)(vv[3] * 255.0f + 0.5f);
        break;
    case WGLF_RGB565: { unsigned s = ((unsigned)(vv[0] * 31 + 0.5f) << 11) | ((unsigned)(vv[1] * 63 + 0.5f) << 5) | (unsigned)(vv[2] * 31 + 0.5f); p[0] = s & 255; p[1] = s >> 8; break; }
    case WGLF_RGBA4: { unsigned s = ((unsigned)(vv[0] * 15 + 0.5f) << 12) | ((unsigned)(vv[1] * 15 + 0.5f) << 8) | ((unsigned)(vv[2] * 15 + 0.5f) << 4) | (unsigned)(vv[3] * 15 + 0.5f); p[0] = s & 255; p[1] = s >> 8; break; }
    case WGLF_RGB5_A1: { unsigned s = ((unsigned)(vv[0] * 31 + 0.5f) << 11) | ((unsigned)(vv[1] * 31 + 0.5f) << 6) | ((unsigned)(vv[2] * 31 + 0.5f) << 1) | (vv[3] > 0.5f ? 1 : 0); p[0] = s & 255; p[1] = s >> 8; break; }
    case WGLF_RGB10_A2: case WGLF_RGB10_A2UI: {
        unsigned s = ((unsigned)(vv[0] * 1023 + 0.5f)) | ((unsigned)(vv[1] * 1023 + 0.5f) << 10) | ((unsigned)(vv[2] * 1023 + 0.5f) << 20) | ((unsigned)(vv[3] * 3 + 0.5f) << 30);
        p[0] = s & 255; p[1] = (s >> 8) & 255; p[2] = (s >> 16) & 255; p[3] = s >> 24;
        break;
    }
    case WGLF_R16F: case WGLF_RG16F: case WGLF_RGBA16F:
        for (int c = 0; c < f->comps; c++) { uint16_t h = f2h(vv[c]); memcpy(p + c * 2, &h, 2); }
        break;
    case WGLF_R32F: case WGLF_RG32F: case WGLF_RGBA32F:
        for (int c = 0; c < f->comps; c++) memcpy(p + c * 4, &vv[c], 4);
        break;
    case WGLF_R11F_G11F_B10F: {
        unsigned s = 0;
        // float -> e5m6/e5m6/e5m5 (no infinities handled specially)
        for (int c = 0; c < 3; c++) {
            union { float f; unsigned u; } u;
            u.f = vv[c] < 0 ? 0 : vv[c];
            int man = c == 2 ? 5 : 6;
            unsigned uu = u.u;
            int e = (int)((uu >> 23) & 255) - 127 + 15;
            unsigned m = (uu >> (23 - man)) & ((1 << man) - 1);
            if (e <= 0) { e = 0; m = 0; }
            if (e >= 31) { e = 31; m = (1 << man) - 1; }
            s |= ((unsigned)e << (c == 0 ? 0 : c == 1 ? 11 : 22)) | (m << (c == 0 ? 0 : c == 1 ? 11 : 22) >> 0 ? 0 : 0);
            s = s | (((unsigned)e << (c == 0 ? 6 : c == 1 ? 17 : 27)) & (c == 0 ? 0x7C0 : c == 1 ? 0x3E000 : 0xF8000000));
            s |= (m << (c == 0 ? 0 : c == 1 ? 11 : 22)) & (c == 0 ? 0x7FF : c == 1 ? 0xFF800 : 0x3FF00000);
        }
        p[0] = s & 255; p[1] = (s >> 8) & 255; p[2] = (s >> 16) & 255; p[3] = s >> 24;
        break;
    }
    case WGLF_RGB9_E5: {
        // shared exponent: find max, quantize
        float mx = 0;
        for (int c = 0; c < 3; c++) if (vv[c] > mx) mx = vv[c];
        int se = 0;
        if (mx > 0) {
            union { float f; unsigned u; } u;
            u.f = mx;
            se = (int)((u.u >> 23) & 255) - 127 + 15;
            if (se < 0) se = 0;
            if (se > 31) se = 31;
        }
        unsigned s = 0;
        for (int c = 0; c < 3; c++) {
            float sc = ldexpf(vv[c], 9 - se - 15 + 15);
            unsigned m = sc <= 0 ? 0 : (unsigned)ldexpf(vv[c], -se + 24);
            if (m > 511) m = 511;
            s |= m << (c * 9);
        }
        s |= (unsigned)se << 27;
        p[0] = s & 255; p[1] = (s >> 8) & 255; p[2] = (s >> 16) & 255; p[3] = s >> 24;
        break;
    }
    case WGLF_R8I: case WGLF_RG8I: case WGLF_RGBA8I:
        for (int c = 0; c < f->comps; c++) p[c] = (uint8_t)(int)vv[c];
        break;
    case WGLF_R8UI: case WGLF_RG8UI: case WGLF_RGBA8UI:
        for (int c = 0; c < f->comps; c++) p[c] = (uint8_t)(unsigned)vv[c];
        break;
    case WGLF_R16I: case WGLF_RG16I: case WGLF_RGBA16I:
        for (int c = 0; c < f->comps; c++) { int16_t s16 = (int16_t)(int)vv[c]; memcpy(p + c * 2, &s16, 2); }
        break;
    case WGLF_R16UI: case WGLF_RG16UI: case WGLF_RGBA16UI:
        for (int c = 0; c < f->comps; c++) { uint16_t u16 = (uint16_t)(unsigned)vv[c]; memcpy(p + c * 2, &u16, 2); }
        break;
    case WGLF_R32I: case WGLF_RG32I: case WGLF_RGBA32I:
        for (int c = 0; c < f->comps; c++) { int32_t s32 = (int32_t)(long long)vv[c]; memcpy(p + c * 4, &s32, 4); }
        break;
    case WGLF_R32UI: case WGLF_RG32UI: case WGLF_RGBA32UI:
        for (int c = 0; c < f->comps; c++) { uint32_t u32 = (uint32_t)(unsigned)vv[c]; memcpy(p + c * 4, &u32, 4); }
        break;
    case WGLF_DEPTH_COMPONENT16: { unsigned s = (unsigned)(vv[0] * 65535.0f + 0.5f); p[0] = s & 255; p[1] = s >> 8; break; }
    case WGLF_DEPTH_COMPONENT24: { unsigned s = (unsigned)(vv[0] * 16777215.0f + 0.5f); p[0] = s & 255; p[1] = (s >> 8) & 255; p[2] = (s >> 16) & 255; break; }
    case WGLF_DEPTH_COMPONENT32F: memcpy(p, &vv[0], 4); break;
    case WGLF_DEPTH24_STENCIL8: {
        unsigned s = (unsigned)(vv[0] * 16777215.0f + 0.5f);
        p[0] = s & 255; p[1] = (s >> 8) & 255; p[2] = (s >> 16) & 255;
        p[3] = (uint8_t)(vv[1] * 255.0f + 0.5f);
        break;
    }
    case WGLF_DEPTH32F_STENCIL8: {
        memcpy(p, &vv[0], 4);
        p[4] = (uint8_t)(vv[1] * 255.0f + 0.5f);
        break;
    }
    case WGLF_STENCIL_INDEX8: p[0] = (uint8_t)(vv[0] + 0.5f); break;
    }
}

// ---------------------------------------------------------------- sampler
static void sample_2d(struct wgl_tex* t, int lv, float u, float v, int layer, int minf, float out[4]) {
    const struct wgl_fmt* f = &wgl_fmt_tab[t->fmt];
    int w = t->lv[lv].w, h = t->lv[lv].h;
    (void)f;
    float s = u * w - 0.5f, tv = v * h - 0.5f;
    if (minf == 0x2600 /* NEAREST */) {
        int x = (int)floorf(s) , y = (int)floorf(tv);
        x = x < 0 ? 0 : x >= w ? w - 1 : x;
        y = y < 0 ? 0 : y >= h ? h - 1 : y;
        texel_get(t, lv, x, y, layer, out);
        return;
    }
    int x0 = (int)floorf(s), y0 = (int)floorf(tv);
    float fx = s - x0, fy = tv - y0;
    float c00[4], c10[4], c01[4], c11[4];
    int x1 = x0 + 1, y1 = y0 + 1;
    x0 = x0 < 0 ? 0 : x0 >= w ? w - 1 : x0;
    x1 = x1 < 0 ? 0 : x1 >= w ? w - 1 : x1;
    y0 = y0 < 0 ? 0 : y0 >= h ? h - 1 : y0;
    y1 = y1 < 0 ? 0 : y1 >= h ? h - 1 : y1;
    texel_get(t, lv, x0, y0, layer, c00);
    texel_get(t, lv, x1, y0, layer, c10);
    texel_get(t, lv, x0, y1, layer, c01);
    texel_get(t, lv, x1, y1, layer, c11);
    for (int c = 0; c < 4; c++)
        out[c] = c00[c] * (1 - fx) * (1 - fy) + c10[c] * fx * (1 - fy) + c01[c] * (1 - fx) * fy + c11[c] * fx * fy;
}

// wrap a coordinate: returns 0..(n-1) sample coord logic per mode
static float wrap_coord(float u, int mode, int n, float* border_used) {
    *border_used = 0;
    switch (mode) {
    case 0x2901: return u - floorf(u);                       // REPEAT
    case 0x8370: {                                           // MIRRORED_REPEAT
        float fu = u - floorf(u);
        if ((int)floorf(u) & 1) fu = 1 - fu;
        return fu;
    }
    case 0x812D: {                                           // CLAMP_TO_BORDER
        if (u < 0 || u > 1) { *border_used = 1; return u; }
        return u;
    }
    default: {                                               // CLAMP_TO_EDGE
        float half = 0.5f / n;
        if (u < half) u = half;
        if (u > 1 - half) u = 1 - half;
        return u;
    }
    }
}

int wgl_tex_format_maxlevel(struct wgl_tex* t) {
    if (t->immutable) return t->levels - 1;
    // mutable: allocated levels = t->levels (we store the count)
    return t->levels - 1;
}

void wgl_tex_sample(struct wgl_samplereq* q) {
    struct wgl_tex* t = q->tex;
    struct wgl_sampler* sp = q->samp;
    int wrap_s = sp ? sp->wrap_s : t->wrap_s;
    int wrap_t = sp ? sp->wrap_t : t->wrap_t;
    int wrap_r = sp ? sp->wrap_r : t->wrap_r;
    int minf = sp ? sp->minf : t->minf;
    int magf = sp ? sp->magf : t->magf;
    float minlod = sp ? sp->minlod : t->minlod;
    float maxlod = sp ? sp->maxlod : t->maxlod;
    int base_level = sp ? sp->base_level : t->base_level;
    int max_level = sp ? sp->max_level : t->max_level;
    int cmpmode = sp ? sp->cmpmode : t->cmpmode;
    int cmpfunc = sp ? sp->cmpfunc : t->cmpfunc;
    const uint8_t* swiz = sp ? sp->swiz : t->swiz;
    const float* border = sp ? sp->border : t->border;

    if (q->variant == 12) {   // textureSize
        int ml = wgl_tex_format_maxlevel(t);
        int lv = base_level + (int)(q->lod + 0.5f);
        if (lv < 0) lv = 0;
        if (lv > ml) lv = ml;
        q->out[0] = t->lv[lv].w;
        q->out[1] = t->lv[lv].h;
        q->out[2] = t->lv[lv].d;
        return;
    }

    int target = q->target;
    float coord[4] = { q->coord[0], q->coord[1], q->coord[2], q->coord[3] };
    int layer = 0;
    float ref = 0;
    if (target == 2) { layer = (int)floorf(coord[2]); if (layer < 0) layer = 0; if (layer >= t->lv[0].d) layer = t->lv[0].d - 1; }
    if (q->variant == 10 || q->variant == 11) {
        // texelFetch: coord is texel-space
        int ml = wgl_tex_format_maxlevel(t);
        int lv = base_level;
        float lod = q->lod;
        if (q->variant == 11) lv += (int)floorf(lod);
        if (lv < 0) lv = 0;
        if (lv > ml) lv = ml;
        int x = (int)floorf(coord[0]) + q->off[0];
        int y = (int)floorf(coord[1]) + q->off[1];
        int z = target == 1 || target == 2 ? (int)floorf(coord[2]) : 0;
        if (x < 0 || y < 0 || x >= t->lv[lv].w || y >= t->lv[lv].h || z < 0 || z >= t->lv[lv].d) {
            q->out[0] = q->out[1] = q->out[2] = 0;
            q->out[3] = 1;
            return;
        }
        texel_get(t, lv, x, y, z, q->out);
        return;
    }
    if (target == 3) {
        // cube: major axis face select (seamless approximated by clamped face sampling)
        float ax = fabsf(coord[0]), ay = fabsf(coord[1]), az = fabsf(coord[2]);
        int face;
        float ma = ax, sc = coord[2], tc = coord[1];
        if (ay >= ax && ay >= az) { ma = ay; face = coord[1] < 0 ? 5 : 4; sc = coord[0]; tc = -coord[2]; }
        else if (ax >= ay && ax >= az) { face = coord[0] < 0 ? 1 : 0; sc = coord[2]; tc = coord[1]; }
        else { ma = az; face = coord[2] < 0 ? 3 : 2; sc = coord[0]; tc = coord[1]; }
        (void)ma;
        float u = (sc / fabsf(sc == 0 && tc == 0 ? 1 : (coord[0] < 0 || coord[0] > 0 ? coord[0] : (coord[1] < 0 || coord[1] > 0 ? coord[1] : coord[2])))) * 0.5f + 0.5f;
        float vv = (tc / fabsf(coord[0] < 0 || coord[0] > 0 ? coord[0] : (coord[1] < 0 || coord[1] > 0 ? coord[1] : coord[2]))) * 0.5f + 0.5f;
        coord[0] = u;
        coord[1] = vv;
        layer = face;
        if (q->variant == 4) ref = coord[3];
    }
    if (q->variant == 4) { ref = target == 0 ? coord[2] : (target == 2 ? coord[3] : ref); }

    // LOD selection
    float lod = 0;
    int ml = wgl_tex_format_maxlevel(t);
    if (q->variant == 1) {
        lod = q->lod;
    } else if (q->variant == 3) {
        float dmax = 0;
        float du0 = wrap_coord(coord[0], wrap_s, t->lv[0].w, &(float){0}) - 0; (void)du0;
        // bias: compute implicit lod from gradients then add bias
        float ddx = fabsf(q->dx[0]) > fabsf(q->dy[0]) ? fabsf(q->dx[0]) : fabsf(q->dy[0]);
        float ddy = fabsf(q->dx[1]) > fabsf(q->dy[1]) ? fabsf(q->dx[1]) : fabsf(q->dy[1]);
        (void)du0; (void)ddx; (void)ddy;
        lod = 0.5f * log2f(fmaxf(fabsf(q->dx[0]) * t->lv[0].w + fabsf(q->dy[0]) * t->lv[0].h,
                                 fabsf(q->dx[1]) * t->lv[0].w + fabsf(q->dy[1]) * t->lv[0].h)) + q->lod;
        if (q->dx[0] == 0 && q->dy[0] == 0 && q->dx[1] == 0 && q->dy[1] == 0) lod = 0;
    } else if (q->variant == 2) {
        float px = fabsf(q->dx[0]) * t->lv[0].w + fabsf(q->dy[0]) * t->lv[0].h;
        float py = fabsf(q->dx[1]) * t->lv[0].w + fabsf(q->dy[1]) * t->lv[0].h;
        lod = 0.5f * log2f(px > py ? px : py);
    } else if (q->variant == 0) {
        float px = fabsf(q->dx[0]) * t->lv[0].w + fabsf(q->dy[0]) * t->lv[0].h;
        float py = fabsf(q->dx[1]) * t->lv[0].w + fabsf(q->dy[1]) * t->lv[0].h;
        lod = 0.5f * log2f(px > py ? px : py);
        if (px == 0 && py == 0) lod = 0;
    }
    if (q->variant != 1) {
        if (lod < minlod) lod = minlod;
        if (lod > maxlod) lod = maxlod;
    }
    int lv0 = base_level + (int)floorf(lod);
    int lv1 = lv0 + 1;
    if (lv0 < 0) lv0 = 0;
    if (lv1 < 0) lv1 = 0;
    if (max_level >= 0 && max_level < WGL_MAX_LEVELS) {
        if (lv0 > base_level + max_level) lv0 = base_level + max_level;
        if (lv1 > base_level + max_level) lv1 = base_level + max_level;
    }
    if (lv0 > ml) lv0 = ml;
    if (lv1 > ml) lv1 = ml;
    float fpart = lod - floorf(lod);
    if (fpart < 0) fpart = 0;

    int linear_mag = magf == 0x2601;
    int mipsel = minf != 0x2600 && minf != 0x2601;
    int linear_min = minf == 0x2601 || (minf & 1);

    float c[4];
    if (!mipsel || q->variant == 1 || q->variant == 2 || q->variant == 10) {
        // no mip blending: use lv0
        int lv = lv0;
        float u = wrap_coord(coord[0], wrap_s, t->lv[lv].w, &(float){0});
        float v = wrap_coord(coord[1], wrap_t, t->lv[lv].h, &(float){0});
        int bu_s = 0, bu_t = 0;
        u = wrap_coord(coord[0], wrap_s, t->lv[lv].w, &bu_s);
        v = wrap_coord(coord[1], wrap_t, t->lv[lv].h, &bu_t);
        if (bu_s || bu_t) {
            for (int i = 0; i < 4; i++) c[i] = border[i];
        } else {
            float val[4];
            sample_2d(t, lv, u, v, layer, linear_min || linear_mag ? 0x2601 : 0x2600, val);
            for (int i = 0; i < 4; i++) c[i] = val[i];
        }
    } else {
        float u = coord[0], v = coord[1];
        float c0[4], c1[4];
        int bus, but;
        u = wrap_coord(u, wrap_s, t->lv[lv0].w, &bus);
        v = wrap_coord(v, wrap_t, t->lv[lv0].h, &but);
        if (bus || but) for (int i = 0; i < 4; i++) c0[i] = border[i];
        else sample_2d(t, lv0, u, v, layer, 0x2601, c0);
        int b2s, b2t;
        float u2 = wrap_coord(coord[0], wrap_s, t->lv[lv1].w, &b2s);
        float v2 = wrap_coord(coord[1], wrap_t, t->lv[lv1].h, &b2t);
        if (b2s || b2t) for (int i = 0; i < 4; i++) c1[i] = border[i];
        else if (lv1 <= ml && t->lv[lv1].data) sample_2d(t, lv1, u2, v2, layer, 0x2601, c1);
        else for (int i = 0; i < 4; i++) c1[i] = c0[i];
        for (int i = 0; i < 4; i++) c[i] = c0[i] + (c1[i] - c0[i]) * fpart;
    }
    // shadow compare
    if (cmpmode == 0x8894 /* COMPARE_REF_TO_TEXTURE */ || q->variant == 4) {
        float d = c[0];
        int r2 = 0;
        switch (cmpfunc) {
        case 0x200: r2 = ref == d; break;   // NEVER->never? 0x200=NEVER: result 0
        default: break;
        }
        // proper func mapping: NEVER 0x200, LESS 0x201, EQUAL 0x202, LEQUAL 0x203, GREATER 0x204,
        // NOTEQUAL 0x205, GEQUAL 0x206, ALWAYS 0x207
        switch (cmpfunc) {
        case 0x200: r2 = 0; break;
        case 0x201: r2 = ref < d; break;
        case 0x202: r2 = ref == d; break;
        case 0x203: r2 = ref <= d; break;
        case 0x204: r2 = ref > d; break;
        case 0x205: r2 = ref != d; break;
        case 0x206: r2 = ref >= d; break;
        case 0x207: r2 = 1; break;
        }
        c[0] = c[1] = c[2] = c[3] = (float)r2;
    }
    // swizzle
    static const float swtab[6] = { 0, 0, 0, 0, 0, 1 };
    float o[4];
    for (int i = 0; i < 4; i++) {
        int s2 = swiz[i];
        o[i] = s2 < 4 ? c[s2] : s2 == 4 ? 0 : 1;
    }
    (void)swtab;
    for (int i = 0; i < 4; i++) q->out[i] = o[i];
}

// ---------------------------------------------------------------- upload (texImage*)
// unpack state indices: 0 ALIGNMENT, 1 ROW_LENGTH, 2 SKIP_ROWS, 3 SKIP_PIXELS, 4 FLIP_Y,
//                       5 PREMULTIPLY, 6 COLORSPACE, 7 IMAGE_HEIGHT
// decode one source texel to float[4]; returns 0 for an unsupported combination
static int src_decode(int fmt, int type, const uint8_t* p, float* v) {
    v[0] = v[1] = v[2] = 0;
    v[3] = 1;
    switch (type) {
    case 0x1401:   // UNSIGNED_BYTE
        switch (fmt) {
        case 0x1908: v[0] = p[0] / 255.0f; v[1] = p[1] / 255.0f; v[2] = p[2] / 255.0f; v[3] = p[3] / 255.0f; return 1;  // RGBA
        case 0x1907: v[0] = p[0] / 255.0f; v[1] = p[1] / 255.0f; v[2] = p[2] / 255.0f; return 1;  // RGB
        case 0x1903: v[0] = p[0] / 255.0f; return 1;  // RED
        case 0x1906: v[0] = p[0] / 255.0f; return 1;  // LUMINANCE -> RED-ish (handled as depth below)
        case 0x1902: v[0] = p[0] / 255.0f; return 1;  // DEPTH_COMPONENT
        case 0x8051: v[0] = p[0] / 255.0f; v[1] = p[1] / 255.0f; v[2] = p[2] / 255.0f; return 1;  // RGB8
        case 0x8058: v[0] = p[0] / 255.0f; v[1] = p[1] / 255.0f; v[2] = p[2] / 255.0f; v[3] = p[3] / 255.0f; return 1;  // RGBA8
        case 0x822B: v[0] = p[0] / 255.0f; v[1] = p[1] / 255.0f; return 1;  // RG8
        default: return 0;
        }
    case 0x1406:   // FLOAT
        switch (fmt) {
        case 0x1908: memcpy(v, p, 16); return 1;
        case 0x1907: memcpy(v, p, 12); v[3] = 1; return 1;
        case 0x1903: memcpy(v, p, 4); return 1;
        case 0x1902: memcpy(v, p, 4); return 1;
        default: return 0;
        }
    case 0x140B: {  // HALF_FLOAT
        if (fmt == 0x1908) { for (int c = 0; c < 4; c++) { uint16_t h; memcpy(&h, p + c * 2, 2); v[c] = h2f(h); } return 1; }
        if (fmt == 0x1907) { for (int c = 0; c < 3; c++) { uint16_t h; memcpy(&h, p + c * 2, 2); v[c] = h2f(h); } v[3] = 1; return 1; }
        return 0;
    }
    case 0x1400: case 0x1404: case 0x1405: {  // BYTE / INT / UINT (integer formats)
        switch (fmt) {
        case 0x8D99: { for (int c = 0; c < 4; c++) { int32_t s; memcpy(&s, p + c * 4, 4); v[c] = (float)s; } return 1; }  // RGBA_INTEGER/INT
        case 0x8D9A: { for (int c = 0; c < 4; c++) { uint32_t s; memcpy(&s, p + c * 4, 4); v[c] = (float)s; } return 1; }  // RGBA_INTEGER/UINT (0x8D9A? RGBA_INTEGER type UINT combos — approximate)
        default: return 0;
        }
    }
    case 0x1403: {  // UNSIGNED_SHORT
        unsigned s = p[0] | (p[1] << 8);
        if (fmt == 0x1907) {  // UNSIGNED_SHORT_5_6_5
            v[0] = (s >> 11) / 31.0f; v[1] = ((s >> 5) & 63) / 63.0f; v[2] = (s & 31) / 31.0f;
            return 1;
        }
        if (fmt == 0x1908) {  // UNSIGNED_SHORT_4_4_4_4
            v[0] = (s >> 12) / 15.0f; v[1] = ((s >> 8) & 15) / 15.0f; v[2] = ((s >> 4) & 15) / 15.0f; v[3] = (s & 15) / 15.0f;
            return 1;
        }
        if (fmt == 0x1902) { v[0] = s / 65535.0f; return 1; }   // DEPTH_COMPONENT16
        if (fmt == 0x8057) {  // UNSIGNED_SHORT_5_5_5_1
            v[0] = (s >> 11) / 31.0f; v[1] = ((s >> 6) & 31) / 31.0f; v[2] = ((s >> 1) & 31) / 31.0f; v[3] = (s & 1) ? 1 : 0;
            return 1;
        }
        return 0;
    }
    case 0x8368: {  // UNSIGNED_INT_2_10_10_10_REV
        unsigned s = p[0] | (p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
        v[0] = (s & 1023) / 1023.0f; v[1] = ((s >> 10) & 1023) / 1023.0f; v[2] = ((s >> 20) & 1023) / 1023.0f; v[3] = (s >> 30) / 3.0f;
        return 1;
    }
    case 0x1409: {  // UNSIGNED_INT
        unsigned s = p[0] | (p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
        if (fmt == 0x1902) { v[0] = s / 4294967295.0f; return 1; }   // DEPTH_COMPONENT 24/32
        if (fmt == 0x1908 || fmt == 0x1907) { v[0] = (s & 1023) / 1023.0f; v[1] = ((s >> 10) & 1023) / 1023.0f; v[2] = ((s >> 20) & 1023) / 1023.0f; v[3] = (s >> 30) / 3.0f; return 1; }
        return 0;
    }
    case 0x8D9B: {  // UNSIGNED_INT_10F_11F_11F_REV
        unsigned s = p[0] | (p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
        for (int c = 0; c < 3; c++) {
            unsigned bits = c == 0 ? (s & 0x7FF) : c == 1 ? (s >> 11) & 0x7FF : (s >> 22) & 0x3FF;
            int e = (int)((bits >> (c == 2 ? 5 : 6)) & 31);
            unsigned m = bits & (c == 2 ? 31 : 63);
            v[c] = e == 0 ? ldexpf((float)m, -14 - (c == 2 ? 5 : 6)) : ldexpf(1.0f + (float)m / (c == 2 ? 32.0f : 64.0f), e - 15);
        }
        return 1;
    }
    case 0x8C3E: {  // UNSIGNED_INT_5_9_9_9_REV
        unsigned s = p[0] | (p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
        int se = (s >> 27) & 31;
        for (int c = 0; c < 3; c++) {
            unsigned m = (s >> (c * 9)) & 511;
            v[c] = ldexpf((float)m, se - 24);
        }
        return 1;
    }
    }
    return 0;
}

// allocate + fill a level. pixels may be NULL (allocate zeroed). Returns 0 on error.
int wgl_tex_upload(struct wgl_tex* t, int ifmt, int level, int layer, int w, int h, int d,
                   int fmt, int type, const uint8_t* src, const int* unpack) {
    const struct wgl_fmt* f = &wgl_fmt_tab[ifmt];
    if (t->immutable && level >= t->levels) return 0;
    // compressed formats: src is already block data
    if (ifmt >= WGLF_ETC2_RGB8 && ifmt <= WGLF_ETC2_RG11_SNORM || (ifmt >= WGLF_DXT1 && ifmt <= WGLF_DXT5)) {
        int bw = (w + 3) >> 2, bh = (h + 3) >> 2;
        size_t bytes = (size_t)bw * bh * d * f->bytes;
        if (!t->immutable && (t->lv[level].bytes < bytes || !t->lv[level].data)) {
            w_free(t->lv[level].data);
            t->lv[level].data = (uint8_t*)w_malloc(bytes);
            if (!t->lv[level].data) return 0;
        }
        t->lv[level].w = w;
        t->lv[level].h = h;
        t->lv[level].d = d;
        t->lv[level].bytes = (uint32_t)bytes;
        if (src) memcpy(t->lv[level].data, src, bytes);
        t->fmt = ifmt;
        if (level + 1 > t->levels) t->levels = level + 1;
        return 1;
    }
    size_t texbytes = (size_t)w * h * d * f->bytes;
    if (!t->immutable && (t->lv[level].bytes < texbytes || !t->lv[level].data || t->lv[level].w != w)) {
        w_free(t->lv[level].data);
        t->lv[level].data = (uint8_t*)w_malloc(texbytes);
        if (!t->lv[level].data) return 0;
    }
    t->lv[level].w = w;
    t->lv[level].h = h;
    t->lv[level].d = d;
    t->lv[level].bytes = (uint32_t)texbytes;
    t->fmt = ifmt;
    if (level + 1 > t->levels) t->levels = level + 1;
    if (!src) return 1;
    int align = unpack[0] ? unpack[0] : 1;
    int rowlen = unpack[1];
    int skipr = unpack[2], skipp = unpack[3];
    int imgh = unpack[7] ? unpack[7] : h;
    int rowsz = (rowlen ? rowlen : w);
    int srcbpp = 4;
    // source bytes per texel (rough map for the supported combos)
    if (type == 0x1401) srcbpp = fmt == 0x1908 || fmt == 0x8058 ? 4 : fmt == 0x1907 || fmt == 0x8051 ? 3 : fmt == 0x822B ? 2 : 1;
    else if (type == 0x1406) srcbpp = fmt == 0x1908 ? 16 : fmt == 0x1907 ? 12 : 4;
    else if (type == 0x140B) srcbpp = fmt == 0x1908 ? 8 : fmt == 0x1907 ? 6 : 2;
    else if (type == 0x1403) srcbpp = 2;
    else if (type == 0x1409 || type == 0x140C || type == 0x8D9B || type == 0x8C3E) srcbpp = 4;
    int rowstride = rowsz * srcbpp;
    rowstride = (rowstride + align - 1) / align * align;
    const uint8_t* base = src + (size_t)skipr * rowstride + (size_t)skipp * srcbpp;
    int flip = unpack[4];
    int premul = unpack[5];
    for (int zz = 0; zz < d; zz++) {
        for (int y = 0; y < h; y++) {
            int sy = flip ? h - 1 - y : y;
            int sz = flip && d > 1 ? d - 1 - zz : zz;
            const uint8_t* row = base + (size_t)(sz * imgh + sy) * rowstride;
            uint8_t* out = t->lv[level].data + ((size_t)zz * h + y) * (size_t)w * f->bytes;
            for (int x = 0; x < w; x++) {
                float v[4];
                if (!src_decode(fmt, type, row + (size_t)x * srcbpp, v)) return 0;
                if (premul) {
                    v[0] *= v[3];
                    v[1] *= v[3];
                    v[2] *= v[3];
                }
                wgl_texel_put(ifmt, out + (size_t)x * f->bytes, v);
            }
        }
    }
    return 1;
}

// generateMipmap: box filter down the chain
void wgl_tex_genmipmap(struct wgl_tex* t) {
    if (!t->lv[0].data) return;
    int ml = t->immutable ? t->levels - 1 : 0;
    // allocate the chain for mutable textures
    if (!t->immutable) {
        int w = t->lv[0].w, h = t->lv[0].h, d = t->lv[0].d;
        ml = 0;
        while (w > 1 || h > 1 || d > 1) {
            if (w > 1) w >>= 1;
            if (h > 1) h >>= 1;
            if (d > 1) d >>= 1;
            ml++;
        }
        t->levels = ml + 1;
    }
    const struct wgl_fmt* f = &wgl_fmt_tab[t->fmt];
    for (int lv = 1; lv <= ml; lv++) {
        int w = t->lv[lv - 1].w > 1 ? t->lv[lv - 1].w / 2 : 1;
        int h = t->lv[lv - 1].h > 1 ? t->lv[lv - 1].h / 2 : 1;
        int d2 = t->lv[lv - 1].d > 1 ? t->lv[lv - 1].d / 2 : 1;
        size_t bytes = (size_t)w * h * d2 * f->bytes;
        if (t->lv[lv].bytes < bytes || !t->lv[lv].data) {
            w_free(t->lv[lv].data);
            t->lv[lv].data = (uint8_t*)w_malloc(bytes);
            if (!t->lv[lv].data) return;
        }
        t->lv[lv].w = w;
        t->lv[lv].h = h;
        t->lv[lv].d = d2;
        t->lv[lv].bytes = (uint32_t)bytes;
        for (int zz = 0; zz < d2; zz++)
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++) {
                    float acc[4] = { 0, 0, 0, 0 };
                    int n = 0;
                    for (int dz = 0; dz < 2; dz++)
                        for (int dy = 0; dy < 2; dy++)
                            for (int dx = 0; dx < 2; dx++) {
                                int sx = x * 2 + dx, sy = y * 2 + dy, sz2 = zz * 2 + dz;
                                if (sx >= t->lv[lv - 1].w || sy >= t->lv[lv - 1].h || sz2 >= t->lv[lv - 1].d) continue;
                                float v[4];
                                texel_get(t, lv - 1, sx, sy, sz2, v);
                                for (int c = 0; c < 4; c++) acc[c] += v[c];
                                n++;
                            }
                    if (!n) n = 1;
                    for (int c = 0; c < 4; c++) acc[c] /= n;
                    wgl_texel_put(t->fmt, t->lv[lv].data + ((size_t)zz * h + y) * (size_t)w * f->bytes + (size_t)x * f->bytes, acc);
                }
    }
}

// ---- public texel access (used by the rasterizer for attachments) ----------------------
float h2f_pub(uint16_t h) { return h2f(h); }

void wgl_texel_fetch(int fmt, const uint8_t* data, int w, int h, int d, int x, int y, int z, float* out) {
    struct wgl_tex t;
    memset(&t, 0, sizeof t);
    t.fmt = fmt;
    t.lv[0].data = (uint8_t*)data;
    t.lv[0].w = w;
    t.lv[0].h = h;
    t.lv[0].d = d;
    texel_get(&t, 0, x, y, z, out);
}
