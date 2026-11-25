#include "menu.h"

#include "kdc_net.h"
#include "kdc_store.h"
#include "kdc_storage.h"
#include "kdc_log.h"
#include "ui.h"

#include <pspkernel.h>
#include <pspctrl.h>

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

enum { A_SAVEDIR, A_SORT, A_CONFIRM, A_OVERWRITE, A_WIFI, A_LOG, A_UNPAIR, A_INFO, A_BACK };
#define MAX_ITEMS 9

/* Menu state shared with the screen callback. */
static int  g_act[MAX_ITEMS];
static char g_lbl[MAX_ITEMS][36];
static char g_val[MAX_ITEMS][200];
static char g_desc[MAX_ITEMS][120];
static int  g_n = 0, g_sel = 0;

#define VAL_X 214

static void wifi_profile_name(char *out, size_t n)
{
  int ids[KDC_MAX_PROFILES], i, cnt, want = kdc_setting_int("profile", 0);
  char names[KDC_MAX_PROFILES][48];
  cnt = kdc_net_list_profiles(ids, names);
  snprintf(out, n, "ask at start");
  for (i = 0; i < cnt; ++i)
    if (ids[i] == want) { snprintf(out, n, "%s", names[i]); return; }
}

static void add(int act, const char *label, const char *value, const char *desc)
{
  if (g_n >= MAX_ITEMS) return;
  g_act[g_n] = act;
  snprintf(g_lbl[g_n], sizeof(g_lbl[0]), "%s", label);
  snprintf(g_val[g_n], sizeof(g_val[0]), "%s", value);
  snprintf(g_desc[g_n], sizeof(g_desc[0]), "%s", desc);
  g_n++;
}

static void build(const menu_ctx *ctx)
{
  char v[200], d[120], pic[120], vid[120], wifi[48];
  int paired = ctx->link && ctx->link->up && ctx->link->pair == KDC_PAIRED;

  g_n = 0;
  add(A_SAVEDIR, "Save received files in", kdc_save_dir(),
      "Folder for files sent by other devices.");

  kdc_storage_path(KDC_KIND_PICTURE, pic, sizeof(pic));
  kdc_storage_path(KDC_KIND_VIDEO, vid, sizeof(vid));
  if (kdc_storage_sort_enabled())
    snprintf(d, sizeof(d), "Pictures go to %s, videos to %s", pic, vid);
  else
    snprintf(d, sizeof(d), "Everything goes to the save folder.");
  add(A_SORT, "Sort pictures and videos",
      kdc_storage_sort_enabled() ? "On (where the PSP shows them)" : "Off",
      d);

  add(A_CONFIRM, "Incoming files",
      kdc_setting_int("confirm", 0) ? "Ask me each time" : "Save automatically",
      "Save files your device sends right away, or ask first.");
  add(A_OVERWRITE, "If the file exists",
      kdc_setting_int("overwrite", 0) ? "Replace the old file" : "Keep both (rename new one)",
      "What to do when a file with that name already exists.");

  wifi_profile_name(wifi, sizeof(wifi));
  add(A_WIFI, "Wi-Fi connection", wifi,
      "Saved Wi-Fi connection to use. Choosing another reconnects now.");

  add(A_LOG, "Log file", kdc_log_setting() ? "On" : "Off",
      "Write kdeconnect-psp.log next to the app.");

  if (paired) {
    snprintf(v, sizeof(v), "%.40s", ctx->link->peer.name);
    add(A_UNPAIR, "Unpair from", v, "Asks for confirmation. Files cannot be sent until paired again.");
  }
  add(A_INFO, "Device info", "", "Name, id, address and storage of this PSP.");
  add(A_BACK, "Back", "", "Return to the main screen.");
}

static void menu_screen(void)
{
  int i;
  ui_header("Settings", NULL);
  for (i = 0; i < g_n; ++i) {
    int base = 58 + i * 20;
    int sel = (i == g_sel);
    if (sel) ui_fill(8, base - 15, UI_W - 16, 20, UI_COL_SEL);
    ui_text(20, base, VAL_X - 28, UI_COL_TEXT, sel, "%s", g_lbl[i]);
    if (g_val[i][0]) {
      if (g_act[i] == A_SAVEDIR)
        ui_text_tail(VAL_X, base, UI_W - VAL_X - 14, sel ? UI_COL_ACCENT : UI_COL_DIM, 0, "%s", g_val[i]);
      else
        ui_text(VAL_X, base, UI_W - VAL_X - 14, sel ? UI_COL_ACCENT : UI_COL_DIM, 0, "%s", g_val[i]);
    } else if (g_act[i] != A_BACK) {
      ui_text(VAL_X, base, 0, sel ? UI_COL_ACCENT : UI_COL_DIM, 0, ">");
    }
  }
  ui_text(16, 241, UI_W - 32, UI_COL_DIM, 0, "%s", g_desc[g_sel]);
  {
    int a = g_act[g_sel];
    if (a == A_SORT || a == A_CONFIRM || a == A_OVERWRITE || a == A_LOG)
      ui_footer("UP/DOWN select    X or LEFT/RIGHT change    O back");
    else if (a == A_BACK)
      ui_footer("UP/DOWN select    X back    O back");
    else
      ui_footer("UP/DOWN select    X open    O back");
  }
}

static void show_device_info(const menu_ctx *ctx)
{
  char text[520];
  snprintf(text, sizeof(text),
           "Name: %s\nDevice id: %s\nAddress: %s   port %d\nStorage: %s\nSave folder: %s",
           ctx->name, ctx->id, ctx->ip, ctx->tcp_port, kdc_storage_root(), kdc_save_dir());
  ui_wait_button("Device info", text, "O back", PSP_CTRL_CIRCLE | PSP_CTRL_CROSS | PSP_CTRL_TRIANGLE);
}

/* Returns MENU_* flags when the menu must close, 0 to stay. */
static int run_action(const menu_ctx *ctx, int act)
{
  switch (act) {
    case A_SAVEDIR: {
      char p[200];
      snprintf(p, sizeof(p), "%s", kdc_save_dir());
      if (ui_pick_folder(p, sizeof(p))) {
        if (kdc_save_dir_set(p) == 0) kdc_log("settings: save folder = %s", kdc_save_dir());
        else kdc_log("settings: could not set save folder %s", p);
      }
      return 0;
    }
    case A_SORT:
      kdc_setting_set_int("sortmedia", !kdc_storage_sort_enabled());
      return 0;
    case A_LOG:
      kdc_log_set(!kdc_log_setting());
      return 0;
    case A_CONFIRM:
      kdc_setting_set_int("confirm", !kdc_setting_int("confirm", 0));
      return 0;
    case A_OVERWRITE:
      kdc_setting_set_int("overwrite", !kdc_setting_int("overwrite", 0));
      return 0;
    case A_WIFI: {
      int ids[KDC_MAX_PROFILES], cnt, pick;
      char names[KDC_MAX_PROFILES][48];
      cnt = kdc_net_list_profiles(ids, names);
      if (cnt > 0) {
        pick = ui_pick_list("Wi-Fi connection", &names[0][0], 48, cnt);
        if (pick >= 0) {
          kdc_setting_set_int("profile", ids[pick]);
          if (ids[pick] != kdc_net_profile()) return MENU_REJOIN;
        }
      }
      return 0;
    }
    case A_UNPAIR: {
      char text[200];
      unsigned b;
      snprintf(text, sizeof(text),
               "Unpair from %.40s?\n\nIt has to be paired again before files can be sent.",
               ctx->link->peer.name);
      b = ui_wait_button("Unpair", text, "X unpair    O keep paired",
                         PSP_CTRL_CROSS | PSP_CTRL_CIRCLE);
      if (b & PSP_CTRL_CROSS) {
        kdc_link_unpair(ctx->link);
        return MENU_UNPAIRED;
      }
      return 0;
    }
    case A_INFO:
      show_device_info(ctx);
      return 0;
  }
  return 0;
}

int menu_settings(const menu_ctx *ctx)
{
  int dirty = 1, result = 0;

  g_sel = 0;
  ui_poll();
  for (;;) {
    unsigned p = ui_poll();
    int act;

    if (dirty) { ui_lock(); build(ctx); if (g_sel >= g_n) g_sel = g_n - 1; ui_unlock(); dirty = 0; }
    act = g_act[g_sel];

    if (p & PSP_CTRL_UP) g_sel = (g_sel + g_n - 1) % g_n;
    if (p & PSP_CTRL_DOWN) g_sel = (g_sel + 1) % g_n;
    if (p & (PSP_CTRL_TRIANGLE | PSP_CTRL_CIRCLE | PSP_CTRL_SELECT)) return result;

    if (p & (PSP_CTRL_CROSS | PSP_CTRL_LEFT | PSP_CTRL_RIGHT)) {
      int toggle = (act == A_SORT || act == A_CONFIRM || act == A_OVERWRITE || act == A_LOG);
      if (act == A_BACK) {
        if (p & PSP_CTRL_CROSS) return result;
      } else if ((p & PSP_CTRL_CROSS) || toggle) {
        int r = run_action(ctx, act);
        result |= r;
        ui_poll();
        if (r) return result;
        dirty = 1;
      }
    }
    ui_draw(menu_screen);
  }
}
