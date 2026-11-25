#include "kdc_tls.h"

#include "kdc_net.h"
#include "kdc_store.h"
#include "kirk-trng.h"

#include <pspkernel.h>

#include "mbedtls/entropy.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/pk.h"
#include "mbedtls/ecp.h"
#include "mbedtls/ecdsa.h"
#include "mbedtls/bignum.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/oid.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/error.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/socket.h>

#define KEY_PATH  KDC_BASE "device.key.pem"
#define CRT_PATH  KDC_BASE "device.crt.pem"

static mbedtls_entropy_context  g_entropy;
static mbedtls_ctr_drbg_context g_drbg;
static mbedtls_pk_context       g_key;
static mbedtls_x509_crt         g_crt;
static mbedtls_ssl_config       g_conf_server;
static mbedtls_ssl_config       g_conf_client;
static int g_ready = 0;

/* Only strong, widely-supported TLS 1.2 suites (RSA and ECDSA certificates,
 * since peers may use either key type). */
static const int g_suites[] = {
  MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
  MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
  MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
  MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
  MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA,
  MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA,
  0
};

/* ---- entropy: KIRK hardware generator ------------------------------------
 *
 * What is known about KIRK command 0x0F (see the kirk-rng notes) and how this
 * code relies on it:
 *  - Every call takes a fresh 256-bit hardware TRNG sample, compresses it with
 *    SHA-1 inside KIRK and runs one deterministic generator step on it. A draw
 *    therefore carries at most 160 bits, however good the sample was.
 *  - No health test of the noise source is visible in KIRK's ROM, and the
 *    conditioning hides a failing source from statistics, so only outright
 *    failures can be detected from outside: zeros, a stuck or repeating
 *    output, a sequence that replays after every launch.
 *  - The input block is always all zero. With constant input the output is a
 *    fixed function of the hardware sample alone, so an output that repeats
 *    means the sample repeated. Mixing other values into the input would make
 *    a stuck source look healthy, so it is deliberately left at zero.
 *  - Command 0x0E only steps the generator without taking a new sample and is
 *    never used.
 * Any failed check stops the app; there is no other source to fall back to. */

#define KIRK_REC       28     /* 8-byte counter field + 20 random bytes */
#define KIRK_RND       20
#define KIRK_HIST      32     /* recent draws a new draw is compared with */
#define KIRK_STARTUP   64     /* draws examined (then discarded) at start-up */
#define KIRK_SEEN_MAX  16     /* launches remembered by the replay check */
#define KIRK_SEEN_PATH KDC_BASE "kirk.seen"
/* Bytes taken from KIRK for every seed or reseed of the DRBG. The DRBG needs
 * 48 bytes (384 bits); 256 bytes is 13 draws, over 2000 bits of nominal
 * entropy, so the seed stays full-strength even if each draw carries only a
 * fraction of what the 160-bit output allows. */
#define KIRK_SEED_BYTES 256

static unsigned g_kirk_draws = 0;           /* validated draws so far */
static const char *g_kirk_fail = NULL;      /* why KIRK was rejected, if it was */
static unsigned char g_hist[KIRK_HIST][KIRK_RND];
static unsigned g_hist_n = 0;               /* draws recorded in g_hist */

/* Checks one raw 28-byte record and remembers it. 0 = fine. */
static int kirk_check(const unsigned char *rec)
{
  unsigned i, n = g_hist_n < KIRK_HIST ? g_hist_n : KIRK_HIST;
  int ctr_nz = 0, rnd_nz = 0;

  for (i = 0; i < 8; ++i)       if (rec[i]) ctr_nz = 1;
  for (i = 8; i < KIRK_REC; ++i) if (rec[i]) rnd_nz = 1;
  if (!ctr_nz) { g_kirk_fail = "KIRK did not run the command (counter is zero)"; return -1; }
  if (!rnd_nz) { g_kirk_fail = "KIRK returned an all-zero draw"; return -1; }
  for (i = 0; i < n; ++i) {
    if (memcmp(g_hist[i], rec + 8, KIRK_RND) == 0) {
      g_kirk_fail = "KIRK repeated an earlier output (stuck generator)";
      return -1;
    }
  }
  memcpy(g_hist[g_hist_n % KIRK_HIST], rec + 8, KIRK_RND);
  g_hist_n++;
  g_kirk_draws++;
  return 0;
}

/* mbedtls entropy source: raw KIRK draws, each one checked. */
static int kirk_entropy(void *data, unsigned char *out, size_t len, size_t *olen)
{
  static unsigned char buf[KIRK_REC * 4] __attribute__((aligned(64)));
  size_t got = 0;
  (void)data;

  while (got < len) {
    unsigned int draws = (unsigned int)((len - got + KIRK_RND - 1) / KIRK_RND);
    int rc, d;
    if (draws > 4) draws = 4;
    rc = kirk_trng_bulk(buf, draws);
    if (rc <= 0) { g_kirk_fail = "KIRK command failed"; goto fail; }
    for (d = 0; d < rc && got < len; ++d) {
      const unsigned char *rec = buf + d * KIRK_REC;
      int i;
      if (kirk_check(rec) != 0) goto fail;
      for (i = 0; i < KIRK_RND && got < len; ++i)
        out[got++] = rec[8 + i];            /* skip the 8-byte counter field */
    }
  }
  memset(buf, 0, sizeof(buf));
  *olen = len;
  return 0;

fail:
  memset(buf, 0, sizeof(buf));
  *olen = 0;
  return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
}

/* Start-up test: examines a batch of draws before anything is seeded from
 * KIRK, and rejects the generator if its first output of this launch equals
 * the first output of an earlier launch (a source that replays the same
 * sequence after every power-up). These draws are discarded, never used as
 * key material, so recording a short fingerprint of the first one reveals
 * nothing about any key. */
static int kirk_startup_test(void)
{
  static unsigned char buf[KIRK_REC * 16] __attribute__((aligned(64)));
  unsigned char fp[32], hashin[13 + KIRK_RND], *seen = NULL, *nf = NULL;
  size_t seen_len = 0, count = 0, skip = 0, i;
  unsigned done = 0;
  int rc = 0, first = 1;

  while (done < KIRK_STARTUP) {
    int got, d;
    got = kirk_trng_bulk(buf, 16);
    if (got <= 0) { g_kirk_fail = "KIRK command failed"; rc = -1; goto out; }
    for (d = 0; d < got && done < KIRK_STARTUP; ++d, ++done) {
      const unsigned char *rec = buf + d * KIRK_REC;
      if (kirk_check(rec) != 0) { rc = -1; goto out; }
      if (first) {
        memcpy(hashin, "kdc-kirk-seen", 13);
        memcpy(hashin + 13, rec + 8, KIRK_RND);
        rc = mbedtls_sha256_ret(hashin, sizeof(hashin), fp, 0);
        if (rc != 0) goto out;
        first = 0;
      }
    }
  }

  if (kdc_file_exists(KIRK_SEEN_PATH)) {
    if (kdc_read_file(KIRK_SEEN_PATH, &seen, &seen_len) != 0) {
      g_kirk_fail = "could not read the KIRK launch record";
      rc = -1; goto out;
    }
  }
  count = seen_len / 8;                       /* a torn tail entry is dropped */
  for (i = 0; i < count; ++i) {
    if (memcmp(seen + i * 8, fp, 8) == 0) {
      g_kirk_fail = "KIRK gave the same first output as an earlier launch";
      rc = -1; goto out;
    }
  }
  if (count >= KIRK_SEEN_MAX) {               /* keep the newest entries */
    skip = count - (KIRK_SEEN_MAX - 1);
    count = KIRK_SEEN_MAX - 1;
  }
  nf = (unsigned char *)malloc((count + 1) * 8);
  if (!nf) { g_kirk_fail = "out of memory"; rc = -1; goto out; }
  if (count) memcpy(nf, seen + skip * 8, count * 8);
  memcpy(nf + count * 8, fp, 8);
  if (kdc_write_file(KIRK_SEEN_PATH, nf, (count + 1) * 8) != 0) {
    g_kirk_fail = "could not record the KIRK launch check";
    rc = -1;
  }
out:
  free(nf);
  free(seen);
  memset(buf, 0, sizeof(buf));
  return rc;
}

unsigned kdc_tls_kirk_draws(void)
{
  return g_kirk_draws;
}

void kdc_tls_errstr(int rc, char *buf, size_t n)
{
  if (g_kirk_fail) {
    snprintf(buf, n, "KIRK check failed: %s", g_kirk_fail);
    return;
  }
  mbedtls_strerror(rc, buf, n);
}

int kdc_tls_random(unsigned char *out, size_t len)
{
  return mbedtls_ctr_drbg_random(&g_drbg, out, len);
}

/* ---- identity ------------------------------------------------------------ */

static int crt_cn(const mbedtls_x509_crt *crt, char *out, size_t n)
{
  const mbedtls_x509_name *nm;
  for (nm = &crt->subject; nm != NULL; nm = nm->next) {
    if (nm->oid.len == MBEDTLS_OID_SIZE(MBEDTLS_OID_AT_CN) &&
        memcmp(nm->oid.p, MBEDTLS_OID_AT_CN, nm->oid.len) == 0) {
      if (nm->val.len >= n) return -1;
      memcpy(out, nm->val.p, nm->val.len);
      out[nm->val.len] = 0;
      return 0;
    }
  }
  return -1;
}

static int load_identity(char *cn_out, size_t cn_size)
{
  unsigned char *kd = NULL, *cd = NULL;
  size_t kl, cl;
  int ok = 0;

  if (kdc_read_file(KEY_PATH, &kd, &kl) != 0 ||
      kdc_read_file(CRT_PATH, &cd, &cl) != 0)
    goto out;

  mbedtls_pk_free(&g_key);
  mbedtls_x509_crt_free(&g_crt);
  mbedtls_pk_init(&g_key);
  mbedtls_x509_crt_init(&g_crt);

  if (mbedtls_pk_parse_key(&g_key, kd, kl + 1, NULL, 0) != 0) goto out;
  if (mbedtls_x509_crt_parse(&g_crt, cd, cl + 1) != 0) goto out;
  if (mbedtls_pk_check_pair(&g_crt.pk, &g_key) != 0) goto out;
  if (crt_cn(&g_crt, cn_out, cn_size) != 0 || !kdc_id_valid(cn_out)) goto out;
  ok = 1;
out:
  free(kd);
  free(cd);
  if (!ok) {
    mbedtls_pk_free(&g_key);
    mbedtls_x509_crt_free(&g_crt);
    mbedtls_pk_init(&g_key);
    mbedtls_x509_crt_init(&g_crt);
  }
  return ok;
}

static int generate_identity(char *id_out)
{
  unsigned char rnd[16];
  unsigned char *pem = NULL;
  char subject[128];
  static const char hx[] = "0123456789abcdef";
  mbedtls_x509write_cert wc;
  mbedtls_mpi serial;
  int rc, i;

  /* Pull fresh KIRK entropy into the DRBG right before any identity material
   * is drawn, so the device id, key, serial and signature all follow a reseed
   * from the hardware generator. A KIRK failure aborts generation. */
  rc = mbedtls_ctr_drbg_reseed(&g_drbg, (const unsigned char *)"identity", 8);
  if (rc != 0) return rc;
  rc = mbedtls_ctr_drbg_random(&g_drbg, rnd, sizeof(rnd));
  if (rc != 0) return rc;
  for (i = 0; i < 16; ++i) {
    id_out[i * 2] = hx[rnd[i] >> 4];
    id_out[i * 2 + 1] = hx[rnd[i] & 15];
  }
  id_out[32] = 0;

  /* Same key type the current Android app generates (EC, secp256r1): the key
   * is made in well under a second, and every handshake signs with it, which
   * is far cheaper on the PSP than RSA-2048. Existing RSA identities still
   * load. */
  mbedtls_pk_free(&g_key);
  mbedtls_pk_init(&g_key);
  rc = mbedtls_pk_setup(&g_key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
  if (rc != 0) return rc;
  rc = mbedtls_ctr_drbg_reseed(&g_drbg, (const unsigned char *)"eckey", 5);
  if (rc != 0) return rc;
  rc = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(g_key),
                           mbedtls_ctr_drbg_random, &g_drbg);
  if (rc != 0) return rc;

  snprintf(subject, sizeof(subject), "CN=%s,O=KDE,OU=KDE Connect", id_out);

  mbedtls_x509write_crt_init(&wc);
  mbedtls_mpi_init(&serial);
  mbedtls_x509write_crt_set_version(&wc, MBEDTLS_X509_CRT_VERSION_3);
  mbedtls_x509write_crt_set_md_alg(&wc, MBEDTLS_MD_SHA256);
  mbedtls_x509write_crt_set_subject_key(&wc, &g_key);
  mbedtls_x509write_crt_set_issuer_key(&wc, &g_key);

  rc = mbedtls_x509write_crt_set_subject_name(&wc, subject);
  if (rc == 0) rc = mbedtls_x509write_crt_set_issuer_name(&wc, subject);
  if (rc == 0) rc = mbedtls_mpi_fill_random(&serial, 8, mbedtls_ctr_drbg_random, &g_drbg);
  if (rc == 0) rc = mbedtls_mpi_set_bit(&serial, 0, 1); /* never zero */
  if (rc == 0) rc = mbedtls_x509write_crt_set_serial(&wc, &serial);
  /* Wide fixed window: the PSP clock may be unset, and peers pin the
   * certificate rather than validating a chain. */
  if (rc == 0) rc = mbedtls_x509write_crt_set_validity(&wc, "20190101000000",
                                                       "20491231235959");
  if (rc == 0) {
    pem = (unsigned char *)malloc(4096);
    if (!pem) rc = -1;
  }
  if (rc == 0) {
    rc = mbedtls_x509write_crt_pem(&wc, pem, 4096,
                                   mbedtls_ctr_drbg_random, &g_drbg);
    if (rc == 0 && kdc_write_file(CRT_PATH, pem, strlen((char *)pem)) != 0) rc = -1;
  }
  if (rc == 0) {
    rc = mbedtls_pk_write_key_pem(&g_key, pem, 4096);
    if (rc == 0 && kdc_write_file(KEY_PATH, pem, strlen((char *)pem)) != 0) rc = -1;
  }
  free(pem);
  mbedtls_mpi_free(&serial);
  mbedtls_x509write_crt_free(&wc);
  return rc;
}

/* Accept any presented peer certificate during the handshake: trust is
 * decided afterwards by comparing it with the pinned DER copy. */
static int verify_any(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
  (void)ctx; (void)crt; (void)depth;
  *flags = 0;
  return 0;
}

static int setup_confs(void)
{
  int rc;

  mbedtls_ssl_config_init(&g_conf_server);
  mbedtls_ssl_config_init(&g_conf_client);

  rc = mbedtls_ssl_config_defaults(&g_conf_server, MBEDTLS_SSL_IS_SERVER,
                                   MBEDTLS_SSL_TRANSPORT_STREAM,
                                   MBEDTLS_SSL_PRESET_DEFAULT);
  if (rc != 0) return rc;
  rc = mbedtls_ssl_config_defaults(&g_conf_client, MBEDTLS_SSL_IS_CLIENT,
                                   MBEDTLS_SSL_TRANSPORT_STREAM,
                                   MBEDTLS_SSL_PRESET_DEFAULT);
  if (rc != 0) return rc;

  mbedtls_ssl_conf_rng(&g_conf_server, mbedtls_ctr_drbg_random, &g_drbg);
  mbedtls_ssl_conf_rng(&g_conf_client, mbedtls_ctr_drbg_random, &g_drbg);
  mbedtls_ssl_conf_min_version(&g_conf_server, MBEDTLS_SSL_MAJOR_VERSION_3,
                               MBEDTLS_SSL_MINOR_VERSION_3);
  mbedtls_ssl_conf_min_version(&g_conf_client, MBEDTLS_SSL_MAJOR_VERSION_3,
                               MBEDTLS_SSL_MINOR_VERSION_3);
  mbedtls_ssl_conf_ciphersuites(&g_conf_server, g_suites);
  mbedtls_ssl_conf_ciphersuites(&g_conf_client, g_suites);

  rc = mbedtls_ssl_conf_own_cert(&g_conf_server, &g_crt, &g_key);
  if (rc != 0) return rc;
  rc = mbedtls_ssl_conf_own_cert(&g_conf_client, &g_crt, &g_key);
  if (rc != 0) return rc;

  /* Server role: ask the peer for its certificate, accept whatever it is
   * (pinning is checked by the caller). */
  mbedtls_ssl_conf_authmode(&g_conf_server, MBEDTLS_SSL_VERIFY_OPTIONAL);
  mbedtls_ssl_conf_ca_chain(&g_conf_server, &g_crt, NULL);
  mbedtls_ssl_conf_verify(&g_conf_server, verify_any, NULL);
#ifdef MBEDTLS_SSL_CERT_REQ_CA_LIST_DISABLED
  mbedtls_ssl_conf_cert_req_ca_list(&g_conf_server,
                                    MBEDTLS_SSL_CERT_REQ_CA_LIST_DISABLED);
#endif

  /* Client role: same approach. The peer certificate is retained and
   * pinned by the caller; chain validation is not meaningful for these
   * self-signed device certificates. */
  mbedtls_ssl_conf_authmode(&g_conf_client, MBEDTLS_SSL_VERIFY_OPTIONAL);
  mbedtls_ssl_conf_ca_chain(&g_conf_client, &g_crt, NULL);
  mbedtls_ssl_conf_verify(&g_conf_client, verify_any, NULL);
  return 0;
}

int kdc_tls_identity_exists(void)
{
  return kdc_file_exists(KEY_PATH) && kdc_file_exists(CRT_PATH);
}

int kdc_tls_init(char device_id[KDC_ID_MAX])
{
  int rc;
  char cn[KDC_ID_MAX];
  static const char pers[] = "kdeconnect-psp";

  if (g_ready) return 0;

  mbedtls_entropy_init(&g_entropy);
  /* mbedtls_entropy_init() registers the platform source, which on the PSP
   * is getentropy() = a Mersenne Twister seeded from the clock. Drop it so
   * the KIRK hardware generator is the only entropy source: if KIRK fails
   * there is nothing to fall back to and seeding fails. */
  g_entropy.source_count = 0;
  mbedtls_ctr_drbg_init(&g_drbg);
  mbedtls_pk_init(&g_key);
  mbedtls_x509_crt_init(&g_crt);

  rc = kirk_startup_test();
  if (rc != 0) return rc;
  rc = mbedtls_entropy_add_source(&g_entropy, kirk_entropy, NULL, KIRK_SEED_BYTES,
                                  MBEDTLS_ENTROPY_SOURCE_STRONG);
  if (rc != 0) return rc;
  rc = mbedtls_ctr_drbg_seed(&g_drbg, mbedtls_entropy_func, &g_entropy,
                             (const unsigned char *)pers, sizeof(pers) - 1);
  if (rc != 0) return rc;

  if (load_identity(cn, sizeof(cn))) {
    strcpy(device_id, cn);
  } else {
    rc = generate_identity(device_id);
    if (rc != 0) return rc;
    if (!load_identity(cn, sizeof(cn))) return -1;
    strcpy(device_id, cn);
  }

  rc = setup_confs();
  if (rc != 0) return rc;
  g_ready = 1;
  return 0;
}

void kdc_tls_free(void)
{
  if (!g_ready) return;
  mbedtls_ssl_config_free(&g_conf_server);
  mbedtls_ssl_config_free(&g_conf_client);
  mbedtls_x509_crt_free(&g_crt);
  mbedtls_pk_free(&g_key);
  mbedtls_ctr_drbg_free(&g_drbg);
  mbedtls_entropy_free(&g_entropy);
  g_ready = 0;
}

const unsigned char *kdc_tls_own_der(size_t *len)
{
  *len = g_crt.raw.len;
  return g_crt.raw.p;
}

/* ---- connections --------------------------------------------------------- */

static unsigned long long now_us(void)
{
  return sceKernelGetSystemTimeWide();
}

#define ST_MAX(field, v) do { if ((v) > (field)) (field) = (unsigned)(v); } while (0)

/* Largest piece handed to send() in non-blocking send mode: two full TCP
 * segments, so a piece never needs more room than the stack makes available
 * when it reports the socket writable. */
#define SEND_PIECE 2920

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
  kdc_conn *c = (kdc_conn *)ctx;
  kdc_conn_stats *st = &c->stats;
  unsigned long long t0, t1, t2;
  int w, r;

  /* Wait for room first, so a stalled peer does not hold the thread inside
   * send(). In non-blocking send mode the socket itself never blocks either:
   * send() takes what fits and returns at once, so the caller (and with it
   * the screen and the buttons) is back in control after every piece. */
  t0 = now_us();
  w = kdc_sock_wait_write(c->fd, c->nb ? 20 : 50);
  t1 = now_us();
  st->bs_sel_us += t1 - t0;
  ST_MAX(st->bs_sel_max_us, t1 - t0);
  if (w < 0) { st->bs_err++; return MBEDTLS_ERR_NET_SEND_FAILED; }
  if (w == 0) { st->bs_timeouts++; return MBEDTLS_ERR_SSL_WANT_WRITE; }
  if (c->nb && len > SEND_PIECE) len = SEND_PIECE;
  r = (int)send(c->fd, buf, len, 0);
  t2 = now_us();
  st->bs_calls++;
  st->bs_send_us += t2 - t1;
  ST_MAX(st->bs_send_max_us, t2 - t1);
  if (r < 0) {
    st->bs_errno = errno;
    if (c->nb && kdc_sock_error(c->fd) == 0) {      /* buffer full: try again */
      st->bs_blocked++;
      sceKernelDelayThread(2000);
      st->bs_nap_us += now_us() - t2;
      return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    st->bs_err++;
    return MBEDTLS_ERR_NET_SEND_FAILED;
  }
  if (r == 0 && c->nb) {
    st->bs_zero++;
    sceKernelDelayThread(2000);
    st->bs_nap_us += now_us() - t2;
    return MBEDTLS_ERR_SSL_WANT_WRITE;
  }
  st->bs_bytes += (unsigned)r;
  ST_MAX(st->bs_acc_max, r);
  if ((size_t)r < len) st->bs_partial++;
  if (c->last_send_ok_us) {
    unsigned long long gap = t1 - c->last_send_ok_us;
    unsigned ms = (unsigned)(gap / 1000ULL);
    int b = ms < 5 ? 0 : ms < 20 ? 1 : ms < 50 ? 2 : ms < 100 ? 3 :
            ms < 250 ? 4 : ms < 500 ? 5 : ms < 1000 ? 6 : 7;
    st->bs_gap[b]++;
    ST_MAX(st->bs_gap_max_us, gap);
  }
  c->last_send_ok_us = t2;
  return r;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
  kdc_conn *c = (kdc_conn *)ctx;
  kdc_conn_stats *st = &c->stats;
  unsigned long long t0, t1, t2;
  int w, r;
  t0 = now_us();
  w = kdc_sock_wait_read(c->fd, c->poll_ms);
  t1 = now_us();
  st->br_sel_us += t1 - t0;
  ST_MAX(st->br_sel_max_us, t1 - t0);
  if (w < 0) return MBEDTLS_ERR_NET_RECV_FAILED;
  if (w == 0) { st->br_timeouts++; return MBEDTLS_ERR_SSL_WANT_READ; }
  r = (int)recv(c->fd, buf, len, 0);
  t2 = now_us();
  st->br_calls++;
  st->br_recv_us += t2 - t1;
  ST_MAX(st->br_recv_max_us, t2 - t1);
  if (r == 0) return MBEDTLS_ERR_NET_CONN_RESET;
  if (r < 0) {
    /* Non-blocking socket: "nothing there after all" is not a failure. */
    if (c->nb && kdc_sock_error(c->fd) == 0) return MBEDTLS_ERR_SSL_WANT_READ;
    return MBEDTLS_ERR_NET_RECV_FAILED;
  }
  st->br_bytes += (unsigned)r;
  return r;
}

void kdc_conn_nonblocking_send(kdc_conn *c)
{
  if (c->fd < 0) return;
  kdc_sock_set_nonblock(c->fd, 1);
  c->nb = 1;
}

void kdc_conn_describe(kdc_conn *c, char *out, size_t n)
{
  if (!c->ssl_ready) { snprintf(out, n, "no session"); return; }
  snprintf(out, n, "%s %s", mbedtls_ssl_get_version(&c->ssl),
           mbedtls_ssl_get_ciphersuite(&c->ssl));
}

void kdc_conn_set_abort(kdc_conn *c, int (*fn)(void *), void *arg)
{
  c->abort_cb = fn;
  c->abort_arg = arg;
}

static int aborted(kdc_conn *c)
{
  return c->abort_cb && c->abort_cb(c->abort_arg);
}

void kdc_conn_init(kdc_conn *c)
{
  memset(c, 0, sizeof(*c));
  c->fd = -1;
  c->poll_ms = 100;
}

static unsigned long long now_ms(void)
{
  return sceKernelGetSystemTimeWide() / 1000ULL;
}

int kdc_conn_handshake(kdc_conn *c, int fd, int as_server, int timeout_ms)
{
  unsigned long long deadline = now_ms() + (unsigned long long)timeout_ms;
  int rc;

  c->fd = fd;
  c->poll_ms = 50;
  mbedtls_ssl_init(&c->ssl);
  c->ssl_ready = 1;

  rc = mbedtls_ssl_setup(&c->ssl, as_server ? &g_conf_server : &g_conf_client);
  if (rc != 0) return rc;
  mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, NULL);

  for (;;) {
    rc = mbedtls_ssl_handshake(&c->ssl);
    if (rc == 0) return 0;
    if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE)
      return rc;
    if (aborted(c)) return KDC_ERR_ABORTED;
    if (now_ms() > deadline) return -1;
  }
}

const unsigned char *kdc_conn_peer_der(kdc_conn *c, size_t *len)
{
  const mbedtls_x509_crt *p = mbedtls_ssl_get_peer_cert(&c->ssl);
  if (!p) { *len = 0; return NULL; }
  *len = p->raw.len;
  return p->raw.p;
}

int kdc_conn_peer_cn(kdc_conn *c, char *out, size_t n)
{
  const mbedtls_x509_crt *p = mbedtls_ssl_get_peer_cert(&c->ssl);
  if (!p) return -1;
  return crt_cn(p, out, n);
}

int kdc_conn_read(kdc_conn *c, void *buf, size_t len, int wait_ms)
{
  int rc;
  unsigned long long t0;
  c->poll_ms = wait_ms;
  t0 = now_us();
  rc = mbedtls_ssl_read(&c->ssl, (unsigned char *)buf, len);
  {
    unsigned long long dt = now_us() - t0;
    c->stats.sr_calls++;
    c->stats.sr_us += dt;
    ST_MAX(c->stats.sr_max_us, dt);
    if (rc > 0) c->stats.sr_bytes += (unsigned)rc;
    else if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) c->stats.sr_want++;
  }
  if (rc > 0) return rc;
  if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) return 0;
  if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return -2;
  return rc < 0 ? rc : -2;
}

int kdc_conn_write(kdc_conn *c, const void *buf, size_t len)
{
  size_t off = 0;
  unsigned long long last_progress = now_ms();
  c->poll_ms = 20;
  while (off < len) {
    unsigned long long t0 = now_us(), dt;
    int r = mbedtls_ssl_write(&c->ssl, (const unsigned char *)buf + off, len - off);
    dt = now_us() - t0;
    c->stats.sw_calls++;
    c->stats.sw_us += dt;
    ST_MAX(c->stats.sw_max_us, dt);
    if (r > 0) c->stats.sw_bytes += (unsigned)r;
    else if (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ) c->stats.sw_want++;
    if (r > 0) { off += (size_t)r; last_progress = now_ms(); continue; }
    if (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ) {
      if (aborted(c)) return KDC_ERR_ABORTED;
      if (now_ms() - last_progress > 20000) return -1;   /* peer stopped reading */
      continue;
    }
    return r < 0 ? r : -1;
  }
  return (int)len;
}

void kdc_conn_stats_take(kdc_conn *c, kdc_conn_stats *out)
{
  *out = c->stats;
  memset(&c->stats, 0, sizeof(c->stats));
}

void kdc_conn_close(kdc_conn *c)
{
  if (c->ssl_ready) {
    c->poll_ms = 20;
    c->abort_cb = NULL;
    mbedtls_ssl_close_notify(&c->ssl);   /* best effort; bio_send never blocks long */
    mbedtls_ssl_free(&c->ssl);
    c->ssl_ready = 0;
  }
  if (c->fd >= 0) {
    kdc_sock_close(c->fd);
    c->fd = -1;
  }
  c->nb = 0;
}
