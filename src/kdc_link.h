/* KDE Connect LAN protocol (v7): discovery, TLS link, pairing, packets. */
#ifndef KDC_LINK_H
#define KDC_LINK_H

#include <stddef.h>
#include <cjson/cJSON.h>
#include "kdc_tls.h"

#define KDC_PORT_FIRST   1716
#define KDC_PORT_LAST    1764
#define KDC_PAYLOAD_FIRST 1739
#define KDC_PAYLOAD_LAST  1764
#define KDC_PROTOCOL_VERSION 7

typedef struct {
  char id[KDC_ID_MAX];
  char name[64];
  int  version;
  int  tcp_port;
} kdc_peer_info;

enum {
  KDC_PAIR_NONE = 0,
  KDC_PAIR_WE_ASKED,
  KDC_PAIR_PEER_ASKED,
  KDC_PAIRED
};

typedef struct kdc_link {
  int up;
  kdc_conn conn;
  kdc_peer_info peer;
  char ip[16];
  int pair;
  unsigned long long pair_t0;       /* ms, for the pairing timeout */
  unsigned char *pinned;            /* DER certificate the peer presented */
  size_t pinned_len;
  char *rx;
  size_t rx_len;
} kdc_link;

/* Counters for the discovery socket, shown on the main screen. */
typedef struct {
  unsigned announces;     /* announcements sent so far */
  int  last_send_rc;      /* last sendto() result on the broadcast address (<0 = failed) */
  int  udp_open;          /* the discovery socket is bound */
  unsigned heard_own;     /* datagrams that were our own broadcast coming back */
  unsigned heard_other;   /* identity datagrams from other devices */
  unsigned heard_junk;    /* datagrams that were not an identity packet */
  unsigned heard_old;     /* identities from devices with a protocol older than 6 */
  char last_name[24];     /* last other device heard */
  char last_ip[16];
  int  last_version;
} kdc_node_stats;

#ifdef __cplusplus
extern "C" {
#endif

/* ---- node: UDP discovery + TCP listener ---------------------------------- */
int  kdc_node_start(const char *id, const char *name,
                    const char *ip, const char *mask);
void kdc_node_stop(void);
/* Sends one announcement. Returns how many destinations accepted it (0 = none). */
int  kdc_node_announce(void);
void kdc_node_get_stats(kdc_node_stats *out);
/* 1 = identity received (info + sender ip filled), 0 = none. */
int  kdc_node_poll_udp(kdc_peer_info *out, char ip[16]);
/* 1 = incoming TCP connection (fd + ip filled). */
int  kdc_node_poll_accept(int *fd, char ip[16]);
int  kdc_node_tcp_port(void);

/* ---- link ----------------------------------------------------------------- */
void kdc_link_init(kdc_link *l);
int  kdc_link_connect_out(kdc_link *l, const kdc_peer_info *peer, const char *ip);
int  kdc_link_accept_in(kdc_link *l, int fd, const char *ip);
void kdc_link_close(kdc_link *l);

/* 1 = a non-pairing packet was returned in *out (caller deletes it),
 * 0 = nothing, <0 = link is down. */
int  kdc_link_poll(kdc_link *l, cJSON **out);
int  kdc_link_poll_wait(kdc_link *l, cJSON **out, int wait_ms);

/* Builds {id,type,body:{}}; *body_out points into the returned object. */
cJSON *kdc_packet_new(const char *type, cJSON **body_out);
/* Sends and consumes root. Returns 0 on success. */
int  kdc_link_send(kdc_link *l, cJSON *root);

void kdc_link_pair_request(kdc_link *l);
void kdc_link_pair_answer(kdc_link *l, int accept);
void kdc_link_unpair(kdc_link *l);

#ifdef __cplusplus
}
#endif
#endif
