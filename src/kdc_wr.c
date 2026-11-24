#include "kdc_wr.h"

#include <pspkernel.h>

#include <malloc.h>
#include <stdlib.h>
#include <string.h>

/* Largest single sceIoWrite. */
#define WR_MAX       (64 * 1024)
#define WAIT_US      50000U
/* A little below the main thread and the network threads (both 0x20): the
 * writer never delays the network stack or the TLS work, and it still runs
 * whenever those wait for data, which is when the network is the bottleneck.
 * Most of its time is spent inside the write, waiting for the card. */
#define WR_PRIO      0x24
#define WR_STACK     0x4000

struct kdc_wr {
  SceUID       fd;
  unsigned char *ring;
  size_t       size;              /* power of two */
  /* head and tail only ever grow; the index is (value & (size - 1)).
   * head is written by the producer only, tail by the writer thread only. */
  volatile size_t head, tail;
  volatile int err;               /* writer failed */
  volatile int quit;
  SceUID       thid;
  SceUID       sem_data;          /* producer -> writer: there is data */
  SceUID       sem_space;         /* writer -> producer: there is room / all done */
};

#define BARRIER() __asm__ volatile("" ::: "memory")

static void signal_sema(SceUID s)
{
  sceKernelSignalSema(s, 1);      /* max count is 1: a second signal is a no-op */
}

static int wait_sema(SceUID s)
{
  SceUInt t = WAIT_US;
  return sceKernelWaitSema(s, 1, &t);   /* < 0 on timeout */
}

static int writer_thread(SceSize args, void *argp)
{
  kdc_wr *w = *(kdc_wr **)argp;
  (void)args;
  for (;;) {
    size_t avail, off, n;
    int r;
    sceKernelWaitSema(w->sem_data, 1, NULL);
    for (;;) {
      if (w->quit) return 0;
      avail = w->head - w->tail;
      if (avail == 0) break;
      off = w->tail & (w->size - 1);
      n = avail;
      if (n > w->size - off) n = w->size - off;     /* up to the end of the ring */
      if (n > WR_MAX) n = WR_MAX;
      if (w->err) {
        w->tail += n;                               /* failed: discard */
      } else {
        r = sceIoWrite(w->fd, w->ring + off, (unsigned int)n);
        if (r != (int)n) w->err = 1;
        BARRIER();
        w->tail += n;
      }
      signal_sema(w->sem_space);
    }
  }
}

kdc_wr *kdc_wr_open(SceUID fd, size_t ring_bytes)
{
  kdc_wr *w;
  kdc_wr *self;
  size_t size = 64 * 1024;

  if (fd < 0) return NULL;
  while (size < ring_bytes && size < (size_t)1 << 24) size <<= 1;

  w = (kdc_wr *)calloc(1, sizeof(*w));
  if (!w) return NULL;
  w->fd = fd;
  /* Aligned, and halved while memory is short (down to 64 KB). */
  for (w->size = size; w->size >= 64 * 1024; w->size >>= 1) {
    w->ring = (unsigned char *)memalign(64, w->size);
    if (w->ring) break;
  }
  if (!w->ring) { free(w); return NULL; }

  w->sem_data  = sceKernelCreateSema("kdc_wr_data", 0, 0, 1, NULL);
  w->sem_space = sceKernelCreateSema("kdc_wr_space", 0, 0, 1, NULL);
  if (w->sem_data < 0 || w->sem_space < 0) goto fail;

  w->thid = sceKernelCreateThread("kdc_writer", writer_thread, WR_PRIO, WR_STACK,
                                  PSP_THREAD_ATTR_USER, NULL);
  if (w->thid < 0) goto fail;
  self = w;
  if (sceKernelStartThread(w->thid, sizeof(self), &self) < 0) {
    sceKernelDeleteThread(w->thid);
    w->thid = -1;
    goto fail;
  }
  return w;

fail:
  if (w->sem_data >= 0) sceKernelDeleteSema(w->sem_data);
  if (w->sem_space >= 0) sceKernelDeleteSema(w->sem_space);
  free(w->ring);
  free(w);
  return NULL;
}

int kdc_wr_put(kdc_wr *w, const void *data, size_t len,
               int (*idle)(void *), void *arg)
{
  const unsigned char *p = (const unsigned char *)data;

  while (len > 0) {
    size_t used, room, off, n;
    if (w->err) return -1;
    used = w->head - w->tail;
    room = w->size - used;
    if (room == 0) {
      wait_sema(w->sem_space);                      /* timeout is fine: loop */
      if (idle && idle(arg)) return -2;
      continue;
    }
    off = w->head & (w->size - 1);
    n = len < room ? len : room;
    if (n > w->size - off) n = w->size - off;
    memcpy(w->ring + off, p, n);
    BARRIER();
    w->head += n;
    signal_sema(w->sem_data);
    p += n;
    len -= n;
  }
  return w->err ? -1 : 0;
}

int kdc_wr_finish(kdc_wr *w, int (*idle)(void *), void *arg)
{
  while (w->tail != w->head) {
    if (w->err) break;
    signal_sema(w->sem_data);                       /* in case a signal was missed */
    wait_sema(w->sem_space);
    if (idle && idle(arg)) return -2;
  }
  return w->err ? -1 : 0;
}

void kdc_wr_close(kdc_wr *w)
{
  if (!w) return;
  w->quit = 1;
  signal_sema(w->sem_data);
  sceKernelWaitThreadEnd(w->thid, NULL);
  sceKernelDeleteThread(w->thid);
  sceKernelDeleteSema(w->sem_data);
  sceKernelDeleteSema(w->sem_space);
  free(w->ring);
  free(w);
}
