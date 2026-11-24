/* Recovery from a Wi-Fi connection that drops, including the silent kind where
 * apctl still says "connected" but nothing gets through. The ladder (cheapest
 * step first, real traffic re-checked after every step) follows the one in the
 * net diagnostics sample. */
#ifndef KDC_RECOVER_H
#define KDC_RECOVER_H

#ifdef __cplusplus
extern "C" {
#endif

/* Call often from the main loop with a millisecond clock. Checks every few
 * seconds whether Wi-Fi is up and passing traffic. Returns 1 when it has
 * failed several checks in a row and kdc_wifi_recover() should run. */
int kdc_wifi_watch(unsigned long long now_ms);

/* Runs the ladder until traffic flows again (0) or the user stops it with
 * TRIANGLE (-2). Close every socket first: the later steps tear the stack
 * down. After success the IP address may be different. */
int kdc_wifi_recover(const char *why);

#ifdef __cplusplus
}
#endif
#endif
