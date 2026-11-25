#include "kdc_xfer.h"

#include "kdc_net.h"
#include "kdc_log.h"
#include "ui.h"

#include <pspkernel.h>
#include <pspctrl.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define ANY_BUTTON 0x0000FFFFu     /* every digital button */
#define DRAW_MS    150
#define LINK_MS    200
#define WIFI_MS    1000
#define SHOW_OK_MS    2500   /* result stays this long after a good transfer */
#define SHOW_FAIL_MS  5000   /* ...and this long after a failed one */
#define SHOW_GRACE_MS  400   /* presses this soon after the end are ignored */

static unsigned long long now_ms(void)
{
  return sceKernelGetSystemTimeWide() / 1000ULL;
}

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

static void fmt_time(unsigned long long ms, char *out, size_t n)
{
  unsigned s = (unsigned)(ms / 1000);
  snprintf(out, n, "%02u:%02u", s / 60, s % 60);
}

/* ---- drawing ------------------------------------------------------------ */

static const kdc_xfer *g_xf = NULL;      /* the transfer the screen shows */

#define COL_TRACK 0xFF4A423C

static void draw_phase(const kdc_xfer *x, int i, int cx, int y, int w)
{
  unsigned box = COL_TRACK, col = UI_COL_DIM;
  int bold = 0, nw, ix;

  switch (x->phase_state[i]) {
    case XP_DONE:    box = UI_COL_GOOD;   col = UI_COL_TEXT; break;
    case XP_ACTIVE:  box = UI_COL_ACCENT; col = UI_COL_TEXT; bold = 1; break;
    case XP_FAILED:  box = UI_COL_BAD;    col = UI_COL_BAD;  bold = 1; break;
    case XP_SKIPPED: box = COL_TRACK;     col = UI_COL_DIM;  break;
    default: break;
  }
  ui_fill(cx, y - 9, 9, 9, box);
  ui_text(cx + 15, y, w - 15, col, bold, "%s", x->phase_name[i]);
  if (x->phase_info[i][0]) {
    nw = ui_text_width(bold, x->phase_name[i]);
    ix = cx + 15 + nw + 8;
    if (cx + w - ix > 36)
      ui_text(ix, y, cx + w - ix, UI_COL_DIM, 0, "%s", x->phase_info[i]);
  }
}

static void xfer_screen(void)
{
  const kdc_xfer *x = g_xf;
  char a[24], b[24], el[16], eta[16], title[40], sz[24];
  unsigned pct = 0;
  unsigned long long now = now_ms();
  unsigned long long dur;
  int i, rows, pitch, per_col, fill;
  const kdc_link *l;
  int paired;
  unsigned bar_col;

  if (!x) return;
  l = x->link;
  paired = l && l->up && l->pair == KDC_PAIRED;

  if (x->size) pct = (unsigned)((x->done * 100ULL) / x->size);
  if (x->finished && x->ok) pct = 100;
  if (pct > 100) pct = 100;

  dur = (x->finished ? x->last_draw_end : now) - x->t0;
  fmt_time(dur, el, sizeof(el));
  fmt_size(x->size, sz, sizeof(sz));

  if (x->finished)
    snprintf(title, sizeof(title), "%s",
             x->ok ? (x->sending ? "Sent" : "Received")
                   : (x->reason == XF_CANCELLED ? "Cancelled" : "Transfer failed"));
  else
    snprintf(title, sizeof(title), "%s", x->sending ? "Sending file" : "Receiving file");

  {
    char right[32];
    snprintf(right, sizeof(right), "elapsed %s", el);
    ui_header(title, right);
  }

  /* Device, pairing, Wi-Fi: refreshed every frame, so a dropping signal or an
   * unpair shows up at once. */
  ui_fill(8, 38, UI_W - 16, 42, UI_COL_PANEL);
  ui_text(16, 54, 330, UI_COL_TEXT, 1, "%s  (%s)", l ? l->peer.name : "?", l ? l->ip : "?");
  ui_text_right(UI_W - 16, 54, paired ? UI_COL_GOOD : UI_COL_BAD, 1,
                paired ? "Paired" : "NOT PAIRED");
  ui_signal(16, 76, x->wifi_pct);
  if (x->wifi_pct >= 0)
    ui_text(48, 72, 250, ui_signal_color(x->wifi_pct), 0, "Wi-Fi %d%%   %s  ch %d",
            x->wifi_pct, x->wifi_ssid, x->wifi_channel);
  else
    ui_text(48, 72, 250, UI_COL_DIM, 0, "Wi-Fi signal unknown");

  /* Speed (right of the Wi-Fi line). */
  if (x->data_t0 && x->done > 0) {
    unsigned long long span = (x->finished ? x->last_draw_end : now) - x->data_t0;
    unsigned avg = span ? (unsigned)((x->done * 1000ULL / span) >> 10) : 0;   /* KB/s */
    if (x->finished)
      ui_text_right(UI_W - 16, 72, UI_COL_DIM, 0, "avg %u KB/s", avg);
    else
      ui_text_right(UI_W - 16, 72, UI_COL_TEXT, 0, "now %u KB/s   avg %u KB/s", x->spd_kbs, avg);
    if (!x->finished && avg > 0 && x->size > x->done)
      fmt_time((x->size - x->done) * 1000ULL / ((unsigned long long)avg * 1024ULL), eta, sizeof(eta));
    else
      strcpy(eta, "--:--");
  } else {
    strcpy(eta, "--:--");
  }

  /* File, and where it is read from / saved to. */
  ui_text(16, 98, UI_W - 32 - 96, UI_COL_TEXT, 1, "%s", x->name);
  ui_text_right(UI_W - 16, 98, UI_COL_DIM, 0, "%s", sz);
  ui_text(16, 114, 0, UI_COL_DIM, 0, "%s", x->sending ? "Reading from" : "Saving to");
  ui_text_tail(100, 114, UI_W - 116, UI_COL_TEXT, 0, "%s", x->where);
  if (x->note[0])
    ui_text(16, 130, UI_W - 32, UI_COL_ACCENT, 0, "%s", x->note);

  /* Every phase of the transfer, two columns, read down then across. */
  rows = (x->nphase + 1) / 2;
  if (rows < 1) rows = 1;
  per_col = rows;
  pitch = 60 / rows;
  if (pitch > 15) pitch = 15;
  for (i = 0; i < x->nphase; ++i) {
    int col = i / per_col, row = i % per_col;
    draw_phase(x, i, col == 0 ? 16 : 244, 148 + row * pitch, 220);
  }

  /* Progress bar and numbers. */
  fill = (int)(((unsigned long long)(UI_W - 32) * pct) / 100);
  bar_col = x->finished ? (x->ok ? UI_COL_GOOD : UI_COL_BAD) : UI_COL_ACCENT;
  ui_fill(16, 200, UI_W - 32, 10, UI_COL_PANEL);
  ui_fill(16, 200, fill, 10, bar_col);
  fmt_size(x->done, a, sizeof(a));
  fmt_size(x->size, b, sizeof(b));
  ui_text(16, 226, 300, UI_COL_TEXT, 0, "%s / %s   %u%%", a, b, pct);
  if (!x->finished) ui_text_right(UI_W - 16, 226, UI_COL_DIM, 0, "ETA %s", eta);

  /* Live detail, the question being asked, or the final result. */
  if (x->finished)
    ui_text(16, 242, UI_W - 32, x->ok ? UI_COL_GOOD : UI_COL_BAD, 1, "%s", x->result);
  else if (x->prompting)
    ui_text(16, 242, UI_W - 32, UI_COL_WARN, 1, "%s", x->status);
  else if (x->status[0])
    ui_text(16, 242, UI_W - 32, UI_COL_ACCENT, 0, "%s", x->status);

  if (x->prompting)
    ui_footer("X = yes    O = no");
  else if (!x->finished)
    ui_footer("Press any button to cancel");
}

static void draw(kdc_xfer *x)
{
  unsigned long long t0 = sceKernelGetSystemTimeWide(), dt;
  x->last_draw = now_ms();
  g_xf = x;
  ui_show(xfer_screen);            /* the UI thread draws it; no waiting here */
  dt = sceKernelGetSystemTimeWide() - t0;
  x->diag.draws++;
  x->diag.draw_us += dt;
  if (dt > x->diag.draw_max_us) x->diag.draw_max_us = (unsigned)dt;
}

/* ---- lifecycle ----------------------------------------------------------- */

void xfer_start(kdc_xfer *x, kdc_link *l, int sending, const char *name,
                unsigned long long size, const char *where,
                const char *const *phases, int nphases)
{
  int i;
  memset(x, 0, sizeof(*x));
  x->link = l;
  x->sending = sending;
  snprintf(x->name, sizeof(x->name), "%s", name);
  snprintf(x->where, sizeof(x->where), "%s", where ? where : "");
  x->size = size;
  x->nphase = nphases > XF_MAX_PHASES ? XF_MAX_PHASES : nphases;
  for (i = 0; i < x->nphase; ++i) x->phase_name[i] = phases[i];
  x->wifi_pct = x->wifi_channel = -1;
  x->t0 = now_ms();
  x->answer = -1;
  {
    kdc_wifi_info w;
    kdc_net_wifi_info(&w);
    x->wifi_pct = w.strength;
    x->wifi_channel = w.channel;
    snprintf(x->wifi_ssid, sizeof(x->wifi_ssid), "%s", w.ssid);
    x->last_wifi = x->t0;
  }
  ui_poll();                       /* sync: a button still held does not cancel */
  x->saved_screen = ui_get_screen();
  g_xf = x;
  ui_set_screen(xfer_screen);        /* link events repaint this screen, not the main one */
  kdc_log("xfer start: %s '%s' %llu bytes, peer %s",
          sending ? "send" : "receive", x->name, size, l ? l->peer.name : "?");
  draw(x);
}

void xfer_phase(kdc_xfer *x, int idx, const char *info)
{
  int i;
  if (idx < 0 || idx >= x->nphase) return;
  for (i = 0; i < idx; ++i)
    if (x->phase_state[i] == XP_ACTIVE || x->phase_state[i] == XP_PENDING)
      x->phase_state[i] = XP_DONE;
  x->phase_state[idx] = XP_ACTIVE;
  snprintf(x->phase_info[idx], sizeof(x->phase_info[idx]), "%s", info ? info : "");
  kdc_log("xfer phase: %s %s", x->phase_name[idx], info ? info : "");
  draw(x);
}

void xfer_skip(kdc_xfer *x, int idx, const char *info)
{
  if (idx < 0 || idx >= x->nphase) return;
  x->phase_state[idx] = XP_SKIPPED;
  snprintf(x->phase_info[idx], sizeof(x->phase_info[idx]), "%s", info ? info : "");
}

void xfer_status(kdc_xfer *x, const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(x->status, sizeof(x->status), fmt, ap);
  va_end(ap);
  kdc_log("xfer: %s", x->status);
  draw(x);
}

void xfer_note(kdc_xfer *x, const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(x->note, sizeof(x->note), fmt, ap);
  va_end(ap);
}

void xfer_progress(kdc_xfer *x, unsigned long long done)
{
  unsigned long long now = now_ms();
  if (!x->data_t0) { x->data_t0 = now; x->spd_t = now; x->spd_bytes = 0; }
  x->done = done;
  if (now - x->spd_t >= 1000) {
    x->spd_kbs = (unsigned)(((done - x->spd_bytes) * 1000ULL / (now - x->spd_t)) >> 10);
    x->spd_t = now;
    x->spd_bytes = done;
  }
}

/* ---- service ---------------------------------------------------------------- */

static int service_body(kdc_xfer *x)
{
  unsigned long long now = now_ms();
  unsigned p;

  if (x->reason) return 1;

  p = ui_poll() & ANY_BUTTON;
  if (p) {
    if (x->prompting) {
      if (p & PSP_CTRL_CROSS) x->answer = 1;
      else if (p & PSP_CTRL_CIRCLE) x->answer = 0;
    } else {
      x->reason = XF_CANCELLED;
      kdc_log("xfer: cancelled by button (0x%X)", p);
      return 1;
    }
  }

  if (x->link && now - x->last_link >= LINK_MS) {
    cJSON *pkt = NULL;
    int r;
    x->last_link = now;
    r = kdc_link_poll_wait(x->link, &pkt, 0);
    if (pkt) {
      if (x->on_packet) x->on_packet(pkt); else cJSON_Delete(pkt);
    }
    if (r < 0 || !x->link->up) {
      x->reason = XF_LINK_LOST;
      kdc_log("xfer: control link lost (%d)", r);
      return 1;
    }
    if (x->link->pair != KDC_PAIRED) {
      x->reason = XF_UNPAIRED;
      kdc_log("xfer: device is no longer paired");
      return 1;
    }
  }

  if (now - x->last_wifi >= WIFI_MS) {
    kdc_wifi_info w;
    x->last_wifi = now;
    kdc_net_wifi_info(&w);
    x->wifi_pct = w.strength;
    x->wifi_channel = w.channel;
    snprintf(x->wifi_ssid, sizeof(x->wifi_ssid), "%s", w.ssid);
    if (w.state != 4) {
      x->reason = XF_WIFI_LOST;
      kdc_log("xfer: Wi-Fi lost (apctl state %d)", w.state);
      return 1;
    }
  }

  if (now - x->last_draw >= DRAW_MS) draw(x);
  return 0;
}

/* Wraps the work above with timing: how long one call takes, and how long the
 * caller stayed away between two calls. */
int xfer_service(kdc_xfer *x)
{
  unsigned long long t0 = sceKernelGetSystemTimeWide(), t1;
  int rc;
  if (x->diag.last_exit_us) {
    unsigned long long gap = t0 - x->diag.last_exit_us;
    if (gap > x->diag.gap_max_us) x->diag.gap_max_us = (unsigned)gap;
  }
  rc = service_body(x);
  t1 = sceKernelGetSystemTimeWide();
  x->diag.calls++;
  x->diag.svc_us += t1 - t0;
  if (t1 - t0 > x->diag.svc_max_us) x->diag.svc_max_us = (unsigned)(t1 - t0);
  x->diag.last_exit_us = t1;
  return rc;
}

int xfer_abort_cb(void *x) { return xfer_service((kdc_xfer *)x); }

int xfer_ask(kdc_xfer *x, const char *question, int timeout_ms)
{
  unsigned long long t0 = now_ms();
  int ans;
  x->prompting = 1;
  x->answer = -1;
  xfer_status(x, "%s", question);
  while (x->answer < 0) {
    if (xfer_service(x)) { x->prompting = 0; return -1; }
    if (now_ms() - t0 > (unsigned long long)timeout_ms) {
      x->prompting = 0;
      return -1;
    }
    sceKernelDelayThread(30 * 1000);
  }
  ans = x->answer;
  x->prompting = 0;
  x->status[0] = 0;
  return ans;
}

const char *xfer_reason_text(const kdc_xfer *x)
{
  switch (x->reason) {
    case XF_CANCELLED: return "Cancelled: a button was pressed";
    case XF_UNPAIRED:  return "Stopped: this device is no longer paired";
    case XF_LINK_LOST: return "Stopped: connection to the device was lost";
    case XF_WIFI_LOST: return "Stopped: Wi-Fi connection was lost";
  }
  return "";
}

void xfer_finish(kdc_xfer *x, int ok, const char *msg)
{
  int i;
  unsigned long long t0;
  x->finished = 1;
  x->ok = ok;
  x->last_draw_end = now_ms();
  if (ok) {
    for (i = 0; i < x->nphase; ++i)
      if (x->phase_state[i] != XP_SKIPPED) x->phase_state[i] = XP_DONE;
  } else {
    for (i = 0; i < x->nphase; ++i)
      if (x->phase_state[i] == XP_ACTIVE) x->phase_state[i] = XP_FAILED;
  }
  x->status[0] = 0;
  snprintf(x->result, sizeof(x->result), "%s", x->reason ? xfer_reason_text(x) : (msg ? msg : ""));
  if (x->reason && msg && msg[0])
    snprintf(x->note, sizeof(x->note), "%s", msg);
  kdc_log("xfer end: %s - %s", ok ? "OK" : "FAILED", x->result);
  draw(x);

  /* Show the result for a couple of seconds; no button press is needed. It
   * closes early when a button is pressed (after a short grace period, so the
   * press that cancelled does not also dismiss it), when the next packet
   * arrives from the other device (a following file), or when the link or
   * Wi-Fi drops. */
  t0 = now_ms();
  {
    unsigned long long hold = ok ? SHOW_OK_MS : SHOW_FAIL_MS;
    unsigned long long last_link = t0, last_wifi = t0;
    while (now_ms() - t0 < hold) {
      unsigned long long now = now_ms();
      unsigned p = ui_poll() & ANY_BUTTON;
      if (p && now - t0 >= SHOW_GRACE_MS) break;
      if (x->link && now - last_link >= LINK_MS) {
        cJSON *pkt = NULL;
        int r = kdc_link_poll_wait(x->link, &pkt, 0);
        last_link = now;
        if (pkt) {
          if (x->on_packet) x->on_packet(pkt); else cJSON_Delete(pkt);
          break;                   /* something new happened */
        }
        if (r < 0 || !x->link->up || x->link->pair != KDC_PAIRED) break;
      }
      if (now - last_wifi >= WIFI_MS) {
        kdc_wifi_info w;
        last_wifi = now;
        kdc_net_wifi_info(&w);
        if (w.state != 4) break;
      }
      ui_draw(xfer_screen);        /* also paces the loop to the display */
    }
  }
  g_xf = NULL;
  ui_set_screen(x->saved_screen);
}
