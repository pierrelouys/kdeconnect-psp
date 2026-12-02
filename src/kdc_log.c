#include "kdc_log.h"

/* Whether logging is on when settings.ini has no "log" entry. build.sh release sets it to 0. */
#ifndef KDC_LOG_DEFAULT
#define KDC_LOG_DEFAULT 1
#endif
#include "kdc_paths.h"
#include "kdc_store.h"

#include <pspkernel.h>
#include <pspiofilemgr.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define LOG_PATH KDC_BASE "kdeconnect-psp.log"

static SceUID g_fd = -1;

void kdc_log_init(void)
{
  if (g_fd >= 0 || !kdc_log_setting()) return;
  g_fd = sceIoOpen(LOG_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
  if (g_fd >= 0) kdc_log("kdeconnect-psp started");
}

int kdc_log_enabled(void)
{
  return g_fd >= 0;
}

int kdc_log_setting(void)
{
  return kdc_setting_int("log", KDC_LOG_DEFAULT) != 0;
}

void kdc_log_set(int on)
{
  kdc_setting_set_int("log", on ? 1 : 0);
  if (on && g_fd < 0) {
    g_fd = sceIoOpen(LOG_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (g_fd >= 0) kdc_log("logging turned on");
  } else if (!on && g_fd >= 0) {
    kdc_log("logging turned off");
    sceIoClose(g_fd);
    g_fd = -1;
  }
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
