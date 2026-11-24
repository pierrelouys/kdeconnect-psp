/* GU + intraFont user interface: screens, input, progress, file browser and
 * the PSP's own network dialog. Screen is 480x272; text y is the baseline. */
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

/* HOME > Exit Game. The exit callback (main.c) clears g_running; every frame
 * and every input poll in the UI layer then calls app_exit(), which shuts down
 * cleanly on the main thread. */
extern volatile int g_running;
void app_exit(void) __attribute__((noreturn));
#define UI_EXIT_IF_REQUESTED() do { if (!g_running) app_exit(); } while (0)

/* Brings up the GU, loads the fonts. Call once, first. */
void ui_init(void);

/* The screen drawn by ui_redraw()/ui_msg(). `fn` only issues drawing calls
 * (ui_fill/ui_text/...); the frame is opened and presented by the UI layer.
 * NULL selects a plain startup screen showing the status lines. */
void ui_set_screen(void (*fn)(void));

/* Render one frame of the current screen. */
void ui_redraw(void);

/* Append a status line (and redraw). */
void ui_msg(const char *fmt, ...);
const char *ui_msg_line(int index_from_oldest);  /* NULL when empty */
int  ui_msg_count(void);

/* Input. ui_poll() returns buttons newly pressed since the previous call and
 * refreshes the held mask. */
unsigned ui_poll(void);
unsigned ui_held(void);
int      ui_cancel_held(void);   /* CIRCLE held */

/* ---- drawing primitives (only inside a screen callback) ------------------ */
void ui_fill(int x, int y, int w, int h, unsigned abgr);
int  ui_text_width(int bold, const char *s);
/* Left aligned; text is cut with "..." at max_w pixels (0 = no limit). */
void ui_text(int x, int y, int max_w, unsigned abgr, int bold, const char *fmt, ...);
void ui_text_right(int x_right, int y, unsigned abgr, int bold, const char *fmt, ...);
void ui_text_center(int x_center, int y, unsigned abgr, int bold, const char *fmt, ...);
/* Word-wrapped paragraph; returns the baseline y of the next free line. */
int  ui_text_wrap(int x, int y, int max_w, int line_h, unsigned abgr, const char *text);
void ui_header(const char *title, const char *right);
void ui_footer(const char *hint);

/* ---- one-shot screens ------------------------------------------------------ */

/* Full-screen progress (throttled). */
void ui_progress(const char *title, const char *name,
                 unsigned long long done, unsigned long long total);

/* Busy spinner with elapsed time for long computations; safe to call very
 * often (throttled internally). */
void ui_busy(const char *label);
/* Same, with a second dim line under the timer (may be NULL). Must be called
 * from the main thread only; a long job belongs on a worker thread while the
 * main thread loops on ui_poll() + ui_busy_ex() + a short sleep. */
void ui_busy_ex(const char *label, const char *sub);
/* Restarts the elapsed-time counter for a new job. */
void ui_busy_reset(void);

/* Shows a message and blocks until one of the buttons in `mask` is pressed;
 * returns that button. */
unsigned ui_wait_button(const char *title, const char *text,
                        const char *hint, unsigned mask);

/* Shows an error and never returns (HOME exits). */
void ui_fatal(const char *text) __attribute__((noreturn));

/* List picker. Returns the chosen index, or -1 when cancelled (TRIANGLE). */
int ui_pick_list(const char *title, const char *items, size_t stride, int count);

/* File browser on ms0:/. Returns 1 and fills `out` on selection, 0 when
 * cancelled. */
int ui_pick_file(char *out, size_t out_size);

/* The PSP's own network connection dialog (pick, edit, test and connect to a
 * saved Wi-Fi connection). Offered as an alternative when a profile fails. Returns the dialog result: 0 when the dialog
 * finished normally, non-zero when it was cancelled or failed. The caller
 * must still check that an IP address was obtained. */
int ui_net_dialog(void);

#ifdef __cplusplus
}
#endif
#endif
