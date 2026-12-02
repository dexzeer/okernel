// Host test: typing into a text field is a display-only change. The value edit
// must re-emit the display list (the typed glyphs appear in the paint) WITHOUT a
// restyle + relayout (wdoc_layout_epoch does not advance) and WITHOUT moving any
// other pixel (only the field's own box changes).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "web/wdoc.h"
#include "web/wdoc_int.h"
#include "web/wdom.h"
#include "web/layout.h"
#include "web/paint.h"

static int fails;
#define CHECK(c, m) do { if (c) printf("PASS: %s\n", m); else { printf("FAIL: %s\n", m); fails++; } } while (0)

int main(void) {
    static const char html[] =
        "<html><body style='margin:0;background:#ffffff'>"
        "<p style='margin:0;padding:8px;font-size:16px'>hello world</p>"
        "<input id=q style='margin:8px;width:300px;height:24px;font-size:16px'>"
        "<p style='margin:0;padding:8px;font-size:16px'>footer text</p>"
        "</body></html>";
    struct wdoc* d = wdoc_new();
    CHECK(wdoc_load(d, "http://x.test/", html, (int)strlen(html), "utf-8") == 0, "load");

    struct wdom* dom = wdoc_dom(d);
    int q = wdom_find_id(dom, "q");
    CHECK(q >= 0, "the input element exists");

    wdoc_set_viewport(d, 400, 300);
    wdoc_update(d);
    uint32_t epoch0 = wdoc_layout_epoch(d);

    // paint the empty page into a surface
    enum { W = 400, H = 300 };
    uint32_t* a = (uint32_t*)calloc(W * H, 4);
    struct wsurf s = { a, W, H, W, 0, 0, W, H };
    wdoc_paint(d, &s, 0);

    // type a character by setting the value through the same path edit_field uses
    wdom_set_attr(dom, q, A_value, "x", 1);
    wdoc_value_changed(d);
    uint32_t r = wdoc_update(d);
    uint32_t epoch1 = wdoc_layout_epoch(d);
    CHECK(r == 1, "the value edit produced an update");
    CHECK(epoch1 == epoch0, "no relayout happened (layout epoch unchanged)");

    uint32_t* b = (uint32_t*)calloc(W * H, 4);
    struct wsurf s2 = { b, W, H, W, 0, 0, W, H };
    wdoc_paint(d, &s2, 0);

    // the header and footer paragraphs must be pixel-identical; only the field box differs
    int header_diff = 0, footer_diff = 0, qx, qy, qw, qh;
    CHECK(wdoc_node_rect(d, q, &qx, &qy, &qw, &qh) == 1, "the field has a box");
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            if (a[y * W + x] == b[y * W + x]) continue;
            int in_field = (x >= qx && x < qx + qw && y >= qy && y < qy + qh);
            if (in_field) continue;
            if (y < qy) header_diff++;
            else footer_diff++;
        }
    }
    CHECK(header_diff == 0, "nothing above the field changed");
    CHECK(footer_diff == 0, "nothing below the field changed");

    // and the field itself DID change (the typed glyph was drawn)
    int field_diff = 0;
    for (int y = qy; y < qy + qh; y++)
        for (int x = qx; x < qx + qw; x++)
            if (a[y * W + x] != b[y * W + x]) field_diff++;
    CHECK(field_diff > 0, "the typed glyph is painted inside the field");

    free(a); free(b);
    wdoc_free(d);
    printf(fails ? "RESULT FAIL (%d)\n" : "RESULT PASS\n", fails);
    return fails ? 1 : 0;
}
