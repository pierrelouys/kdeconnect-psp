/*
 * KDE Connect for PSP: pair with a KDE Connect desktop or Android device and
 * exchange files in both directions over Wi-Fi.
 */
#include <pspkernel.h>
#include <pspctrl.h>
#include <psputility.h>
#include <pspnet_apctl.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kcall-loader.h"
#include "kirk-trng.h"
#include "kdc_net.h"
#include "kdc_store.h"
#include "kdc_tls.h"
#include "kdc_link.h"
#include "kdc_share.h"
#include "kdc_storage.h"
#include "menu.h"
#include "kdc_recover.h"
#include "ui.h"
#include "kdc_log.h"
#include "kdc_mem.h"

PSP_MODULE_INFO("kdeconnect-psp", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER);
/* Leave plenty of user memory for the system net modules, which are loaded
 * outside our heap. */
PSP_HEAP_SIZE_KB(-6144);
PSP_MAIN_THREAD_STACK_SIZE_KB(512);

#define ANNOUNCE_MS      4000
#define RETRY_MS         3000
#define WIFI_INFO_MS     1000

/* ---- exit (HOME > Exit Game) -------------------------------------------------- */

/* The callback only raises g_running = 0. Every UI frame and input poll sees
 * it (UI_EXIT_IF_REQUESTED) and runs app_exit() on the main thread. If the
 * main thread is stuck somewhere that never polls, the callback thread forces
 * the exit after a grace period. */
#define EXIT_GRACE_MS 3000

volatile int g_running = 1;
static volatile int g_exit_started = 0;

void app_exit(void)
{
  if (g_exit_started) for (;;) sceKernelDelayThread(100000);
  g_exit_started = 1;
  kdc_log("HOME > Exit Game");
  kdc_node_stop();
  kdc_net_shutdown();
  sceKernelExitGame();
  for (;;) sceKernelDelayThread(100000);
}

static int exit_cb(int arg1, int arg2, void *common)
{
  unsigned waited = 0;
  (void)arg1; (void)arg2; (void)common;
  g_running = 0;
  while (waited < EXIT_GRACE_MS || (g_exit_started && waited < 2u * EXIT_GRACE_MS)) {
    sceKernelDelayThread(20000);
    waited += 20;
  }
  kdc_log("exit forced by the HOME callback");
  sceKernelExitGame();
  return 0;
}

static int cb_thread(SceSize args, void *argp)
{
  int id;
  (void)args; (void)argp;
  id = sceKernelCreateCallback("exit_cb", exit_cb, NULL);
  if (id >= 0) sceKernelRegisterExitCallback(id);
  sceKernelSleepThreadCB();
  return 0;
}

static void setup_exit_callback(void)
{
  int th = sceKernelCreateThread("cb_thread", cb_thread, 0x11, 0xFA0,
                                 PSP_THREAD_ATTR_USER, NULL);
  if (th >= 0) sceKernelStartThread(th, 0, NULL);
}

/* ---- state -------------------------------------------------------------------- */

/* Several devices can be linked at once. g_cur is the one the screen shows and
 * "Send a file" goes to (the one whose menu was opened last). */
#define MAX_LINKS 4
static kdc_link g_links[MAX_LINKS];
static kdc_link *g_cur = &g_links[0];

static int links_up(void)
{
  int i, n = 0;
  for (i = 0; i < MAX_LINKS; ++i) if (g_links[i].up) n++;
  return n;
}

static void links_close_all(void)
{
  int i;
  for (i = 0; i < MAX_LINKS; ++i) kdc_link_close(&g_links[i]);
}

static kdc_link *link_free_slot(void)
{
  int i;
  for (i = 0; i < MAX_LINKS; ++i) if (!g_links[i].up) return &g_links[i];
  return NULL;
}

static kdc_link *link_with_id(const char *id)
{
  int i;
  for (i = 0; i < MAX_LINKS; ++i)
    if (g_links[i].up && strcmp(g_links[i].peer.id, id) == 0) return &g_links[i];
  return NULL;
}

/* Keeps g_cur on a link that is up whenever there is one. */
static void links_normalize(void)
{
  int i;
  if (g_cur->up) return;
  for (i = 0; i < MAX_LINKS; ++i) if (g_links[i].up) { g_cur = &g_links[i]; return; }
}


static char g_id[KDC_ID_MAX];
static char g_name[64];
static char g_ip[16] = "";

static kdc_wifi_info g_wifi;                 /* cached for the main screen */
static unsigned long long g_wifi_t = 0;

static unsigned long long mono_ms(void)
{
  return sceKernelGetSystemTimeWide() / 1000ULL;
}

static void fatal(const char *fmt, ...) __attribute__((noreturn));
static void fatal(const char *fmt, ...)
{
  char tmp[240];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  kdc_log("FATAL: %s", tmp);
  ui_fatal(tmp);
}

/* ---- main screen ----------------------------------------------------------------- */

#define LOG_ROWS 2

static void refresh_wifi(unsigned long long now)
{
  if (now - g_wifi_t < WIFI_INFO_MS && g_wifi_t) return;
  g_wifi_t = now;
  kdc_net_wifi_info(&g_wifi);
}

static void draw_main(void);

/* ---- Wi-Fi ----------------------------------------------------------------------- */

static unsigned long long g_ct0 = 0, g_cinfo = 0;
static int g_conn_state = 0;
static char g_conn_profile[48] = "";
static kdc_wifi_info g_cw;

static const char *state_hint(int state)
{
  switch (state) {
    case PSP_NET_APCTL_STATE_SCANNING:
      return "Looking for the access point saved in this connection.";
    case PSP_NET_APCTL_STATE_JOINING:
      return "Joining the network.";
    case PSP_NET_APCTL_STATE_KEY_EXCHANGE:
      return "Exchanging keys with the access point.";
    case PSP_NET_APCTL_STATE_GETTING_IP:
      return "Asking the router for an IP address (DHCP).";
  }
  return "";
}

static void connect_screen(void)
{
  const char *sec;
  unsigned secs = (unsigned)((mono_ms() - g_ct0) / 1000);
  int tmo = KDC_NET_CONNECT_TIMEOUT_MS / 1000;
  char right[32];

  switch (g_cw.security) {
    case 0: sec = "open"; break;
    case 1: sec = "WEP"; break;
    case 2: sec = "WPA/WPA2"; break;
    default: sec = "?"; break;
  }
  if (kdc_net_connect_attempt() > 1)
    snprintf(right, sizeof(right), "attempt %d   %u s of %d s", kdc_net_connect_attempt(), secs, tmo);
  else
    snprintf(right, sizeof(right), "%u s of %d s", secs, tmo);
  ui_header("Connecting to Wi-Fi", right);

  ui_fill(8, 40, UI_W - 16, 118, UI_COL_PANEL);
  ui_text(16, 58, 0, UI_COL_DIM, 0, "Profile");
  ui_text(100, 58, UI_W - 116, UI_COL_TEXT, 1, "%s", g_conn_profile);
  ui_text(16, 76, 0, UI_COL_DIM, 0, "Network");
  if (g_cw.ssid[0])
    ui_text(100, 76, UI_W - 116, UI_COL_TEXT, 0, "%s   ch %d   %s", g_cw.ssid, g_cw.channel, sec);
  else
    ui_text(100, 76, UI_W - 116, UI_COL_DIM, 0, "(not known yet)");
  ui_text(16, 94, 0, UI_COL_DIM, 0, "State");
  ui_text(100, 94, UI_W - 116, UI_COL_TEXT, 0, "%d of 4: %s", g_conn_state, kdc_net_state_name(g_conn_state));
  ui_text(16, 112, 0, UI_COL_DIM, 0, "Signal");
  if (g_cw.strength >= 0 && g_conn_state >= PSP_NET_APCTL_STATE_JOINING) {
    ui_signal(100, 114, g_cw.strength);
    ui_text(132, 112, UI_W - 148, ui_signal_color(g_cw.strength), 0, "%d%%", g_cw.strength);
  } else {
    ui_signal(100, 114, -1);
    ui_text(132, 112, UI_W - 148, UI_COL_DIM, 0, "measured once the network is found");
  }
  if (g_cw.last_error != 0) {
    ui_text(16, 130, 0, UI_COL_DIM, 0, "Error");
    ui_text(100, 130, UI_W - 116, UI_COL_BAD, 0, "%s   0x%08X",
            g_cw.last_event >= 0 ? kdc_net_event_name(g_cw.last_event) : "error", g_cw.last_error);
  }

  /* Time used of the allowed time. */
  ui_fill(16, 144, UI_W - 32, 5, 0xFF4A423C);
  ui_fill(16, 144, (int)(((unsigned long long)(UI_W - 32) * (secs > (unsigned)tmo ? (unsigned)tmo : secs)) / (unsigned)tmo), 5, UI_COL_ACCENT);

  ui_text_wrap(16, 182, UI_W - 32, 17, UI_COL_ACCENT, state_hint(g_conn_state));
  ui_footer("TRIANGLE cancels");
}

static int connect_tick(int state)
{
  unsigned long long now = mono_ms();

  g_conn_state = state;
  if (ui_poll() & PSP_CTRL_TRIANGLE) return 1;
  if (now - g_cinfo >= 250 || !g_cinfo) {
    g_cinfo = now;
    kdc_net_wifi_info(&g_cw);
  }
  ui_draw(connect_screen);
  return 0;
}

static int g_force_pick = 0;   /* ignore the saved Wi-Fi profile once */

static int choose_profile(void)
{
  int force = g_force_pick;
  int ids[KDC_MAX_PROFILES];
  char names[KDC_MAX_PROFILES][48];
  int n = kdc_net_list_profiles(ids, names);
  char saved[16];
  int i, pick;

  g_force_pick = 0;
  ui_poll();

  if (n == 0)
    fatal("No Wi-Fi connection is saved.\nCreate one in Settings > Network Settings > Infrastructure Mode.");

  if (!force && kdc_settings_get("profile", saved, sizeof(saved)) == 0) {
    int want = atoi(saved);
    for (i = 0; i < n; ++i)
      if (ids[i] == want) return want;
  }
  if (n == 1) return ids[0];

  pick = ui_pick_list("Choose a Wi-Fi connection", &names[0][0], 48, n);
  if (pick < 0) pick = 0;
  snprintf(saved, sizeof(saved), "%d", ids[pick]);
  kdc_settings_set("profile", saved);
  return ids[pick];
}

/* Connects to a saved profile as the known-good nhpsp app does. If that fails
 * the PSP's own network dialog can be used instead. Returns once an IP address
 * is held. `reconnect` skips the "already connected" shortcut (used when the
 * connection was changed on purpose or dropped). */
static void connect_wifi(int reconnect)
{
  char mask[16];
  char text[420];

  for (;;) {
    int profile, rc, ids[KDC_MAX_PROFILES], i, cnt;
    char names[KDC_MAX_PROFILES][48];

    if (!reconnect && kdc_net_is_up() && kdc_net_local(g_ip, mask) == 0) return;
    reconnect = 0;

    profile = choose_profile();
    cnt = kdc_net_list_profiles(ids, names);
    snprintf(g_conn_profile, sizeof(g_conn_profile), "profile %d", profile);
    for (i = 0; i < cnt; ++i)
      if (ids[i] == profile) snprintf(g_conn_profile, sizeof(g_conn_profile), "%s", names[i]);

    g_ct0 = mono_ms();
    g_cinfo = 0;
    g_conn_state = 0;
    memset(&g_cw, 0, sizeof(g_cw));
    g_cw.last_event = -1;
    rc = kdc_net_connect(profile, connect_tick);
    if (rc == 0 && kdc_net_local(g_ip, mask) == 0) return;

    {
      kdc_wifi_info w;
      const char *items[3];
      int act[3], ni = 0, c, attempts = kdc_net_connect_attempt();
      size_t len;

      kdc_net_wifi_info(&w);
      kdc_log("connect_wifi: failed rc=%d last state %d after %d attempt(s)", rc, g_conn_state, attempts);
      if (rc == -2)
        snprintf(text, sizeof(text), "Wi-Fi connection cancelled.");
      else if (rc == -3 && attempts > 1)
        snprintf(text, sizeof(text), "Could not connect: timed out after %d attempts.", attempts);
      else if (rc == -3)
        snprintf(text, sizeof(text), "Could not connect: timed out.");
      else
        snprintf(text, sizeof(text), "Wi-Fi connection failed.");
      len = strlen(text);
      snprintf(text + len, sizeof(text) - len, "\n\nProfile: %s\nStopped in state %d (%s).",
               g_conn_profile, g_conn_state, kdc_net_state_name(g_conn_state));
      if (w.last_error != 0) {
        len = strlen(text);
        snprintf(text + len, sizeof(text) - len, "\nError: 0x%08X", w.last_error);
      }

      items[ni] = "Try again"; act[ni++] = 0;
      if (cnt > 1) { items[ni] = "Choose another connection"; act[ni++] = 1; }
      items[ni] = "Use the PSP network dialog"; act[ni++] = 2;
      c = ui_choose("Wi-Fi", text, items, ni);
      if (act[c] == 1) g_force_pick = 1;
      else if (act[c] == 2) ui_net_dialog();
    }
  }
}

static int start_node(void)
{
  char mask[16] = "255.255.255.0";
  kdc_net_local(g_ip, mask);
  kdc_log("local ip %s mask %s", g_ip, mask);
  return kdc_node_start(g_id, g_name, g_ip, mask);
}

/* Drops the link and sockets, connects Wi-Fi again, reopens the sockets. */
static void rejoin(const char *why)
{
  ui_msg("%s", why);
  links_close_all();
  kdc_node_stop();
  connect_wifi(1);
  if (start_node() != 0)
    fatal("Could not open the KDE Connect port (%d-%d).", KDC_PORT_FIRST, KDC_PORT_LAST);
  ui_set_screen(draw_main);
  ui_msg("Back online at %s", g_ip);
}

/* ---- link events ----------------------------------------------------------------------- */

static void drop_link(kdc_link *l, const char *why)
{
  if (why) ui_msg("%s: %.40s", why, l->peer.name);
  kdc_link_close(l);
  links_normalize();
  ui_redraw();
}

/* Handles what a transfer left queued, for the link that queued it. */
static void service_pending(kdc_link *l)
{
  for (;;) {
    cJSON *q = kdc_share_pop_pending();
    if (!q) break;
    if (l->up) kdc_share_handle(l, q);
    cJSON_Delete(q);
  }
}

/* Devices whose identity we heard. Every datagram is kept (it used to be read
 * and thrown away whenever a connect attempt was still resting, so a phone's
 * single broadcast could be lost); each one is tried once per datagram. */
#define CAND_MAX 4
static struct {
  kdc_peer_info peer;
  char ip[16];
  unsigned long long seen;
  int used, fresh;
} g_cand[CAND_MAX];
static int g_cand_rr;

static void cand_note(const kdc_peer_info *p, const char *ip, unsigned long long now)
{
  int i, slot = -1;
  for (i = 0; i < CAND_MAX; ++i)
    if (g_cand[i].used && strcmp(g_cand[i].peer.id, p->id) == 0) { slot = i; break; }
  if (slot < 0) {
    for (i = 0; i < CAND_MAX; ++i) if (!g_cand[i].used) { slot = i; break; }
    if (slot < 0) {
      slot = 0;
      for (i = 1; i < CAND_MAX; ++i) if (g_cand[i].seen < g_cand[slot].seen) slot = i;
    }
    kdc_log("heard device %.32s (%s v%d) at %s", p->name, p->id, p->version, ip);
  }
  g_cand[slot].peer = *p;
  strncpy(g_cand[slot].ip, ip, sizeof(g_cand[slot].ip) - 1);
  g_cand[slot].ip[sizeof(g_cand[slot].ip) - 1] = 0;
  g_cand[slot].seen = now;
  g_cand[slot].used = 1;
  g_cand[slot].fresh = 1;
}

static int cand_pick(void)
{
  int k;
  for (k = 1; k <= CAND_MAX; ++k) {
    int i = (g_cand_rr + k) % CAND_MAX;
    if (g_cand[i].used && g_cand[i].fresh) { g_cand_rr = i; g_cand[i].fresh = 0; return i; }
  }
  return -1;
}

static void try_connect_out(const kdc_peer_info *peer, const char *ip)
{
  kdc_link *slot;
  if (link_with_id(peer->id)) return;              /* already linked */
  slot = link_free_slot();
  if (!slot) return;
  kdc_log("UDP identity from %s (%s v%d tcp %d)", ip, peer->id, peer->version, peer->tcp_port);
  ui_msg("Connecting to %.40s...", peer->name);
  if (kdc_link_connect_out(slot, peer, ip) == 0) {
    ui_msg("Linked with %.40s", peer->name);
    if (!g_cur->up) g_cur = slot;
  }
  ui_redraw();
}

static void handle_incoming(int fd, const char *ip)
{
  /* A new connection takes a free slot. A second connection from a device we
   * are already linked with replaces that device's old link. */
  kdc_link *slot = link_free_slot(), *old;
  int rc;
  if (!slot) { kdc_sock_close(fd); return; }
  rc = kdc_link_accept_in(slot, fd, ip);
  kdc_log("incoming TCP from %s: accept_in = %d", ip, rc);
  if (rc != 0) return;
  old = link_with_id(slot->peer.id);
  if (old && old != slot) {
    int was_cur = (old == g_cur);
    kdc_link_close(old);
    if (was_cur) g_cur = slot;
  }
  if (!g_cur->up) g_cur = slot;
  ui_msg("Linked with %.40s", slot->peer.name);
  ui_redraw();
}

/* ---- main screen: one list of devices and actions -------------------------- */

#define LIST_Y0       90
#define LIST_ROWS     5
#define ROW_H         22
#define FOUND_AGE_MS  90000ULL
#define MI_SETTLE_MS  500       /* ignore X right after the list changes */

enum { R_LINK, R_FOUND, R_ANNOUNCE, R_SETTINGS };
typedef struct { int kind; int idx; } mrow;
#define ROW_MAX (MAX_LINKS + CAND_MAX + 2)
#define KEY_LEN (KDC_ID_MAX + 4)

static mrow g_rows[ROW_MAX];
static char g_keys[ROW_MAX][KEY_LEN];
static int  g_nrows = 0, g_sel = 0, g_top = 0;
static unsigned long long g_mi_ok_ms = 0;
static int g_prev_pair[MAX_LINKS];

static void row_key(const mrow *r, char *out)
{
  const char *id = "";
  if (r->kind == R_LINK) id = g_links[r->idx].peer.id;
  else if (r->kind == R_FOUND) id = g_cand[r->idx].peer.id;
  snprintf(out, KEY_LEN, "%d%s", r->kind, id);
}

/* Devices that are linked, devices heard but not linked, then the actions.
 * The selection stays on the same entry when it is still there. */
static void build_rows(unsigned long long now)
{
  mrow nr[ROW_MAX];
  char nk[ROW_MAX][KEY_LEN];
  char selkey[KEY_LEN];
  int n = 0, i, same;

  selkey[0] = 0;
  if (g_nrows > 0 && g_sel < g_nrows) strcpy(selkey, g_keys[g_sel]);

  for (i = 0; i < MAX_LINKS; ++i)
    if (g_links[i].up) { nr[n].kind = R_LINK; nr[n].idx = i; n++; }
  for (i = 0; i < CAND_MAX; ++i)
    if (g_cand[i].used && g_cand[i].peer.version >= 6 &&
        now - g_cand[i].seen < FOUND_AGE_MS && !link_with_id(g_cand[i].peer.id) &&
        link_free_slot()) {
      nr[n].kind = R_FOUND; nr[n].idx = i; n++;
    }
  nr[n].kind = R_ANNOUNCE; nr[n].idx = 0; n++;
  nr[n].kind = R_SETTINGS; nr[n].idx = 0; n++;
  for (i = 0; i < n; ++i) row_key(&nr[i], nk[i]);

  same = (n == g_nrows);
  for (i = 0; same && i < n; ++i) if (strcmp(nk[i], g_keys[i]) != 0) same = 0;
  memcpy(g_rows, nr, sizeof(nr[0]) * (size_t)n);
  memcpy(g_keys, nk, sizeof(nk));
  g_nrows = n;
  if (!same) {
    int found = 0;
    for (i = 0; i < n; ++i) if (selkey[0] && strcmp(nk[i], selkey) == 0) { g_sel = i; found = 1; }
    if (!found) g_sel = 0;
    g_mi_ok_ms = now + MI_SETTLE_MS;
  }
  if (g_sel >= g_nrows) g_sel = 0;
  if (g_sel < g_top) g_top = g_sel;
  if (g_sel >= g_top + LIST_ROWS) g_top = g_sel - LIST_ROWS + 1;
  if (g_top < 0) g_top = 0;
}

static void send_file_to(kdc_link *l)
{
  char path[256];
  if (ui_pick_file(path, sizeof(path))) {
    kdc_share_send_file(l, path);
    service_pending(l);
  }
  ui_poll();
}

static void draw_main(void)
{
  unsigned long long now = mono_ms();
  int i, n, first;

  ui_header("KDE Connect", g_ip);

  /* This device, and the live Wi-Fi signal. */
  ui_fill(12, 42, UI_W - 24, 40, UI_COL_PANEL);
  ui_text(24, 61, 230, UI_COL_TEXT, 1, "%s", g_name);
  ui_text(24, 77, 230, UI_COL_DIM, 0, "id %.8s...", g_id);
  if (g_wifi.state == PSP_NET_APCTL_STATE_GOT_IP) {
    ui_signal(268, 76, g_wifi.strength);
    if (g_wifi.strength >= 0)
      ui_text(300, 61, UI_W - 36 - 300, ui_signal_color(g_wifi.strength), 0, "Wi-Fi %d%%", g_wifi.strength);
    else
      ui_text(300, 61, UI_W - 36 - 300, UI_COL_DIM, 0, "Wi-Fi signal unknown");
    ui_text(300, 77, UI_W - 36 - 300, UI_COL_DIM, 0, "%s  ch %d", g_wifi.ssid, g_wifi.channel);
  } else {
    ui_signal(268, 76, -1);
    ui_text(300, 61, UI_W - 36 - 300, UI_COL_BAD, 0, "Wi-Fi not connected");
    ui_text(300, 77, UI_W - 36 - 300, UI_COL_DIM, 0, "%s", kdc_net_state_name(g_wifi.state));
  }

  /* The list. */
  ui_fill(12, LIST_Y0, UI_W - 24, LIST_ROWS * ROW_H + 8, UI_COL_PANEL);
  for (i = 0; i < LIST_ROWS && g_top + i < g_nrows; ++i) {
    const mrow *r = &g_rows[g_top + i];
    int base = LIST_Y0 + 18 + i * ROW_H;
    int sel = (g_top + i == g_sel);
    if (sel) ui_fill(14, base - 15, UI_W - 28, 21, UI_COL_SEL);
    switch (r->kind) {
      case R_LINK: {
        const kdc_link *l = &g_links[r->idx];
        unsigned col = UI_COL_DIM;
        const char *state = "Not paired";
        if (l->pair == KDC_PAIRED) { col = UI_COL_GOOD; state = "Paired"; }
        else if (l->pair == KDC_PAIR_PEER_ASKED) { col = UI_COL_WARN; state = "Wants to pair"; }
        else if (l->pair == KDC_PAIR_WE_ASKED) { col = UI_COL_WARN; state = "Waiting for it to accept"; }
        ui_fill(24, base - 8, 8, 8, UI_COL_GOOD);
        ui_text(40, base, 240, sel ? UI_COL_ACCENT : UI_COL_TEXT, 1, "%s", l->peer.name);
        ui_text(290, base, UI_W - 290 - 24, col, 0, "%s", state);
        break;
      }
      case R_FOUND: {
        const kdc_peer_info *p = &g_cand[r->idx].peer;
        ui_fill(24, base - 8, 8, 8, UI_COL_WARN);
        ui_text(40, base, 240, sel ? UI_COL_ACCENT : UI_COL_TEXT, 1, "%s", p->name);
        ui_text(290, base, UI_W - 290 - 24, UI_COL_DIM, 0, "Found: X connects");
        break;
      }
      case R_ANNOUNCE: {
        kdc_node_stats st;
        kdc_node_get_stats(&st);
        ui_text(40, base, 240, sel ? UI_COL_ACCENT : UI_COL_TEXT, sel, "Search for devices now");
        if (!st.udp_open)
          ui_text(290, base, UI_W - 290 - 24, UI_COL_BAD, 0, "Discovery port busy");
        else
          ui_text(290, base, UI_W - 290 - 24, UI_COL_DIM, 0, "Heard %u, sent %u", st.heard_other, st.announces);
        break;
      }
      default:
        ui_text(40, base, 240, sel ? UI_COL_ACCENT : UI_COL_TEXT, sel, "Settings");
        break;
    }
  }
  if (g_top > 0) ui_text_right(UI_W - 18, LIST_Y0 + 14, UI_COL_DIM, 0, "^");
  if (g_top + LIST_ROWS < g_nrows) ui_text_right(UI_W - 18, LIST_Y0 + LIST_ROWS * ROW_H + 4, UI_COL_DIM, 0, "v");
  (void)now;

  /* Recent messages. */
  n = ui_msg_count();
  first = n > LOG_ROWS ? n - LOG_ROWS : 0;
  for (i = first; i < n; ++i)
    ui_text(16, 226 + (i - first) * 16, UI_W - 32,
            i == n - 1 ? UI_COL_TEXT : UI_COL_DIM, 0, "%s", ui_msg_line(i));

  ui_footer("UP/DOWN select    X choose");
}

/* Everything you can do with one linked device. */
static void device_menu(kdc_link *l)
{
  enum { A_SEND, A_PAIR, A_ACCEPT, A_REJECT, A_UNPAIR, A_DISC, A_BACK };
  const char *items[5];
  int act[5], n = 0, c;
  const char *state;
  char title[64], text[160];

  g_cur = l;
  switch (l->pair) {
    case KDC_PAIRED:
      state = "Paired: ready to send and receive files.";
      items[n] = "Send a file"; act[n++] = A_SEND;
      items[n] = "Unpair";      act[n++] = A_UNPAIR;
      break;
    case KDC_PAIR_PEER_ASKED:
      state = "This device asks to pair with the PSP.";
      items[n] = "Accept pairing"; act[n++] = A_ACCEPT;
      items[n] = "Reject pairing"; act[n++] = A_REJECT;
      break;
    case KDC_PAIR_WE_ASKED:
      state = "Waiting for the device to accept pairing...";
      break;
    default:
      state = "Not paired. Pair to send and receive files.";
      items[n] = "Pair"; act[n++] = A_PAIR;
      break;
  }
  items[n] = "Disconnect"; act[n++] = A_DISC;
  items[n] = "Back";       act[n++] = A_BACK;

  snprintf(title, sizeof(title), "%.50s", l->peer.name);
  snprintf(text, sizeof(text), "%s\n%s", l->ip, state);
  c = ui_choose(title, text, items, n);
  ui_poll();

  switch (act[c]) {
    case A_SEND:
      send_file_to(l);
      break;
    case A_PAIR:   kdc_link_pair_request(l); break;
    case A_ACCEPT: kdc_link_pair_answer(l, 1); break;
    case A_REJECT: kdc_link_pair_answer(l, 0); break;
    case A_UNPAIR: {
      unsigned b;
      snprintf(text, sizeof(text),
               "Unpair from %.40s?\n\nIt has to be paired again before files can be sent.",
               l->peer.name);
      b = ui_wait_button("Unpair", text, "X unpair    O keep paired",
                         PSP_CTRL_CROSS | PSP_CTRL_CIRCLE);
      if (b & PSP_CTRL_CROSS) {
        kdc_link_unpair(l);
        ui_msg("Unpaired from %.40s", l->peer.name);
      }
      break;
    }
    case A_DISC:
      ui_msg("Disconnected from %.40s", l->peer.name);
      kdc_link_close(l);
      links_normalize();
      break;
    default:
      break;
  }
  ui_poll();
}

/* Wi-Fi dropped (or went silent): run the recovery ladder, then bring the
 * KDE Connect sockets back up on whatever address we have now. */
static void recover_wifi(void)
{
  int rc;

  kdc_log("Wi-Fi drop detected: closing link and sockets");
  links_close_all();
  kdc_node_stop();                 /* sockets must not outlive a stack restart */

  rc = kdc_wifi_recover("connection dropped or silent");
  if (rc != 0) connect_wifi(1);    /* stopped by the user: hand-driven reconnect */

  if (start_node() != 0)
    fatal("Could not reopen the KDE Connect port after reconnecting.");
  kdc_log("back online: ip %s", g_ip);
  ui_set_screen(draw_main);
  ui_msg("Wi-Fi %s: %s", rc == 0 ? "recovered" : "reconnected", g_ip);
}

/* ---- main --------------------------------------------------------------------------------- */

int main(void)
{
  unsigned long long next_announce = 0, next_try = 0;
  char nick[64] = "";
  int rc, had_identity;

  setup_exit_callback();
  kdc_store_init();
  kdc_log_init();
  kdc_mem_start();
  kdc_storage_init();
  ui_init();

  ui_msg("Starting...");

  /* Wi-Fi first, before anything touches the kernel helper or KIRK. */
  ui_msg("Starting the network...");
  rc = kdc_net_init();
  if (rc < 0)
    fatal("Network start failed at %s.\nSee kdeconnect-psp.log for the codes of each step.", kdc_net_fail_step());
  connect_wifi(0);
  ui_msg("Wi-Fi connected: %s", g_ip);

  /* Kernel helper that exposes the KIRK hardware generator. */
  rc = kcallLoadPrx();
  kdc_log("kcallLoadPrx = %d", rc);
  if (rc < 0)
    fatal("Could not load the kernel helper (code %d).\nThis app needs custom firmware that allows loading kernel modules.", rc);
  {
    unsigned char probe[20];
    int pr = kirk_trng_once(probe);
    kdc_log("kirk_trng_once = %d", pr);
    if (pr != 0)
      fatal("The KIRK random generator is not available on this firmware.");
    memset(probe, 0, sizeof(probe));
  }

  ui_msg("Preparing encryption...");
  had_identity = kdc_tls_identity_exists();
  ui_busy_reset();
  ui_busy_ex(had_identity ? "Loading the device identity"
                          : "Creating the device key (first run only)",
             "This takes a moment.");
  rc = kdc_tls_init(g_id);
  kdc_log("kdc_tls_init = %d (id %s)", rc, rc == 0 ? g_id : "-");
  if (rc != 0) {
    char e[80];
    kdc_tls_errstr(rc, e, sizeof(e));
    fatal("Encryption setup failed (%d): %s", rc, e);
  }
  ui_msg(had_identity ? "Encryption ready" : "Encryption ready (new device key created)");
  if (!had_identity) {
    /* Key generation is quick (EC), so say what happened instead of letting
     * the busy screen flash past: key type and how much KIRK entropy fed it. */
    char text[200];
    snprintf(text, sizeof(text),
             "New device key created.\n\n"
             "Type: EC secp256r1 (about 128-bit security)\n"
             "Seed: KIRK command 0x0F, the hardware generator; %u draws checked\n"
             "Device id: %.8s...",
             kdc_tls_kirk_draws(), g_id);
    ui_wait_button("Device key", text, "X continue", PSP_CTRL_CROSS);
  }

  if (sceUtilityGetSystemParamString(PSP_SYSTEMPARAM_ID_STRING_NICKNAME, nick, sizeof(nick)) < 0 ||
      nick[0] == 0)
    strcpy(nick, "PSP");
  if (kdc_settings_get("name", g_name, sizeof(g_name)) != 0) {
    strncpy(g_name, nick, sizeof(g_name) - 1);
    g_name[sizeof(g_name) - 1] = 0;
  }
  g_name[32] = 0;

  /* The link may have dropped while the key was being made. */
  if (!kdc_net_is_up()) connect_wifi(0);

  if (start_node() != 0)
    fatal("Could not open the KDE Connect port (%d-%d).", KDC_PORT_FIRST, KDC_PORT_LAST);

  { int i; for (i = 0; i < MAX_LINKS; ++i) kdc_link_init(&g_links[i]); }
  g_cur = &g_links[0];

  kdc_log("listening on tcp %d", kdc_node_tcp_port());
  refresh_wifi(mono_ms());
  ui_set_screen(draw_main);
  ui_msg("Online as %.40s", g_name);

  for (;;) {
    unsigned p = ui_poll();
    unsigned long long now = mono_ms();
    int fd;
    char ip[16];

    kdc_net_drain_events();
    refresh_wifi(now);

    links_normalize();
    ui_lock();
    build_rows(now);
    ui_unlock();
    if (p & PSP_CTRL_UP)   g_sel = (g_sel + g_nrows - 1) % g_nrows;
    if (p & PSP_CTRL_DOWN) g_sel = (g_sel + 1) % g_nrows;
    if (g_sel < g_top) g_top = g_sel;
    if (g_sel >= g_top + LIST_ROWS) g_top = g_sel - LIST_ROWS + 1;
    if ((p & PSP_CTRL_CROSS) && now >= g_mi_ok_ms) {
      mrow r = g_rows[g_sel];
      switch (r.kind) {
        case R_LINK:
          device_menu(&g_links[r.idx]);
          g_wifi_t = 0;
          continue;
        case R_FOUND:
          g_cand[r.idx].fresh = 0;
          try_connect_out(&g_cand[r.idx].peer, g_cand[r.idx].ip);
          next_try = mono_ms() + RETRY_MS;
          break;
        case R_ANNOUNCE: {
          int sent = kdc_node_announce();
          kdc_node_stats st;
          kdc_node_get_stats(&st);
          if (sent > 0) ui_msg("Announced to the network (%d target%s)", sent, sent == 1 ? "" : "s");
          else ui_msg("Announce failed (send error %d)", st.last_send_rc);
          next_announce = now + ANNOUNCE_MS;
          break;
        }
        default: {
          menu_ctx mc;
          int act;
          links_normalize();
          mc.link = g_cur;
          mc.name = g_name;
          mc.id = g_id;
          mc.ip = g_ip;
          mc.tcp_port = kdc_node_tcp_port();
          act = menu_settings(&mc);
          ui_poll();
          next_announce = 0;
          g_wifi_t = 0;
          if (act & MENU_REJOIN) rejoin("Changing Wi-Fi connection");
          continue;
        }
      }
    }

    if (kdc_wifi_watch(now)) {
      recover_wifi();
      next_announce = 0;
      g_wifi_t = 0;
      continue;
    }

    {
      kdc_peer_info peer;
      int i, n, ci, nup = links_up();

      for (i = 0; i < MAX_LINKS; ++i) {
        kdc_link *l = &g_links[i];
        cJSON *pkt = NULL;
        int r;
        if (!l->up) continue;
        r = kdc_link_poll_wait(l, &pkt, nup > 1 ? 5 : 30);
        if (r < 0) {
          drop_link(l, "Device disconnected");
        } else if (r > 0) {
          kdc_share_handle(l, pkt);
          cJSON_Delete(pkt);
          service_pending(l);
          g_wifi_t = 0;
          ui_redraw();
        }
      }
      links_normalize();
      for (i = 0; i < MAX_LINKS; ++i) {
        int pr = g_links[i].up ? g_links[i].pair : KDC_PAIR_NONE;
        if (pr == KDC_PAIR_PEER_ASKED && g_prev_pair[i] != KDC_PAIR_PEER_ASKED)
          ui_msg("%.40s wants to pair: open it in the list", g_links[i].peer.name);
        g_prev_pair[i] = pr;
      }

      /* Discovery keeps running while linked, so more devices can join. */
      if (link_free_slot()) {
        /* Announce only while nothing is linked: a device that hears an
         * announcement opens a new connection even when one is already up,
         * and each new connection starts pairing over from nothing. */
        if (nup == 0 && now >= next_announce) {
          kdc_node_announce();
          next_announce = now + ANNOUNCE_MS;
        }
        for (n = 0; n < 8 && kdc_node_poll_udp(&peer, ip); ++n) cand_note(&peer, ip, now);
        if (now >= next_try && (ci = cand_pick()) >= 0) {
          try_connect_out(&g_cand[ci].peer, g_cand[ci].ip);
          next_try = mono_ms() + RETRY_MS;
        }
      }
      if (kdc_node_poll_accept(&fd, ip)) {
        handle_incoming(fd, ip);
        next_try = mono_ms() + RETRY_MS;
      }
    }

    /* One frame per pass: this also paces the loop to the display, and keeps
     * the Wi-Fi signal and link state on screen live. */
    ui_redraw();
  }
  return 0;
}
