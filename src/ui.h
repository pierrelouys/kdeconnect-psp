/* GU + intraFont user interface: screens, input, pickers and the PSP's own
 * network dialog. Screen is 480x272; text y is the baseline. */
#ifndef KDC_UI_H
#define KDC_UI_H

#include <stddef.h>

#define UI_MSG_LINES 8
#define UI_MSG_WIDTH 80

#define UI_W 480
#define UI_H 272

/* Colours are ABGR (0xAABBGGRR). */
#define UI_COL_BG      0xFF1E1814
#define UI_COL_PANEL   0xFF2D2620
#define UI_COL_SEL     0xFF5A4630
#define UI_COL_ACCENT  0xFFE9AE3D
#define UI_COL_TEXT    0xFFF0F0F0
#define UI_COL_DIM     0xFF9C9690
#define UI_COL_GOOD    0xFF60AE27
#define UI_COL_WARN    0xFF3DB9F6
#define UI_COL_BAD     0xFF5344DA

#ifdef __cplusplus
extern "C" {
#endif

/* HOME > Exit Game. The exit callback (main.c) clears g_running; every input
 * poll and every wait for a frame in the UI layer (always on the calling,
 * main thread) then calls app_exit(), which shuts down cleanly. */
extern volatile int g_running;
void app_exit(void) __attribute__((noreturn));
#define UI_EXIT_IF_REQUESTED() do { if (!g_running) app_exit(); } while (0)

/* Brings up the GU, loads the fonts and starts the UI thread. Call once,
 * first. From then on ALL drawing happens on that thread, at the display's
 * pace, so the screen keeps refreshing whatever the rest of the app is doing.
 * Other threads only choose what is shown (the calls below). A screen callback
 * runs on the UI thread with the draw lock held: it may read shared state but
 * must not call anything that takes the lock (ui_msg, ui_set_screen, ...). */
void ui_init(void);

/* The draw lock. Take it around changes to state a screen callback reads when
 * a half-updated value could matter (lists rebuilt in place, buffers freed). */
void ui_lock(void);
void ui_unlock(void);

/* The screen drawn by ui_redraw()/ui_msg(). `fn` only issues drawing calls
 * (ui_fill/ui_text/...); the frame is opened and presented by the UI layer.
 * NULL selects a plain startup screen showing the status lines. */
void ui_set_screen(void (*fn)(void));
void (*ui_get_screen(void))(void);

/* Show the current screen; returns once a frame with it has been presented,
 * so calling it in a loop paces the loop to the display. */
void ui_redraw(void);
/* Show `fn` (does not change the current screen) and wait for that frame. The
 * UI thread keeps showing `fn` until another screen is requested. */
void ui_draw(void (*fn)(void));
/* Same as ui_draw, but returns at once. For code that must not lose time. */
void ui_show(void (*fn)(void));

/* Append a status line (and redraw). */
void ui_msg(const char *fmt, ...);
const char *ui_msg_line(int index_from_oldest);  /* NULL when empty */
int  ui_msg_count(void);

/* Input. ui_poll() returns buttons newly pressed since the previous call and
 * refreshes the held mask. */
unsigned ui_poll(void);
unsigned ui_held(void);

/* ---- drawing primitives (only inside a screen callback) ------------------ */
void ui_fill(int x, int y, int w, int h, unsigned abgr);
int  ui_text_width(int bold, const char *s);
/* Left aligned; text is cut with "..." at max_w pixels (0 = no limit). */
void ui_text(int x, int y, int max_w, unsigned abgr, int bold, const char *fmt, ...);
/* Like ui_text, but when too long the START is cut ("...ceived/photo.jpg"):
 * for paths, where the end matters most. */
void ui_text_tail(int x, int y, int max_w, unsigned abgr, int bold, const char *fmt, ...);
void ui_text_right(int x_right, int y, unsigned abgr, int bold, const char *fmt, ...);
void ui_text_center(int x_center, int y, unsigned abgr, int bold, const char *fmt, ...);
/* Word-wrapped paragraph; returns the baseline y of the next free line. */
int  ui_text_wrap(int x, int y, int max_w, int line_h, unsigned abgr, const char *text);
void ui_header(const char *title, const char *right);
void ui_footer(const char *hint);
/* Four signal bars, 16 px high, bottom edge at y_bottom. pct < 0 = unknown. */
void ui_signal(int x, int y_bottom, int pct);
/* Colour that goes with a signal strength (UI_COL_DIM when unknown). */
unsigned ui_signal_color(int pct);

/* ---- one-shot screens ------------------------------------------------------ */

/* Busy spinner with elapsed time for long computations; safe to call very
 * often (throttled internally). */
void ui_busy(const char *label);
/* Same, with a second dim line under the timer (may be NULL). Main thread
 * only. */
void ui_busy_ex(const char *label, const char *sub);
/* Restarts the elapsed-time counter for a new job. */
void ui_busy_reset(void);

/* Shows a message and blocks until one of the buttons in `mask` is pressed;
 * returns that button. */
unsigned ui_wait_button(const char *title, const char *text,
                        const char *hint, unsigned mask);

/* Shows a message with a vertical menu under it (UP/DOWN, X to choose).
 * Blocks and returns the chosen index; there is no cancel. */
int ui_choose(const char *title, const char *text,
              const char *const *items, int count);

/* Shows an error and never returns (HOME exits). */
void ui_fatal(const char *text) __attribute__((noreturn));

/* List picker. Returns the chosen index, or -1 when cancelled (O/TRIANGLE). */
int ui_pick_list(const char *title, const char *items, size_t stride, int count);

/* File browser, starting on the memory stick. Returns 1 and fills `out` on
 * selection, 0 when cancelled. */
int ui_pick_file(char *out, size_t out_size);
/* Folder chooser: browse with X, choose the shown folder with START or the
 * first entry. `path` is the start folder and receives the choice.
 * 1 = chosen, 0 = cancelled. */
int ui_pick_folder(char *path, size_t size);

/* The PSP's own network connection dialog (pick, edit, test and connect to a
 * saved Wi-Fi connection). Offered as an alternative when a profile fails.
 * Returns the dialog result: 0 when it finished normally, non-zero when it
 * was cancelled or failed. The caller must still check that an IP address
 * was obtained. */
int ui_net_dialog(void);

#ifdef __cplusplus
}
#endif
#endif
