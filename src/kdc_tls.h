/* TLS layer (mbedtls): device identity (key + self-signed certificate),
 * KIRK-backed entropy, and per-connection TLS sessions over plain sockets. */
#ifndef KDC_TLS_H
#define KDC_TLS_H

#include <stddef.h>
#include "mbedtls/ssl.h"

#define KDC_ID_MAX 48

typedef struct kdc_conn {
  int fd;
  int poll_ms;       /* how long the BIO waits for data before WANT_READ */
  int ssl_ready;
  mbedtls_ssl_context ssl;
  char peer_ip[16];
  /* Polled while the connection waits (handshake, reads, writes). Returning
   * non-zero aborts the operation with KDC_ERR_ABORTED. */
  int (*abort_cb)(void *arg);
  void *abort_arg;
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

#ifdef __cplusplus
}
#endif
#endif
