#include "kdc_log.h"
#include "kdc_paths.h"

#include <pspkernel.h>
#include <pspiofilemgr.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define LOG_PATH KDC_BASE "kdeconnect-psp.log"

static SceUID g_fd = -1;

void kdc_log_init(void)
{
  if (g_fd >= 0) return;
  g_fd = sceIoOpen(LOG_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
  if (g_fd >= 0) kdc_log("kdeconnect-psp started");
}

void kdc_log(const char *fmt, ...)
{
  char line[320];
  va_list ap;
  unsigned long long ms = sceKernelGetSystemTimeWide() / 1000ULL;
  int n;

  if (g_fd < 0) return;
  n = snprintf(line, sizeof(line), "[%6u.%03u] ", (unsigned)(ms / 1000), (unsigned)(ms % 1000));
  va_start(ap, fmt);
  vsnprintf(line + n, sizeof(line) - (size_t)n - 2, fmt, ap);
  va_end(ap);
  n = (int)strlen(line);
  line[n++] = '\n';
  sceIoWrite(g_fd, line, (unsigned int)n);
}
