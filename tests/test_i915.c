// Host test for the pure Intel-graphics helpers in src/i915.c: device id
// classification and register/PTE decoding. The id list below is independent of
// the implementation (spot checks per platform across all generations).
#include <stdio.h>
#include <string.h>
#include "../src/i915.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

struct id { uint16_t id; uint8_t gen; };

int main(void) {
    static const struct id ids[] = {
        { 0x2582, 3 }, { 0x27A2, 3 }, { 0x2972, 4 }, { 0x2A42, 4 }, { 0x2E22, 4 }, { 0xA011, 3 },
        { 0x0042, 5 }, { 0x0046, 5 },
        { 0x0102, 6 }, { 0x0116, 6 }, { 0x0126, 6 },
        { 0x0152, 7 }, { 0x0162, 7 }, { 0x0166, 7 }, { 0x0F31, 7 },
        { 0x0412, 7 }, { 0x0A16, 7 }, { 0x0D22, 7 }, { 0x0C06, 7 },
        { 0x1616, 8 }, { 0x1626, 8 }, { 0x162B, 8 }, { 0x22B1, 8 },
        { 0x1912, 9 }, { 0x191B, 9 }, { 0x1926, 9 }, { 0x5912, 9 }, { 0x591B, 9 }, { 0x3E92, 9 }, { 0x3E9B, 9 },
        { 0x9B41, 9 }, { 0x9BC8, 9 }, { 0x3185, 9 }, { 0x1A84, 9 }, { 0x5A85, 9 },
        { 0x8A52, 11 }, { 0x8A56, 11 }, { 0x4541, 11 },
        { 0x9A49, 12 }, { 0x9A40, 12 }, { 0x4C8A, 12 }, { 0x4680, 12 }, { 0x46A6, 12 }, { 0xA780, 12 }, { 0x4905, 12 },
    };
    for (unsigned i = 0; i < sizeof ids / sizeof ids[0]; i++) {
        struct i915_gen g = i915_classify(ids[i].id);
        CHECK(g.gen == ids[i].gen, "id %04x: gen %d, want %d (%s)", ids[i].id, g.gen, ids[i].gen, g.name);
    }
    CHECK(i915_classify(0x1234).gen == 0, "unknown id must stay unknown");
    CHECK(i915_display_base(0x22B1) == 0x180000 && i915_display_base(0x0F31) == 0x180000 && i915_display_base(0x1912) == 0 &&
          i915_display_base(0x0166) == 0, "Valleyview/Cherryview display registers sit at BAR0 + 0x180000");
    CHECK(strstr(i915_classify(0x1912).name, "Skylake") != 0, "name");
    CHECK(strstr(i915_classify(0x9A49).name, "Tiger") != 0, "name");

    // plane control decode
    CHECK(i915_plane_enabled(9, 0x84000000u) == 1 && i915_plane_enabled(9, 0x04000000u) == 0, "enable bit");
    CHECK(strcmp(i915_plane_format(9, 4u << 24), "XRGB 8888") == 0, "gen9 format");
    CHECK(strcmp(i915_plane_format(7, 6u << 26), "XRGB 8888") == 0, "gen7 format");
    CHECK(strcmp(i915_plane_format(7, 2u << 26), "8bpp indexed") == 0, "gen7 8bpp");
    CHECK(i915_plane_tiling(9, 0) == 0 && i915_plane_tiling(9, 1u << 10) == 1 && i915_plane_tiling(9, 4u << 10) == 2, "gen9 tiling");
    CHECK(i915_plane_tiling(7, 0) == 0 && i915_plane_tiling(7, 1u << 10) == 1, "gen7 tiling");

    // PTEs
    CHECK(i915_pte_phys(8, 0x12345003u, 1) == 0x112345000ull, "gen8 pte");
    CHECK(i915_pte_phys(8, 0x12345003u, 0x80) == 0x12345000ull, "gen8 pte ignores bit 39+");
    CHECK(i915_pte_phys(7, 0x12345013u, 0) == 0x112345000ull, "gen7 pte high bits");
    CHECK(i915_pte_phys(5, 0x12345001u, 0) == 0x12345000ull, "gen5 pte");
    CHECK(i915_pte_valid(9, 3) == 1 && i915_pte_valid(9, 2) == 0, "valid bit");

    // the takeover health rule: a 1366x768 panel scanning the bootloader
    // framebuffer at the backbuffer's stride; everything else refuses
    struct i915_pipe pi = { 0, 1366, 768, 1366 * 4, 0xC0000000u, 6u << 26, 0x12345 << 12, 0x112345000ull, 1 };
    CHECK(i915_pipe_healthy(&pi, 1366, 768, 0x112345000ull, 0xFFFFFFFFu) == 1, "GOP scanning the bootloader framebuffer: take over");
    CHECK(i915_pipe_healthy(&pi, 1366, 768, 0, 0xFFFFFFFFu) == 1, "no bootloader framebuffer: stride match is enough");
    CHECK(i915_pipe_healthy(&pi, 1366, 768, 0x998877000ull, 0xFFFFFFFFu) == 0, "plane scans a different buffer than GRUB gave us: refuse");
    CHECK(i915_pipe_healthy(&pi, 1367, 768, 0x112345000ull, 0xFFFFFFFFu) == 0, "width mismatch: refuse");
    CHECK(i915_pipe_healthy(&pi, 1366, 769, 0x112345000ull, 0xFFFFFFFFu) == 0, "height mismatch: refuse");
    {
        struct i915_pipe odd = pi;
        odd.stride = 1376 * 4;                 // padded stride: not our backbuffer layout
        CHECK(i915_pipe_healthy(&odd, 1366, 768, 0, 0xFFFFFFFFu) == 0, "stride mismatch with no fb: refuse");
    }
    {
        struct i915_pipe bad = pi;
        bad.surf_valid = 0;
        CHECK(i915_pipe_healthy(&bad, 1366, 768, 0x112345000ull, 0xFFFFFFFFu) == 0, "surf GTT entry invalid: refuse");

    // 2026-12-02 laptop: the fb is a page of the APERTURE (mboot address = BAR2 + k*4K) while the
    // plane PTE targets the stolen page under it. The health check must match by aperture page index.
    struct i915_pipe aper;
    memset(&aper, 0, sizeof aper);
    aper.pipe = 1; aper.w = 1366; aper.h = 768; aper.stride = 1366 * 4;
    aper.surf = 0x00000000;                 // DSPSURF = PTE index 0
    aper.surf_valid = 1; aper.surf_phys = 0x7CE00000ull;
    CHECK(i915_pipe_healthy(&aper, 1366, 768, 0x90000000ull, 0) == 1, "fb = aperture page 0 and the plane scans PTE 0: take over (real laptop shape)");
    CHECK(i915_pipe_healthy(&aper, 1366, 768, 0x90000000ull, 3) == 0, "plane scans PTE 0 but the fb is aperture page 3: refuse");
    aper.stride = 5504;                     // the GOP pads 1366 to a 1376-pixel stride: takeover reprograms it
    CHECK(i915_pipe_healthy(&aper, 1366, 768, 0x90000000ull, 0) == 1, "padded GOP stride does not block the takeover (stride gets reprogrammed)");
    }

    // `gpu flip` mode selector (exact words)
    CHECK(i915_flip_mode("gop") == 0, "flip gop");
    CHECK(i915_flip_mode("ram") == 1, "flip ram");
    CHECK(i915_flip_mode("ram2") == 2, "flip ram2");
    CHECK(i915_flip_mode("ram3") == 3, "flip ram3");
    CHECK(i915_flip_mode("take") == 4, "flip take");
    CHECK(i915_flip_mode("stolen") == -1 && i915_flip_mode("ram55") == -1,
          "the blind/aliased variants are dropped");
    CHECK(i915_flip_mode("ramplainx") == -1 && i915_flip_mode("go") == -1 && i915_flip_mode("") == -1,
          "flip selector refuses prefixes and junk");

    printf(fails ? "FAILED %d\n" : "ALL OK\n", fails);
    return fails != 0;
}
