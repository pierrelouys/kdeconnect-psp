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
 
#include "kcall.h"
#include <pspsdk.h>
#include <psputils.h>          /* declares D-cache range maintenance APIs */
#include <psputilsforkernel.h>
#include <pspmodulemgr.h>
#include <psploadcore.h>
#include <psptypes.h>
#include <stddef.h>


PSP_MODULE_INFO("kcall", 0x1006, 1, 1);
PSP_NO_CREATE_MAIN_THREAD();

int module_start(SceSize args, void *argp) {
  return 0;
}

int module_stop() {
  return 0;
}

/*
 * One-shot KIRK hardware TRNG call.
 *
 * This deliberately resolves sceUtilsBufferCopyWithRange at runtime instead
 * of importing it: the KIRK High Card project observed NOT_YET_LINKED for a
 * static firmware import on the target setup.  This code runs inside this
 * already-working kernel helper PRX, using the same kernel-module/export
 * mechanism as the reference driver.
 */
typedef int (*KirkBufferCopyFn)(void *outbuf, int outsize,
                                void *inbuf, int insize, int cmd);

#define KIRK_BUFFER_COPY_NID  0x4C537C72u
#define KIRK_SEED_COMMAND     0x0F
#define KIRK_IO_SIZE          28
#define KIRK_RANDOM_SIZE      20
#define KIRK_COUNTER_SIZE     8
#define KIRK_RANDOM_OFFSET    8
#define KIRK_MAX_MODULES      128
#define KIRK_USER_MEM_START   0x08800000u
#define KIRK_USER_MEM_END     0x0C000000u

#define KIRK_TRNG_ERR_NOT_RUN       (-0x7101)
#define KIRK_TRNG_ERR_ALL_ZERO      (-0x7103)
#define KIRK_TRNG_ERR_BAD_POINTER   (-0x7105)
#define KIRK_TRNG_ERR_NO_EXPORT     (-0x7107)
#define KIRK_TRNG_ERR_KIRK_FAIL     (-0x7109)
#define KIRK_BULK_MAX               1024u

static __attribute__((aligned(64))) unsigned char g_kirk_io[KIRK_IO_SIZE];

static int kirk_name_is_semaphore(const char *name)
{
  static const char wanted[] = "semaphore";
  unsigned int i;
  if (name == NULL) return 0;
  for (i = 0; i < sizeof(wanted); ++i) {
    if (name[i] != wanted[i]) return 0;
  }
  return 1;
}

/* Export entries are 16-byte records.  The function table contains NIDs,
 * followed by the corresponding function addresses.  Prefer the
 * "semaphore" library if firmware exposes the NID more than once, matching
 * the resolver used by the original KIRK driver. */
static int kirk_resolve_buffer_copy(KirkBufferCopyFn *function_out)
{
  SceUID module_ids[KIRK_MAX_MODULES];
  int module_count = 0;
  int rc;
  int i;
  u32 best_address = 0;
  int best_is_semaphore = 0;

  if (function_out == NULL) return KIRK_TRNG_ERR_NO_EXPORT;
  *function_out = NULL;

  rc = sceKernelGetModuleIdList(module_ids, sizeof(module_ids), &module_count);
  if (rc < 0 || module_count <= 0) return KIRK_TRNG_ERR_NO_EXPORT;
  if (module_count > KIRK_MAX_MODULES) module_count = KIRK_MAX_MODULES;

  for (i = 0; i < module_count; ++i) {
    SceModule *module = sceKernelFindModuleByUID(module_ids[i]);
    u32 top, size, end, entry;
    unsigned int library_count = 0;

    if (module == NULL) continue;
    top = (u32)module->ent_top;
    size = (u32)module->ent_size;
    if (top == 0 || size < 16 || top > 0xFFFFFFFFu - size) continue;
    end = top + size;

    entry = top;
    while (entry <= end && end - entry >= 16 && library_count++ < 64) {
      u32 name_address = *(volatile u32 *)(entry + 0);
      u32 words2 = *(volatile u32 *)(entry + 8);
      u32 table = *(volatile u32 *)(entry + 12);
      u32 entry_words = words2 & 0xFFu;
      u32 stub_count = words2 >> 16;
      u32 j;
      const char *library_name = name_address
          ? (const char *)name_address : NULL;

      if (entry_words < 4 || entry_words > (end - entry) / 4) break;

      if (table != 0 && stub_count <= 0x10000u &&
          table <= 0xFFFFFFFFu - (stub_count * 8u)) {
        for (j = 0; j < stub_count; ++j) {
          u32 nid = *(volatile u32 *)(table + 4u * j);
          if (nid == KIRK_BUFFER_COPY_NID) {
            u32 address = *(volatile u32 *)(table + 4u * (stub_count + j));
            int is_semaphore = kirk_name_is_semaphore(library_name);
            if (address != 0 &&
                (best_address == 0 || (is_semaphore && !best_is_semaphore))) {
              best_address = address;
              best_is_semaphore = is_semaphore;
            }
          }
        }
      }

      entry += entry_words * 4u;
    }
  }

  if (best_address == 0) return KIRK_TRNG_ERR_NO_EXPORT;
  *function_out = (KirkBufferCopyFn)best_address;
  return 0;
}

/*
 * User-callable syscall export.  It performs exactly one KIRK command 0x0F
 * and returns the 20 conditioned TRNG bytes.  There is intentionally no
 * retry and no software-random fallback.
 */
int kirk_trng_once(unsigned char *user_output)
{
  u32 old_k1 = pspSdkSetK1(0);
  u32 output_address = (u32)user_output;
  KirkBufferCopyFn kirk_function = NULL;
  unsigned int i;
  int counter_nonzero = 0;
  int random_nonzero = 0;
  int rc;

  if (user_output == NULL ||
      (old_k1 != 0 &&
       (output_address < KIRK_USER_MEM_START ||
        output_address > KIRK_USER_MEM_END - KIRK_RANDOM_SIZE))) {
    rc = KIRK_TRNG_ERR_BAD_POINTER;
    goto done;
  }

  for (i = 0; i < KIRK_RANDOM_SIZE; ++i) user_output[i] = 0;

  rc = kirk_resolve_buffer_copy(&kirk_function);
  if (rc != 0) goto done;

  for (i = 0; i < KIRK_IO_SIZE; ++i) g_kirk_io[i] = 0;
  sceKernelDcacheWritebackInvalidateRange(g_kirk_io, sizeof(g_kirk_io));

  /* One and only one hardware TRNG command. */
  rc = kirk_function(g_kirk_io, KIRK_IO_SIZE,
                     g_kirk_io, KIRK_IO_SIZE, KIRK_SEED_COMMAND);

  sceKernelDcacheInvalidateRange(g_kirk_io, sizeof(g_kirk_io));
  if (rc != 0) goto clear_and_done;

  for (i = 0; i < KIRK_COUNTER_SIZE; ++i) {
    if (g_kirk_io[i] != 0) counter_nonzero = 1;
  }
  if (!counter_nonzero) {
    rc = KIRK_TRNG_ERR_NOT_RUN;
    goto clear_and_done;
  }

  for (i = 0; i < KIRK_RANDOM_SIZE; ++i) {
    if (g_kirk_io[KIRK_RANDOM_OFFSET + i] != 0) random_nonzero = 1;
  }
  if (!random_nonzero) {
    rc = KIRK_TRNG_ERR_ALL_ZERO;
    goto clear_and_done;
  }

  for (i = 0; i < KIRK_RANDOM_SIZE; ++i) {
    user_output[i] = g_kirk_io[KIRK_RANDOM_OFFSET + i];
  }
  rc = 0;

clear_and_done:
  for (i = 0; i < KIRK_IO_SIZE; ++i) g_kirk_io[i] = 0;
done:
  pspSdkSetK1(old_k1);
  return rc;
}


/*
 * Statistical-test collector (user-callable syscall export).
 *
 * Performs `count` independent KIRK command 0x0F draws, each with the same
 * zeroed 28-byte input as kirk_trng_once(), and stores the RAW 28-byte
 * response of every draw (8-byte counter + 20 random bytes) back to back in
 * user_output.  Nothing is filtered, validated, retried or conditioned: the
 * point is to let an offline analysis see exactly what the hardware returns,
 * including counter behaviour and any failures.
 *
 * Returns the number of draws completed (>0).  If the first draw fails, or
 * on a setup error, returns a negative error code.  A short count means a
 * later draw failed; only the first `return value` records are valid.
 */
int kirk_trng_bulk(unsigned char *user_output, unsigned int count)
{
  u32 old_k1 = pspSdkSetK1(0);
  u32 output_address = (u32)user_output;
  KirkBufferCopyFn kirk_function = NULL;
  unsigned int n = 0;
  unsigned int i;
  int rc;

  if (user_output == NULL || count == 0 || count > KIRK_BULK_MAX ||
      (old_k1 != 0 &&
       (output_address < KIRK_USER_MEM_START ||
        output_address > KIRK_USER_MEM_END - count * KIRK_IO_SIZE))) {
    rc = KIRK_TRNG_ERR_BAD_POINTER;
    goto done;
  }

  rc = kirk_resolve_buffer_copy(&kirk_function);
  if (rc != 0) goto done;

  for (n = 0; n < count; ++n) {
    for (i = 0; i < KIRK_IO_SIZE; ++i) g_kirk_io[i] = 0;
    sceKernelDcacheWritebackInvalidateRange(g_kirk_io, sizeof(g_kirk_io));

    rc = kirk_function(g_kirk_io, KIRK_IO_SIZE,
                       g_kirk_io, KIRK_IO_SIZE, KIRK_SEED_COMMAND);

    sceKernelDcacheInvalidateRange(g_kirk_io, sizeof(g_kirk_io));
    if (rc != 0) break;

    for (i = 0; i < KIRK_IO_SIZE; ++i) {
      user_output[n * KIRK_IO_SIZE + i] = g_kirk_io[i];
    }
  }

  for (i = 0; i < KIRK_IO_SIZE; ++i) g_kirk_io[i] = 0;

  if (n > 0) {
    rc = (int)n;
  } else if (rc >= 0) {
    rc = KIRK_TRNG_ERR_KIRK_FAIL;
  }

done:
  pspSdkSetK1(old_k1);
  return rc;
}
