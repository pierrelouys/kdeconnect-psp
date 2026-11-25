/* Transfer screen: shows every phase of a send or receive, live Wi-Fi signal,
 * pairing state and elapsed time, and ends the transfer immediately on any
 * button press, on unpairing, or when the link or Wi-Fi drops. */
#ifndef KDC_XFER_H
#define KDC_XFER_H

#include <stddef.h>
#include <cjson/cJSON.h>
#include "kdc_link.h"

#define XF_MAX_PHASES 10

enum { XP_PENDING = 0, XP_ACTIVE, XP_DONE, XP_FAILED, XP_SKIPPED };
enum { XF_RUN = 0, XF_CANCELLED, XF_UNPAIRED, XF_LINK_LOST, XF_WIFI_LOST };

typedef struct kdc_xfer {
  kdc_link *link;
  int sending;
  char name[112];
  char where[200];            /* where the file is saved / read from */
  char note[100];             /* extra line under the location */
  unsigned long long size, done;
  unsigned long long t0, last_draw_end, data_t0, last_draw, last_link, last_wifi;
  unsigned long long spd_t, spd_bytes;
  unsigned spd_kbs;
  const char *phase_name[XF_MAX_PHASES];
  char phase_info[XF_MAX_PHASES][48];
  int phase_state[XF_MAX_PHASES];
  int nphase;
  int reason;                 /* XF_* once the transfer must stop */
  char status[100];           /* live detail line */
  char result[100];
  int finished, ok;
  int prompting, answer;      /* yes/no question in progress: X = 1, O = 0 */
  int wifi_pct;               /* cached signal strength, -1 unknown */
  int wifi_channel;           /* -1 unknown */
  char wifi_ssid[33];
  void (*saved_screen)(void);  /* main screen, restored at the end */
  void (*on_packet)(cJSON *pkt);   /* control-link packets seen meanwhile */
  /* Diagnostics, microseconds; kdc_share.c logs and clears them each second. */
  struct {
    unsigned long long last_exit_us;      /* when xfer_service() last returned */
    unsigned calls, svc_max_us, gap_max_us, draws, draw_max_us;
    unsigned long long svc_us, draw_us;
  } diag;
} kdc_xfer;

#ifdef __cplusplus
extern "C" {
#endif

void xfer_start(kdc_xfer *x, kdc_link *l, int sending, const char *name,
                unsigned long long size, const char *where,
                const char *const *phases, int nphases);
/* Marks earlier phases done, `idx` active. info may be NULL. */
void xfer_phase(kdc_xfer *x, int idx, const char *info);
void xfer_skip(kdc_xfer *x, int idx, const char *info);
void xfer_status(kdc_xfer *x, const char *fmt, ...);
void xfer_note(kdc_xfer *x, const char *fmt, ...);
void xfer_progress(kdc_xfer *x, unsigned long long done);

/* Polls buttons, the control link and Wi-Fi, and redraws (throttled).
 * Returns non-zero when the transfer must stop; x->reason says why. */
int  xfer_service(kdc_xfer *x);
int  xfer_abort_cb(void *x);          /* for kdc_conn_set_abort() */

/* Asks X/O. Returns 1 yes, 0 no, -1 when the transfer was aborted/timed out. */
int  xfer_ask(kdc_xfer *x, const char *question, int timeout_ms);

/* Final summary, shown for a few seconds. */
void xfer_finish(kdc_xfer *x, int ok, const char *msg);
const char *xfer_reason_text(const kdc_xfer *x);

#ifdef __cplusplus
}
#endif
#endif
