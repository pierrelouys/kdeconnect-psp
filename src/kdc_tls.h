/* TLS layer (mbedtls): device identity (key + self-signed certificate),
 * KIRK-backed entropy, and per-connection TLS sessions over plain sockets. */
#ifndef KDC_TLS_H
#define KDC_TLS_H

#include <stddef.h>
#include "mbedtls/ssl.h"

#define KDC_ID_MAX 48

/* I/O counters of one connection, for the transfer diagnostics in kdc_share.c.
 * Times are microseconds. kdc_conn_stats_take() returns them and starts over. */
typedef struct kdc_conn_stats {
  /* mbedtls_ssl_write() as called by kdc_conn_write() (time includes the BIO) */
  unsigned sw_calls, sw_want, sw_max_us;
  unsigned long long sw_bytes, sw_us;
  /* mbedtls_ssl_read() as called by kdc_conn_read() (time includes the BIO) */
  unsigned sr_calls, sr_want, sr_max_us;
  unsigned long long sr_bytes, sr_us;
  /* BIO send: select() wait for room, then send() */
  unsigned bs_calls, bs_timeouts, bs_partial, bs_err, bs_sel_max_us, bs_send_max_us;
  unsigned bs_blocked, bs_zero, bs_acc_max;   /* non-blocking: send() < 0 / == 0, largest piece taken */
  /* time between two accepted send() calls, buckets in ms:
   * <5, <20, <50, <100, <250, <500, <1000, >=1000 */
  unsigned bs_gap[8], bs_gap_max_us;
  int bs_errno;                               /* errno of the last failed send() */
  unsigned long long bs_bytes, bs_sel_us, bs_send_us, bs_nap_us;
  /* BIO recv: select() wait for data, then recv() */
  unsigned br_calls, br_timeouts, br_sel_max_us, br_recv_max_us;
  unsigned long long br_bytes, br_sel_us, br_recv_us;
} kdc_conn_stats;

typedef struct kdc_conn {
  int fd;
  int poll_ms;       /* how long the BIO waits for data before WANT_READ */
  int ssl_ready;
  int nb;            /* non-blocking send mode (see kdc_conn_nonblocking_send) */
  unsigned long long last_send_ok_us;   /* diagnostics: end of the last accepted send() */
  mbedtls_ssl_context ssl;
  char peer_ip[16];
  /* Polled while the connection waits (handshake, reads, writes). Returning
   * non-zero aborts the operation with KDC_ERR_ABORTED. */
  int (*abort_cb)(void *arg);
  void *abort_arg;
  kdc_conn_stats stats;
} kdc_conn;

#define KDC_ERR_ABORTED (-0x7F01)

#ifdef __cplusplus
extern "C" {
#endif

/* Seeds the RNG from KIRK (kcall.prx must already be loaded), then loads
 * device.key.pem / device.crt.pem or generates them. The device id is the
 * certificate's CN and is returned in device_id. Returns 0 on success.
 * Does not touch the display, so it can run on a worker thread. */
int  kdc_tls_init(char device_id[KDC_ID_MAX]);
/* 1 when device.key.pem and device.crt.pem are both present (init then only
 * loads them; otherwise it generates a new identity). */
int  kdc_tls_identity_exists(void);
/* Number of KIRK draws that passed the health checks so far (start-up test
 * draws included). */
unsigned kdc_tls_kirk_draws(void);
void kdc_tls_free(void);
const unsigned char *kdc_tls_own_der(size_t *len);
void kdc_tls_errstr(int rc, char *buf, size_t n);

/* Fills out with random bytes from the seeded DRBG. */
int  kdc_tls_random(unsigned char *out, size_t len);

void kdc_conn_init(kdc_conn *c);
void kdc_conn_set_abort(kdc_conn *c, int (*fn)(void *), void *arg);
/* Takes ownership of fd. as_server: act as the TLS server (requests the
 * peer's certificate). Returns 0 on success, negative on failure. */
int  kdc_conn_handshake(kdc_conn *c, int fd, int as_server, int timeout_ms);
const unsigned char *kdc_conn_peer_der(kdc_conn *c, size_t *len);
int  kdc_conn_peer_cn(kdc_conn *c, char *out, size_t n);   /* 0 = found */

/* >0 bytes read, 0 = nothing within wait_ms, <0 = closed or failed. */
int  kdc_conn_read(kdc_conn *c, void *buf, size_t len, int wait_ms);
/* Writes everything; returns len or a negative error (KDC_ERR_ABORTED when
 * the abort callback fired, -1 when the peer stopped reading). */
int  kdc_conn_write(kdc_conn *c, const void *buf, size_t len);
void kdc_conn_close(kdc_conn *c);
void kdc_conn_stats_take(kdc_conn *c, kdc_conn_stats *out);
/* Switches an established connection that will SEND a file to a socket that
 * never blocks inside send(): data goes to the stack in small pieces and the
 * abort callback runs between them, so the screen and the buttons keep being
 * served however slowly the peer takes the data. Call after the handshake. */
void kdc_conn_nonblocking_send(kdc_conn *c);
/* "TLSv1.2 TLS-ECDHE-..." of an established session (diagnostics). */
void kdc_conn_describe(kdc_conn *c, char *out, size_t n);

#ifdef __cplusplus
}
#endif
#endif
