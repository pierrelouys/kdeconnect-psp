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

static kdc_link g_links[2];
static kdc_link *g_cur = &g_links[0];
static kdc_link *g_spare = &g_links[1];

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

/* Main menu: the entries depend on the link state. */
enum { MI_SEND, MI_PAIR, MI_ACCEPT, MI_REJECT, MI_ANNOUNCE, MI_SETTINGS };
#define MI_MAX 4
#define MI_SETTLE_MS 500     /* ignore X right after the entries change */

static int g_mi[MI_MAX];
static int g_mn = 0, g_msel = 0;
static unsigned long long g_mi_ok_ms = 0;

static const char *mi_label(int id, const kdc_link *l)
{
  static char buf[96];
  switch (id) {
    case MI_SEND:     return "Send a file";
    case MI_PAIR:     snprintf(buf, sizeof(buf), "Pair with %.50s", l->peer.name); return buf;
    case MI_ACCEPT:   return "Accept pairing";
    case MI_REJECT:   return "Reject pairing";
    case MI_ANNOUNCE: return "Announce now";
    case MI_SETTINGS: return "Settings";
  }
  return "";
}

/* Rebuilds the entries; keeps the selection on the same entry when it is
 * still there, otherwise it goes to the first one. Whenever the entries
 * change (for example a pairing request comes in) X is ignored for a moment,
 * so a press meant for the old entries cannot choose a new one. */
static void build_main_menu(unsigned long long now)
{
  const kdc_link *l = g_cur;
  int old[MI_MAX], old_n = g_mn, old_sel = g_mi[g_msel < MI_MAX ? g_msel : 0], i, same;

  memcpy(old, g_mi, sizeof(old));
  g_mn = 0;
  if (l->up) {
    if (l->pair == KDC_PAIRED) g_mi[g_mn++] = MI_SEND;
    else if (l->pair == KDC_PAIR_NONE) g_mi[g_mn++] = MI_PAIR;
    else if (l->pair == KDC_PAIR_PEER_ASKED) { g_mi[g_mn++] = MI_ACCEPT; g_mi[g_mn++] = MI_REJECT; }
  } else {
    g_mi[g_mn++] = MI_ANNOUNCE;
  }
  g_mi[g_mn++] = MI_SETTINGS;

  same = (old_n == g_mn);
  for (i = 0; same && i < g_mn; ++i) if (old[i] != g_mi[i]) same = 0;
  if (!same) {
    g_msel = 0;
    for (i = 0; i < g_mn; ++i) if (g_mi[i] == old_sel && old_n > 0) g_msel = i;
    if (old_n > 0 && g_mi[g_msel] != old_sel) g_msel = 0;
    g_mi_ok_ms = now + MI_SETTLE_MS;
  }
  if (g_msel >= g_mn) g_msel = 0;
}

static void refresh_wifi(unsigned long long now)
{
  if (now - g_wifi_t < WIFI_INFO_MS && g_wifi_t) return;
  g_wifi_t = now;
  kdc_net_wifi_info(&g_wifi);
}

static void draw_main(void)
{
  const kdc_link *l = g_cur;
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

  /* Link status. */
  ui_fill(12, 90, UI_W - 24, 48, UI_COL_PANEL);
  if (!l->up) {
    ui_fill(24, 102, 8, 8, UI_COL_WARN);
    ui_text(40, 110, UI_W - 64, UI_COL_TEXT, 1, "Searching for devices");
    {
      kdc_node_stats st;
      kdc_node_get_stats(&st);
      if (!st.udp_open)
        ui_text(40, 129, UI_W - 64, UI_COL_BAD, 0,
                "Discovery port is busy: devices can only connect to us.");
      else
        ui_text(40, 129, UI_W - 64, UI_COL_DIM, 0,
                "Announced %u times, heard %u from other devices",
                st.announces, st.heard_other);
    }
  } else {
    unsigned col = UI_COL_DIM;
    const char *state = "Not paired";
    ui_fill(24, 102, 8, 8, UI_COL_GOOD);
    ui_text(40, 110, UI_W - 64, UI_COL_TEXT, 1, "%s  (%s)", l->peer.name, l->ip);
    switch (l->pair) {
      case KDC_PAIRED:
        col = UI_COL_GOOD; state = "Paired: ready to send and receive files";
        break;
      case KDC_PAIR_WE_ASKED:
        col = UI_COL_WARN; state = "Waiting for the device to accept pairing...";
        break;
      case KDC_PAIR_PEER_ASKED:
        col = UI_COL_WARN; state = "Pairing requested";
        break;
      default:
        break;
    }
    ui_text(40, 129, UI_W - 64, col, 0, "%s", state);
  }

  /* Menu. */
  for (i = 0; i < g_mn; ++i) {
    int base = 162 + i * 22;
    int sel = (i == g_msel);
    if (sel) ui_fill(8, base - 15, UI_W - 16, 21, UI_COL_SEL);
    ui_text(20, base, UI_W - 40, sel ? UI_COL_ACCENT : UI_COL_TEXT, sel, "%s", mi_label(g_mi[i], l));
  }

  /* Recent messages. */
  n = ui_msg_count();
  first = n > LOG_ROWS ? n - LOG_ROWS : 0;
  for (i = first; i < n; ++i)
    ui_text(16, 226 + (i - first) * 16, UI_W - 32,
            i == n - 1 ? UI_COL_TEXT : UI_COL_DIM, 0, "%s", ui_msg_line(i));

  ui_footer("UP/DOWN select    X choose");
}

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
  kdc_link_close(g_cur);
  kdc_link_close(g_spare);
  kdc_node_stop();
  connect_wifi(1);
  if (start_node() != 0)
    fatal("Could not open the KDE Connect port (%d-%d).", KDC_PORT_FIRST, KDC_PORT_LAST);
  ui_set_screen(draw_main);
  ui_msg("Back online at %s", g_ip);
}

/* ---- link events ----------------------------------------------------------------------- */

static void drop_link(const char *why)
{
  if (why) ui_msg("%s", why);
  kdc_link_close(g_cur);
  ui_redraw();
}

static void try_connect_out(const kdc_peer_info *peer, const char *ip)
{
  kdc_log("UDP identity from %s (%s v%d tcp %d)", ip, peer->id, peer->version, peer->tcp_port);
  ui_msg("Connecting to %.40s...", peer->name);
  if (kdc_link_connect_out(g_cur, peer, ip) == 0)
    ui_msg("Linked with %.40s", peer->name);
  ui_redraw();
}

static void handle_incoming(int fd, const char *ip)
{
  /* Only a second connection from the device we are already linked with
   * replaces the current link; anything else is turned away. */
  int rc = kdc_link_accept_in(g_spare, fd, ip);
  kdc_log("incoming TCP from %s: accept_in = %d", ip, rc);
  if (rc != 0) return;
  if (g_cur->up && strcmp(g_cur->peer.id, g_spare->peer.id) != 0) {
    kdc_link_close(g_spare);
    return;
  }
  if (g_cur->up) kdc_link_close(g_cur);
  {
    kdc_link *t = g_cur;
    g_cur = g_spare;
    g_spare = t;
  }
  ui_msg("Linked with %.40s", g_cur->peer.name);
  ui_redraw();
}

/* Wi-Fi dropped (or went silent): run the recovery ladder, then bring the
 * KDE Connect sockets back up on whatever address we have now. */
static void recover_wifi(void)
{
  int rc;

  kdc_log("Wi-Fi drop detected: closing link and sockets");
  kdc_link_close(g_cur);
  kdc_link_close(g_spare);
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

  kdc_link_init(&g_links[0]);
  kdc_link_init(&g_links[1]);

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

    build_main_menu(now);
    if (p & PSP_CTRL_UP)   g_msel = (g_msel + g_mn - 1) % g_mn;
    if (p & PSP_CTRL_DOWN) g_msel = (g_msel + 1) % g_mn;
    if ((p & PSP_CTRL_CROSS) && now >= g_mi_ok_ms) {
      kdc_link *l = g_cur;
      switch (g_mi[g_msel]) {
        case MI_SETTINGS: {
          menu_ctx mc;
          int act;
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
        case MI_ANNOUNCE: {
          int sent = kdc_node_announce();
          kdc_node_stats st;
          kdc_node_get_stats(&st);
          if (sent > 0) ui_msg("Announced to the network (%d target%s)", sent, sent == 1 ? "" : "s");
          else ui_msg("Announce failed (send error %d)", st.last_send_rc);
          next_announce = now + ANNOUNCE_MS;
          break;
        }
        case MI_PAIR:
          kdc_link_pair_request(l);
          break;
        case MI_ACCEPT:
          kdc_link_pair_answer(l, 1);
          break;
        case MI_REJECT:
          kdc_link_pair_answer(l, 0);
          break;
        case MI_SEND: {
          char path[256];
          if (ui_pick_file(path, sizeof(path))) kdc_share_send_file(l, path);
          ui_poll();
          break;
        }
      }
    }

    if (kdc_wifi_watch(now)) {
      recover_wifi();
      next_announce = 0;
      g_wifi_t = 0;
      continue;
    }

    if (g_cur->up) {
      cJSON *pkt = NULL;
      int r = kdc_link_poll(g_cur, &pkt);
      if (r < 0) {
        drop_link("Device disconnected");
      } else if (r > 0) {
        kdc_share_handle(g_cur, pkt);
        cJSON_Delete(pkt);
        for (;;) {
          cJSON *q = g_cur->up ? kdc_share_pop_pending() : NULL;
          if (!q) break;
          kdc_share_handle(g_cur, q);
          cJSON_Delete(q);
        }
        g_wifi_t = 0;
        ui_redraw();
      }
      if (g_cur->up && kdc_node_poll_accept(&fd, ip)) handle_incoming(fd, ip);
    } else {
      kdc_peer_info peer;
      if (now >= next_announce) {
        kdc_node_announce();
        next_announce = now + ANNOUNCE_MS;
      }
      if (kdc_node_poll_accept(&fd, ip)) {
        handle_incoming(fd, ip);
        next_try = mono_ms() + RETRY_MS;
      } else if (kdc_node_poll_udp(&peer, ip) && now >= next_try) {
        try_connect_out(&peer, ip);
        next_try = mono_ms() + RETRY_MS;
      }
    }

    /* One frame per pass: this also paces the loop to the display, and keeps
     * the Wi-Fi signal and link state on screen live. */
    ui_redraw();
  }
  return 0;
}
