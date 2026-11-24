#include "kdc_recover.h"

#include "kdc_net.h"
#include "kdc_log.h"
#include "ui.h"

#include <pspkernel.h>
#include <pspctrl.h>
#include <pspnet_apctl.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define WATCH_MS        5000
#define FAIL_THRESHOLD  2          /* failed checks in a row before recovery */
#define VERIFY_PROBES   2
#define EXHAUSTED_WAIT_MS 30000

static unsigned long long mono_ms(void)
{
  return sceKernelGetSystemTimeWide() / 1000ULL;
}

/* ---- detection ---------------------------------------------------------------- */

static unsigned long long g_next_check = 0;
static int g_fails = 0;

int kdc_wifi_watch(unsigned long long now)
{
  int up, probe = 1;

  if (now < g_next_check) return 0;
  g_next_check = now + WATCH_MS;

  up = kdc_net_is_up();
  if (up) {
    probe = kdc_net_probe();
    if (probe == 0) kdc_log("watch: apctl says connected but the gateway does not answer");
  } else {
    kdc_log("watch: apctl is not connected");
  }

  if (up && probe != 0) {       /* connected and traffic flows (or cannot be tested) */
    g_fails = 0;
    return 0;
  }
  g_fails++;
  if (g_fails < FAIL_THRESHOLD) return 0;
  g_fails = 0;
  return 1;
}

/* ---- ladder ---------------------------------------------------------------------- */

typedef struct {
  const char *name;
  int (*fn)(void);
} rung_t;

static const char *g_why = "";
static int g_rung = -1, g_nrung = 0;
static const rung_t *g_rungs;
static char g_status[80] = "";
static unsigned long long g_t0 = 0, g_draw = 0;
static int g_stop = 0;

static kdc_wifi_info g_w;
static unsigned long long g_w_t = 0;

static void recover_screen(void)
{
  int i;
  unsigned s = (unsigned)((mono_ms() - g_t0) / 1000);
  char right[24];

  snprintf(right, sizeof(right), "elapsed %02u:%02u", s / 60, s % 60);
  ui_header("Wi-Fi connection lost: recovering", right);

  ui_fill(8, 40, UI_W - 16, 56, UI_COL_PANEL);
  ui_text(16, 56, 0, UI_COL_DIM, 0, "Reason");
  ui_text(84, 56, UI_W - 100, UI_COL_TEXT, 0, "%s", g_why);
  ui_text(16, 73, 0, UI_COL_DIM, 0, "Wi-Fi");
  if (g_w.state == PSP_NET_APCTL_STATE_GOT_IP && g_w.strength >= 0) {
    ui_signal(84, 76, g_w.strength);
    ui_text(116, 73, UI_W - 132, ui_signal_color(g_w.strength), 0, "%s   %d%%",
            kdc_net_state_name(g_w.state), g_w.strength);
  } else {
    ui_text(84, 73, UI_W - 100, g_w.state == PSP_NET_APCTL_STATE_GOT_IP ? UI_COL_TEXT : UI_COL_BAD, 0,
            "%s", kdc_net_state_name(g_w.state));
  }
  ui_text(16, 90, 0, UI_COL_DIM, 0, "Profile");
  ui_text(84, 90, UI_W - 100, UI_COL_TEXT, 0, "%d", kdc_net_profile());

  for (i = 0; i < g_nrung; ++i) {
    int base = 120 + i * 20;
    int cur = (i == g_rung);
    if (cur) ui_fill(8, base - 14, UI_W - 16, 19, UI_COL_SEL);
    ui_fill(18, base - 9, 9, 9, i < g_rung ? UI_COL_DIM : (cur ? UI_COL_ACCENT : 0xFF4A423C));
    ui_text(36, base, UI_W - 150, cur ? UI_COL_TEXT : UI_COL_DIM, cur, "R%d   %s", i, g_rungs[i].name);
    if (i < g_rung) ui_text_right(UI_W - 16, base, UI_COL_DIM, 0, "tried");
    else if (cur) ui_text_right(UI_W - 16, base, UI_COL_ACCENT, 0, "running");
  }
  if (g_status[0]) ui_text(16, 236, UI_W - 32, UI_COL_ACCENT, 0, "%s", g_status);
  ui_footer("TRIANGLE = stop and reconnect by hand");
}

static void draw(void)
{
  unsigned long long now = mono_ms();
  if (now - g_w_t >= 1000) { g_w_t = now; kdc_net_wifi_info(&g_w); }
  ui_draw(recover_screen);
}

static void status(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void status(const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(g_status, sizeof(g_status), fmt, ap);
  va_end(ap);
  kdc_log("recover: %s", g_status);
  draw();
}

static int service(void)
{
  if (ui_poll() & PSP_CTRL_TRIANGLE) g_stop = 1;
  if (mono_ms() - g_draw >= 250) { g_draw = mono_ms(); draw(); }
  return g_stop;
}

static int sleep_ms(int ms)
{
  int n;
  for (n = 0; n < ms / 100; ++n) {
    if (service()) return -2;
    sceKernelDelayThread(100 * 1000);
  }
  return 0;
}

static int conn_tick(int state)
{
  char b[80];
  snprintf(b, sizeof(b), "Connecting: %s", kdc_net_state_name(state));
  strncpy(g_status, b, sizeof(g_status) - 1);
  return service();
}

static int reconnect(void)
{
  kdc_net_drain_events();
  return kdc_net_connect(kdc_net_profile(), conn_tick);
}

static int r0_wait(void)
{
  status("Waiting 3 s for a transient to clear");
  return sleep_ms(3000);
}

static int r1_reconnect(void)
{
  status("Disconnecting");
  kdc_net_disconnect_wait(10000);
  return reconnect();
}

static int r2_apctl_reinit(void)
{
  status("Restarting apctl");
  kdc_net_disconnect_wait(5000);
  if (kdc_net_apctl_reinit() < 0) return -1;
  return reconnect();
}

static int r3_stack_restart(void)
{
  status("Restarting the network stack");
  kdc_net_disconnect_wait(5000);
  kdc_net_stack_down();
  if (sleep_ms(1000)) return -2;
  if (kdc_net_stack_up() < 0) return -1;
  return reconnect();
}

static int r4_modules_reload(void)
{
  status("Reloading the firmware network modules");
  kdc_net_disconnect_wait(5000);
  kdc_net_stack_down();
  if (sleep_ms(1000)) return -2;
  kdc_net_modules_reload();
  if (kdc_net_stack_up() < 0) return -1;
  return reconnect();
}

static const rung_t RUNGS[] = {
  { "wait and re-check",                  r0_wait },
  { "apctl disconnect / reconnect",       r1_reconnect },
  { "apctl restart + reconnect",          r2_apctl_reinit },
  { "network stack restart + reconnect",  r3_stack_restart },
  { "network modules unload / reload",    r4_modules_reload },
};
#define N_RUNGS ((int)(sizeof(RUNGS) / sizeof(RUNGS[0])))

/* Real traffic, not just "connected": the gateway must answer. */
static int verify(void)
{
  int i;
  for (i = 0; i < VERIFY_PROBES; ++i) {
    int p;
    status("Checking traffic (%d/%d)", i + 1, VERIFY_PROBES);
    if (!kdc_net_is_up()) return 0;
    p = kdc_net_probe();
    if (p != 0) return 1;
    if (sleep_ms(2000)) return 0;
  }
  return 0;
}

int kdc_wifi_recover(const char *why)
{
  void (*saved_screen)(void);
  g_why = why ? why : "";
  g_rungs = RUNGS;
  g_nrung = N_RUNGS;
  g_stop = 0;
  g_t0 = mono_ms();
  g_draw = 0;
  g_w_t = 0;
  g_status[0] = 0;
  saved_screen = ui_get_screen();
  ui_set_screen(recover_screen);      /* status lines repaint this screen */
  ui_poll();
  kdc_log("===== RECOVERY START (%s) =====", g_why);

  for (;;) {
    int i, first = 0;
    /* Not connected at all (dropped): waiting cannot help, go straight to
     * reconnecting. */
    if (!kdc_net_is_up()) first = 1;

    for (i = first; i < N_RUNGS; ++i) {
      int r;
      g_rung = i;
      draw();
      kdc_log("recover: --- R%d %s ---", i, RUNGS[i].name);
      r = RUNGS[i].fn();
      kdc_net_drain_events();
      kdc_log("recover: R%d returned %d", i, r);
      if (g_stop) { ui_set_screen(saved_screen); return -2; }
      if (r >= 0 && verify()) {
        kdc_log("===== RECOVERED by R%d %s after %u s =====", i, RUNGS[i].name,
                (unsigned)((mono_ms() - g_t0) / 1000));
        g_rung = -1;
        ui_set_screen(saved_screen);
        return 0;
      }
      if (g_stop) { ui_set_screen(saved_screen); return -2; }
      kdc_log("recover: R%d did not restore traffic", i);
    }
    g_rung = N_RUNGS;
    kdc_log("recover: ladder exhausted; waiting %d s", EXHAUSTED_WAIT_MS / 1000);
    status("Nothing worked yet. Trying again in %d s", EXHAUSTED_WAIT_MS / 1000);
    if (sleep_ms(EXHAUSTED_WAIT_MS)) { ui_set_screen(saved_screen); return -2; }
  }
}
