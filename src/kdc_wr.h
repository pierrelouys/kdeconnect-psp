/* Asynchronous file writer: the receive loop copies data into a ring buffer
 * and a second thread writes it to the memory stick, so the network read (and
 * the TLS decryption) overlaps the slow memory stick write instead of waiting
 * for it. One producer (the thread that calls kdc_wr_put) and one consumer
 * (the writer thread). */
#ifndef KDC_WR_H
#define KDC_WR_H

#include <stddef.h>
#include <pspiofilemgr.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct kdc_wr kdc_wr;

/* Starts a writer for the open file `fd` (which stays owned by the caller).
 * `ring_bytes` is the wanted ring size; smaller rings are tried when memory is
 * short. Returns NULL when no ring or thread can be had: the caller then
 * writes directly with sceIoWrite. */
kdc_wr *kdc_wr_open(SceUID fd, size_t ring_bytes);

/* Queues `len` bytes. When the ring is full it waits for the writer; while
 * waiting it calls idle(arg) about every 50 ms, and a non-zero result stops
 * the wait. Returns 0 on success, -1 when the writer has failed (short write:
 * memory stick full or removed), -2 when idle() asked to stop. */
int kdc_wr_put(kdc_wr *w, const void *data, size_t len,
               int (*idle)(void *), void *arg);

/* Waits until everything queued has been written. Same return values. */
int kdc_wr_finish(kdc_wr *w, int (*idle)(void *), void *arg);

/* Stops the writer thread (queued data that was not written yet is dropped)
 * and frees the ring. Call it before sceIoClose() on the file. */
void kdc_wr_close(kdc_wr *w);

#ifdef __cplusplus
}
#endif
#endif
