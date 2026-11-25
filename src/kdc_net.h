/* Wi-Fi bring-up and thin BSD-socket helpers (IPv4 only). */
#ifndef KDC_NET_H
#define KDC_NET_H

#include <stddef.h>

#define KDC_MAX_PROFILES 20
#define KDC_NET_CONNECT_TIMEOUT_MS 45000   /* give up on one connect attempt */

#ifdef __cplusplus
extern "C" {
#endif

/* Load the net modules and start the network stack. Returns 0 on success. */
int kdc_net_init(void);
/* Name of the init step that failed (valid after kdc_net_init() < 0). */
const char *kdc_net_fail_step(void);
void kdc_net_shutdown(void);

/* ---- recovery primitives (used by kdc_recover.c) ---- */
int  kdc_net_profile(void);                 /* profile used by the last connect */
int  kdc_net_disconnect_wait(int timeout_ms);
int  kdc_net_apctl_reinit(void);            /* apctl Term + Init (+ handler) */
int  kdc_net_stack_down(void);              /* apctl, inet, net Term; close sockets first */
int  kdc_net_stack_up(void);                /* net, inet, apctl Init (+ handler) */
int  kdc_net_modules_reload(void);          /* unload + load the firmware net modules */
/* Does traffic actually flow? Tries a TCP connect to the gateway (ports 80, 443):
 * any answer, even a refusal, proves the path works. 1 = yes, 0 = no answer,
 * -1 = cannot tell (no gateway address). */
int  kdc_net_probe(void);

/* Saved Wi-Fi connection profiles (1-based ids). Returns how many. */
int kdc_net_list_profiles(int ids[KDC_MAX_PROFILES],
                          char names[KDC_MAX_PROFILES][48]);

/* Connect to a saved profile (forces a disconnect first, as nhpsp does).
 * A failed attempt (apctl ERROR event, or falling back to Disconnected) is
 * retried until KDC_NET_CONNECT_TIMEOUT_MS has passed in total.
 * `tick` is called while waiting with the current apctl state; returning
 * non-zero cancels. Returns 0 once we have an IP address: -2 cancelled,
 * -3 timed out (after retrying), -4 could not disconnect, other <0 = SDK
 * error code. */
typedef int (*kdc_net_tick_fn)(int apctl_state);
int kdc_net_connect(int profile_id, kdc_net_tick_fn tick);
/* Which attempt of the current/last kdc_net_connect() this is (1-based). */
int kdc_net_connect_attempt(void);

/* Live Wi-Fi details from apctl. Fields that cannot be read are -1 / "". */
typedef struct {
  int  state;          /* apctl state 0..6, -1 if unreadable */
  int  strength;       /* percent, -1 if unknown */
  int  channel;        /* -1 if unknown */
  int  security;       /* 0 none, 1 WEP, 2 WPA, -1 unknown */
  char ssid[33];
  char profile[64];
  int  last_event;     /* last apctl event seen, -1 none */
  unsigned last_error; /* error code that came with it */
} kdc_wifi_info;
void kdc_net_wifi_info(kdc_wifi_info *out);
const char *kdc_net_state_name(int state);
const char *kdc_net_event_name(int event);
int  kdc_net_state(void);          /* apctl state (PSP_NET_APCTL_STATE_*), <0 on error */
int  kdc_net_is_up(void);          /* apctl state == GOT_IP */
/* Writes pending apctl handler events to the log (call from the main thread). */
void kdc_net_drain_events(void);
int kdc_net_local(char ip[16], char mask[16]);
void kdc_net_broadcast_addr(const char *ip, const char *mask, char out[16]);

/* Socket helpers. All return a descriptor (>=0) or a negative value. */
int  kdc_sock_udp(int port);                       /* broadcast-capable, bound */
int  kdc_sock_tcp_listen(int first, int last, int *port_out);
/* `abort_cb` (optional) is polled about every 100 ms; non-zero aborts. */
int  kdc_sock_tcp_connect(const char *ip, int port, int timeout_ms,
                          int (*abort_cb)(void *), void *abort_arg);
/* Same as kdc_sock_tcp_connect, for a socket that will RECEIVE a file: the
 * receive buffer is enlarged before the connection is made. */
int  kdc_sock_tcp_connect_payload(const char *ip, int port, int timeout_ms,
                                  int (*abort_cb)(void *), void *abort_arg);
int  kdc_sock_accept(int listen_fd, char ip_out[16]);
/* Enlarges the buffer of a payload socket in the direction that carries the
 * file (receiving != 0: receive buffer, else send buffer). Sized from the free
 * network pool (at most half of it, 64 KB maximum); never shrinks a buffer. */
void kdc_sock_payload_buffers(int fd, int receiving);
/* Non-blocking mode on/off (SO_NONBLOCK). */
void kdc_sock_set_nonblock(int fd, int on);
/* Pending socket error (SO_ERROR, cleared by the read): 0 = none. A failed
 * non-blocking send() with no pending error only means "buffer full". */
int  kdc_sock_error(int fd);
int  kdc_sock_wait_read(int fd, int ms);           /* 1 ready, 0 timeout, <0 err */
int  kdc_sock_wait_write(int fd, int ms);
int  kdc_sock_sendto(int fd, const char *ip, int port, const void *buf, size_t n);
int  kdc_sock_recvfrom(int fd, void *buf, size_t n, char ip_out[16]);
void kdc_sock_close(int fd);
/* Diagnostics: logs the buffer sizes, low-water marks, TCP_NODELAY and
 * TCP_MAXSEG the socket actually has, and the network pool state. */
void kdc_sock_log_info(int fd, const char *tag);
/* Network pool state (sceNetGetMallocStat). Returns 0, or <0 if unreadable. */
int  kdc_net_pool_stat(int *pool, int *maximum, int *free_bytes);

#ifdef __cplusplus
}
#endif
#endif
