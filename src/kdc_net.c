#include "kdc_net.h"
#include "kdc_log.h"

#include <pspkernel.h>
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <psputility.h>
#include <psputility_netmodules.h>
#include <psputility_netparam.h>
#include <pspnet_resolver.h>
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

/* ---- apctl events ---------------------------------------------------------
 * The handler runs on the apctl thread, so it only stores values; the main
 * thread writes them to the log (kdc_net_drain_events). */
#define EVQ 16
static struct { int o, n, ev; unsigned err; } g_evq[EVQ];
static volatile int g_ev_head = 0, g_ev_tail = 0;
static volatile int g_last_ev = -1;
static volatile unsigned g_last_err = 0;
static volatile unsigned g_err_count = 0;   /* ERROR events seen, ever */
static volatile int g_attempt = 0;          /* connect attempt in progress */

static void apctl_handler(int old_state, int new_state, int event, int error, void *arg)
{
  int h = g_ev_head;
  (void)arg;
  g_evq[h % EVQ].o = old_state;
  g_evq[h % EVQ].n = new_state;
  g_evq[h % EVQ].ev = event;
  g_evq[h % EVQ].err = (unsigned)error;
  g_ev_head = h + 1;
  g_last_ev = event;
  g_last_err = (unsigned)error;
  if (event == PSP_NET_APCTL_EVENT_ERROR) g_err_count++;
}

const char *kdc_net_state_name(int s)
{
  switch (s) {
    case PSP_NET_APCTL_STATE_DISCONNECTED: return "Disconnected";
    case PSP_NET_APCTL_STATE_SCANNING:     return "Scanning";
    case PSP_NET_APCTL_STATE_JOINING:      return "Joining network";
    case PSP_NET_APCTL_STATE_GETTING_IP:   return "Getting IP address";
    case PSP_NET_APCTL_STATE_GOT_IP:       return "Connected";
    case PSP_NET_APCTL_STATE_EAP_AUTH:     return "EAP authentication";
    case PSP_NET_APCTL_STATE_KEY_EXCHANGE: return "Key exchange (WPA)";
  }
  return "?";
}

const char *kdc_net_event_name(int e)
{
  switch (e) {
    case PSP_NET_APCTL_EVENT_CONNECT_REQUEST:    return "connect request";
    case PSP_NET_APCTL_EVENT_SCAN_REQUEST:       return "scan request";
    case PSP_NET_APCTL_EVENT_SCAN_COMPLETE:      return "scan complete";
    case PSP_NET_APCTL_EVENT_ESTABLISHED:        return "established";
    case PSP_NET_APCTL_EVENT_GET_IP:             return "got IP";
    case PSP_NET_APCTL_EVENT_DISCONNECT_REQUEST: return "disconnect request";
    case PSP_NET_APCTL_EVENT_ERROR:              return "ERROR";
    case PSP_NET_APCTL_EVENT_INFO:               return "info";
    case PSP_NET_APCTL_EVENT_EAP_AUTH:           return "EAP auth";
    case PSP_NET_APCTL_EVENT_KEY_EXCHANGE:       return "key exchange";
    case PSP_NET_APCTL_EVENT_RECONNECT:          return "reconnect";
  }
  return "none";
}

void kdc_net_drain_events(void)
{
  while (g_ev_tail != g_ev_head) {
    int t = g_ev_tail;
    if (g_ev_head - t > EVQ) t = g_ev_head - EVQ;   /* overrun: skip oldest */
    kdc_log("apctl event: state %d (%s) -> %d (%s), event %d (%s), error 0x%08X",
            g_evq[t % EVQ].o, kdc_net_state_name(g_evq[t % EVQ].o),
            g_evq[t % EVQ].n, kdc_net_state_name(g_evq[t % EVQ].n),
            g_evq[t % EVQ].ev, kdc_net_event_name(g_evq[t % EVQ].ev),
            g_evq[t % EVQ].err);
    g_ev_tail = t + 1;
  }
}

static int net_step(const char *name, int rc)
{
  kdc_log("net init: %s = 0x%08X", name, (unsigned)rc);
  if (rc < 0) {
    snprintf(g_fail_step, sizeof(g_fail_step), "%s", name);
    return rc;
  }
  return 0;
}

static int g_handler_id = -1;
static int g_profile = 0;

static void handler_add(void)
{
  /* Registration is diagnostic only; failure is logged, not fatal. */
  g_handler_id = sceNetApctlAddHandler(apctl_handler, NULL);
  kdc_log("net: sceNetApctlAddHandler = 0x%08X", (unsigned)g_handler_id);
}

static void handler_del(void)
{
  if (g_handler_id >= 0) {
    kdc_log("net: sceNetApctlDelHandler(%d) = 0x%08X", g_handler_id,
            (unsigned)sceNetApctlDelHandler(g_handler_id));
    g_handler_id = -1;
  }
}

/* Same bring-up as the known-good nhpsp app: pspSdkInetInit() runs sceNetInit,
 * sceNetInetInit, sceNetResolverInit and sceNetApctlInit with the SDK's own
 * sizes and priorities. Used at start-up and by the recovery ladder. */
int kdc_net_stack_up(void)
{
  if (net_step("pspSdkInetInit", pspSdkInetInit()) < 0) return -1;
  handler_add();
  return 0;
}

int kdc_net_stack_down(void)
{
  int rc = 0, r;
  handler_del();
  r = sceNetApctlTerm();  kdc_log("net down: sceNetApctlTerm = 0x%08X", (unsigned)r);  if (r < 0) rc = r;
  r = sceNetResolverTerm(); kdc_log("net down: sceNetResolverTerm = 0x%08X", (unsigned)r); if (r < 0) rc = r;
  r = sceNetInetTerm();   kdc_log("net down: sceNetInetTerm = 0x%08X", (unsigned)r);   if (r < 0) rc = r;
  r = sceNetTerm();       kdc_log("net down: sceNetTerm = 0x%08X", (unsigned)r);       if (r < 0) rc = r;
  return rc;
}

int kdc_net_apctl_reinit(void)
{
  int r;
  handler_del();
  r = sceNetApctlTerm();
  kdc_log("net: sceNetApctlTerm = 0x%08X", (unsigned)r);
  if (net_step("sceNetApctlInit", sceNetApctlInit(0x1600, 0x42)) < 0) return -1;   /* the SDK's values */
  handler_add();
  return 0;
}

int kdc_net_modules_reload(void)
{
  int r, rc = 0;
  r = sceUtilityUnloadNetModule(PSP_NET_MODULE_INET);
  kdc_log("net: UnloadNetModule(INET) = 0x%08X", (unsigned)r);   if (r < 0) rc = r;
  r = sceUtilityUnloadNetModule(PSP_NET_MODULE_COMMON);
  kdc_log("net: UnloadNetModule(COMMON) = 0x%08X", (unsigned)r); if (r < 0) rc = r;
  sceKernelDelayThread(3 * 1000 * 1000);
  r = sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON);
  kdc_log("net: LoadNetModule(COMMON) = 0x%08X", (unsigned)r);   if (r < 0) rc = r;
  r = sceUtilityLoadNetModule(PSP_NET_MODULE_INET);
  kdc_log("net: LoadNetModule(INET) = 0x%08X", (unsigned)r);     if (r < 0) rc = r;
  return rc;
}

int kdc_net_profile(void) { return g_profile; }

int kdc_net_init(void)
{
  int rc_common, rc_inet;

  /* Load the two net modules, then bring the stack up exactly as the
   * known-good nhpsp app does (kdc_net_stack_up). Module load codes are
   * logged but not fatal: they may already be loaded (for example by
   * PSPLink), and the real test is whether the stack initialises. */
  rc_common = sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON);
  kdc_log("net init: LoadNetModule(COMMON) = 0x%08X", (unsigned)rc_common);
  rc_inet = sceUtilityLoadNetModule(PSP_NET_MODULE_INET);
  kdc_log("net init: LoadNetModule(INET) = 0x%08X", (unsigned)rc_inet);
  return kdc_net_stack_up();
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

int kdc_net_state(void)
{
  int st = 0;
  if (sceNetApctlGetState(&st) < 0) return -1;
  return st;
}

int kdc_net_is_up(void)
{
  return kdc_net_state() == PSP_NET_APCTL_STATE_GOT_IP;
}

void kdc_net_wifi_info(kdc_wifi_info *o)
{
  SceNetApctlInfo i;
  int st = -1;
  memset(o, 0, sizeof(*o));
  o->state = (sceNetApctlGetState(&st) == 0) ? st : -1;
  o->strength = o->channel = o->security = -1;
  o->last_event = g_last_ev;
  o->last_error = g_last_err;

  memset(&i, 0, sizeof(i));
  if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_PROFILE_NAME, &i) == 0) {
    strncpy(o->profile, i.name, sizeof(o->profile) - 1);
  }
  memset(&i, 0, sizeof(i));
  if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_SSID, &i) == 0) {
    memcpy(o->ssid, i.ssid, 32);
    o->ssid[32] = 0;
  }
  memset(&i, 0, sizeof(i));
  if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_SECURITY_TYPE, &i) == 0)
    o->security = (int)i.securityType;
  memset(&i, 0, sizeof(i));
  if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_STRENGTH, &i) == 0) {
    o->strength = i.strength;
    if (o->strength > 100) o->strength = 100;
  }
  memset(&i, 0, sizeof(i));
  if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_CHANNEL, &i) == 0)
    o->channel = i.channel;
}

static int wait_disconnected_ms(int ms)
{
  int st = -1, n;
  for (n = 0; n < ms / 100; ++n) {
    if (sceNetApctlGetState(&st) < 0) return -1;
    if (st == PSP_NET_APCTL_STATE_DISCONNECTED) return 0;
    sceKernelDelayThread(100 * 1000);
  }
  return -2;
}

int kdc_net_disconnect_wait(int timeout_ms)
{
  int r = sceNetApctlDisconnect();
  kdc_log("net: sceNetApctlDisconnect = 0x%08X", (unsigned)r);
  return wait_disconnected_ms(timeout_ms);
}

static unsigned long long now_ms(void)
{
  return sceKernelGetSystemTimeWide() / 1000ULL;
}

int kdc_net_connect_attempt(void) { return g_attempt; }

/* After a failed attempt: make sure apctl is back at Disconnected before the
 * next try (ticking, so the screen stays live and cancel works), then pause
 * briefly. 0 = ready, -2 = cancelled, -4 = would not disconnect. */
static int settle(kdc_net_tick_fn tick)
{
  int st = -1, i;

  sceNetApctlDisconnect();
  for (i = 0; i < 50; ++i) {
    if (sceNetApctlGetState(&st) < 0) return -4;
    if (st == PSP_NET_APCTL_STATE_DISCONNECTED) break;
    if (tick && tick(st)) return -2;
    sceKernelDelayThread(100 * 1000);
  }
  if (st != PSP_NET_APCTL_STATE_DISCONNECTED) return -4;
  for (i = 0; i < 5; ++i) {
    if (tick && tick(st)) return -2;
    sceKernelDelayThread(100 * 1000);
  }
  return 0;
}

/* Mirrors nhpsp's net_connect_profile(): force a disconnect and wait for
 * state 0, request the profile, then poll the state until we have an IP.
 * When an attempt fails (an apctl ERROR event, or the state falls back to
 * Disconnected) the profile is requested again, and this repeats until
 * KDC_NET_CONNECT_TIMEOUT_MS has passed since the first request. */
int kdc_net_connect(int profile_id, kdc_net_tick_fn tick)
{
  int rc, state = 0, last_state, i;
  unsigned long long t0;

  g_profile = profile_id;
  g_attempt = 0;
  g_last_ev = -1;             /* an error from an earlier connection is not ours */
  g_last_err = 0;

  sceNetApctlDisconnect();
  for (i = 0; i < 50; ++i) {
    rc = sceNetApctlGetState(&state);
    if (rc < 0) return rc;
    if (state == PSP_NET_APCTL_STATE_DISCONNECTED) break;
    if (tick && tick(state)) return -2;
    sceKernelDelayThread(100 * 1000);
  }
  if (state != PSP_NET_APCTL_STATE_DISCONNECTED) return -4;

  t0 = now_ms();
  while (now_ms() - t0 < KDC_NET_CONNECT_TIMEOUT_MS) {
    unsigned errs0 = g_err_count;
    int active = 0;                 /* left Disconnected since this request */

    g_attempt++;
    rc = sceNetApctlConnect(profile_id);
    kdc_log("apctl connect profile %d (attempt %d) = 0x%08X", profile_id, g_attempt, (unsigned)rc);
    if (rc < 0) return rc;

    last_state = -1;
    for (;;) {
      if (now_ms() - t0 >= KDC_NET_CONNECT_TIMEOUT_MS) goto timed_out;
      rc = sceNetApctlGetState(&state);
      if (rc < 0) return rc;
      if (state != last_state) {
        kdc_wifi_info w;
        kdc_net_wifi_info(&w);
        kdc_log("apctl state %d (%s) t=%llu ms: ssid '%s' security %d channel %d strength %d",
                state, kdc_net_state_name(state), now_ms() - t0, w.ssid, w.security,
                w.channel, w.strength);
        last_state = state;
      }
      kdc_net_drain_events();
      if (state == PSP_NET_APCTL_STATE_GOT_IP) { kdc_log("apctl: got IP"); return 0; }
      if (state != PSP_NET_APCTL_STATE_DISCONNECTED) active = 1;
      if (g_err_count != errs0 || (active && state == PSP_NET_APCTL_STATE_DISCONNECTED))
        break;                      /* this attempt failed: try again */
      if (tick && tick(state)) {
        sceNetApctlDisconnect();
        wait_disconnected_ms(5000);
        return -2;
      }
      sceKernelDelayThread(100 * 1000);
    }

    kdc_net_drain_events();
    kdc_log("apctl: attempt %d failed in state %d, last event %d (%s) error 0x%08X; retrying",
            g_attempt, state, g_last_ev, kdc_net_event_name(g_last_ev), g_last_err);
    rc = settle(tick);
    if (rc == -2) { kdc_net_drain_events(); return -2; }
    if (rc < 0) return rc;
  }

timed_out:
  kdc_log("apctl: timed out after %d attempt(s), state %d, last event %d (%s) error 0x%08X",
          g_attempt, state, g_last_ev, kdc_net_event_name(g_last_ev), g_last_err);
  sceNetApctlDisconnect();
  wait_disconnected_ms(5000);       /* do not reconnect while the old attempt winds down */
  kdc_net_drain_events();
  return -3;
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

void kdc_sock_set_nonblock(int fd, int on)
{
  if (fd >= 0) set_nonblock(fd, on);
}

int kdc_sock_error(int fd)
{
  int err = 0;
  socklen_t el = sizeof(err);
  if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0) return 0;
  return err;
}

static void tune_tcp(int fd)
{
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}

/* ---- payload socket buffers ------------------------------------------------
 * What the SDK says: every socket buffer is carved out of the one memory pool
 * the whole network stack shares. pspSdkInetInit() creates that pool with
 * sceNetInit(0x20000, ...) = 128 KB (pspsdk src/sdk/inethelper.c; pspnet.h:
 * "appears to be for the whole of the networking library"), and what is left of
 * it can be read with sceNetGetMallocStat(). The SDK documents no per-socket
 * limit, so the size is not guessed: the budget comes from the free pool, and
 * the size the stack actually grants is read back with getsockopt().
 *
 * Only the direction that carries the file is enlarged (receiving: SO_RCVBUF,
 * sending: SO_SNDBUF); the other direction only carries ACKs and TLS records
 * and keeps its default. The enlarged buffer may use at most half of the free
 * pool, so the control link, UDP discovery and the resolver keep theirs. The
 * upper limit is 64 KB because the TCP window field is 16 bit (65535) and
 * window scaling is not used by this app, so more would never be advertised. */
#define PAYLOAD_BUF_MAX  (64 * 1024)
#define PAYLOAD_BUF_MIN  (8 * 1024)

static int payload_buf_size(void)
{
  SceNetMallocStat st;
  int want;
  if (sceNetGetMallocStat(&st) < 0) return 0;
  want = st.free / 2;
  if (want > PAYLOAD_BUF_MAX) want = PAYLOAD_BUF_MAX;
  want &= ~1023;
  return want < PAYLOAD_BUF_MIN ? 0 : want;
}

static void grow_buffer(int fd, int opt, const char *what)
{
  int want = payload_buf_size(), cur = 0, got = 0;
  socklen_t l = sizeof(cur);
  if (want == 0) { kdc_log("sock %d: %s left at default (net pool too full)", fd, what); return; }
  if (getsockopt(fd, SOL_SOCKET, opt, &cur, &l) != 0) cur = 0;
  if (want <= cur) { kdc_log("sock %d: %s already %d", fd, what, cur); return; }
  if (setsockopt(fd, SOL_SOCKET, opt, &want, sizeof(want)) != 0) {
    kdc_log("sock %d: %s set to %d refused", fd, what, want);
    return;
  }
  l = sizeof(got);
  if (getsockopt(fd, SOL_SOCKET, opt, &got, &l) != 0) got = -1;
  kdc_log("sock %d: %s %d -> asked %d, granted %d", fd, what, cur, want, got);
}

void kdc_sock_payload_buffers(int fd, int receiving)
{
  if (fd < 0) return;
  if (receiving) grow_buffer(fd, SO_RCVBUF, "SO_RCVBUF");
  else           grow_buffer(fd, SO_SNDBUF, "SO_SNDBUF");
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

/* recv_buf != 0: the socket will receive a payload, so its receive buffer is
 * enlarged BEFORE connect(): the window advertised in the SYN comes from it. */
static int tcp_connect(const char *ip, int port, int timeout_ms,
                       int (*abort_cb)(void *), void *abort_arg, int recv_buf)
{
  struct sockaddr_in a, peer;
  socklen_t pl = sizeof(peer);
  fd_set wf;
  struct timeval tv;
  int err = 0, waited = 0;
  socklen_t el = sizeof(err);
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;

  set_nonblock(fd, 1);
  if (recv_buf) kdc_sock_payload_buffers(fd, 1);
  fill_addr(&a, ip, port);
  connect(fd, (struct sockaddr *)&a, sizeof(a)); /* result checked below */

  for (;;) {
    int r;
    FD_ZERO(&wf);
    FD_SET(fd, &wf);
    tv.tv_sec = 0;
    tv.tv_usec = 100 * 1000;
    r = select(fd + 1, NULL, &wf, NULL, &tv);
    if (r < 0) goto fail;
    if (r > 0) break;
    waited += 100;
    if (waited >= timeout_ms) goto fail;
    if (abort_cb && abort_cb(abort_arg)) goto fail;
  }
  if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) == 0 && err != 0) goto fail;
  if (getpeername(fd, (struct sockaddr *)&peer, &pl) < 0) goto fail;

  set_nonblock(fd, 0);
  tune_tcp(fd);
  return fd;
fail:
  close(fd);
  return -2;
}

int kdc_sock_tcp_connect(const char *ip, int port, int timeout_ms,
                          int (*abort_cb)(void *), void *abort_arg)
{
  return tcp_connect(ip, port, timeout_ms, abort_cb, abort_arg, 0);
}

int kdc_sock_tcp_connect_payload(const char *ip, int port, int timeout_ms,
                                 int (*abort_cb)(void *), void *abort_arg)
{
  return tcp_connect(ip, port, timeout_ms, abort_cb, abort_arg, 1);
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

int kdc_sock_wait_write(int fd, int ms)
{
  fd_set wf;
  struct timeval tv;
  int r;
  FD_ZERO(&wf);
  FD_SET(fd, &wf);
  tv.tv_sec = ms / 1000;
  tv.tv_usec = (ms % 1000) * 1000;
  r = select(fd + 1, NULL, &wf, NULL, &tv);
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

int kdc_net_pool_stat(int *pool, int *maximum, int *free_bytes)
{
  SceNetMallocStat st;
  if (sceNetGetMallocStat(&st) < 0) { *pool = *maximum = *free_bytes = -1; return -1; }
  *pool = st.pool;
  *maximum = st.maximum;
  *free_bytes = st.free;
  return 0;
}

static int sockopt_int(int fd, int level, int opt)
{
  int v = 0;
  socklen_t l = sizeof(v);
  if (getsockopt(fd, level, opt, &v, &l) != 0) return -1;
  return v;
}

void kdc_sock_log_info(int fd, const char *tag)
{
  int pool, maxi, fr;
  if (fd < 0 || !kdc_log_enabled()) return;
  kdc_net_pool_stat(&pool, &maxi, &fr);
  kdc_log("diag sock %d (%s): sndbuf=%d rcvbuf=%d sndlowat=%d rcvlowat=%d nodelay=%d maxseg=%d | net pool=%d maximum=%d free=%d",
          fd, tag,
          sockopt_int(fd, SOL_SOCKET, SO_SNDBUF), sockopt_int(fd, SOL_SOCKET, SO_RCVBUF),
          sockopt_int(fd, SOL_SOCKET, SO_SNDLOWAT), sockopt_int(fd, SOL_SOCKET, SO_RCVLOWAT),
          sockopt_int(fd, IPPROTO_TCP, TCP_NODELAY), sockopt_int(fd, IPPROTO_TCP, TCP_MAXSEG),
          pool, maxi, fr);
}

/* ---- reachability probe -------------------------------------------------- */

static int probe_port(const char *ip, int port, int ms)
{
  struct sockaddr_in a;
  fd_set wf;
  struct timeval tv;
  int fd = socket(AF_INET, SOCK_STREAM, 0), r;
  if (fd < 0) return -1;
  set_nonblock(fd, 1);
  fill_addr(&a, ip, port);
  connect(fd, (struct sockaddr *)&a, sizeof(a));
  FD_ZERO(&wf);
  FD_SET(fd, &wf);
  tv.tv_sec = ms / 1000;
  tv.tv_usec = (ms % 1000) * 1000;
  r = select(fd + 1, NULL, &wf, NULL, &tv);   /* ready = connected or refused */
  close(fd);
  return r > 0 ? 1 : 0;
}

int kdc_net_probe(void)
{
  SceNetApctlInfo i;
  char gw[16];
  memset(&i, 0, sizeof(i));
  if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_GATEWAY, &i) != 0) return -1;
  strncpy(gw, i.gateway, sizeof(gw) - 1);
  gw[sizeof(gw) - 1] = 0;
  if (gw[0] == 0 || strcmp(gw, "0.0.0.0") == 0) return -1;
  if (probe_port(gw, 80, 1500) == 1) return 1;
  if (probe_port(gw, 443, 1500) == 1) return 1;
  return 0;
}
