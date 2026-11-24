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

#include <pspsdk.h>
#include <pspkernel.h>
#include "kcall-loader.h"

#if defined(KIRK_PSPLINK_HOST0)
  #define PRX_FILE "host0:/kcall.prx"
#elif defined(KIRK_STANDALONE)
  /* PSP sets the standalone application's CWD to its EBOOT.PBP folder. */
  #define PRX_FILE "./kcall.prx"
#else
  #define PRX_FILE "./kcall.prx"
#endif
extern unsigned char embedded_kcall[];
extern unsigned int embedded_kcall_len;

static int writePrx(void* start, int size) {
  SceUID fd = sceIoOpen(PRX_FILE,
                        PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC,
                        0777);
  int bytes_written;
  if (fd < 0) {
    return -1;
  }
  bytes_written = sceIoWrite(fd, start, size);
  sceIoClose(fd);
  return bytes_written == size ? 0 : -1;
}

int kcallLoadPrx(void) {
  SceUID module_id;

  if (writePrx(embedded_kcall, (int)embedded_kcall_len) < 0) {
    return KCALL_ERROR_ON_WRITE_PRX;
  }
  module_id = pspSdkLoadStartModule(PRX_FILE, PSP_MEMORY_PARTITION_KERNEL);
  if (module_id < 0) {
    return KCALL_ERROR_ON_LOAD_PRX;
  }
  return 0;
}
