#include "kdc_store.h"
#include "kdc_storage.h"

#include <pspiofilemgr.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SETTINGS_PATH KDC_BASE "settings.ini"
#define INI_SECTION   "[settings]"
#define PEERS_PATH    KDC_BASE "peers.txt"

void kdc_store_init(void)
{
  sceIoMkdir(KDC_DIR_PAIRED, 0777);
  sceIoMkdir(KDC_DIR_RECEIVED, 0777);
  sceIoMkdir(kdc_save_dir(), 0777);     /* the folder chosen in Settings */
}

int kdc_read_file(const char *path, unsigned char **data, size_t *len)
{
  SceUID fd;
  SceIoStat st;
  unsigned char *buf;
  size_t size, got = 0;

  *data = NULL;
  *len = 0;
  if (sceIoGetstat(path, &st) < 0) return -1;
  size = (size_t)st.st_size;
  if (size > (4u << 20)) return -1; /* these are small config/cert files */
  fd = sceIoOpen(path, PSP_O_RDONLY, 0);
  if (fd < 0) return -1;
  buf = (unsigned char *)malloc(size + 1);
  if (!buf) { sceIoClose(fd); return -1; }
  while (got < size) {
    int r = sceIoRead(fd, buf + got, (unsigned int)(size - got));
    if (r <= 0) break;
    got += (size_t)r;
  }
  sceIoClose(fd);
  if (got != size) { free(buf); return -1; }
  buf[size] = 0;
  *data = buf;
  *len = size;
  return 0;
}

int kdc_write_file(const char *path, const void *data, size_t len)
{
  SceUID fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
  size_t done = 0;
  if (fd < 0) return -1;
  while (done < len) {
    int w = sceIoWrite(fd, (const char *)data + done, (unsigned int)(len - done));
    if (w <= 0) { sceIoClose(fd); return -1; }
    done += (size_t)w;
  }
  sceIoClose(fd);
  return 0;
}

int kdc_file_exists(const char *path)
{
  SceIoStat st;
  return sceIoGetstat(path, &st) >= 0;
}

int kdc_id_valid(const char *id)
{
  size_t i, n;
  if (!id) return 0;
  n = strlen(id);
  if (n < 8 || n > 64) return 0;
  for (i = 0; i < n; ++i) {
    char c = id[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
          (c >= 'A' && c <= 'Z') || c == '_' || c == '-'))  /* Android: [a-zA-Z0-9_-]{32,38} */
      return 0;
  }
  return 1;
}

/* ---- settings ---------------------------------------------------------- */

int kdc_settings_get(const char *key, char *out, size_t out_size)
{
  unsigned char *data;
  size_t len, klen = strlen(key);
  char *p, *line;
  int found = -1;

  if (kdc_read_file(SETTINGS_PATH, &data, &len) != 0) return -1;
  p = (char *)data;
  while (p && *p) {
    char *nl = strchr(p, '\n');
    size_t ll;
    line = p;
    if (nl) { *nl = 0; p = nl + 1; } else p = NULL;
    ll = strlen(line);
    if (ll && line[ll - 1] == '\r') line[--ll] = 0;
    if (ll > klen && strncmp(line, key, klen) == 0 && line[klen] == '=') {
      strncpy(out, line + klen + 1, out_size - 1);
      out[out_size - 1] = 0;
      found = 0;
      break;
    }
  }
  free(data);
  return found;
}

int kdc_settings_set(const char *key, const char *value)
{
  unsigned char *data = NULL;
  size_t len = 0, klen = strlen(key);
  char *out, *p;
  size_t cap, used = 0;
  int rc;

  if (kdc_read_file(SETTINGS_PATH, &data, &len) != 0) { data = NULL; len = 0; }
  cap = len + klen + strlen(value) + sizeof(INI_SECTION) + 8;
  out = (char *)malloc(cap);
  if (!out) { free(data); return -1; }

  used += (size_t)sprintf(out + used, "%s\n", INI_SECTION);
  p = data ? (char *)data : NULL;
  while (p && *p) {
    char *nl = strchr(p, '\n');
    char *line = p;
    size_t ll;
    if (nl) { *nl = 0; p = nl + 1; } else p = NULL;
    ll = strlen(line);
    if (ll && line[ll - 1] == '\r') line[--ll] = 0;
    if (ll == 0 || strcmp(line, INI_SECTION) == 0) continue;
    if (ll > klen && strncmp(line, key, klen) == 0 && line[klen] == '=') continue;
    memcpy(out + used, line, ll);
    used += ll;
    out[used++] = '\n';
  }
  used += (size_t)sprintf(out + used, "%s=%s\n", key, value);
  rc = kdc_write_file(SETTINGS_PATH, out, used);
  free(out);
  free(data);
  return rc;
}

/* ---- save folder / typed settings ----------------------------------------- */

static char g_save_dir[200] = "";

void kdc_path_join(const char *dir, const char *name, char *out, size_t n)
{
  size_t dl = strlen(dir);
  snprintf(out, n, "%s%s%s", dir, (dl && dir[dl - 1] == '/') ? "" : "/", name);
}

static void trim_dir(char *d)
{
  size_t n = strlen(d);
  /* keep "ms0:/" intact, strip other trailing slashes */
  while (n > 1 && d[n - 1] == '/' && d[n - 2] != ':') d[--n] = 0;
}

const char *kdc_save_dir(void)
{
  if (!g_save_dir[0]) {
    char v[200];
    if (kdc_settings_get("savedir", v, sizeof(v)) == 0 && v[0]) {
      strncpy(g_save_dir, v, sizeof(g_save_dir) - 1);
      g_save_dir[sizeof(g_save_dir) - 1] = 0;
    } else {
      /* "received" next to the app, as a full path where it is known. */
      snprintf(g_save_dir, sizeof(g_save_dir), "%s", kdc_storage_default_dir());
    }
    trim_dir(g_save_dir);
  }
  return g_save_dir;
}

int kdc_save_dir_set(const char *dir)
{
  char d[200];
  if (!dir || !dir[0] || strlen(dir) >= sizeof(d)) return -1;
  strcpy(d, dir);
  trim_dir(d);
  sceIoMkdir(d, 0777);                       /* fine if it already exists */
  if (kdc_settings_set("savedir", d) != 0) return -1;
  strcpy(g_save_dir, d);
  return 0;
}

int kdc_setting_int(const char *key, int def)
{
  char v[16];
  if (kdc_settings_get(key, v, sizeof(v)) != 0) return def;
  return atoi(v);
}

int kdc_setting_set_int(const char *key, int v)
{
  char b[16];
  snprintf(b, sizeof(b), "%d", v);
  return kdc_settings_set(key, b);
}

/* ---- trusted devices ---------------------------------------------------- */

int kdc_trust_load(const char *id, unsigned char **der, size_t *len)
{
  char path[96];
  if (!kdc_id_valid(id)) return -1;
  snprintf(path, sizeof(path), KDC_DIR_PAIRED "/%s.der", id);
  return kdc_read_file(path, der, len);
}

int kdc_trust_save(const char *id, const char *name,
                   const unsigned char *der, size_t len)
{
  char path[96];
  if (!kdc_id_valid(id)) return -1;
  snprintf(path, sizeof(path), KDC_DIR_PAIRED "/%s.der", id);
  if (kdc_write_file(path, der, len) != 0) return -1;
  snprintf(path, sizeof(path), KDC_DIR_PAIRED "/%s.name", id);
  kdc_write_file(path, name, strlen(name));
  return 0;
}

void kdc_trust_remove(const char *id)
{
  char path[96];
  if (!kdc_id_valid(id)) return;
  snprintf(path, sizeof(path), KDC_DIR_PAIRED "/%s.der", id);
  sceIoRemove(path);
  snprintf(path, sizeof(path), KDC_DIR_PAIRED "/%s.name", id);
  sceIoRemove(path);
}

/* ---- peers.txt ---------------------------------------------------------- */

int kdc_peers_load(char ips[][16], int max)
{
  unsigned char *data;
  size_t len;
  char *p;
  int n = 0;

  if (kdc_read_file(PEERS_PATH, &data, &len) != 0) return 0;
  p = (char *)data;
  while (p && *p && n < max) {
    char *nl = strchr(p, '\n');
    char *line = p;
    size_t ll;
    if (nl) { *nl = 0; p = nl + 1; } else p = NULL;
    ll = strlen(line);
    while (ll && (line[ll - 1] == '\r' || line[ll - 1] == ' ')) line[--ll] = 0;
    while (*line == ' ') line++;
    ll = strlen(line);
    if (ll < 7 || ll > 15 || line[0] == '#') continue;
    strcpy(ips[n++], line);
  }
  free(data);
  return n;
}
