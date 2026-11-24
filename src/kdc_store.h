/* Small persistent store: settings, trusted-device certificates, helpers. */
#ifndef KDC_STORE_H
#define KDC_STORE_H

#include <stddef.h>

#include "kdc_paths.h"

#define KDC_DIR_PAIRED   KDC_BASE "paired"
#define KDC_DIR_RECEIVED KDC_BASE "received"

#ifdef __cplusplus
extern "C" {
#endif

/* Create the working directories (idempotent). */
void kdc_store_init(void);

/* Reads a whole file into a malloc'd buffer (one extra NUL byte appended,
 * not counted in *len). Returns 0 on success. Caller frees *data. */
int kdc_read_file(const char *path, unsigned char **data, size_t *len);
int kdc_write_file(const char *path, const void *data, size_t len);
int kdc_file_exists(const char *path);

/* Device ids are used in file names, so only [A-Za-z0-9_]{8,64} is accepted. */
int kdc_id_valid(const char *id);

/* settings.txt: simple key=value lines. */
int kdc_settings_get(const char *key, char *out, size_t out_size); /* 0 = found */
int kdc_settings_set(const char *key, const char *value);

/* Trusted (paired) devices: pinned DER certificate + display name. */
int  kdc_trust_load(const char *id, unsigned char **der, size_t *len); /* 0 = found */
int  kdc_trust_save(const char *id, const char *name,
                    const unsigned char *der, size_t len);
void kdc_trust_remove(const char *id);

/* peers.txt: optional list of IPv4 addresses to announce to directly. */
int kdc_peers_load(char ips[][16], int max);

#ifdef __cplusplus
}
#endif
#endif
