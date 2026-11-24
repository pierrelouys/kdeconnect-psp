#include "kdc_share.h"

#include "kdc_net.h"
#include "kdc_store.h"
#include "kdc_storage.h"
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

static unsigned long long mono_ms(void)
{
  return sceKernelGetSystemTimeWide() / 1000ULL;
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
  out[o] = 0;
  if (o == 0) strcpy(out, "file.bin");
}

static void unique_path(const char *dir, const char *name, char *out, size_t n)
{
  const char *dot = strrchr(name, '.');
  size_t base_len = (dot && dot != name) ? (size_t)(dot - name) : strlen(name);
  const char *ext = (dot && dot != name) ? dot : "";
  int i = 1;
  snprintf(out, n, "%s/%s", dir, name);
  while (kdc_file_exists(out) && i < 1000) {
    snprintf(out, n, "%s/%.*s_%d%s", dir, (int)base_len, name, i, ext);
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

static int receive_payload(kdc_link *l, const char *wire_name,
                           unsigned long long size, int port)
{
  char name[128], path[320], dir[200], err[80];
  kdc_kind kind;
  kdc_conn c;
  SceUID out = -1;
  unsigned char *buf = NULL;
  unsigned long long got = 0, last_data;
  int fd, rc, ok = 0, cancelled = 0;

  sanitize_name(wire_name, name, sizeof(name));
  /* Pictures and MP4 videos go where the PSP finds them; everything else
   * (any type at all) goes to the separate folder next to the app. */
  kind = kdc_kind_of(name);
  if (kdc_storage_dir(kind, dir, sizeof(dir)) != 0) {
    kind = KDC_KIND_OTHER;
    if (kdc_storage_dir(kind, dir, sizeof(dir)) != 0) { ui_msg("No folder to save into"); return -1; }
  }
  unique_path(dir, name, path, sizeof(path));
  kdc_conn_init(&c);

  ui_msg("Receiving %.44s", name);
  out = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
  if (out < 0) { ui_msg("Cannot create %.40s", path); return -1; }

  if (size == 0) { sceIoClose(out); ui_msg("Received empty file %.40s", name); ui_msg("Saved in %.64s", dir); return 0; }

  buf = (unsigned char *)malloc(CHUNK);
  if (!buf) goto fail;

  fd = kdc_sock_tcp_connect(l->ip, port, CONNECT_MS);
  kdc_log("payload connect %s:%d = %d (size %llu)", l->ip, port, fd, size);
  if (fd < 0) { ui_msg("Could not open data connection"); goto fail; }
  /* Payload channel: we opened the TCP connection, so we are the TLS client. */
  rc = kdc_conn_handshake(&c, fd, 0, TLS_MS);
  if (rc != 0) {
    if (rc == -1) strcpy(err, "timeout"); else kdc_tls_errstr(rc, err, sizeof(err));
    kdc_log("data TLS (client) failed: %d", rc);
    ui_msg("Data TLS failed: %.50s", err);
    goto fail;
  }
  if (!same_cert(&c, l)) { ui_msg("Data connection certificate mismatch"); goto fail; }

  ui_progress("Receiving", name, 0, size);
  last_data = mono_ms();
  while (got < size) {
    size_t want = (size - got > CHUNK) ? CHUNK : (size_t)(size - got);
    int r = kdc_conn_read(&c, buf, want, 200);
    if (r > 0) {
      if (sceIoWrite(out, buf, (unsigned int)r) != r) {
        ui_msg("Write failed (memory stick full?)");
        goto fail;
      }
      got += (unsigned long long)r;
      last_data = mono_ms();
      ui_progress("Receiving", name, got, size);
    } else if (r < 0) {
      break;
    } else if (mono_ms() - last_data > IDLE_LIMIT_MS) {
      break;
    }
    if (ui_cancel_held()) { cancelled = 1; break; }
  }
  ok = (got == size);
  if (!ok) {
    if (cancelled) ui_msg("Cancelled"); else ui_msg("Transfer incomplete (%u of %u bytes)",
                                                    (unsigned)got, (unsigned)size);
  }

fail:
  kdc_conn_close(&c);
  if (out >= 0) sceIoClose(out);
  free(buf);
  if (ok) {
    ui_msg("Received %.40s (%u KB)", name, (unsigned)(size >> 10));
    ui_msg("Saved in %.64s", dir);
  } else {
    sceIoRemove(path);
  }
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

int kdc_share_send_file(kdc_link *l, const char *path)
{
  SceIoStat st;
  SceUID in = -1;
  kdc_conn c;
  unsigned char *buf = NULL;
  unsigned long long size, sent = 0, t0;
  const char *name = base_of(path);
  char peer_ip[16], err[80];
  int lfd = -1, port = 0, fd = -1, rc, ok = 0;
  cJSON *body = NULL, *root, *info;

  if (!l->up || l->pair != KDC_PAIRED) { ui_msg("Pair with the device first"); return -1; }
  if (sceIoGetstat(path, &st) < 0) { ui_msg("Cannot read %.40s", name); return -1; }
  size = (unsigned long long)st.st_size;
  in = sceIoOpen(path, PSP_O_RDONLY, 0);
  if (in < 0) { ui_msg("Cannot open %.40s", name); return -1; }

  kdc_conn_init(&c);
  buf = (unsigned char *)malloc(CHUNK);
  lfd = kdc_sock_tcp_listen(KDC_PAYLOAD_FIRST, KDC_PAYLOAD_LAST, &port);
  if (!buf || lfd < 0) { ui_msg("No free data port"); goto done; }

  root = kdc_packet_new("kdeconnect.share.request", &body);
  info = cJSON_CreateObject();
  if (!root || !info) { cJSON_Delete(root); cJSON_Delete(info); goto done; }
  cJSON_AddStringToObject(body, "filename", name);
  cJSON_AddNumberToObject(body, "numberOfFiles", 1);
  cJSON_AddNumberToObject(body, "totalPayloadSize", (double)size);
  cJSON_AddNumberToObject(root, "payloadSize", (double)size);
  cJSON_AddNumberToObject(info, "port", port);
  cJSON_AddItemToObject(root, "payloadTransferInfo", info);
  if (kdc_link_send(l, root) != 0) { ui_msg("Link write failed"); goto done; }
  ui_msg("Offering %.40s, waiting for the device...", name);

  /* Wait for the peer to connect to our data port. */
  t0 = mono_ms();
  for (;;) {
    int w = kdc_sock_wait_read(lfd, 200);
    if (w > 0) {
      fd = kdc_sock_accept(lfd, peer_ip);
      if (fd >= 0 && strcmp(peer_ip, l->ip) == 0) break;
      kdc_sock_close(fd);
      fd = -1;
    }
    if (ui_cancel_held()) { ui_msg("Cancelled"); goto done; }
    if (mono_ms() - t0 > WAIT_PEER_MS) { ui_msg("Device did not accept the file"); goto done; }
  }

  /* Payload channel: the peer opened the TCP connection, we are TLS server. */
  rc = kdc_conn_handshake(&c, fd, 1, TLS_MS);
  if (rc != 0) {
    if (rc == -1) strcpy(err, "timeout"); else kdc_tls_errstr(rc, err, sizeof(err));
    kdc_log("data TLS (server) failed: %d", rc);
    ui_msg("Data TLS failed: %.50s", err);
    goto done;
  }
  if (!same_cert(&c, l)) { ui_msg("Data connection certificate mismatch"); goto done; }

  ui_progress("Sending", name, 0, size);
  while (sent < size) {
    size_t want = (size - sent > CHUNK) ? CHUNK : (size_t)(size - sent);
    int r = sceIoRead(in, buf, (unsigned int)want);
    if (r <= 0) { ui_msg("Read error on %.40s", name); break; }
    if (kdc_conn_write(&c, buf, (size_t)r) < 0) { ui_msg("Connection lost while sending"); break; }
    sent += (unsigned long long)r;
    ui_progress("Sending", name, sent, size);
    if (ui_cancel_held()) { ui_msg("Cancelled"); break; }
  }
  ok = (sent == size);

done:
  kdc_conn_close(&c);          /* also closes the accepted fd */
  kdc_sock_close(lfd);
  if (in >= 0) sceIoClose(in);
  free(buf);
  if (ok) ui_msg("Sent %.40s (%u KB)", name, (unsigned)(size >> 10));
  return ok ? 0 : -1;
}
