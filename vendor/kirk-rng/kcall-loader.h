/*
 * Loader for the embedded kernel helper (kcall.prx).
 * Derived from meLibLoadPrx() in the original me-lib (MIT, (c) 2026 m-c/d);
 * see LICENSE.md.
 */
#ifndef KIRK_TRNG_KCALL_LOADER_H
#define KIRK_TRNG_KCALL_LOADER_H

#define KCALL_ERROR_ON_WRITE_PRX  -3
#define KCALL_ERROR_ON_LOAD_PRX   -4

#ifdef __cplusplus
extern "C" {
#endif

/* Writes the embedded kcall.prx to PRX_FILE, then loads/starts it in the
 * kernel partition. Returns 0 on success, KCALL_ERROR_* on failure. */
int kcallLoadPrx(void);

#ifdef __cplusplus
}
#endif

#endif
