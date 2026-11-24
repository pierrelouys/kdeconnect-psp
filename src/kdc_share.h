/* KDE Connect "share" plugin: send and receive files (and shared text). */
#ifndef KDC_SHARE_H
#define KDC_SHARE_H

#include "kdc_link.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Handles kdeconnect.share.request / .update packets from a paired peer.
 * Blocks while a payload is transferred. */
void kdc_share_handle(kdc_link *l, cJSON *pkt);

/* Packets that arrived on the control link during a transfer (for example the
 * next file of a multi-file share). Returns one at a time; caller deletes it
 * after passing it to kdc_share_handle(). NULL when none. */
cJSON *kdc_share_pop_pending(void);

/* Offers a file to the peer and streams it once the peer connects.
 * Returns 0 on success. */
int kdc_share_send_file(kdc_link *l, const char *path);

#ifdef __cplusplus
}
#endif
#endif
