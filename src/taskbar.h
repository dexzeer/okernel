#ifndef TASKBAR_H_MOD
#define TASKBAR_H_MOD

// Desktop dock (taskbar.c). TASKBAR_H itself lives in window.h.
#define TB_HIT_NONE  (-1)

// Dock apps, in drawing order.
#define TB_APP_TERM  0
#define TB_APP_WEB   1
#define TB_APP_FILES 2

// App slot under (mx, my), or TB_HIT_NONE. Returns TB_APP_*, not a window id.
int  taskbar_hit(int mx, int my);
// Screen rectangle {x, y, w, h} of an app's slot.
int  taskbar_app_rect(int app, int r[4]);
// Which dock app owns a window (-1 if it has no slot). Used by minimize/restore.
int  taskbar_app_for_window(int id);
// Mark the bottom band dirty when a repair or window paint touched it.
// The dock is repainted as the final overlay by taskbar_update.
void taskbar_damage(int x, int y, int w, int h);
// Recomposite the scene under the bottom band and draw the dock on top.
void taskbar_paint(void);
// Per frame: animate, and repaint the overlay if its state or scene changed.
// Returns 1 when the dock state changed.
int  taskbar_update(unsigned fps);
// True while a hover animation still has frames to run.
int  taskbar_busy(void);
void taskbar_invalidate(void);
// Screen rectangle {x, y, w, h} of the dock slot a window minimizes into;
// 0 if it has none. (Kept for winfx's minimize animation.)
int  taskbar_button_rect(int id, int r[4]);
// Draw the 20 px app icon of window `id` (the same icon as its dock slot).
struct wsurf;
void taskbar_draw_window_icon(struct wsurf* s, int id, int x, int y);

#endif
