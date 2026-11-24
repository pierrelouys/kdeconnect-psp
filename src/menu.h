/* Settings menu (the "Settings" entry of the main menu). */
#ifndef KDC_MENU_H
#define KDC_MENU_H

#include "kdc_link.h"

typedef struct {
  kdc_link *link;          /* current link (may be down) */
  const char *name;        /* this device's name */
  const char *id;          /* this device's id */
  const char *ip;          /* this device's address */
  int tcp_port;
} menu_ctx;

/* Return flags. */
enum {
  MENU_UNPAIRED = 1,       /* the device was unpaired */
  MENU_REJOIN   = 2        /* another Wi-Fi connection was chosen: reconnect now */
};

#ifdef __cplusplus
extern "C" {
#endif

/* Blocks until the user leaves the menu (or an action needs the caller to
 * act). All settings are saved immediately. Returns MENU_* flags. */
int menu_settings(const menu_ctx *ctx);

#ifdef __cplusplus
}
#endif
#endif
