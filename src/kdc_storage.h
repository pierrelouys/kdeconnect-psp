/* Where received files go. Everything is accepted. Pictures and MP4 videos
 * can be put where the XMB looks for them (PICTURE/ and VIDEO/ at the root of
 * the memory stick); everything else, and those too when sorting is switched
 * off in Settings, goes into the save folder chosen in Settings (default:
 * "received" next to the app). The memory stick device (ms0: on most models,
 * ef0: on a PSP Go) is taken from where the app was started. */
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

/* Detects the storage device. Idempotent; called on demand as well. */
void kdc_storage_init(void);

/* "ms0:/" or "ef0:/". */
const char *kdc_storage_root(void);

/* Default save folder ("received" next to the app), no trailing slash. */
const char *kdc_storage_default_dir(void);

/* Chooses the folder kind from the file name's extension. Never rejects. */
kdc_kind kdc_kind_of(const char *filename);

/* Setting "sortmedia" (default on): pictures and videos go to PICTURE/ and
 * VIDEO/ instead of the save folder. */
int  kdc_storage_sort_enabled(void);

/* Folder path for a kind, no trailing slash; nothing is created. */
void kdc_storage_path(kdc_kind k, char *out, size_t n);

/* Same, but creates the folder if needed. 0 = folder exists afterwards. */
int  kdc_storage_dir(kdc_kind k, char *out, size_t n);

#ifdef __cplusplus
}
#endif
#endif
