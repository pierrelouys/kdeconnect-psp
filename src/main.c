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
#include "ui.h"
#include "kdc_log.h"

PSP_MODULE_INFO("kdeconnect-psp", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER);
/* Leave plenty of user memory for the system net modules, which are loaded
 * outside our heap. */
PSP_HEAP_SIZE_KB(-6144);
PSP_MAIN_THREAD_STACK_SIZE_KB(512);

#define ANNOUNCE_MS      4000
#define RETRY_MS         3000
#define WIFI_CHECK_MS    2000
#define WIFI_LOST_CHECKS 3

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

#define LOG_ROWS 6

static void draw_main(void)
{
  const kdc_link *l = g_cur;
  const char *hint = "";
  int i, n, first;

  ui_header("KDE Connect", g_ip);

  /* This device. */
  ui_fill(12, 42, UI_W - 24, 40, UI_COL_PANEL);
  ui_text(24, 61, UI_W - 48, UI_COL_TEXT, 1, "%s", g_name);
  ui_text(24, 77, UI_W - 48, UI_COL_DIM, 0, "id %.8s...", g_id);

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
    hint = "START announce now    SELECT settings";
  } else {
    unsigned col = UI_COL_DIM;
    const char *state = "Not paired";
    ui_fill(24, 102, 8, 8, UI_COL_GOOD);
    ui_text(40, 110, UI_W - 64, UI_COL_TEXT, 1, "%s  (%s)", l->peer.name, l->ip);
    switch (l->pair) {
      case KDC_PAIRED:
        col = UI_COL_GOOD; state = "Paired";
        hint = "TRIANGLE send file    SELECT settings";
        break;
      case KDC_PAIR_WE_ASKED:
        col = UI_COL_WARN; state = "Waiting for the device to accept pairing...";
        break;
      case KDC_PAIR_PEER_ASKED:
        col = UI_COL_WARN; state = "Pairing requested";
        hint = "X accept    O reject";
        break;
      default:
        hint = "SQUARE pair with this device    SELECT settings";
        break;
    }
    ui_text(40, 129, UI_W - 64, col, 0, "%s", state);
  }

  /* Recent messages. */
  n = ui_msg_count();
  first = n > LOG_ROWS ? n - LOG_ROWS : 0;
  for (i = first; i < n; ++i)
    ui_text(16, 160 + (i - first) * 16, UI_W - 32,
            i == n - 1 ? UI_COL_TEXT : UI_COL_DIM, 0, "%s", ui_msg_line(i));

  ui_footer(hint);
}

/* ---- Wi-Fi ----------------------------------------------------------------------- */

static int connect_tick(int state)
{
  const char *what = state == 1 ? "searching for the network" :
                     state == 2 ? "joining the network" :
                     state == 3 ? "getting an IP address" :
                     state == 5 ? "authenticating" :
                     state == 6 ? "exchanging keys" : "connecting";
  char buf[96];
  snprintf(buf, sizeof(buf), "Wi-Fi: %s   (TRIANGLE cancels)", what);
  ui_busy(buf);
  return (ui_poll() & PSP_CTRL_TRIANGLE) != 0;
}

static int g_force_pick = 0;   /* ignore the saved Wi-Fi profile once */

static int choose_profile(void)
{
  int force = g_force_pick;
  g_force_pick = 0;
  int ids[KDC_MAX_PROFILES];
  char names[KDC_MAX_PROFILES][48];
  int n = kdc_net_list_profiles(ids, names);
  char saved[16];
  int i, pick;

  ui_poll();

  if (n == 0)
    fatal("No Wi-Fi connection is saved.\nCreate one in Settings > Network Settings > Infrastructure Mode.");

  if (!force && kdc_settings_get("profile", saved, sizeof(saved)) == 0 &&
      !(ui_held() & PSP_CTRL_LTRIGGER)) {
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

/* Connects to a saved profile exactly as the known-good nhpsp app does. If
 * that fails the PSP's own network dialog can be used instead. Returns once an
 * IP address is held. */
static void connect_wifi(int force)
{
  char mask[16];
  char text[220];

  for (;;) {
    int profile, rc;
    unsigned b;

    if (!force && kdc_net_is_up() && kdc_net_local(g_ip, mask) == 0) return;

    g_force_pick = force;
    force = 0;
    profile = choose_profile();
    ui_busy("Wi-Fi: connecting   (TRIANGLE cancels)");
    rc = kdc_net_connect(profile, connect_tick);
    if (rc == 0 && kdc_net_local(g_ip, mask) == 0) return;

    snprintf(text, sizeof(text),
             "Wi-Fi connection %s (code %d, state %d).\n\n"
             "X: try again (hold L to pick another connection)\n"
             "SQUARE: connect with the PSP's own network dialog",
             rc == -2 ? "cancelled" : "failed", rc, kdc_net_state());
    b = ui_wait_button("Wi-Fi", text, "X try again    SQUARE PSP network dialog",
                       PSP_CTRL_CROSS | PSP_CTRL_SQUARE);
    if (b & PSP_CTRL_SQUARE) ui_net_dialog();
  }
}

static int start_node(void)
{
  char mask[16] = "255.255.255.0";
  kdc_net_local(g_ip, mask);
  kdc_log("local ip %s mask %s", g_ip, mask);
  return kdc_node_start(g_id, g_name, g_ip, mask);
}

static void rejoin(const char *why, int force_pick)
{
  ui_msg("%s", why);
  if (g_cur->up) kdc_link_close(g_cur);
  kdc_node_stop();
  connect_wifi(force_pick);
  if (start_node() != 0)
    fatal("Could not open the KDE Connect port (%d-%d).", KDC_PORT_FIRST, KDC_PORT_LAST);
  ui_set_screen(draw_main);
  ui_msg("Back online at %s", g_ip);
}

static void wifi_lost(void)
{
  rejoin("Wi-Fi connection lost", 0);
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

/* ---- settings --------------------------------------------------------------------------- */

static void show_text(const char *title, const char *text)
{
  ui_wait_button(title, text, "O back", PSP_CTRL_CIRCLE | PSP_CTRL_CROSS | PSP_CTRL_TRIANGLE);
}

static void show_save_locations(void)
{
  char pic[200], vid[200], oth[200], text[700];
  kdc_storage_path(KDC_KIND_PICTURE, pic, sizeof(pic));
  kdc_storage_path(KDC_KIND_VIDEO, vid, sizeof(vid));
  kdc_storage_path(KDC_KIND_OTHER, oth, sizeof(oth));
  snprintf(text, sizeof(text),
           "Everything sent to this PSP is saved.\n\n"
           "Pictures (jpg, png, gif, bmp, tif):\n%s\n\n"
           "Videos (mp4):\n%s\n\n"
           "All other files:\n%s",
           pic, vid, oth);
  show_text("Where files are saved", text);
}

static void show_device_info(void)
{
  char text[400];
  snprintf(text, sizeof(text),
           "Name: %s\nDevice id: %s\nAddress: %s   port %d\nStorage: %s",
           g_name, g_id, g_ip, kdc_node_tcp_port(), kdc_storage_root());
  show_text("Device info", text);
}

/* Returns 1 when the main screen should refresh because the link changed. */
static int open_settings(void)
{
  for (;;) {
    char items[4][56];
    int act[4];
    int n = 0, pick;
    int paired = g_cur->up && g_cur->pair == KDC_PAIRED;

    if (paired) {
      snprintf(items[n], sizeof(items[n]), "Unpair from %.30s", g_cur->peer.name);
      act[n++] = 0;
    }
    snprintf(items[n], sizeof(items[n]), "Where files are saved");   act[n++] = 1;
    snprintf(items[n], sizeof(items[n]), "Choose Wi-Fi connection"); act[n++] = 2;
    snprintf(items[n], sizeof(items[n]), "Device info");             act[n++] = 3;

    pick = ui_pick_list("Settings", &items[0][0], sizeof(items[0]), n);
    if (pick < 0) return 0;

    switch (act[pick]) {
      case 0: {
        char text[200];
        unsigned b;
        snprintf(text, sizeof(text),
                 "Unpair from %.40s?\n\nIt has to be paired again before files can be sent.",
                 g_cur->peer.name);
        b = ui_wait_button("Unpair", text, "X unpair    O keep paired",
                           PSP_CTRL_CROSS | PSP_CTRL_CIRCLE);
        if (b & PSP_CTRL_CROSS) {
          kdc_link_unpair(g_cur);
          return 1;
        }
        break;
      }
      case 1: show_save_locations(); break;
      case 2: rejoin("Changing Wi-Fi connection", 1); return 1;
      case 3: show_device_info(); break;
    }
  }
}

static void handle_buttons(unsigned p)
{
  kdc_link *l = g_cur;
  if (!l->up) return;

  if (l->pair == KDC_PAIR_PEER_ASKED) {
    if (p & PSP_CTRL_CROSS) { kdc_link_pair_answer(l, 1); ui_redraw(); }
    else if (p & PSP_CTRL_CIRCLE) { kdc_link_pair_answer(l, 0); ui_redraw(); }
    return;
  }
  /* Unpairing lives in the settings menu (SELECT), not on a single button. */
  if ((p & PSP_CTRL_SQUARE) && l->pair == KDC_PAIR_NONE) {
    kdc_link_pair_request(l);
    ui_redraw();
  }
  if ((p & PSP_CTRL_TRIANGLE) && l->pair == KDC_PAIRED) {
    char path[256];
    if (ui_pick_file(path, sizeof(path))) {
      kdc_share_send_file(l, path);
      /* Sending can take a while: re-check the link afterwards. */
    }
    ui_poll();
    ui_redraw();
  }
}

/* ---- main --------------------------------------------------------------------------------- */

int main(void)
{
  unsigned long long next_announce = 0, next_try = 0, next_wifi_check = 0;
  int wifi_bad = 0, had_identity;
  char nick[64] = "";
  int rc;

  setup_exit_callback();
  kdc_store_init();
  kdc_log_init();
  kdc_storage_init();
  ui_init();

  ui_msg("Starting...");

  /* Wi-Fi first, before anything touches the kernel helper or KIRK. */
  ui_msg("Starting the network...");
  rc = kdc_net_init();
  if (rc < 0)
    fatal("Network start failed at %s.", kdc_net_fail_step());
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
  ui_busy_ex(kdc_tls_identity_exists() ? "Loading the device identity"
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

  if (sceUtilityGetSystemParamString(PSP_SYSTEMPARAM_ID_STRING_NICKNAME, nick, sizeof(nick)) < 0 ||
      nick[0] == 0)
    strcpy(nick, "PSP");
  if (kdc_settings_get("name", g_name, sizeof(g_name)) != 0) {
    strncpy(g_name, nick, sizeof(g_name) - 1);
    g_name[sizeof(g_name) - 1] = 0;
  }
  g_name[32] = 0;

  /* The link may have dropped during key generation. */
  if (!kdc_net_is_up()) connect_wifi(0);

  if (start_node() != 0)
    fatal("Could not open the KDE Connect port (%d-%d).", KDC_PORT_FIRST, KDC_PORT_LAST);

  kdc_link_init(&g_links[0]);
  kdc_link_init(&g_links[1]);

  kdc_log("listening on tcp %d", kdc_node_tcp_port());
  ui_set_screen(draw_main);
  ui_msg("Online as %.40s", g_name);

  for (;;) {
    unsigned p = ui_poll();
    unsigned long long now = mono_ms();
    int fd;
    char ip[16];

    if (now >= next_wifi_check) {
      next_wifi_check = now + WIFI_CHECK_MS;
      if (kdc_net_is_up()) {
        wifi_bad = 0;
      } else if (++wifi_bad >= WIFI_LOST_CHECKS) {
        wifi_bad = 0;
        wifi_lost();
        next_announce = 0;
        continue;
      }
    }

    if (p & PSP_CTRL_SELECT) {
      open_settings();
      ui_poll();
      next_announce = 0;
      next_wifi_check = 0;
      ui_redraw();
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
        ui_redraw();
      }
      if (g_cur->up && kdc_node_poll_accept(&fd, ip)) handle_incoming(fd, ip);
      if (g_cur->up) handle_buttons(p);
    } else {
      kdc_peer_info peer;
      if (p & PSP_CTRL_START) {
        int sent = kdc_node_announce();
        kdc_node_stats st;
        kdc_node_get_stats(&st);
        if (sent > 0) ui_msg("Announced to the network (%d target%s)", sent, sent == 1 ? "" : "s");
        else ui_msg("Announce failed (send error %d)", st.last_send_rc);
        next_announce = now + ANNOUNCE_MS;
      } else if (now >= next_announce) {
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

    /* One frame per pass: this also paces the loop to the display. */
    ui_redraw();
  }
  return 0;
}
