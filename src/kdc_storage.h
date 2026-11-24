/* Where received files go. Everything is accepted; files the PSP can show
 * itself are put where the XMB looks for them, everything else goes into a
 * separate folder next to the app. The memory stick device (ms0: on most
 * models, ef0: on a PSP Go) is taken from where the app was started. */
#ifndef KDC_STORAGE_H
#define KDC_STORAGE_H

#include <stddef.h>

typedef enum {
  KDC_KIND_OTHER = 0,    /* anything the PSP cannot show by itself */
  KDC_KIND_PICTURE,      /* jpg, png, gif, bmp, tif */
  KDC_KIND_VIDEO         /* mp4, m4v */
} kdc_kind;

#ifdef __cplusplus
extern "C" {
#endif

/* Detects the storage device. Call once at startup (after the log). */
void kdc_storage_init(void);

/* "ms0:/" or "ef0:/". */
const char *kdc_storage_root(void);

/* Chooses the folder kind from the file name's extension. Never rejects. */
kdc_kind kdc_kind_of(const char *filename);

/* Folder path for a kind, no trailing slash; nothing is created. */
void kdc_storage_path(kdc_kind k, char *out, size_t n);

/* Same, but creates the folder if needed. 0 = folder exists afterwards. */
int  kdc_storage_dir(kdc_kind k, char *out, size_t n);

#ifdef __cplusplus
}
#endif
#endif
