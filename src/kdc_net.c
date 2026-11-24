#include "kdc_net.h"
#include "kdc_log.h"

#include <pspkernel.h>
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <psputility.h>
#include <psputility_netmodules.h>
#include <pspsdk.h>

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>

static char g_fail_step[40] = "";

const char *kdc_net_fail_step(void) { return g_fail_step; }

static int net_step(const char *name, int rc)
{
  kdc_log("net init: %s = 0x%08X", name, (unsigned)rc);
  if (rc < 0) {
    snprintf(g_fail_step, sizeof(g_fail_step), "%s", name);
    return rc;
  }
  return 0;
}

int kdc_net_init(void)
{
  int rc_common, rc_inet;

  /* Same bring-up as the known-good nhpsp app: load the two net modules, then
   * pspSdkInetInit() (sceNetInit, sceNetInetInit, sceNetResolverInit,
   * sceNetApctlInit with the SDK's own sizes and priorities). Module load
   * codes are logged but not fatal: they may already be loaded (PSPLink). */
  rc_common = sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON);
  kdc_log("net init: LoadNetModule(COMMON) = 0x%08X", (unsigned)rc_common);
  rc_inet = sceUtilityLoadNetModule(PSP_NET_MODULE_INET);
  kdc_log("net init: LoadNetModule(INET) = 0x%08X", (unsigned)rc_inet);

  if (net_step("pspSdkInetInit", pspSdkInetInit()) < 0) return -1;
  return 0;
}

void kdc_net_shutdown(void)
{
  sceNetApctlDisconnect();
  pspSdkInetTerm();
}

int kdc_net_list_profiles(int ids[KDC_MAX_PROFILES],
                          char names[KDC_MAX_PROFILES][48])
{
  int id, n = 0;
  for (id = 1; id <= 100 && n < KDC_MAX_PROFILES; ++id) {
    netData d;
    if (sceUtilityCheckNetParam(id) != 0) continue;
    memset(&d, 0, sizeof(d));
    ids[n] = id;
    names[n][0] = 0;
    if (sceUtilityGetNetParam(id, PSP_NETPARAM_NAME, &d) >= 0) {
      d.asString[sizeof(d.asString) - 1] = 0;
      snprintf(names[n], 48, "%s", (const char *)d.asString);
    }
    if (!names[n][0]) snprintf(names[n], 48, "Profile %d", id);
    n++;
  }
  return n;
}

/* Mirrors nhpsp's net_connect_profile(): force a disconnect and wait for state
 * 0, request the profile, then poll the state for up to 30 s. */
int kdc_net_connect(int profile_id, kdc_net_tick_fn tick)
{
  int rc, state = 0, i, prev = -1;

  sceNetApctlDisconnect();
  for (i = 0; i < 50; ++i) {
    rc = sceNetApctlGetState(&state);
    if (rc < 0) return rc;
    if (state == PSP_NET_APCTL_STATE_DISCONNECTED) break;
    if (tick && tick(state)) return -2;
    sceKernelDelayThread(100 * 1000);
  }
  if (state != PSP_NET_APCTL_STATE_DISCONNECTED) return -4;

  rc = sceNetApctlConnect(profile_id);
  kdc_log("apctl connect profile %d = 0x%08X", profile_id, (unsigned)rc);
  if (rc < 0) return rc;

  for (i = 0; i < 300; ++i) {
    rc = sceNetApctlGetState(&state);
    if (rc < 0) return rc;
    if (state != prev) {
      kdc_log("apctl state %d -> %d after %d ms", prev, state, i * 100);
      prev = state;
    }
    if (state == PSP_NET_APCTL_STATE_GOT_IP) return 0;
    if (tick && tick(state)) {
      sceNetApctlDisconnect();
      return -2;
    }
    sceKernelDelayThread(100 * 1000);
  }
  sceNetApctlDisconnect();
  return -3;
}

int kdc_net_state(void)
{
  int state = 0;
  if (sceNetApctlGetState(&state) < 0) return -1;
  return state;
}

int kdc_net_is_up(void)
{
  return kdc_net_state() == PSP_NET_APCTL_STATE_GOT_IP;
}

static int apctl_string(int code, char *out, const char *what)
{
  SceNetApctlInfo info;
  memset(&info, 0, sizeof(info));
  if (sceNetApctlGetInfo(code, &info) < 0) return -1;
  (void)what;
  /* Union: the string lives at offset 0 for both ip and subnet mask. */
  strncpy(out, (const char *)&info, 15);
  out[15] = 0;
  return 0;
}

int kdc_net_local(char ip[16], char mask[16])
{
  if (apctl_string(PSP_NET_APCTL_INFO_IP, ip, "ip") < 0) return -1;
  if (apctl_string(PSP_NET_APCTL_INFO_SUBNETMASK, mask, "mask") < 0)
    strcpy(mask, "255.255.255.0");
  return 0;
}

void kdc_net_broadcast_addr(const char *ip, const char *mask, char out[16])
{
  struct in_addr a, m;
  unsigned int b;
  strcpy(out, "255.255.255.255");
  if (!inet_aton(ip, &a) || !inet_aton(mask, &m)) return;
  b = a.s_addr | ~m.s_addr; /* both are in network byte order */
  snprintf(out, 16, "%u.%u.%u.%u", b & 0xFF, (b >> 8) & 0xFF,
           (b >> 16) & 0xFF, (b >> 24) & 0xFF);
}

/* ---- sockets ------------------------------------------------------------ */

static void fill_addr(struct sockaddr_in *a, const char *ip, int port)
{
  memset(a, 0, sizeof(*a));
  a->sin_len = sizeof(*a);
  a->sin_family = AF_INET;
  a->sin_port = htons((unsigned short)port);
  if (ip) inet_aton(ip, &a->sin_addr);
  else a->sin_addr.s_addr = 0;
}

static void set_nonblock(int fd, int on)
{
  int v = on ? 1 : 0;
  setsockopt(fd, SOL_SOCKET, SO_NONBLOCK, &v, sizeof(v));
}

static void tune_tcp(int fd)
{
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}

int kdc_sock_udp(int port)
{
  struct sockaddr_in a;
  int one = 1;
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) return -1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
  fill_addr(&a, NULL, port);
  if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
    close(fd);
    return -2;
  }
  return fd;
}

int kdc_sock_tcp_listen(int first, int last, int *port_out)
{
  int port;
  for (port = first; port <= last; ++port) {
    struct sockaddr_in a;
    int one = 1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    fill_addr(&a, NULL, port);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) == 0 &&
        listen(fd, 4) == 0) {
      if (port_out) *port_out = port;
      return fd;
    }
    close(fd);
  }
  return -2;
}

int kdc_sock_tcp_connect(const char *ip, int port, int timeout_ms)
{
  struct sockaddr_in a, peer;
  socklen_t pl = sizeof(peer);
  fd_set wf;
  struct timeval tv;
  int err = 0;
  socklen_t el = sizeof(err);
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;

  set_nonblock(fd, 1);
  fill_addr(&a, ip, port);
  connect(fd, (struct sockaddr *)&a, sizeof(a)); /* result checked below */

  FD_ZERO(&wf);
  FD_SET(fd, &wf);
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  if (select(fd + 1, NULL, &wf, NULL, &tv) <= 0) goto fail;
  if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) == 0 && err != 0) goto fail;
  if (getpeername(fd, (struct sockaddr *)&peer, &pl) < 0) goto fail;

  set_nonblock(fd, 0);
  tune_tcp(fd);
  return fd;
fail:
  close(fd);
  return -2;
}

int kdc_sock_accept(int listen_fd, char ip_out[16])
{
  struct sockaddr_in a;
  socklen_t al = sizeof(a);
  int fd;
  memset(&a, 0, sizeof(a));
  fd = accept(listen_fd, (struct sockaddr *)&a, &al);
  if (fd < 0) return -1;
  if (ip_out) {
    ip_out[0] = 0;
    inet_ntop(AF_INET, &a.sin_addr, ip_out, 16);
  }
  set_nonblock(fd, 0);
  tune_tcp(fd);
  return fd;
}

int kdc_sock_wait_read(int fd, int ms)
{
  fd_set rf;
  struct timeval tv;
  int r;
  FD_ZERO(&rf);
  FD_SET(fd, &rf);
  tv.tv_sec = ms / 1000;
  tv.tv_usec = (ms % 1000) * 1000;
  r = select(fd + 1, &rf, NULL, NULL, &tv);
  if (r < 0) return -1;
  return r > 0 ? 1 : 0;
}

int kdc_sock_sendto(int fd, const char *ip, int port, const void *buf, size_t n)
{
  struct sockaddr_in a;
  fill_addr(&a, ip, port);
  return (int)sendto(fd, buf, n, 0, (struct sockaddr *)&a, sizeof(a));
}

int kdc_sock_recvfrom(int fd, void *buf, size_t n, char ip_out[16])
{
  struct sockaddr_in a;
  socklen_t al = sizeof(a);
  int r;
  memset(&a, 0, sizeof(a));
  r = (int)recvfrom(fd, buf, n, 0, (struct sockaddr *)&a, &al);
  if (r >= 0 && ip_out) {
    ip_out[0] = 0;
    inet_ntop(AF_INET, &a.sin_addr, ip_out, 16);
  }
  return r;
}

void kdc_sock_close(int fd)
{
  if (fd >= 0) close(fd);
}
