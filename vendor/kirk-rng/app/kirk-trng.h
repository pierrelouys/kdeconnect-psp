/*
 * KIRK one-shot API declaration for the POC sample.
 * Kept separate from kernel/kcall.h (which has its own unique guard) so the
 * app never depends on include-path order or a stale installed kcall.h.
 */
#ifndef KIRK_TRNG_APP_API_H
#define KIRK_TRNG_APP_API_H

#ifdef __cplusplus
extern "C" {
#endif

/* Performs exactly one KIRK command 0x0F; returns 0 on success. */
int kirk_trng_once(unsigned char *user_output);

/* Statistical-test collector: `count` (1..1024) raw KIRK 0x0F draws, 28 bytes
 * each (8-byte counter + 20 random bytes), unfiltered. Returns draws completed
 * (>0) or a negative error. */
int kirk_trng_bulk(unsigned char *user_output, unsigned int count);

#ifdef __cplusplus
}
#endif

#endif /* KIRK_TRNG_APP_API_H */
