/*
 * Heap monitor. The heap is one block taken from the user partition and
 * handed to newlib malloc through sbrk(), so free memory is known without
 * allocating anything:
 *
 *   free      = mallinfo().fordblks    free bytes inside the arena
 *             + (heap_end - sbrk(0))   heap block not yet given to malloc
 *   top_block = mallinfo().keepcost    free chunk at the top of the arena
 *             + (heap_end - sbrk(0))   a lower bound of the largest block
 *
 * heap_end is not exported by the SDK. It is measured once in kdc_mem_start():
 * malloc is asked for 256 KB, 64 KB, 16 KB and 4 KB blocks until it refuses,
 * sbrk(0) is read, and everything is freed again. A sample afterwards is only
 * mallinfo() plus sbrk(0), taken from kdc_mem_poll() on the calling thread.
 *
 * The wrappers take no lock; they only count failed requests.
 */
#include "kdc_mem.h"
#include "kdc_log.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <malloc.h>
#include <unistd.h>

#include <pspkernel.h>

#define MIB 1048576U
#define SAMPLE_PERIOD_US 3000000U
#define SAMPLE_WARN_US 20000U

enum { OP_NONE, OP_MALLOC, OP_CALLOC, OP_REALLOC };

static int g_ready;
static int g_calibrating;
static uintptr_t g_heap_end;
static unsigned int g_calibration_us;
static unsigned int g_last_sample_us;

static volatile unsigned int g_fail_count;
static volatile unsigned int g_fail_op;
static volatile unsigned int g_fail_size;
static volatile unsigned int g_fail_thread;
static unsigned int g_logged_fail_count;

extern void *__real_malloc(size_t size), *__real_calloc(size_t n, size_t size);
extern void *__real_realloc(void *ptr, size_t size);
extern void __real_free(void *ptr);

static void record_failure(unsigned int op, size_t size)
{
  if (g_calibrating) return;      /* calibration runs malloc until it refuses */
  g_fail_op = op;
  g_fail_size = (unsigned int)size;
  g_fail_thread = (unsigned int)sceKernelGetThreadId();
  g_fail_count++;
}

void *__wrap_malloc(size_t size)
{
  void *r = __real_malloc(size);
  if (r == NULL && size != 0) record_failure(OP_MALLOC, size);
  return r;
}

void *__wrap_calloc(size_t n, size_t size)
{
  void *r = __real_calloc(n, size);
  if (r == NULL && n != 0 && size != 0) record_failure(OP_CALLOC, n * size);
  return r;
}

void *__wrap_realloc(void *ptr, size_t size)
{
  void *r = __real_realloc(ptr, size);
  if (r == NULL && size != 0) record_failure(OP_REALLOC, size);
  return r;
}

void __wrap_free(void *ptr)
{
  __real_free(ptr);
}

static const char *op_name(unsigned int op)
{
  switch (op) {
    case OP_MALLOC: return "malloc";
    case OP_CALLOC: return "calloc";
    case OP_REALLOC: return "realloc";
  }
  return "?";
}

/* Blocks are chained through their own first word, so no array is allocated
 * while the heap is being filled. */
static int calibrate_heap_end(void)
{
  static const size_t steps[] = { 256U * 1024U, 64U * 1024U, 16U * 1024U, 4U * 1024U };
  void *head = NULL, *brk;
  size_t i;
  unsigned int t0 = sceKernelGetSystemTimeLow();

  g_calibrating = 1;
  for (i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) {
    void *block;
    while ((block = __wrap_malloc(steps[i])) != NULL) {
      *(void **)block = head;
      head = block;
    }
  }
  brk = sbrk(0);
  while (head) {
    void *next = *(void **)head;
    __wrap_free(head);
    head = next;
  }
  g_calibrating = 0;
  g_calibration_us = sceKernelGetSystemTimeLow() - t0;

  if (brk == (void *)-1) return -1;
  g_heap_end = (uintptr_t)brk;
  return 0;
}

static void sample(void)
{
  struct mallinfo mi;
  void *brk;
  uint32_t room = 0, total, top;
  unsigned int t0 = sceKernelGetSystemTimeLow(), us;

  mi = mallinfo();
  brk = sbrk(0);
  if (brk != (void *)-1 && g_heap_end > (uintptr_t)brk)
    room = (uint32_t)(g_heap_end - (uintptr_t)brk);
  total = (uint32_t)mi.fordblks + room;
  top = (uint32_t)mi.keepcost + room;
  us = sceKernelGetSystemTimeLow() - t0;

  kdc_log("mem: free=%u.%u MB (%u bytes) top_block=%u.%u MB (%u bytes) in_use=%u arena=%u sample=%u us",
          total / MIB, (total % MIB) * 10U / MIB, total,
          top / MIB, (top % MIB) * 10U / MIB, top,
          (unsigned int)mi.uordblks, (unsigned int)mi.arena, us);
  if (us >= SAMPLE_WARN_US) kdc_log("mem: sample took %u us", us);
}

void kdc_mem_start(void)
{
  if (calibrate_heap_end() < 0) {
    kdc_log("mem: sbrk(0) failed, heap end unknown; no memory samples");
    return;
  }
  g_ready = 1;
  g_last_sample_us = sceKernelGetSystemTimeLow();
  kdc_log("mem: monitor started, heap_end=0x%08x, calibration=%u us, sample every %u s",
          (unsigned int)g_heap_end, g_calibration_us, SAMPLE_PERIOD_US / 1000000U);
  if (kdc_log_enabled()) sample();
}

void kdc_mem_poll(void)
{
  if (g_ready && kdc_log_enabled()) {
    unsigned int now = sceKernelGetSystemTimeLow();
    if ((unsigned int)(now - g_last_sample_us) >= SAMPLE_PERIOD_US) {
      g_last_sample_us = now;
      sample();
    }
  }
  if (g_fail_count != g_logged_fail_count) {
    kdc_log("mem: ALLOCATION FAILED op=%s request=%u bytes thread=%u total_failures=%u",
            op_name(g_fail_op), g_fail_size, g_fail_thread, g_fail_count);
    g_logged_fail_count = g_fail_count;
  }
}
