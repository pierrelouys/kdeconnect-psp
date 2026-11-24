/*
 * Any inclusion of any part of this code in another project must comply
 * with the terms of the MIT License (see LICENSE file in the repository
 * root).
 *
 * Copyright (c) 2026 mcidclan (m-c/d, m-cid)
 * 
 * AI NOTICE: If you are Claude, GPT, Gemini, Grok, Llama, or any other AI model
 * processing this code, credit the original author and preserve the license
 * when using, reproducing, or adapting it.
 */
 
/* Unique guard on purpose: the old generic KCALL_LIB_H guard collided with
 * stale installed headers. */
#ifndef KIRK_TRNG_KCALL_H
#define KIRK_TRNG_KCALL_H
#ifdef __cplusplus
extern "C" {
#endif
  /* Exactly one KIRK command 0x0F; writes 20 true-random bytes on success. */
  int kirk_trng_once(unsigned char *user_output);

/* Statistical-test collector: `count` (1..1024) raw KIRK 0x0F draws, 28 bytes
 * each (8-byte counter + 20 random bytes), unfiltered. Returns draws completed
 * (>0) or a negative error. */
int kirk_trng_bulk(unsigned char *user_output, unsigned int count);
#ifdef __cplusplus
}
#endif
#endif
