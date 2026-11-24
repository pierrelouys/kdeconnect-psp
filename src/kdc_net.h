/* Wi-Fi bring-up and thin BSD-socket helpers (IPv4 only). */
#ifndef KDC_NET_H
#define KDC_NET_H

#include <stddef.h>

#define KDC_MAX_PROFILES 20

#ifdef __cplusplus
extern "C" {
#endif

/* Load the net modules and start the network stack. Returns 0 on success. */
int kdc_net_init(void);
/* Name of the init step that failed (valid after kdc_net_init() < 0). */
const char *kdc_net_fail_step(void);
void kdc_net_shutdown(void);

/* Saved Wi-Fi connection profiles (1-based ids). Returns how many. */
int kdc_net_list_profiles(int ids[KDC_MAX_PROFILES],
                          char names[KDC_MAX_PROFILES][48]);

/* Connect to a saved profile. `tick` is called while waiting with the current
 * apctl state; returning non-zero cancels. Returns 0 once we have an IP:
 * -2 cancelled, -3 timed out, -4 could not disconnect first, other <0 = SDK
 * error code. */
typedef int (*kdc_net_tick_fn)(int apctl_state);
int kdc_net_connect(int profile_id, kdc_net_tick_fn tick);

/* Current apctl state (PSP_NET_APCTL_STATE_*), or <0 on error. */
int kdc_net_state(void);
/* 1 when the access point link has an IP address. */
int kdc_net_is_up(void);
int kdc_net_local(char ip[16], char mask[16]);
void kdc_net_broadcast_addr(const char *ip, const char *mask, char out[16]);

/* Socket helpers. All return a descriptor (>=0) or a negative value. */
int  kdc_sock_udp(int port);                       /* broadcast-capable, bound */
int  kdc_sock_tcp_listen(int first, int last, int *port_out);
int  kdc_sock_tcp_connect(const char *ip, int port, int timeout_ms);
int  kdc_sock_accept(int listen_fd, char ip_out[16]);
int  kdc_sock_wait_read(int fd, int ms);           /* 1 ready, 0 timeout, <0 err */
int  kdc_sock_sendto(int fd, const char *ip, int port, const void *buf, size_t n);
int  kdc_sock_recvfrom(int fd, void *buf, size_t n, char ip_out[16]);
void kdc_sock_close(int fd);

#ifdef __cplusplus
}
#endif
#endif
