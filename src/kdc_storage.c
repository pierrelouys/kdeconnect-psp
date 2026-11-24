#include "kdc_storage.h"
#include "kdc_store.h"

#include <pspiofilemgr.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>

static int  g_inited = 0;
static char g_root[8] = "ms0:/";
static char g_others[200] = "";

static int prefix_ci(const char *s, const char *prefix)
{
  for (; *prefix; ++s, ++prefix) {
    char a = *s, b = *prefix;
    if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
    if (a != b) return 0;
  }
  return 1;
}

static int dev_has_psp(const char *dev)
{
  char p[16];
  SceIoStat st;
  snprintf(p, sizeof(p), "%s/PSP", dev);
  return sceIoGetstat(p, &st) >= 0;
}

void kdc_storage_init(void)
{
  char cwd[256] = "";
  const char *dev;
  int from_cwd = 0;
  size_t n;

  if (g_inited) return;
  g_inited = 1;

  if (getcwd(cwd, sizeof(cwd)) == NULL) cwd[0] = 0;

  if (prefix_ci(cwd, "ms0:"))      { dev = "ms0:"; from_cwd = 1; }
  else if (prefix_ci(cwd, "ef0:")) { dev = "ef0:"; from_cwd = 1; }
  else if (dev_has_psp("ms0:"))    dev = "ms0:";
  else if (dev_has_psp("ef0:"))    dev = "ef0:";
  else                             dev = "ms0:";
  snprintf(g_root, sizeof(g_root), "%s/", dev);

#ifdef KDC_PSPLINK
  snprintf(g_others, sizeof(g_others), "%s", KDC_DIR_RECEIVED);
  (void)from_cwd;
#else
  if (from_cwd) {
    n = strlen(cwd);
    while (n > 0 && cwd[n - 1] == '/') cwd[--n] = 0;
    snprintf(g_others, sizeof(g_others), "%s/received", cwd);
  } else {
    snprintf(g_others, sizeof(g_others), "%s", KDC_DIR_RECEIVED);
  }
#endif
}

const char *kdc_storage_root(void)
{
  kdc_storage_init();
  return g_root;
}

static const char *ext_of(const char *name)
{
  const char *dot = strrchr(name, '.');
  return dot ? dot + 1 : "";
}

static int ext_is(const char *name, const char *const *list)
{
  const char *e = ext_of(name);
  char low[8];
  size_t i, n = strlen(e);
  if (n == 0 || n >= sizeof(low)) return 0;
  for (i = 0; i < n; ++i) {
    char c = e[i];
    if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    low[i] = c;
  }
  low[n] = 0;
  for (; *list; ++list)
    if (strcmp(low, *list) == 0) return 1;
  return 0;
}

kdc_kind kdc_kind_of(const char *filename)
{
  static const char *const pics[]   = { "jpg", "jpeg", "png", "gif", "bmp", "tif", "tiff", NULL };
  static const char *const videos[] = { "mp4", "m4v", NULL };
  if (ext_is(filename, pics))   return KDC_KIND_PICTURE;
  if (ext_is(filename, videos)) return KDC_KIND_VIDEO;
  return KDC_KIND_OTHER;
}

void kdc_storage_path(kdc_kind k, char *out, size_t n)
{
  kdc_storage_init();
  switch (k) {
    case KDC_KIND_PICTURE: snprintf(out, n, "%sPICTURE", g_root); break;
    case KDC_KIND_VIDEO:   snprintf(out, n, "%sVIDEO", g_root); break;
    default:               snprintf(out, n, "%s", g_others); break;
  }
}

int kdc_storage_dir(kdc_kind k, char *out, size_t n)
{
  SceIoStat st;
  kdc_storage_path(k, out, n);
  sceIoMkdir(out, 0777);   /* already existing is fine */
  return sceIoGetstat(out, &st) >= 0 ? 0 : -1;
}
