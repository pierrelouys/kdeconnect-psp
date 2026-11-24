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

static void frame_present(void)
{
  UI_EXIT_IF_REQUESTED();
  sceDisplayWaitVblankStart();
  sceGuSwapBuffers();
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
  intraFont *f = font_for(bold);
  if (!f) return;
  intraFontSetStyle(f, FONT_SIZE, color, 0, 0.0f, 0);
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

static void vtext(int mode, int x, int y, int max_w, unsigned color, int bold,
                  const char *fmt, va_list ap)
{
  char buf[256];
  vsnprintf(buf, sizeof(buf), fmt, ap);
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
  ui_text(16, 22, 300, UI_COL_TEXT, 1, "%s", title);
  if (right && right[0]) ui_text_right(UI_W - 16, 22, UI_COL_DIM, 0, "%s", right);
}

void ui_footer(const char *hint)
{
  ui_fill(0, 250, UI_W, 22, UI_COL_PANEL);
  if (hint && hint[0]) ui_text(16, 265, UI_W - 32, UI_COL_DIM, 0, "%s", hint);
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

void ui_set_screen(void (*fn)(void)) { g_screen = fn; }

void ui_redraw(void)
{
  if (!g_ready) return;
  frame_begin();
  if (g_screen) g_screen(); else startup_screen();
  frame_finish();
  frame_present();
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

  if (g_line_count == UI_MSG_LINES) {
    for (i = 1; i < UI_MSG_LINES; ++i)
      memcpy(g_lines[i - 1], g_lines[i], UI_MSG_WIDTH + 1);
    g_line_count--;
  }
  strcpy(g_lines[g_line_count++], tmp);
  ui_redraw();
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

int ui_cancel_held(void)
{
  SceCtrlData pad;
  UI_EXIT_IF_REQUESTED();
  sceCtrlPeekBufferPositive(&pad, 1);
  return (pad.Buttons & PSP_CTRL_CIRCLE) != 0;
}

/* ---- init ------------------------------------------------------------------------- */

static intraFont *load_font(const char *a, const char *b)
{
  intraFont *f = intraFontLoad(a, INTRAFONT_CACHE_MED | INTRAFONT_STRING_UTF8);
  if (!f && b) f = intraFontLoad(b, INTRAFONT_CACHE_MED | INTRAFONT_STRING_UTF8);
  kdc_log("font %s = %s", a, f ? "ok" : "failed");
  return f;
}

void ui_init(void)
{
  sceCtrlSetSamplingCycle(0);
  sceCtrlSetSamplingMode(PSP_CTRL_MODE_DIGITAL);

  gu_setup();
  intraFontInit();
  g_font[0] = load_font("flash0:/font/ltn8.pgf", "flash0:/font/ltn0.pgf");
  g_font[1] = load_font("flash0:/font/ltn10.pgf", "flash0:/font/ltn2.pgf");
  g_ready = 1;
  ui_redraw();
}

/* ---- progress / busy -------------------------------------------------------------- */

static void fmt_size(unsigned long long v, char *out, size_t n)
{
  if (v >= (1ULL << 20))
    snprintf(out, n, "%u.%02u MB", (unsigned)(v >> 20),
             (unsigned)(((v & ((1ULL << 20) - 1)) * 100) >> 20));
  else if (v >= 1024)
    snprintf(out, n, "%u KB", (unsigned)(v >> 10));
  else
    snprintf(out, n, "%u B", (unsigned)v);
}

void ui_progress(const char *title, const char *name,
                 unsigned long long done, unsigned long long total)
{
  static unsigned long long t0 = 0, last = 0;
  unsigned long long now = sceKernelGetSystemTimeWide();
  unsigned long long el;
  char a[24], b[24];
  unsigned pct = 0, rate = 0;
  int fill;

  UI_EXIT_IF_REQUESTED();
  if (done == 0) { t0 = now; last = 0; }
  if (now - last < 100000ULL && done != total) return;
  last = now;

  if (total) pct = (unsigned)((done * 100ULL) / total);
  fill = (int)(((unsigned long long)(UI_W - 32) * pct) / 100);
  el = (now - t0) / 1000ULL; /* ms */
  if (el > 0) rate = (unsigned)((done * 1000ULL / el) >> 10); /* KB/s */
  fmt_size(done, a, sizeof(a));
  fmt_size(total, b, sizeof(b));

  frame_begin();
  ui_header(title, NULL);
  ui_text(16, 76, UI_W - 32, UI_COL_TEXT, 0, "%s", name);
  ui_fill(16, 94, UI_W - 32, 16, UI_COL_PANEL);
  ui_fill(16, 94, fill, 16, UI_COL_ACCENT);
  ui_text_center(UI_W / 2, 140, UI_COL_TEXT, 1, "%u%%", pct);
  ui_text_center(UI_W / 2, 166, UI_COL_DIM, 0, "%s / %s    %u KB/s", a, b, rate);
  ui_footer("Hold O to cancel");
  frame_finish();
  frame_present();
}

static unsigned long long g_busy_t0 = 0, g_busy_last_call = 0, g_busy_last_draw = 0;

void ui_busy_reset(void)
{
  g_busy_last_call = 0;   /* the next call restarts the elapsed-time counter */
  g_busy_last_draw = 0;
}

void ui_busy_ex(const char *label, const char *sub)
{
  unsigned long long now = sceKernelGetSystemTimeWide();
  unsigned secs;
  int i, phase;

  UI_EXIT_IF_REQUESTED();
  if (now - g_busy_last_call > 2000000ULL) g_busy_t0 = now;
  g_busy_last_call = now;
  if (now - g_busy_last_draw < 30000ULL) return;
  g_busy_last_draw = now;

  secs = (unsigned)((now - g_busy_t0) / 1000000ULL);
  phase = (int)((now / 80000ULL) % 12ULL);

  frame_begin();
  ui_header("KDE Connect", NULL);
  for (i = 0; i < 12; ++i) {
    int d = (phase - i + 12) % 12;
    unsigned alpha = 255u - (unsigned)d * 18u;
    float ang = (float)i * (6.2831853f / 12.0f) - 1.5707963f;
    int x = UI_W / 2 + (int)(cosf(ang) * 24.0f) - 3;
    int y = 104 + (int)(sinf(ang) * 24.0f) - 3;
    ui_fill(x, y, 6, 6, (alpha << 24) | 0x00E9AE3Du);
  }
  ui_text_center(UI_W / 2, 164, UI_COL_TEXT, 0, "%s", label);
  ui_text_center(UI_W / 2, 190, UI_COL_DIM, 0, "%u:%02u", secs / 60, secs % 60);
  if (sub && sub[0]) ui_text_center(UI_W / 2, 222, UI_COL_DIM, 0, "%s", sub);
  frame_finish();
  frame_present();
}

void ui_busy(const char *label)
{
  ui_busy_ex(label, NULL);
}

/* ---- blocking message screens ------------------------------------------------------- */

unsigned ui_wait_button(const char *title, const char *text,
                        const char *hint, unsigned mask)
{
  ui_poll();
  for (;;) {
    unsigned p = ui_poll() & mask;
    if (p) return p;
    frame_begin();
    ui_header(title, NULL);
    ui_text_wrap(16, 62, UI_W - 32, LINE_H, UI_COL_TEXT, text);
    ui_footer(hint);
    frame_finish();
    frame_present();
  }
}

void ui_fatal(const char *text)
{
  for (;;) {
    frame_begin();
    ui_header("KDE Connect", NULL);
    ui_text(16, 62, 0, UI_COL_BAD, 1, "Cannot continue");
    ui_text_wrap(16, 88, UI_W - 32, LINE_H, UI_COL_TEXT, text);
    ui_footer("Press HOME to exit");
    frame_finish();
    frame_present();
    sceKernelDelayThread(50000);
  }
}

/* ---- the PSP's network dialog -------------------------------------------------------- */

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

  while (!finished) {
    frame_begin();
    ui_header("Wi-Fi", NULL);
    ui_text_center(UI_W / 2, 140, UI_COL_DIM, 0, "Choose a network connection");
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
  return data.base.result;
}

#define BROWSER_ROWS 12

/* ---- list picker ---------------------------------------------------------------------- */

int ui_pick_list(const char *title, const char *items, size_t stride, int count)
{
  int sel = 0, top = 0, i;
  const int rows = BROWSER_ROWS;
  if (count <= 0) return -1;
  ui_poll();
  for (;;) {
    unsigned p = ui_poll();
    if (p & PSP_CTRL_UP) sel = (sel + count - 1) % count;
    if (p & PSP_CTRL_DOWN) sel = (sel + 1) % count;
    if (p & PSP_CTRL_CROSS) return sel;
    if (p & (PSP_CTRL_TRIANGLE | PSP_CTRL_CIRCLE)) return -1;
    if (sel < top) top = sel;
    if (sel >= top + rows) top = sel - rows + 1;

    frame_begin();
    ui_header(title, NULL);
    for (i = top; i < count && i < top + rows; ++i) {
      int base = 58 + (i - top) * 16;
      if (i == sel) ui_fill(8, base - 12, UI_W - 16, 16, UI_COL_SEL);
      ui_text(20, base, UI_W - 40, UI_COL_TEXT, 0, "%s", items + (size_t)i * stride);
    }
    ui_footer("UP/DOWN move    X select    O back");
    frame_finish();
    frame_present();
  }
}

/* ---- file browser -------------------------------------------------------------------- */

typedef struct {
  char name[112];
  int  dir;
} Entry;

static int entry_cmp(const void *x, const void *y)
{
  const Entry *a = (const Entry *)x, *b = (const Entry *)y;
  if (a->dir != b->dir) return b->dir - a->dir;
  return strcmp(a->name, b->name);
}

static int load_dir(const char *path, Entry **out, int *count, int with_up)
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
      int r;
      memset(&ent, 0, sizeof(ent));
      r = sceIoDread(d, &ent);
      if (r <= 0) break;
      if (strcmp(ent.d_name, ".") == 0 || strcmp(ent.d_name, "..") == 0) continue;
      if (strlen(ent.d_name) >= sizeof(list[0].name)) continue;
      if (n >= cap - 1) break;
      strcpy(list[n].name, ent.d_name);
      list[n].dir = FIO_S_ISDIR(ent.d_stat.st_mode) ? 1 : 0;
      n++;
    }
    sceIoDclose(d);
  }
  qsort(list, (size_t)n, sizeof(Entry), entry_cmp);
  if (with_up) {
    memmove(list + 1, list, sizeof(Entry) * (size_t)n);
    strcpy(list[0].name, "..");
    list[0].dir = 1;
    n++;
  }
  *out = list;
  *count = n;
  return 0;
}

static void path_up(char *path)
{
  size_t n = strlen(path);
  if (n <= 5) return;               /* "ms0:/" */
  if (path[n - 1] == '/') path[--n] = 0;
  while (n > 0 && path[n - 1] != '/') n--;
  path[n] = 0;
}


int ui_pick_file(char *out, size_t out_size)
{
  static char cwd[256] = "";
  Entry *list = NULL;
  int count = 0, sel = 0, top = 0, i, reload = 1;
  const int rows = BROWSER_ROWS;

  if (!cwd[0]) snprintf(cwd, sizeof(cwd), "%s", kdc_storage_root());
  ui_poll();
  for (;;) {
    unsigned p;
    if (reload) {
      free(list);
      list = NULL;
      if (load_dir(cwd, &list, &count, strlen(cwd) > 5) < 0) return 0;
      sel = 0;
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
    if (p & PSP_CTRL_TRIANGLE) { free(list); return 0; }
    if (p & PSP_CTRL_CIRCLE) {
      if (strlen(cwd) > 5) { path_up(cwd); reload = 1; continue; }
      free(list);
      return 0;
    }
    if ((p & PSP_CTRL_CROSS) && count > 0) {
      Entry *e = &list[sel];
      if (e->dir) {
        if (strcmp(e->name, "..") == 0) path_up(cwd);
        else if (strlen(cwd) + strlen(e->name) + 2 < sizeof(cwd)) {
          strcat(cwd, e->name);
          strcat(cwd, "/");
        }
        reload = 1;
        continue;
      }
      if (strlen(cwd) + strlen(e->name) + 1 <= out_size) {
        snprintf(out, out_size, "%s%s", cwd, e->name);
        free(list);
        return 1;
      }
    }
    if (sel < top) top = sel;
    if (sel >= top + rows) top = sel - rows + 1;

    frame_begin();
    ui_header("Send a file", NULL);
    ui_text(16, 52, 380, UI_COL_ACCENT, 0, "%s", cwd);
    if (count > 0) ui_text_right(UI_W - 16, 52, UI_COL_DIM, 0, "%d/%d", sel + 1, count);
    if (count == 0) ui_text(16, 74, 0, UI_COL_DIM, 0, "(empty)");
    for (i = top; i < count && i < top + rows; ++i) {
      int base = 70 + (i - top) * 16;
      if (i == sel) ui_fill(8, base - 12, UI_W - 16, 16, UI_COL_SEL);
      if (list[i].dir) ui_fill(16, base - 9, 13, 9, UI_COL_ACCENT);
      else ui_fill(18, base - 10, 9, 11, UI_COL_DIM);
      ui_text(38, base, UI_W - 54, UI_COL_TEXT, 0, "%s", list[i].name);
    }
    ui_footer("X open/select    O back    L/R page    TRIANGLE cancel");
    frame_finish();
    frame_present();
  }
}
