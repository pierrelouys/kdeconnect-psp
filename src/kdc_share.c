#include "kdc_share.h"

#include "kdc_net.h"
#include "kdc_store.h"
#include "kdc_storage.h"
#include "kdc_xfer.h"
#include "kdc_wr.h"
#include "ui.h"
#include "kdc_log.h"

#include <pspkernel.h>
#include <pspiofilemgr.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHUNK            16384
#define CONNECT_MS       8000
#define TLS_MS           20000
#define IDLE_LIMIT_MS    30000
#define WAIT_PEER_MS     60000
#define ASK_MS           60000
#define MAX_PENDING      16
#define WRITE_RING       (256 * 1024)   /* memory stick write-behind ring */

static unsigned long long mono_ms(void)
{
  return sceKernelGetSystemTimeWide() / 1000ULL;
}

/* ---- transfer diagnostics ---------------------------------------------------
 * Once a second during the data phase, three log lines say where the time went
 * in that second, for sending and receiving alike:
 *   diag <dir>   the transfer loop: bytes, file I/O, the TLS call, the transfer
 *                screen service (calls, time, longest gap between calls, draws)
 *   diag tls-*   inside the TLS call: mbedtls, select() waits, send()/recv()
 *   diag net     network pool, Wi-Fi signal
 * Everything is measured and nothing is interpreted here. */
#define MS(us) ((unsigned)((us) / 1000ULL))

#define XD_THR 40
typedef struct { SceUID id; unsigned long long us; char name[32]; } xthr;

typedef struct {
  unsigned long long t_us, done0, io_us, net_us;
  unsigned io_max, net_max, chunks;
  xthr thr[XD_THR];                 /* CPU time of every thread, last second */
  int nthr;
  SceUID self;
} xdiag;

/* CPU time (microseconds run) of every thread we are allowed to look at. */
static int xd_threads(xthr *t)
{
  SceUID ids[XD_THR];
  int n = 0, i, k = 0;
  if (sceKernelGetThreadmanIdList(SCE_KERNEL_TMID_Thread, ids, XD_THR, &n) < 0) return 0;
  if (n > XD_THR) n = XD_THR;
  for (i = 0; i < n; ++i) {
    SceKernelThreadInfo ti;
    memset(&ti, 0, sizeof(ti));
    ti.size = sizeof(ti);
    if (sceKernelReferThreadStatus(ids[i], &ti) != 0) continue;
    t[k].id = ids[i];
    t[k].us = ((unsigned long long)ti.runClocks.hi << 32) | ti.runClocks.low;
    snprintf(t[k].name, sizeof(t[k].name), "%s", ti.name);
    k++;
  }
  return k;
}

static unsigned long long now_us(void)
{
  return sceKernelGetSystemTimeWide();
}

static void xd_add_io(xdiag *d, unsigned long long dt)
{
  d->io_us += dt;
  if (dt > d->io_max) d->io_max = (unsigned)dt;
}

static void xd_add_net(xdiag *d, unsigned long long dt)
{
  d->net_us += dt;
  if (dt > d->net_max) d->net_max = (unsigned)dt;
  d->chunks++;
}

static void xd_start(xdiag *d, kdc_xfer *x, kdc_conn *c)
{
  kdc_conn_stats junk;
  char cs[96];
  memset(d, 0, sizeof(*d));
  d->t_us = now_us();
  d->done0 = x->done;
  d->self = sceKernelGetThreadId();
  d->nthr = xd_threads(d->thr);
  kdc_conn_stats_take(c, &junk);
  memset(&x->diag, 0, sizeof(x->diag));
  kdc_sock_log_info(c->fd, x->sending ? "payload, sending" : "payload, receiving");
  kdc_conn_describe(c, cs, sizeof(cs));
  kdc_log("diag tls session: %s | threads readable: %d", cs, d->nthr);
  c->last_send_ok_us = 0;
}

/* Where did a TLS handshake spend its time? Right after kdc_conn_handshake(). */
static void log_handshake(kdc_conn *c, const char *role, unsigned long long t0_us, int rc)
{
  kdc_conn_stats s;
  unsigned long long total = now_us() - t0_us;
  long long ours;
  if (!kdc_log_enabled()) return;
  kdc_conn_stats_take(c, &s);
  ours = (long long)total - (long long)(s.br_sel_us + s.bs_sel_us + s.bs_send_us + s.bs_nap_us);
  kdc_log("diag handshake (%s) rc=%d total %u ms: waiting for peer data %u (recv n=%u %uB, select timeouts %u) | waiting for send room %u (timeouts %u) | send() n=%u %uB %u (max %u) | remainder (our computation) %d [ms]",
          role, rc, MS(total),
          MS(s.br_sel_us), s.br_calls, (unsigned)s.br_bytes, s.br_timeouts,
          MS(s.bs_sel_us), s.bs_timeouts,
          s.bs_calls, (unsigned)s.bs_bytes, MS(s.bs_send_us), MS(s.bs_send_max_us),
          (int)(ours / 1000LL));
}

static void xd_tick(xdiag *d, kdc_xfer *x, kdc_conn *c, int force)
{
  unsigned long long now = now_us(), span, bytes;
  kdc_conn_stats s;
  int pool, maxi, fr;
  const char *dir = x->sending ? "send" : "recv";

  if (!force && now - d->t_us < 1000000ULL) return;
  span = now - d->t_us;
  bytes = x->done - d->done0;
  if (!kdc_log_enabled() || span == 0) goto reset;
  kdc_conn_stats_take(c, &s);

  kdc_log("diag %s %ums: %uKB (%uKB/s) chunks=%u | %s %u (max %u) | tls %s %u (max %u) | svc n=%u %u (max %u) gapmax=%u | draw n=%u %u (max %u) [ms]",
          dir, MS(span), (unsigned)(bytes >> 10), (unsigned)((bytes * 1000000ULL / span) >> 10),
          d->chunks,
          x->sending ? "file-read" : "file-write", MS(d->io_us), MS(d->io_max),
          x->sending ? "write" : "read", MS(d->net_us), MS(d->net_max),
          x->diag.calls, MS(x->diag.svc_us), MS(x->diag.svc_max_us), MS(x->diag.gap_max_us),
          x->diag.draws, MS(x->diag.draw_us), MS(x->diag.draw_max_us));

  if (x->sending) {
    kdc_log("diag tls-w: ssl_write n=%u want=%u acc=%uKB %u (max %u) | select %u (max %u) timeouts=%u | send() n=%u %uKB (max piece %u B) partial=%u full=%u zero=%u err=%u errno=%d %u (max %u) nap=%u [ms]",
            s.sw_calls, s.sw_want, (unsigned)(s.sw_bytes >> 10), MS(s.sw_us), MS(s.sw_max_us),
            MS(s.bs_sel_us), MS(s.bs_sel_max_us), s.bs_timeouts,
            s.bs_calls, (unsigned)(s.bs_bytes >> 10), s.bs_acc_max, s.bs_partial,
            s.bs_blocked, s.bs_zero, s.bs_err, s.bs_errno,
            MS(s.bs_send_us), MS(s.bs_send_max_us), MS(s.bs_nap_us));
    kdc_log("diag send-gaps (time between accepted send() calls): <5ms:%u <20:%u <50:%u <100:%u <250:%u <500:%u <1000:%u >=1000:%u | longest %u ms",
            s.bs_gap[0], s.bs_gap[1], s.bs_gap[2], s.bs_gap[3], s.bs_gap[4],
            s.bs_gap[5], s.bs_gap[6], s.bs_gap[7], MS(s.bs_gap_max_us));
  } else {
    kdc_log("diag tls-r: ssl_read n=%u want=%u got=%uKB %u (max %u) | select %u (max %u) timeouts=%u | recv() n=%u %uKB %u (max %u) [ms]",
            s.sr_calls, s.sr_want, (unsigned)(s.sr_bytes >> 10), MS(s.sr_us), MS(s.sr_max_us),
            MS(s.br_sel_us), MS(s.br_sel_max_us), s.br_timeouts,
            s.br_calls, (unsigned)(s.br_bytes >> 10), MS(s.br_recv_us), MS(s.br_recv_max_us));
  }

  kdc_net_pool_stat(&pool, &maxi, &fr);
  kdc_log("diag net: pool=%d maximum=%d free=%d | wifi=%d%% ch=%d", pool, maxi, fr,
          x->wifi_pct, x->wifi_channel);

  /* CPU share of each thread over the span, busiest first. */
  {
    xthr cur[XD_THR];
    unsigned pct[XD_THR];
    char line[300];
    int n = xd_threads(cur), i, j, shown = 0, len;
    for (i = 0; i < n; ++i) {
      unsigned long long prev = cur[i].us;           /* new thread: all of it */
      for (j = 0; j < d->nthr; ++j)
        if (d->thr[j].id == cur[i].id) { prev = d->thr[j].us; break; }
      pct[i] = cur[i].us > prev ? (unsigned)(((cur[i].us - prev) * 1000ULL) / span) : 0;  /* tenths of a percent */
    }
    len = snprintf(line, sizeof(line), "diag cpu:");
    while (shown < 8 && len < (int)sizeof(line) - 48) {
      int best = -1;
      for (i = 0; i < n; ++i)
        if (pct[i] >= 10 && (best < 0 || pct[i] > pct[best])) best = i;
      if (best < 0) break;
      len += snprintf(line + len, sizeof(line) - (size_t)len, " %s%s %u.%u%%",
                      cur[best].id == d->self ? "*" : "", cur[best].name,
                      pct[best] / 10, pct[best] % 10);
      pct[best] = 0;
      shown++;
    }
    if (shown == 0) snprintf(line + len, sizeof(line) - (size_t)len, " (nothing above 1%%, %d threads)", n);
    kdc_log("%s", line);
    memcpy(d->thr, cur, sizeof(cur[0]) * (size_t)n);
    d->nthr = n;
  }

reset:
  d->t_us = now;
  d->done0 = x->done;
  d->io_us = d->net_us = 0;
  d->io_max = d->net_max = d->chunks = 0;
  memset(&x->diag, 0, sizeof(x->diag));
  x->diag.last_exit_us = now;
}

/* ---- names ----------------------------------------------------------------- */

static void sanitize_name(const char *in, char *out, size_t n)
{
  const char *base = in, *p;
  size_t o = 0;
  for (p = in; *p; ++p)
    if (*p == '/' || *p == '\\') base = p + 1;
  while (*base == '.' || *base == ' ') base++;
  for (; *base && o + 1 < n && o < 100; ++base) {
    unsigned char c = (unsigned char)*base;
    if (c < 32 || strchr("<>:\"|?*", c)) c = '_';
    out[o++] = (char)c;
  }
  if (*base && ((unsigned char)*base & 0xC0) == 0x80) {
    /* stopped inside a multi-byte character: drop the part already copied */
    while (o > 0 && ((unsigned char)out[o - 1] & 0xC0) == 0x80) o--;
    if (o > 0) o--;
  }
  out[o] = 0;
  if (o == 0) strcpy(out, "file.bin");
}

/* Packets that arrive on the control link while a transfer is running (for
 * example the next file of a multi-file share) are kept and handled after. */
static cJSON *g_pending[MAX_PENDING];
static int g_pending_n = 0;

static void keep_packet(cJSON *pkt)
{
  if (g_pending_n < MAX_PENDING) g_pending[g_pending_n++] = pkt;
  else cJSON_Delete(pkt);
}

cJSON *kdc_share_pop_pending(void)
{
  cJSON *p;
  int i;
  if (g_pending_n == 0) return NULL;
  p = g_pending[0];
  for (i = 1; i < g_pending_n; ++i) g_pending[i - 1] = g_pending[i];
  g_pending_n--;
  return p;
}

static void unique_path(const char *dir, const char *name, char *out, size_t n)
{
  const char *dot = strrchr(name, '.');
  size_t base_len = (dot && dot != name) ? (size_t)(dot - name) : strlen(name);
  const char *ext = (dot && dot != name) ? dot : "";
  int i = 1;
  kdc_path_join(dir, name, out, n);
  if (kdc_setting_int("overwrite", 0)) return;      /* "replace existing" */
  while (kdc_file_exists(out) && i < 1000) {
    char alt[140];
    snprintf(alt, sizeof(alt), "%.*s_%d%s", (int)base_len, name, i, ext);
    kdc_path_join(dir, alt, out, n);
    i++;
  }
}

static const char *base_of(const char *path)
{
  const char *b = path, *p;
  for (p = path; *p; ++p)
    if (*p == '/' || *p == ':') b = p + 1;
  return b;
}

static int same_cert(kdc_conn *c, const kdc_link *l)
{
  size_t n = 0;
  const unsigned char *der = kdc_conn_peer_der(c, &n);
  return der && n == l->pinned_len && memcmp(der, l->pinned, n) == 0;
}

/* ---- receive ---------------------------------------------------------------- */

static const char *const RECV_PHASES[] = {
  "Offer received",
  "Accept file",
  "Create file",
  "Open data connection",
  "Secure channel (TLS)",
  "Verify device certificate",
  "Receive data",
  "Check size and save",
};
enum { R_OFFER, R_ACCEPT, R_CREATE, R_CONNECT, R_TLS, R_CERT, R_DATA, R_SAVE };

static int receive_payload(kdc_link *l, const char *wire_name,
                           unsigned long long size, int port)
{
  char name[128], path[320], dir[200], err[80], msg[100], info[48];
  kdc_kind kind;
  kdc_conn c;
  kdc_xfer x;
  xdiag dg;
  unsigned long long t_hs;
  SceUID out = -1;
  kdc_wr *wr = NULL;
  unsigned char *buf = NULL;
  unsigned long long got = 0, last_data;
  int fd = -1, rc, ok = 0;

  sanitize_name(wire_name, name, sizeof(name));
  /* Pictures and MP4 videos go where the PSP finds them (unless sorting is
   * off in Settings); everything else, of any type, goes to the save folder. */
  kind = kdc_kind_of(name);
  if (kdc_storage_dir(kind, dir, sizeof(dir)) != 0) {
    kind = KDC_KIND_OTHER;
    if (kdc_storage_dir(kind, dir, sizeof(dir)) != 0) { ui_msg("No folder to save into"); return -1; }
  }
  unique_path(dir, name, path, sizeof(path));
  kdc_conn_init(&c);
  msg[0] = 0;

  xfer_start(&x, l, 0, name, size, path, RECV_PHASES, 8);
  x.on_packet = keep_packet;
  kdc_conn_set_abort(&c, xfer_abort_cb, &x);
  {
    char first[260];
    kdc_path_join(dir, name, first, sizeof(first));
    if (strcmp(first, path) != 0)
      xfer_note(&x, "A file with this name exists: saving under a new name");
    else if (kind != KDC_KIND_OTHER && kdc_storage_sort_enabled())
      xfer_note(&x, "%s are saved where the PSP shows them",
                kind == KDC_KIND_PICTURE ? "Pictures" : "Videos");
  }
  snprintf(info, sizeof(info), "data port %d", port);
  xfer_phase(&x, R_OFFER, info);

  /* Accept: automatic or ask. */
  if (kdc_setting_int("confirm", 0)) {
    int a;
    xfer_phase(&x, R_ACCEPT, "asking");
    a = xfer_ask(&x, "Accept this file?  X = yes  O = no", ASK_MS);
    if (a != 1) {
      if (a == 0) snprintf(msg, sizeof(msg), "You rejected the file");
      else if (!x.reason) snprintf(msg, sizeof(msg), "No answer: file not accepted");
      goto finish;
    }
    xfer_phase(&x, R_ACCEPT, "accepted by you");
  } else {
    xfer_phase(&x, R_ACCEPT, "automatic (see Settings)");
  }

  xfer_phase(&x, R_CREATE, NULL);
  out = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
  if (out < 0) {
    snprintf(msg, sizeof(msg), "Cannot create file (0x%08X): check the save folder", (unsigned)out);
    goto finish;
  }
  if (size == 0) { ok = 1; goto finish; }
  buf = (unsigned char *)malloc(CHUNK);
  if (!buf) { snprintf(msg, sizeof(msg), "Out of memory"); goto finish; }

  xfer_phase(&x, R_CONNECT, NULL);
  xfer_status(&x, "Connecting to %s port %d", l->ip, port);
  fd = kdc_sock_tcp_connect_payload(l->ip, port, CONNECT_MS, xfer_abort_cb, &x);
  kdc_log("payload connect %s:%d = %d (size %llu)", l->ip, port, fd, size);
  if (fd < 0) {
    if (!x.reason) snprintf(msg, sizeof(msg), "Could not open the data connection to %s:%d", l->ip, port);
    goto finish;
  }

  /* Payload channel: we opened the TCP connection, so we are the TLS client. */
  xfer_phase(&x, R_TLS, NULL);
  xfer_status(&x, "TLS handshake (we are the client)");
  t_hs = now_us();
  rc = kdc_conn_handshake(&c, fd, 0, TLS_MS);
  fd = -1;                       /* owned by c from here on */
  log_handshake(&c, "client", t_hs, rc);
  if (rc != 0) {
    if (rc == -1) strcpy(err, "timeout"); else kdc_tls_errstr(rc, err, sizeof(err));
    kdc_log("data TLS (client) failed: %d", rc);
    if (!x.reason) snprintf(msg, sizeof(msg), "TLS failed: %.70s", err);
    goto finish;
  }
  xfer_phase(&x, R_CERT, NULL);
  if (!same_cert(&c, l)) { snprintf(msg, sizeof(msg), "Data connection certificate does not match the paired device"); goto finish; }

  xfer_phase(&x, R_DATA, NULL);
  xfer_status(&x, "Receiving...");
  /* A second thread writes to the memory stick while this one keeps reading
   * and decrypting. If the ring cannot be had, writes are done in place. */
  wr = kdc_wr_open(out, WRITE_RING);
  kdc_log("diag recv: write-behind ring %s", wr ? "in use" : "NOT available (writing in place)");
  last_data = mono_ms();
  xd_start(&dg, &x, &c);
  while (got < size) {
    size_t want = (size - got > CHUNK) ? CHUNK : (size_t)(size - got);
    int r;
    unsigned long long t_a, t_b;
    xd_tick(&dg, &x, &c, 0);
    if (xfer_service(&x)) break;
    t_a = now_us();
    r = kdc_conn_read(&c, buf, want, 100);
    t_b = now_us();
    if (r > 0) xd_add_net(&dg, t_b - t_a); else dg.net_us += t_b - t_a;
    if (r > 0) {
      if (wr) {
        int w = kdc_wr_put(wr, buf, (size_t)r, xfer_abort_cb, &x);
        if (w == -2) break;                       /* stopped: x.reason is set */
        if (w < 0) {
          snprintf(msg, sizeof(msg), "Write failed (memory stick full or removed?)");
          break;
        }
      } else if (sceIoWrite(out, buf, (unsigned int)r) != r) {
        snprintf(msg, sizeof(msg), "Write failed (memory stick full or removed?)");
        break;
      }
      xd_add_io(&dg, now_us() - t_b);
      got += (unsigned long long)r;
      last_data = mono_ms();
      xfer_progress(&x, got);
    } else if (r < 0) {
      break;
    } else if (mono_ms() - last_data > IDLE_LIMIT_MS) {
      snprintf(msg, sizeof(msg), "Device stopped sending for %d s", IDLE_LIMIT_MS / 1000);
      break;
    }
  }
  xfer_progress(&x, got);
  xd_tick(&dg, &x, &c, 1);
  kdc_log("diag recv total: %llu of %llu bytes, data phase %llu ms", got, size,
          x.data_t0 ? mono_ms() - x.data_t0 : 0ULL);
  if (got == size) {
    xfer_phase(&x, R_SAVE, wr ? "writing the last data" : NULL);
    ok = 1;
    if (wr) {
      int w = kdc_wr_finish(wr, xfer_abort_cb, &x);
      if (w != 0) {
        ok = 0;
        if (w == -1) snprintf(msg, sizeof(msg), "Write failed (memory stick full or removed?)");
      }
    }
  } else if (!x.reason && !msg[0]) {
    snprintf(msg, sizeof(msg), "Connection closed early: got %u of %u bytes", (unsigned)got, (unsigned)size);
  }

finish:
  kdc_conn_close(&c);
  if (fd >= 0) kdc_sock_close(fd);
  kdc_wr_close(wr);               /* before the file is closed */
  if (out >= 0) sceIoClose(out);
  free(buf);
  if (!ok && out >= 0) sceIoRemove(path);       /* never keep a partial file */
  if (ok) {
    char sz[24];
    snprintf(sz, sizeof(sz), "%u KB", (unsigned)((size + 1023) >> 10));
    snprintf(msg, sizeof(msg), "Saved %s: %.60s", sz, path);
    xfer_note(&x, "Saved in %.60s", dir);
  } else if (out >= 0 || x.reason) {
    if (msg[0] == 0 && !x.reason) snprintf(msg, sizeof(msg), "Failed");
    xfer_note(&x, "Partial file removed");
  }
  xfer_finish(&x, ok, msg);
  ui_msg("%s %.40s", ok ? "Received" : "Receive failed:", name);
  return ok ? 0 : -1;
}

static void save_text(const char *base, const char *text)
{
  char path[320], dir[200];
  if (kdc_storage_dir(KDC_KIND_OTHER, dir, sizeof(dir)) != 0) { ui_msg("No folder to save into"); return; }
  unique_path(dir, base, path, sizeof(path));
  if (kdc_write_file(path, text, strlen(text)) == 0)
    ui_msg("Saved shared text in %.60s", dir);
  else
    ui_msg("Could not save shared text");
}

void kdc_share_handle(kdc_link *l, cJSON *pkt)
{
  cJSON *type = cJSON_GetObjectItemCaseSensitive(pkt, "type");
  cJSON *body = cJSON_GetObjectItemCaseSensitive(pkt, "body");
  cJSON *v;

  if (!cJSON_IsString(type) || !cJSON_IsObject(body)) return;

  if (strcmp(type->valuestring, "kdeconnect.share.request.update") == 0) {
    v = cJSON_GetObjectItemCaseSensitive(body, "numberOfFiles");
    if (cJSON_IsNumber(v) && v->valuedouble > 1)
      ui_msg("Incoming: %d files", (int)v->valuedouble);
    return;
  }
  if (strcmp(type->valuestring, "kdeconnect.share.request") != 0) return;

  v = cJSON_GetObjectItemCaseSensitive(body, "filename");
  if (cJSON_IsString(v)) {
    cJSON *size = cJSON_GetObjectItemCaseSensitive(pkt, "payloadSize");
    cJSON *info = cJSON_GetObjectItemCaseSensitive(pkt, "payloadTransferInfo");
    cJSON *port = cJSON_IsObject(info) ? cJSON_GetObjectItemCaseSensitive(info, "port") : NULL;
    if (!cJSON_IsNumber(size) || size->valuedouble < 0 ||
        !cJSON_IsNumber(port) || port->valuedouble < 1 || port->valuedouble > 65535) {
      ui_msg("Ignored malformed file offer");
      return;
    }
    receive_payload(l, v->valuestring, (unsigned long long)size->valuedouble,
                    (int)port->valuedouble);
    return;
  }
  v = cJSON_GetObjectItemCaseSensitive(body, "text");
  if (cJSON_IsString(v)) { save_text("shared-text.txt", v->valuestring); return; }
  v = cJSON_GetObjectItemCaseSensitive(body, "url");
  if (cJSON_IsString(v)) { save_text("shared-url.txt", v->valuestring); return; }
}

/* ---- send ------------------------------------------------------------------- */

static const char *const SEND_PHASES[] = {
  "Read file",
  "Open data port",
  "Send offer to device",
  "Wait for device to accept",
  "Secure channel (TLS)",
  "Verify device certificate",
  "Send data",
  "Flush and close",
};
enum { S_READ, S_PORT, S_OFFER, S_WAIT, S_TLS, S_CERT, S_DATA, S_CLOSE };

int kdc_share_send_file(kdc_link *l, const char *path)
{
  SceIoStat st;
  SceUID in = -1;
  kdc_conn c;
  kdc_xfer x;
  xdiag dg;
  unsigned long long t_hs;
  unsigned char *buf = NULL;
  unsigned long long size = 0, sent = 0, t0;
  const char *name = base_of(path);
  char peer_ip[16], err[80], msg[100], info[48];
  int lfd = -1, port = 0, fd = -1, rc, ok = 0;
  cJSON *body = NULL, *root, *info_obj;

  if (!l->up || l->pair != KDC_PAIRED) { ui_msg("Pair with the device first"); return -1; }
  if (sceIoGetstat(path, &st) >= 0) size = (unsigned long long)st.st_size;

  kdc_conn_init(&c);
  msg[0] = 0;
  xfer_start(&x, l, 1, name, size, path, SEND_PHASES, 8);
  x.on_packet = keep_packet;
  kdc_conn_set_abort(&c, xfer_abort_cb, &x);
  xfer_note(&x, "%.20s chooses where the file is stored", l->peer.name);

  xfer_phase(&x, S_READ, NULL);
  if (sceIoGetstat(path, &st) < 0) { snprintf(msg, sizeof(msg), "Cannot read file information"); goto done; }
  in = sceIoOpen(path, PSP_O_RDONLY, 0);
  if (in < 0) { snprintf(msg, sizeof(msg), "Cannot open the file (0x%08X)", (unsigned)in); goto done; }
  buf = (unsigned char *)malloc(CHUNK);
  if (!buf) { snprintf(msg, sizeof(msg), "Out of memory"); goto done; }

  xfer_phase(&x, S_PORT, NULL);
  lfd = kdc_sock_tcp_listen(KDC_PAYLOAD_FIRST, KDC_PAYLOAD_LAST, &port);
  if (lfd < 0) { snprintf(msg, sizeof(msg), "No free data port in %d-%d", KDC_PAYLOAD_FIRST, KDC_PAYLOAD_LAST); goto done; }
  snprintf(info, sizeof(info), "listening on %d", port);
  xfer_phase(&x, S_PORT, info);

  xfer_phase(&x, S_OFFER, NULL);
  root = kdc_packet_new("kdeconnect.share.request", &body);
  info_obj = cJSON_CreateObject();
  if (!root || !info_obj) { cJSON_Delete(root); cJSON_Delete(info_obj); snprintf(msg, sizeof(msg), "Out of memory"); goto done; }
  cJSON_AddStringToObject(body, "filename", name);
  cJSON_AddNumberToObject(body, "numberOfFiles", 1);
  cJSON_AddNumberToObject(body, "totalPayloadSize", (double)size);
  cJSON_AddNumberToObject(root, "payloadSize", (double)size);
  cJSON_AddNumberToObject(info_obj, "port", port);
  cJSON_AddItemToObject(root, "payloadTransferInfo", info_obj);
  if (kdc_link_send(l, root) != 0) { snprintf(msg, sizeof(msg), "Could not send the offer: link write failed"); goto done; }

  /* Wait for the peer to connect to our data port. */
  xfer_phase(&x, S_WAIT, NULL);
  xfer_status(&x, "Waiting for %.30s to connect (up to %d s)", l->peer.name, WAIT_PEER_MS / 1000);
  t0 = mono_ms();
  for (;;) {
    int w;
    if (xfer_service(&x)) goto done;
    w = kdc_sock_wait_read(lfd, 100);
    if (w > 0) {
      fd = kdc_sock_accept(lfd, peer_ip);
      if (fd >= 0 && strcmp(peer_ip, l->ip) == 0) { kdc_sock_payload_buffers(fd, 0); break; }
      kdc_sock_close(fd);
      fd = -1;
    }
    if (mono_ms() - t0 > WAIT_PEER_MS) { snprintf(msg, sizeof(msg), "%.30s did not accept the file in time", l->peer.name); goto done; }
  }

  /* Payload channel: the peer opened the TCP connection, we are TLS server. */
  xfer_phase(&x, S_TLS, NULL);
  xfer_status(&x, "TLS handshake (we are the server)");
  t_hs = now_us();
  rc = kdc_conn_handshake(&c, fd, 1, TLS_MS);
  fd = -1;                       /* owned by c from here on */
  log_handshake(&c, "server", t_hs, rc);
  if (rc != 0) {
    if (rc == -1) strcpy(err, "timeout"); else kdc_tls_errstr(rc, err, sizeof(err));
    kdc_log("data TLS (server) failed: %d", rc);
    if (!x.reason) snprintf(msg, sizeof(msg), "TLS failed: %.70s", err);
    goto done;
  }
  xfer_phase(&x, S_CERT, NULL);
  if (!same_cert(&c, l)) { snprintf(msg, sizeof(msg), "Data connection certificate does not match the paired device"); goto done; }

  xfer_phase(&x, S_DATA, NULL);
  xfer_status(&x, "Sending...");
  /* From here the socket never blocks inside send(): every write returns after
   * at most a few KB, so the loop below (and xfer_service with it) keeps
   * running however slowly the other device takes the data. */
  kdc_conn_nonblocking_send(&c);
  xd_start(&dg, &x, &c);
  while (sent < size) {
    size_t want = (size - sent > CHUNK) ? CHUNK : (size_t)(size - sent);
    int r;
    unsigned long long t_a, t_b, t_c;
    xd_tick(&dg, &x, &c, 0);
    if (xfer_service(&x)) break;
    t_a = now_us();
    r = sceIoRead(in, buf, (unsigned int)want);
    t_b = now_us();
    xd_add_io(&dg, t_b - t_a);
    if (r <= 0) { snprintf(msg, sizeof(msg), "Read error on the file"); break; }
    r = kdc_conn_write(&c, buf, (size_t)r);
    t_c = now_us();
    xd_add_net(&dg, t_c - t_b);
    if (r < 0) {
      if (!x.reason) snprintf(msg, sizeof(msg), "Connection lost while sending (device stopped reading)");
      break;
    }
    sent += (unsigned long long)r;
    xfer_progress(&x, sent);
  }
  xfer_progress(&x, sent);
  xd_tick(&dg, &x, &c, 1);
  kdc_log("diag send total: %llu of %llu bytes, data phase %llu ms", sent, size,
          x.data_t0 ? mono_ms() - x.data_t0 : 0ULL);
  if (sent == size && !x.reason) {
    xfer_phase(&x, S_CLOSE, NULL);
    ok = 1;
  }

done:
  kdc_conn_close(&c);          /* also closes the accepted fd */
  if (fd >= 0) kdc_sock_close(fd);
  kdc_sock_close(lfd);
  if (in >= 0) sceIoClose(in);
  free(buf);
  if (ok) snprintf(msg, sizeof(msg), "Sent %u KB to %.40s", (unsigned)((size + 1023) >> 10), l->peer.name);
  else if (!x.reason && !msg[0]) snprintf(msg, sizeof(msg), "Failed");
  xfer_finish(&x, ok, msg);
  ui_msg("%s %.40s", ok ? "Sent" : "Send failed:", name);
  return ok ? 0 : -1;
}
