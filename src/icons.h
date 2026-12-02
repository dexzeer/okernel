#ifndef ICONS_H
#define ICONS_H

// KAnarchy icon registry: crisp anti-aliased vector glyphs on the UI drawing
// stack (ui_draw.h), drawn into any struct wsurf at any box size. One source of
// truth for the taskbar, window title bars, the file manager and the dock.
//
// Integer/fixed-point only (compiled with the desktop's -mno-sse flags): the
// scale factors are folded into integer arithmetic, no runtime float.
#include <stdint.h>
#include "web/surface.h"

enum {
    ICON_TERM, ICON_WEB, ICON_FILES, ICON_EDITOR, ICON_INFO, ICON_GAME,
    ICON_FOLDER, ICON_FILE_TEXT, ICON_FILE_BIN, ICON_DRIVE, ICON_COUNT
};

// Draw icon `kind` in a size x size box at (x, y) on surface s. `color` is the
// primary (stroke/body) colour (0 = default ink); `a` 0/255 = opaque, else it
// is applied as an alpha to `color`.
void icon_draw(struct wsurf* s, int kind, int x, int y, int size, uint32_t color, int a);

// Same, with a second accent colour for the glyph's small details (the
// terminal prompt, a folder tab, a browser satellite, a file's folded
// corner). `accent` 0 = the KAnarchy red. Alpha applies to both colours.
void icon_draw_tinted(struct wsurf* s, int kind, int x, int y, int size,
                      uint32_t color, uint32_t accent, int a);

// Convenience: draw onto the desktop backbuffer at (x, y) and mark the box dirty.
void icon_draw_screen(int kind, int x, int y, int size, uint32_t color);

#endif
