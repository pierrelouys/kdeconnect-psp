#include "ui.h"
#include "kdc_log.h"
#include "kdc_storage.h"

#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspgu.h>
#include <pspctrl.h>
#include <pspiofilemgr.h>
#include <psputility.h>
#include <intraFont.h>
#include "kdc_mem.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BUF_W      512
#define FRAME_SIZE (BUF_W * UI_H * 4)

#define FONT_SIZE  1.0f
#define LINE_H     17

static unsigned int __attribute__((aligned(16))) g_list[131072];

typedef struct { unsigned int color; float x, y, z; } Vtx;

static intraFont *g_font[2];            /* 0 regular, 1 bold */
static int  g_ready = 0;
static void (*g_screen)(void) = NULL;

static char g_lines[UI_MSG_LINES][UI_MSG_WIDTH + 1];
static int  g_line_count = 0;

static unsigned g_prev = 0, g_cur = 0;

/* ---- GU frame -------------------------------------------------------------- */

static void gu_setup(void)
{
  sceGuInit();
  sceGuStart(GU_DIRECT, g_list);
  sceGuDrawBuffer(GU_PSM_8888, (void *)0, BUF_W);
  sceGuDispBuffer(UI_W, UI_H, (void *)FRAME_SIZE, BUF_W);
  sceGuDepthBuffer((void *)(FRAME_SIZE * 2), BUF_W);
  sceGuOffset(2048 - (UI_W / 2), 2048 - (UI_H / 2));
  sceGuViewport(2048, 2048, UI_W, UI_H);
  sceGuDepthRange(0xc350, 0x2710);
  sceGuScissor(0, 0, UI_W, UI_H);
  sceGuEnable(GU_SCISSOR_TEST);
  sceGuDepthFunc(GU_GEQUAL);
  sceGuFrontFace(GU_CW);
  sceGuShadeModel(GU_SMOOTH);
  sceGuFinish();
  sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
  sceDisplayWaitVblankStart();
  sceGuDisplay(GU_TRUE);
}

static void frame_begin(void)
{
  sceGuStart(GU_DIRECT, g_list);
  sceGuDisable(GU_DEPTH_TEST);
  sceGuDisable(GU_CULL_FACE);
  sceGuEnable(GU_BLEND);
  sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
  sceGuClearColor(UI_COL_BG);
  sceGuClearDepth(0);
  sceGuClear(GU_COLOR_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);
}

static void frame_finish(void)
{
  sceGuFinish();
  sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
}

/* Presents the frame just drawn. Used by the UI thread and by the network
 * dialog (which parks the UI thread and drives the frames itself). */
static void swap_now(void)
{
  sceDisplayWaitVblankStart();
  sceGuSwapBuffers();
}

static void frame_present(void)
{
  UI_EXIT_IF_REQUESTED();
  swap_now();
}

/* ---- the UI thread -------------------------------------------------------------
 * All drawing happens on one thread of its own, at the display's pace, no
 * matter what the rest of the app is doing (TLS handshakes, file transfers,
 * Wi-Fi recovery, long file operations). Other threads only choose WHAT is
 * shown: ui_set_screen() sets the screen, ui_draw()/ui_show()/ui_redraw()
 * ask for a particular one. A screen callback runs on the UI thread with the
 * draw lock held, so state it reads is never freed under it. */

#define UI_THREAD_PRIO   0x1E        /* above the main thread (0x20) */
#define UI_THREAD_STACK  (64 * 1024)

static SceUID g_ui_thid = -1;
static SceUID g_lock = -1;
static void (*volatile g_active)(void) = NULL;   /* NULL: the current screen */
static volatile unsigned g_began = 0, g_done = 0;
static volatile int g_park = 0, g_parked = 0;

void ui_lock(void)   { if (g_lock >= 0) sceKernelWaitSema(g_lock, 1, NULL); }
void ui_unlock(void) { if (g_lock >= 0) sceKernelSignalSema(g_lock, 1); }

static void startup_screen(void);
static void load_script_fonts(void);

static int ui_thread(SceSize args, void *argp)
{
  int first = 1;
  (void)args; (void)argp;
  for (;;) {
    void (*fn)(void);

    if (g_park) {
      g_parked = 1;
      while (g_park) sceKernelDelayThread(2000);
      g_parked = 0;
      continue;
    }
    ui_lock();
    fn = g_active ? g_active : (g_screen ? g_screen : startup_screen);
    g_began++;
    frame_begin();
    fn();
    ui_unlock();            /* the list holds no pointers into app data */
    frame_finish();
    swap_now();
    g_done = g_began;

    if (first) {            /* the first frame is up; now load the CJK fonts */
      first = 0;
      load_script_fonts();
    }
  }
  return 0;
}

/* Asks for `fn` (NULL = the current screen). Returns the frame number that
 * will be the first to show it. */
static unsigned ui_request(void (*fn)(void))
{
  unsigned target;
  ui_lock();
  g_active = fn;
  target = g_began + 1;
  ui_unlock();
  return target;
}

/* Waits (main thread) until frame `target` has been presented. Bounded, so a
 * stalled display can never hang the caller. */
static void ui_wait_frame(unsigned target)
{
  unsigned long long t0 = sceKernelGetSystemTimeWide();
  while ((int)(g_done - target) < 0) {
    UI_EXIT_IF_REQUESTED();
    if (sceKernelGetSystemTimeWide() - t0 > 100000ULL) break;
    sceKernelDelayThread(1000);
  }
}

/* Ends a modal screen: its data (often on the caller's stack) is about to go
 * away, so the UI thread goes back to the current screen first. */
static void modal_end(void)
{
  ui_lock();
  g_active = NULL;
  ui_unlock();
}

void ui_draw(void (*fn)(void))
{
  kdc_mem_poll();
  if (!g_ready) return;
  ui_wait_frame(ui_request(fn));
}

void ui_show(void (*fn)(void))
{
  kdc_mem_poll();
  if (!g_ready) return;
  ui_request(fn);
}

/* ---- primitives -------------------------------------------------------------- */

void ui_fill(int x, int y, int w, int h, unsigned abgr)
{
  Vtx *v;
  if (w <= 0 || h <= 0) return;
  v = (Vtx *)sceGuGetMemory(2 * sizeof(Vtx));
  v[0].color = abgr; v[0].x = (float)x;       v[0].y = (float)y;       v[0].z = 0.0f;
  v[1].color = abgr; v[1].x = (float)(x + w); v[1].y = (float)(y + h); v[1].z = 0.0f;
  sceGuDisable(GU_TEXTURE_2D);
  sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 2, 0, v);
}

static intraFont *font_for(int bold)
{
  intraFont *f = g_font[bold ? 1 : 0];
  return f ? f : g_font[0];
}

int ui_text_width(int bold, const char *s)
{
  intraFont *f = font_for(bold);
  if (!f) return 0;
  return (int)(intraFontMeasureText(f, s) + 0.5f);
}

static void draw_raw(int bold, int x, int y, unsigned color, const char *s)
{
  intraFont *f = font_for(bold), *a;
  if (!f) return;
  /* intraFontSetStyle does not reach the alternative fonts, which draw the
   * glyphs the Latin font lacks: style the whole chain. */
  for (a = f; a; a = a->altFont) intraFontSetStyle(a, FONT_SIZE, color, 0, 0.0f, 0);
  intraFontPrint(f, (float)x, (float)y, s);
}

/* Cuts buf (UTF-8) and appends "..." so that it fits max_w pixels. */
static void fit_text(int bold, char *buf, size_t cap, int max_w)
{
  size_t n = strlen(buf);
  if (max_w <= 0 || ui_text_width(bold, buf) <= max_w) return;
  while (n > 0) {
    n--;
    while (n > 0 && (((unsigned char)buf[n]) & 0xC0) == 0x80) n--;
    if (n + 4 > cap) continue;
    buf[n] = 0;
    strcat(buf, "...");
    if (ui_text_width(bold, buf) <= max_w) return;
    buf[n] = 0;
  }
  buf[0] = 0;
}

/* Fits src into max_w pixels by cutting its START: "...ceived/photo.jpg". */
static void fit_tail(int bold, const char *src, char *out, size_t cap, int max_w)
{
  size_t i, n = strlen(src);
  if (max_w <= 0 || ui_text_width(bold, src) <= max_w) {
    snprintf(out, cap, "%s", src);
    return;
  }
  for (i = 1; i < n; ++i) {
    if ((((unsigned char)src[i]) & 0xC0) == 0x80) continue;
    snprintf(out, cap, "...%s", src + i);
    if (ui_text_width(bold, out) <= max_w) return;
  }
  snprintf(out, cap, "...");
}

static void vtext(int mode, int x, int y, int max_w, unsigned color, int bold,
                  const char *fmt, va_list ap)
{
  char buf[256];
  vsnprintf(buf, sizeof(buf), fmt, ap);
  if (mode == 3) {                       /* keep the tail */
    char cut[256];
    fit_tail(bold, buf, cut, sizeof(cut), max_w);
    draw_raw(bold, x, y, color, cut);
    return;
  }
  fit_text(bold, buf, sizeof(buf), max_w);
  if (mode == 1) x -= ui_text_width(bold, buf);
  else if (mode == 2) x -= ui_text_width(bold, buf) / 2;
  draw_raw(bold, x, y, color, buf);
}

void ui_text(int x, int y, int max_w, unsigned abgr, int bold, const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  vtext(0, x, y, max_w, abgr, bold, fmt, ap);
  va_end(ap);
}

void ui_text_tail(int x, int y, int max_w, unsigned abgr, int bold, const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  vtext(3, x, y, max_w, abgr, bold, fmt, ap);
  va_end(ap);
}

void ui_text_right(int x_right, int y, unsigned abgr, int bold, const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  vtext(1, x_right, y, UI_W - 16, abgr, bold, fmt, ap);
  va_end(ap);
}

void ui_text_center(int x_center, int y, unsigned abgr, int bold, const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  vtext(2, x_center, y, UI_W - 16, abgr, bold, fmt, ap);
  va_end(ap);
}

static int flush_line(int x, int y, int max_w, int line_h, unsigned color, char *line)
{
  char tmp[160];
  snprintf(tmp, sizeof(tmp), "%s", line);
  fit_text(0, tmp, sizeof(tmp), max_w);
  draw_raw(0, x, y, color, tmp);
  line[0] = 0;
  return y + line_h;
}

int ui_text_wrap(int x, int y, int max_w, int line_h, unsigned abgr, const char *text)
{
  char line[160] = "";
  char trial[320];
  const char *p = text;

  while (*p) {
    char word[96];
    size_t wl = 0;

    while (*p == ' ') p++;
    if (*p == '\n') {
      y = flush_line(x, y, max_w, line_h, abgr, line);
      p++;
      continue;
    }
    while (*p && *p != ' ' && *p != '\n' && wl < sizeof(word) - 1) word[wl++] = *p++;
    word[wl] = 0;
    if (wl == 0) continue;

    snprintf(trial, sizeof(trial), "%s%s%s", line, line[0] ? " " : "", word);
    if (line[0] && ui_text_width(0, trial) > max_w) {
      y = flush_line(x, y, max_w, line_h, abgr, line);
      snprintf(line, sizeof(line), "%s", word);
    } else {
      snprintf(line, sizeof(line), "%s", trial);
    }
  }
  if (line[0]) y = flush_line(x, y, max_w, line_h, abgr, line);
  return y;
}

void ui_header(const char *title, const char *right)
{
  ui_fill(0, 0, UI_W, 32, UI_COL_PANEL);
  ui_fill(0, 32, UI_W, 2, UI_COL_ACCENT);
  ui_text(16, 22, 320, UI_COL_TEXT, 1, "%s", title);
  if (right && right[0]) ui_text_right(UI_W - 16, 22, UI_COL_DIM, 0, "%s", right);
}

void ui_footer(const char *hint)
{
  ui_fill(0, 250, UI_W, 22, UI_COL_PANEL);
  if (hint && hint[0]) ui_text(16, 265, UI_W - 32, UI_COL_DIM, 0, "%s", hint);
}

unsigned ui_signal_color(int pct)
{
  if (pct < 0) return UI_COL_DIM;
  if (pct < 25) return UI_COL_BAD;
  if (pct < 50) return UI_COL_WARN;
  return UI_COL_GOOD;
}

void ui_signal(int x, int y_bottom, int pct)
{
  int i, lit = 0;
  unsigned col = ui_signal_color(pct);
  if (pct >= 0) {
    lit = (pct + 12) / 25;           /* 0..4 */
    if (lit > 4) lit = 4;
  }
  for (i = 0; i < 4; ++i) {
    int h = 4 + i * 4;
    ui_fill(x + i * 6, y_bottom - h, 4, h, i < lit ? col : 0xFF4A423C);
  }
}

/* ---- screens and status lines ------------------------------------------------- */

static void startup_screen(void)
{
  int i, n = g_line_count;
  ui_header("KDE Connect", "starting");
  for (i = 0; i < n; ++i)
    ui_text(16, 58 + i * LINE_H, UI_W - 32, i == n - 1 ? UI_COL_TEXT : UI_COL_DIM, 0,
            "%s", g_lines[i]);
}

void ui_set_screen(void (*fn)(void))
{
  ui_lock();
  g_screen = fn;
  g_active = NULL;
  ui_unlock();
}
void (*ui_get_screen(void))(void) { return g_screen; }

void ui_redraw(void)
{
  ui_draw(NULL);
}

void ui_msg(const char *fmt, ...)
{
  char tmp[200];
  va_list ap;
  int i;

  va_start(ap, fmt);
  vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  kdc_log("%s", tmp);
  tmp[UI_MSG_WIDTH] = 0;

  ui_lock();
  if (g_line_count == UI_MSG_LINES) {
    for (i = 1; i < UI_MSG_LINES; ++i)
      memcpy(g_lines[i - 1], g_lines[i], UI_MSG_WIDTH + 1);
    g_line_count--;
  }
  strcpy(g_lines[g_line_count++], tmp);
  ui_unlock();
  ui_show(NULL);
}

const char *ui_msg_line(int i)
{
  if (i < 0 || i >= g_line_count) return NULL;
  return g_lines[i];
}

int ui_msg_count(void) { return g_line_count; }

/* ---- input ------------------------------------------------------------------------ */

unsigned ui_poll(void)
{
  SceCtrlData pad;
  UI_EXIT_IF_REQUESTED();
  sceCtrlPeekBufferPositive(&pad, 1);
  g_prev = g_cur;
  g_cur = pad.Buttons;
  return g_cur & ~g_prev;
}

unsigned ui_held(void) { return g_cur; }

/* ---- init ------------------------------------------------------------------------- */

static intraFont *load_font(const char *a, const char *b)
{
  intraFont *f = intraFontLoad(a, INTRAFONT_CACHE_MED | INTRAFONT_STRING_UTF8);
  if (!f && b) f = intraFontLoad(b, INTRAFONT_CACHE_MED | INTRAFONT_STRING_UTF8);
  kdc_log("font %s = %s", a, f ? "ok" : "failed");
  return f;
}

/* Non-Latin glyphs come from the other firmware fonts, chained behind the
 * Latin ones with intraFontSetAltFont: a character the Latin font lacks is
 * looked up in the next font, and so on. Order: Japanese (kana, kanji), Chinese
 * (simplified hanzi), Korean. The large cache keeps a screenful of different
 * CJK characters from glitching. Some custom firmwares ship no kr0.pgf: a font
 * that does not load is left out of the chain. */
static void load_script_fonts(void)
{
  static const char *const files[] = {
    "flash0:/font/jpn0.pgf", "flash0:/font/gb3s1518.bwfon", "flash0:/font/kr0.pgf"
  };
  intraFont *tail = NULL, *head = NULL;
  size_t i;

  for (i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
    unsigned int t0 = sceKernelGetSystemTimeLow();
    intraFont *f = intraFontLoad(files[i], INTRAFONT_CACHE_LARGE | INTRAFONT_STRING_UTF8);
    kdc_log("font %s = %s (%u ms)", files[i], f ? "ok" : "failed",
            (sceKernelGetSystemTimeLow() - t0) / 1000U);
    if (!f) continue;
    intraFontSetStyle(f, FONT_SIZE, UI_COL_TEXT, 0, 0.0f, 0);
    if (tail) intraFontSetAltFont(tail, f); else head = f;
    tail = f;
  }
  if (!head) return;
  if (g_font[0]) intraFontSetAltFont(g_font[0], head);
  if (g_font[1]) intraFontSetAltFont(g_font[1], head);
}  /* runs on the UI thread, between frames */

void ui_init(void)
{
  sceCtrlSetSamplingCycle(0);
  sceCtrlSetSamplingMode(PSP_CTRL_MODE_DIGITAL);

  gu_setup();
  intraFontInit();
  g_font[0] = load_font("flash0:/font/ltn8.pgf", "flash0:/font/ltn0.pgf");
  g_font[1] = load_font("flash0:/font/ltn10.pgf", "flash0:/font/ltn2.pgf");
  g_ready = 1;

  g_lock = sceKernelCreateSema("ui_lock", 0, 1, 1, NULL);
  g_ui_thid = sceKernelCreateThread("ui", ui_thread, UI_THREAD_PRIO, UI_THREAD_STACK,
                                    PSP_THREAD_ATTR_USER, NULL);
  if (g_ui_thid >= 0) sceKernelStartThread(g_ui_thid, 0, NULL);
  else kdc_log("ui thread: create failed 0x%08X", (unsigned)g_ui_thid);
}

/* ---- busy ------------------------------------------------------------------------- */

static unsigned long long g_busy_t0 = 0, g_busy_last_call = 0;
static char g_busy_label[96], g_busy_sub[96];

void ui_busy_reset(void)
{
  g_busy_last_call = 0;   /* the next call restarts the elapsed-time counter */
}

static void busy_screen(void)
{
  unsigned long long now = sceKernelGetSystemTimeWide();
  unsigned secs = (unsigned)((now - g_busy_t0) / 1000000ULL);
  int i, phase = (int)((now / 80000ULL) % 12ULL);

  ui_header("KDE Connect", NULL);
  for (i = 0; i < 12; ++i) {
    int d = (phase - i + 12) % 12;
    unsigned alpha = 255u - (unsigned)d * 18u;
    float ang = (float)i * (6.2831853f / 12.0f) - 1.5707963f;
    int x = UI_W / 2 + (int)(cosf(ang) * 24.0f) - 3;
    int y = 104 + (int)(sinf(ang) * 24.0f) - 3;
    ui_fill(x, y, 6, 6, (alpha << 24) | 0x00E9AE3Du);
  }
  ui_text_center(UI_W / 2, 164, UI_COL_TEXT, 0, "%s", g_busy_label);
  ui_text_center(UI_W / 2, 190, UI_COL_DIM, 0, "%u:%02u", secs / 60, secs % 60);
  if (g_busy_sub[0]) ui_text_center(UI_W / 2, 222, UI_COL_DIM, 0, "%s", g_busy_sub);
}

/* Only names the job; the UI thread animates it and counts the time. */
void ui_busy_ex(const char *label, const char *sub)
{
  unsigned long long now = sceKernelGetSystemTimeWide();

  UI_EXIT_IF_REQUESTED();
  if (!g_ready) return;
  ui_lock();
  if (now - g_busy_last_call > 2000000ULL) g_busy_t0 = now;
  g_busy_last_call = now;
  snprintf(g_busy_label, sizeof(g_busy_label), "%s", label ? label : "");
  snprintf(g_busy_sub, sizeof(g_busy_sub), "%s", sub ? sub : "");
  ui_unlock();
  ui_request(busy_screen);
}

void ui_busy(const char *label)
{
  ui_busy_ex(label, NULL);
}

/* ---- blocking message screens ------------------------------------------------------- */

static const char *g_wb_title, *g_wb_text, *g_wb_hint;

static void wait_button_screen(void)
{
  ui_header(g_wb_title, NULL);
  ui_text_wrap(16, 62, UI_W - 32, LINE_H, UI_COL_TEXT, g_wb_text);
  ui_footer(g_wb_hint);
}

unsigned ui_wait_button(const char *title, const char *text,
                        const char *hint, unsigned mask)
{
  g_wb_title = title; g_wb_text = text; g_wb_hint = hint;
  ui_poll();
  for (;;) {
    unsigned p = ui_poll() & mask;
    if (p) { modal_end(); return p; }
    ui_draw(wait_button_screen);
  }
}

static const char *g_ch_title, *g_ch_text;
static const char *const *g_ch_items;
static int g_ch_count, g_ch_sel;

static void choose_screen(void)
{
  int i, y;
  ui_header(g_ch_title, NULL);
  y = ui_text_wrap(16, 56, UI_W - 32, LINE_H, UI_COL_TEXT, g_ch_text);
  y += 10;
  for (i = 0; i < g_ch_count; ++i) {
    int base = y + i * 24;
    int sel = (i == g_ch_sel);
    if (sel) ui_fill(8, base - 16, UI_W - 16, 23, UI_COL_SEL);
    ui_text(20, base, UI_W - 40, sel ? UI_COL_ACCENT : UI_COL_TEXT, sel, "%s", g_ch_items[i]);
  }
  ui_footer("UP/DOWN select    X choose");
}

int ui_choose(const char *title, const char *text,
              const char *const *items, int count)
{
  g_ch_title = title; g_ch_text = text; g_ch_items = items;
  g_ch_count = count; g_ch_sel = 0;
  ui_poll();
  for (;;) {
    unsigned p = ui_poll();
    if (p & PSP_CTRL_UP)   g_ch_sel = (g_ch_sel + count - 1) % count;
    if (p & PSP_CTRL_DOWN) g_ch_sel = (g_ch_sel + 1) % count;
    if (p & PSP_CTRL_CROSS) { int c = g_ch_sel; modal_end(); return c; }
    ui_draw(choose_screen);
  }
}

static const char *g_fatal_text;

static void fatal_screen(void)
{
  ui_header("KDE Connect", NULL);
  ui_text(16, 62, 0, UI_COL_BAD, 1, "Cannot continue");
  ui_text_wrap(16, 88, UI_W - 32, LINE_H, UI_COL_TEXT, g_fatal_text);
  ui_footer("Press HOME to exit");
}

void ui_fatal(const char *text)
{
  g_fatal_text = text;
  for (;;) {
    ui_draw(fatal_screen);
    sceKernelDelayThread(50000);
  }
}

/* ---- the PSP's network dialog -------------------------------------------------------- */

static void netdlg_screen(void)
{
  ui_header("Wi-Fi", NULL);
  ui_text_center(UI_W / 2, 140, UI_COL_DIM, 0, "Choose a network connection");
}

int ui_net_dialog(void)
{
  pspUtilityNetconfData data;
  struct pspUtilityNetconfAdhoc adhoc;
  int lang = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
  int swap = PSP_UTILITY_ACCEPT_CROSS;
  int rc, finished = 0, none_frames = 0;

  sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_LANGUAGE, &lang);
  sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_BUTTON_SWAP, &swap);

  memset(&data, 0, sizeof(data));
  memset(&adhoc, 0, sizeof(adhoc));
  data.base.size = sizeof(data);
  data.base.language = lang;
  data.base.buttonSwap = swap;
  data.base.graphicsThread = 17;
  data.base.accessThread = 19;
  data.base.fontThread = 18;
  data.base.soundThread = 16;
  data.action = PSP_NETCONF_ACTION_CONNECTAP;
  data.adhocparam = &adhoc;
  data.hotspot = 1;
  data.wifisp = 1;

  rc = sceUtilityNetconfInitStart(&data);
  kdc_log("netconf init = 0x%08X", (unsigned)rc);
  if (rc < 0) return rc;

  /* The dialog drives the frames itself: the UI thread steps aside. */
  if (g_ui_thid >= 0) {
    g_park = 1;
    while (!g_parked) sceKernelDelayThread(1000);
  }

  while (!finished) {
    frame_begin();
    netdlg_screen();
    frame_finish();

    switch (sceUtilityNetconfGetStatus()) {
      case PSP_UTILITY_DIALOG_NONE:
        if (++none_frames > 120) { data.base.result = -1; finished = 1; }
        break;
      case PSP_UTILITY_DIALOG_VISIBLE:
        none_frames = 0;
        sceUtilityNetconfUpdate(1);
        break;
      case PSP_UTILITY_DIALOG_QUIT:
        none_frames = 0;
        sceUtilityNetconfShutdownStart();
        break;
      case PSP_UTILITY_DIALOG_FINISHED:
        finished = 1;
        break;
      default:
        none_frames = 0;
        break;
    }
    frame_present();
  }
  kdc_log("netconf result = 0x%08X", (unsigned)data.base.result);
  modal_end();
  g_park = 0;
  return data.base.result;
}

#define BROWSER_ROWS 12

/* ---- list picker ---------------------------------------------------------------------- */

static const char *g_pl_title, *g_pl_items;
static size_t g_pl_stride;
static int g_pl_count, g_pl_sel, g_pl_top;

static void pick_list_screen(void)
{
  int i;
  ui_header(g_pl_title, NULL);
  for (i = g_pl_top; i < g_pl_count && i < g_pl_top + BROWSER_ROWS; ++i) {
    int base = 58 + (i - g_pl_top) * 16;
    if (i == g_pl_sel) ui_fill(8, base - 12, UI_W - 16, 16, UI_COL_SEL);
    ui_text(20, base, UI_W - 40, UI_COL_TEXT, 0, "%s", g_pl_items + (size_t)i * g_pl_stride);
  }
  ui_footer("UP/DOWN move    X select    O back");
}

int ui_pick_list(const char *title, const char *items, size_t stride, int count)
{
  const int rows = BROWSER_ROWS;
  if (count <= 0) return -1;
  g_pl_title = title; g_pl_items = items; g_pl_stride = stride;
  g_pl_count = count; g_pl_sel = 0; g_pl_top = 0;
  ui_poll();
  for (;;) {
    unsigned p = ui_poll();
    if (p & PSP_CTRL_UP) g_pl_sel = (g_pl_sel + count - 1) % count;
    if (p & PSP_CTRL_DOWN) g_pl_sel = (g_pl_sel + 1) % count;
    if (p & PSP_CTRL_CROSS) { int c = g_pl_sel; modal_end(); return c; }
    if (p & (PSP_CTRL_TRIANGLE | PSP_CTRL_CIRCLE)) { modal_end(); return -1; }
    if (g_pl_sel < g_pl_top) g_pl_top = g_pl_sel;
    if (g_pl_sel >= g_pl_top + rows) g_pl_top = g_pl_sel - rows + 1;
    ui_draw(pick_list_screen);
  }
}

/* ---- file / folder browser ----------------------------------------------------------- */

typedef struct {
  char name[112];
  int  kind;     /* 0 file, 1 folder, 2 "use this folder" */
} Entry;

static int entry_cmp(const void *x, const void *y)
{
  const Entry *a = (const Entry *)x, *b = (const Entry *)y;
  if (a->kind != b->kind) return b->kind - a->kind;
  return strcmp(a->name, b->name);
}

static int is_root(const char *path)
{
  const char *c = strchr(path, ':');
  return c && c[1] == '/' && c[2] == 0;
}

static int load_dir(const char *path, Entry **out, int *count, int folders_only)
{
  SceUID d;
  SceIoDirent ent;
  Entry *list;
  int n = 0, cap = 512;

  list = (Entry *)malloc(sizeof(Entry) * (size_t)cap);
  if (!list) return -1;
  d = sceIoDopen(path);
  if (d >= 0) {
    for (;;) {
      int r, isdir;
      memset(&ent, 0, sizeof(ent));
      r = sceIoDread(d, &ent);
      if (r <= 0) break;
      if (strcmp(ent.d_name, ".") == 0 || strcmp(ent.d_name, "..") == 0) continue;
      if (strlen(ent.d_name) >= sizeof(list[0].name)) continue;
      isdir = FIO_S_ISDIR(ent.d_stat.st_mode) ? 1 : 0;
      if (folders_only && !isdir) continue;
      if (n >= cap - 2) break;
      strcpy(list[n].name, ent.d_name);
      list[n].kind = isdir;
      n++;
    }
    sceIoDclose(d);
  }
  qsort(list, (size_t)n, sizeof(Entry), entry_cmp);
  if (!is_root(path)) {
    memmove(list + 1, list, sizeof(Entry) * (size_t)n);
    strcpy(list[0].name, "..");
    list[0].kind = 1;
    n++;
  }
  if (folders_only) {
    memmove(list + 1, list, sizeof(Entry) * (size_t)n);
    strcpy(list[0].name, "[ Use this folder ]");
    list[0].kind = 2;
    n++;
  }
  *out = list;
  *count = n;
  return 0;
}

static void path_up(char *path)
{
  size_t n = strlen(path);
  if (is_root(path)) return;
  if (n && path[n - 1] == '/') path[--n] = 0;
  while (n > 0 && path[n - 1] != '/' && path[n - 1] != ':') n--;
  path[n] = 0;
  if (n && path[n - 1] == ':') strcat(path, "/");
}

static const char *g_br_cwd;
static const Entry *g_br_list;
static int g_br_count, g_br_sel, g_br_top, g_br_folders;

static void browser_screen(void)
{
  int i;
  ui_header(g_br_folders ? "Choose a folder" : "Send a file", NULL);
  ui_text_tail(16, 52, 380, UI_COL_ACCENT, 0, "%s", g_br_cwd);
  if (g_br_count > 0) ui_text_right(UI_W - 16, 52, UI_COL_DIM, 0, "%d/%d", g_br_sel + 1, g_br_count);
  if (g_br_count == 0) ui_text(16, 74, 0, UI_COL_DIM, 0, "(empty)");
  for (i = g_br_top; i < g_br_count && i < g_br_top + BROWSER_ROWS; ++i) {
    int base = 70 + (i - g_br_top) * 16;
    const Entry *e = &g_br_list[i];
    if (i == g_br_sel) ui_fill(8, base - 12, UI_W - 16, 16, UI_COL_SEL);
    if (e->kind == 2) ui_fill(16, base - 9, 13, 9, UI_COL_GOOD);
    else if (e->kind == 1) ui_fill(16, base - 9, 13, 9, UI_COL_ACCENT);
    else ui_fill(18, base - 10, 9, 11, UI_COL_DIM);
    ui_text(38, base, UI_W - 54, e->kind == 2 ? UI_COL_GOOD : UI_COL_TEXT, 0, "%s", e->name);
  }
  if (g_br_folders)
    ui_footer("X open    O up    START use this folder    TRIANGLE cancel");
  else
    ui_footer("X open/select    O back    L/R page    TRIANGLE cancel");
}

/* The UI thread reads the list: it lets go of it before it is freed. */
static void release_list(Entry **list)
{
  ui_lock();
  g_br_list = NULL;
  g_br_count = 0;
  ui_unlock();
  free(*list);
  *list = NULL;
}

static int browse_inner(char *cwd, size_t cwd_size, char *out, size_t out_size, int folders_only)
{
  Entry *list = NULL;
  int count = 0, sel = 0, top = 0, reload = 1;
  const int rows = BROWSER_ROWS;

  ui_poll();
  for (;;) {
    unsigned p;
    if (reload) {
      release_list(&list);
      if (load_dir(cwd, &list, &count, folders_only) < 0) return 0;
      sel = (folders_only && count > 1) ? 1 : 0;
      top = 0;
      reload = 0;
    }
    p = ui_poll();
    if (count > 0) {
      if (p & PSP_CTRL_UP) sel = (sel + count - 1) % count;
      if (p & PSP_CTRL_DOWN) sel = (sel + 1) % count;
      if (p & PSP_CTRL_LTRIGGER) { sel -= rows; if (sel < 0) sel = 0; }
      if (p & PSP_CTRL_RTRIGGER) { sel += rows; if (sel >= count) sel = count - 1; }
    }
    if (p & PSP_CTRL_TRIANGLE) { release_list(&list); return 0; }
    if (folders_only && (p & PSP_CTRL_START)) {
      snprintf(out, out_size, "%s", cwd);
      release_list(&list);
      return 1;
    }
    if (p & PSP_CTRL_CIRCLE) {
      if (!is_root(cwd)) { path_up(cwd); reload = 1; continue; }
      release_list(&list);
      return 0;
    }
    if ((p & PSP_CTRL_CROSS) && count > 0) {
      Entry *e = &list[sel];
      if (e->kind == 2) {
        snprintf(out, out_size, "%s", cwd);
        release_list(&list);
        return 1;
      }
      if (e->kind == 1) {
        if (strcmp(e->name, "..") == 0) path_up(cwd);
        else if (strlen(cwd) + strlen(e->name) + 2 < cwd_size) {
          strcat(cwd, e->name);
          strcat(cwd, "/");
        }
        reload = 1;
        continue;
      }
      if (strlen(cwd) + strlen(e->name) + 1 <= out_size) {
        snprintf(out, out_size, "%s%s", cwd, e->name);
        release_list(&list);
        return 1;
      }
    }
    if (sel < top) top = sel;
    if (sel >= top + rows) top = sel - rows + 1;

    ui_lock();
    g_br_cwd = cwd; g_br_list = list; g_br_count = count;
    g_br_sel = sel; g_br_top = top; g_br_folders = folders_only;
    ui_unlock();
    ui_draw(browser_screen);
  }
}

static int browse(char *cwd, size_t cwd_size, char *out, size_t out_size, int folders_only)
{
  int r = browse_inner(cwd, cwd_size, out, out_size, folders_only);
  modal_end();
  return r;
}

int ui_pick_file(char *out, size_t out_size)
{
  static char cwd[256] = "";
  if (!cwd[0]) snprintf(cwd, sizeof(cwd), "%s", kdc_storage_root());
  return browse(cwd, sizeof(cwd), out, out_size, 0);
}

int ui_pick_folder(char *path, size_t size)
{
  char cwd[256];
  SceUID d;
  snprintf(cwd, sizeof(cwd), "%s", path);
  if (cwd[0] && cwd[strlen(cwd) - 1] != '/' && strlen(cwd) + 1 < sizeof(cwd)) strcat(cwd, "/");
  d = sceIoDopen(cwd);
  if (d < 0) snprintf(cwd, sizeof(cwd), "%s", kdc_storage_root()); else sceIoDclose(d);
  return browse(cwd, sizeof(cwd), path, size, 1);
}
