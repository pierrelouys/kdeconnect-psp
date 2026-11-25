#include "kdc_link.h"

#include "kdc_net.h"
#include "kdc_store.h"
#include "ui.h"
#include "kdc_log.h"

#include <pspkernel.h>
#include <psprtc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/socket.h>

#define RX_MAX            (32 * 1024)
#define PLAIN_ID_MAX      8192
#define PAIR_TIMEOUT_MS   30000
#define HANDSHAKE_MS      20000

/* ---- node state ---------------------------------------------------------- */

static char g_id[KDC_ID_MAX];
static char g_name[64];
static int  g_udp = -1, g_tcp = -1, g_tcp_port = 0;
static char g_bcast[16] = "255.255.255.255";
static char g_peers[8][16];
static int  g_peer_count = 0;
static kdc_node_stats g_stats;

static unsigned long long mono_ms(void)
{
  return sceKernelGetSystemTimeWide() / 1000ULL;
}

static double epoch_ms(void)
{
  u64 tick = 0;
  sceRtcGetCurrentTick(&tick);
  /* PSP ticks are microseconds since 0001-01-01; Unix epoch is 62135596800 s
   * after that. */
  if (tick < 62135596800ULL * 1000000ULL) return 0.0;
  return (double)((tick - 62135596800ULL * 1000000ULL) / 1000ULL);
}

cJSON *kdc_packet_new(const char *type, cJSON **body_out)
{
  cJSON *root = cJSON_CreateObject();
  cJSON *body = cJSON_CreateObject();
  if (!root || !body) { cJSON_Delete(root); cJSON_Delete(body); return NULL; }
  cJSON_AddNumberToObject(root, "id", epoch_ms());
  cJSON_AddStringToObject(root, "type", type);
  cJSON_AddItemToObject(root, "body", body);
  if (body_out) *body_out = body;
  return root;
}

/* Serialises with the trailing newline that frames packets. */
static char *packet_line(cJSON *root, size_t *len)
{
  char *s = cJSON_PrintUnformatted(root);
  char *line;
  size_t n;
  if (!s) return NULL;
  n = strlen(s);
  line = (char *)malloc(n + 2);
  if (line) {
    memcpy(line, s, n);
    line[n] = '\n';
    line[n + 1] = 0;
    *len = n + 1;
  }
  cJSON_free(s);
  return line;
}

static char *identity_line(int with_port, size_t *len)
{
  static const char *in_caps[]  = { "kdeconnect.share.request",
                                    "kdeconnect.share.request.update" };
  static const char *out_caps[] = { "kdeconnect.share.request" };
  cJSON *body = NULL;
  cJSON *root = kdc_packet_new("kdeconnect.identity", &body);
  char *line;
  if (!root) return NULL;
  cJSON_AddStringToObject(body, "deviceId", g_id);
  cJSON_AddStringToObject(body, "deviceName", g_name);
  cJSON_AddStringToObject(body, "deviceType", "phone");
  cJSON_AddNumberToObject(body, "protocolVersion", KDC_PROTOCOL_VERSION);
  cJSON_AddItemToObject(body, "incomingCapabilities",
                        cJSON_CreateStringArray(in_caps, 2));
  cJSON_AddItemToObject(body, "outgoingCapabilities",
                        cJSON_CreateStringArray(out_caps, 1));
  if (with_port) cJSON_AddNumberToObject(body, "tcpPort", g_tcp_port);
  line = packet_line(root, len);
  cJSON_Delete(root);
  return line;
}

static int parse_identity(const char *text, kdc_peer_info *out)
{
  cJSON *root = cJSON_Parse(text);
  cJSON *type, *body, *v;
  int ok = 0;
  if (!root) return 0;
  type = cJSON_GetObjectItemCaseSensitive(root, "type");
  body = cJSON_GetObjectItemCaseSensitive(root, "body");
  if (!cJSON_IsString(type) || strcmp(type->valuestring, "kdeconnect.identity") != 0 ||
      !cJSON_IsObject(body))
    goto done;

  memset(out, 0, sizeof(*out));
  v = cJSON_GetObjectItemCaseSensitive(body, "deviceId");
  if (!cJSON_IsString(v) || !kdc_id_valid(v->valuestring) ||
      strlen(v->valuestring) >= KDC_ID_MAX)
    goto done;
  strcpy(out->id, v->valuestring);

  v = cJSON_GetObjectItemCaseSensitive(body, "deviceName");
  if (cJSON_IsString(v)) {
    strncpy(out->name, v->valuestring, sizeof(out->name) - 1);
  } else {
    strcpy(out->name, "device");
  }
  v = cJSON_GetObjectItemCaseSensitive(body, "protocolVersion");
  out->version = cJSON_IsNumber(v) ? (int)v->valuedouble : 0;
  v = cJSON_GetObjectItemCaseSensitive(body, "tcpPort");
  out->tcp_port = cJSON_IsNumber(v) ? (int)v->valuedouble : KDC_PORT_FIRST;
  if (out->tcp_port < 1 || out->tcp_port > 65535) out->tcp_port = KDC_PORT_FIRST;
  ok = 1;
done:
  cJSON_Delete(root);
  return ok;
}

/* ---- node ----------------------------------------------------------------- */

int kdc_node_start(const char *id, const char *name,
                   const char *ip, const char *mask)
{
  strncpy(g_id, id, sizeof(g_id) - 1);
  strncpy(g_name, name, sizeof(g_name) - 1);
  kdc_net_broadcast_addr(ip, mask, g_bcast);
  g_peer_count = kdc_peers_load(g_peers, 8);

  g_tcp = kdc_sock_tcp_listen(KDC_PORT_FIRST, KDC_PORT_LAST, &g_tcp_port);
  if (g_tcp < 0) return -1;
  memset(&g_stats, 0, sizeof(g_stats));
  g_udp = kdc_sock_udp(KDC_PORT_FIRST); /* may fail; TCP side still works */
  g_stats.udp_open = g_udp >= 0;
  if (g_udp < 0) kdc_log("udp bind on %d failed (%d): discovery by broadcast will not work", KDC_PORT_FIRST, g_udp);
  return 0;
}

void kdc_node_stop(void)
{
  kdc_sock_close(g_udp);
  kdc_sock_close(g_tcp);
  g_udp = g_tcp = -1;
}

int kdc_node_tcp_port(void) { return g_tcp_port; }

int kdc_node_announce(void)
{
  size_t n = 0;
  char *line;
  int i, ok = 0, r;
  if (g_udp < 0) return 0;
  line = identity_line(1, &n);
  if (!line) return 0;
  r = kdc_sock_sendto(g_udp, "255.255.255.255", KDC_PORT_FIRST, line, n);
  g_stats.last_send_rc = r;
  if (r >= 0) ok++;
  if (strcmp(g_bcast, "255.255.255.255") != 0) {
    r = kdc_sock_sendto(g_udp, g_bcast, KDC_PORT_FIRST, line, n);
    if (r >= 0) ok++;
    else if (g_stats.last_send_rc >= 0) g_stats.last_send_rc = r;
  }
  for (i = 0; i < g_peer_count; ++i)
    if (kdc_sock_sendto(g_udp, g_peers[i], KDC_PORT_FIRST, line, n) >= 0) ok++;
  free(line);
  g_stats.announces++;
  return ok;
}

void kdc_node_get_stats(kdc_node_stats *out)
{
  *out = g_stats;
}

int kdc_node_poll_udp(kdc_peer_info *out, char ip[16])
{
  char buf[4096];
  int r;
  if (g_udp < 0) return 0;
  if (kdc_sock_wait_read(g_udp, 0) <= 0) return 0;
  r = kdc_sock_recvfrom(g_udp, buf, sizeof(buf) - 1, ip);
  if (r <= 0) return 0;
  buf[r] = 0;
  if (!parse_identity(buf, out)) { g_stats.heard_junk++; return 0; }
  if (strcmp(out->id, g_id) == 0) { g_stats.heard_own++; return 0; }  /* our own broadcast */
  g_stats.heard_other++;
  strncpy(g_stats.last_name, out->name, sizeof(g_stats.last_name) - 1);
  g_stats.last_name[sizeof(g_stats.last_name) - 1] = 0;
  strncpy(g_stats.last_ip, ip, sizeof(g_stats.last_ip) - 1);
  g_stats.last_ip[sizeof(g_stats.last_ip) - 1] = 0;
  g_stats.last_version = out->version;
  if (out->version < 6) { g_stats.heard_old++; return 0; }                /* pre-TLS protocol */
  return 1;
}

int kdc_node_poll_accept(int *fd, char ip[16])
{
  if (g_tcp < 0) return 0;
  if (kdc_sock_wait_read(g_tcp, 0) <= 0) return 0;
  *fd = kdc_sock_accept(g_tcp, ip);
  return *fd >= 0;
}

/* ---- link ------------------------------------------------------------------ */

void kdc_link_init(kdc_link *l)
{
  memset(l, 0, sizeof(*l));
  kdc_conn_init(&l->conn);
}

void kdc_link_close(kdc_link *l)
{
  kdc_conn_close(&l->conn);
  free(l->pinned);
  free(l->rx);
  l->pinned = NULL;
  l->rx = NULL;
  l->rx_len = l->pinned_len = 0;
  l->up = 0;
  l->pair = KDC_PAIR_NONE;
}

static int send_plain(int fd, const char *buf, size_t n)
{
  size_t off = 0;
  while (off < n) {
    int r = (int)send(fd, buf + off, n - off, 0);
    if (r <= 0) return -1;
    off += (size_t)r;
  }
  return 0;
}

/* Handshake + identity/pinning checks shared by both directions. */
static int link_finish(kdc_link *l, int fd, const char *ip,
                       const kdc_peer_info *peer, int as_server)
{
  char cn[KDC_ID_MAX], err[80];
  const unsigned char *der;
  size_t der_len = 0;
  unsigned char *stored = NULL;
  size_t stored_len = 0;
  int rc;

  kdc_link_init(l);
  l->peer = *peer;
  strncpy(l->ip, ip, sizeof(l->ip) - 1);

  rc = kdc_conn_handshake(&l->conn, fd, as_server, HANDSHAKE_MS);
  if (rc != 0) {
    if (rc == -1) strcpy(err, "timeout");
    else kdc_tls_errstr(rc, err, sizeof(err));
    kdc_log("TLS handshake (%s) with %s failed: %d (-0x%04X)", as_server ? "server" : "client", ip, rc, (unsigned)-rc);
    ui_msg("TLS handshake failed: %.40s", err);
    kdc_link_close(l);
    return -1;
  }

  /* The certificate's CN must be the device id announced in the identity. */
  if (kdc_conn_peer_cn(&l->conn, cn, sizeof(cn)) != 0 || strcmp(cn, peer->id) != 0) {
    ui_msg("Rejected %.30s: certificate does not match device id", peer->name);
    kdc_link_close(l);
    return -2;
  }
  der = kdc_conn_peer_der(&l->conn, &der_len);
  if (!der || der_len == 0) {
    ui_msg("Rejected %.30s: no certificate", peer->name);
    kdc_link_close(l);
    return -3;
  }
  l->pinned = (unsigned char *)malloc(der_len);
  if (!l->pinned) { kdc_link_close(l); return -4; }
  memcpy(l->pinned, der, der_len);
  l->pinned_len = der_len;

  if (kdc_trust_load(peer->id, &stored, &stored_len) == 0) {
    int same = (stored_len == der_len && memcmp(stored, der, der_len) == 0);
    free(stored);
    if (!same) {
      ui_msg("%.28s: certificate changed. Delete paired/%.8s*.der to re-pair",
             peer->name, peer->id);
      kdc_link_close(l);
      return -5;
    }
    l->pair = KDC_PAIRED;
  }

  l->rx = (char *)malloc(RX_MAX);
  if (!l->rx) { kdc_link_close(l); return -6; }
  l->rx_len = 0;
  l->up = 1;
  kdc_log("link up with %s (%s), paired=%d", peer->name, peer->id, l->pair == KDC_PAIRED);
  return 0;
}

int kdc_link_connect_out(kdc_link *l, const kdc_peer_info *peer, const char *ip)
{
  size_t n = 0;
  char *line;
  int fd;

  fd = kdc_sock_tcp_connect(ip, peer->tcp_port, 6000, NULL, NULL);
  kdc_log("tcp connect %s:%d = %d", ip, peer->tcp_port, fd);
  if (fd < 0) return -1;
  line = identity_line(0, &n);
  if (!line || send_plain(fd, line, n) != 0) {
    free(line);
    kdc_sock_close(fd);
    return -2;
  }
  free(line);
  /* The side that opened the TCP connection is the TLS *server*. */
  return link_finish(l, fd, ip, peer, 1);
}

int kdc_link_accept_in(kdc_link *l, int fd, const char *ip)
{
  char *buf = (char *)malloc(PLAIN_ID_MAX);
  size_t used = 0;
  kdc_peer_info peer;
  unsigned long long deadline = mono_ms() + 5000;
  char *nl = NULL;

  if (!buf) { kdc_sock_close(fd); return -1; }
  while (!nl && used < PLAIN_ID_MAX - 1 && mono_ms() < deadline) {
    int w = kdc_sock_wait_read(fd, 200);
    int r;
    if (w < 0) break;
    if (w == 0) continue;
    r = (int)recv(fd, buf + used, PLAIN_ID_MAX - 1 - used, 0);
    if (r <= 0) break;
    used += (size_t)r;
    buf[used] = 0;
    nl = strchr(buf, '\n');
  }
  if (!nl) { free(buf); kdc_sock_close(fd); return -2; }
  *nl = 0;
  if (!parse_identity(buf, &peer) || strcmp(peer.id, g_id) == 0) {
    free(buf);
    kdc_sock_close(fd);
    return -3;
  }
  free(buf);
  /* The side that accepted the TCP connection is the TLS *client*. */
  return link_finish(l, fd, ip, &peer, 0);
}

int kdc_link_send(kdc_link *l, cJSON *root)
{
  size_t n = 0;
  char *line;
  int rc;
  if (!l->up || !root) { cJSON_Delete(root); return -1; }
  line = packet_line(root, &n);
  cJSON_Delete(root);
  if (!line) return -1;
  rc = kdc_conn_write(&l->conn, line, n);
  free(line);
  return rc < 0 ? rc : 0;
}

/* Returns 1 with a malloc'd line, 0 if none yet, <0 on failure. */
static int read_line(kdc_link *l, int wait_ms, char **line)
{
  int tries = 0;
  for (;;) {
    char *nl = (char *)memchr(l->rx, '\n', l->rx_len);
    int r;
    if (nl) {
      size_t n = (size_t)(nl - l->rx);
      char *out = (char *)malloc(n + 1);
      if (!out) return -1;
      memcpy(out, l->rx, n);
      out[n] = 0;
      l->rx_len -= n + 1;
      memmove(l->rx, nl + 1, l->rx_len);
      *line = out;
      return 1;
    }
    if (l->rx_len >= RX_MAX) {              /* oversize packet: skip it, keep the link */
      kdc_log("link %s: packet over %d bytes skipped", l->ip, RX_MAX);
      l->rx_len = 0;
    }
    r = kdc_conn_read(&l->conn, l->rx + l->rx_len, RX_MAX - l->rx_len,
                      tries ? 20 : wait_ms);
    if (r == 0) return 0;
    if (r < 0) return r;
    l->rx_len += (size_t)r;
    tries++;
  }
}

/* ---- pairing --------------------------------------------------------------- */

static void send_pair(kdc_link *l, int yes)
{
  cJSON *body = NULL;
  cJSON *root = kdc_packet_new("kdeconnect.pair", &body);
  if (!root) return;
  cJSON_AddBoolToObject(body, "pair", yes ? 1 : 0);
  kdc_link_send(l, root);
}

static void complete_pair(kdc_link *l)
{
  if (kdc_trust_save(l->peer.id, l->peer.name, l->pinned, l->pinned_len) == 0) {
    l->pair = KDC_PAIRED;
    ui_msg("Paired with %.40s", l->peer.name);
  } else {
    l->pair = KDC_PAIR_NONE;
    ui_msg("Could not store pairing (memory stick?)");
    send_pair(l, 0);
  }
}

static void handle_pair(kdc_link *l, cJSON *root)
{
  kdc_log("pair packet received (state %d)", l->pair);
  cJSON *body = cJSON_GetObjectItemCaseSensitive(root, "body");
  cJSON *p = cJSON_IsObject(body) ? cJSON_GetObjectItemCaseSensitive(body, "pair") : NULL;
  if (!p) return;

  if (cJSON_IsTrue(p)) {
    if (l->pair == KDC_PAIR_WE_ASKED) {
      complete_pair(l);
    } else if (l->pair == KDC_PAIRED) {
      send_pair(l, 1);
    } else {
      l->pair = KDC_PAIR_PEER_ASKED;
      l->pair_t0 = mono_ms();
    }
  } else {
    if (l->pair == KDC_PAIRED) {
      kdc_trust_remove(l->peer.id);
      ui_msg("%.40s unpaired this device", l->peer.name);
    } else if (l->pair == KDC_PAIR_WE_ASKED) {
      ui_msg("%.40s rejected pairing", l->peer.name);
    }
    l->pair = KDC_PAIR_NONE;
  }
}

void kdc_link_pair_request(kdc_link *l)
{
  if (!l->up || l->pair != KDC_PAIR_NONE) return;
  send_pair(l, 1);
  l->pair = KDC_PAIR_WE_ASKED;
  l->pair_t0 = mono_ms();
  ui_msg("Pair request sent: accept it on %.30s", l->peer.name);
}

void kdc_link_pair_answer(kdc_link *l, int accept)
{
  if (!l->up || l->pair != KDC_PAIR_PEER_ASKED) return;
  if (accept) {
    send_pair(l, 1);
    complete_pair(l);
  } else {
    send_pair(l, 0);
    l->pair = KDC_PAIR_NONE;
    ui_msg("Pairing rejected");
  }
}

void kdc_link_unpair(kdc_link *l)
{
  if (!l->up || l->pair != KDC_PAIRED) return;
  send_pair(l, 0);
  kdc_trust_remove(l->peer.id);
  l->pair = KDC_PAIR_NONE;
  ui_msg("Unpaired from %.40s", l->peer.name);
}

int kdc_link_poll(kdc_link *l, cJSON **out)
{
  return kdc_link_poll_wait(l, out, 30);
}

int kdc_link_poll_wait(kdc_link *l, cJSON **out, int wait_ms)
{
  char *line = NULL;
  cJSON *root, *type;
  int rc;

  if (!l->up) return -1;

  if ((l->pair == KDC_PAIR_WE_ASKED || l->pair == KDC_PAIR_PEER_ASKED) &&
      mono_ms() - l->pair_t0 > PAIR_TIMEOUT_MS) {
    if (l->pair == KDC_PAIR_PEER_ASKED) send_pair(l, 0);
    l->pair = KDC_PAIR_NONE;
    ui_msg("Pairing timed out");
  }

  rc = read_line(l, wait_ms, &line);
  if (rc <= 0) return rc;

  root = cJSON_Parse(line);
  free(line);
  if (!root) return 0;
  type = cJSON_GetObjectItemCaseSensitive(root, "type");
  if (!cJSON_IsString(type)) { cJSON_Delete(root); return 0; }

  if (strcmp(type->valuestring, "kdeconnect.pair") == 0) {
    handle_pair(l, root);
    cJSON_Delete(root);
    return 0;
  }
  if (l->pair != KDC_PAIRED) {
    /* Not paired: refuse anything else, as the reference clients do. */
    send_pair(l, 0);
    cJSON_Delete(root);
    return 0;
  }
  kdc_log("packet: %s", type->valuestring);
  *out = root;
  return 1;
}
