/* Memory monitor: logs free heap every few seconds (log file only, nothing on
 * screen) and reports failed allocations. Needs the malloc wrappers from the
 * link line (-Wl,--wrap=malloc,calloc,realloc,free, see CMakeLists.txt). */
#ifndef KDC_MEM_H
#define KDC_MEM_H

#ifdef __cplusplus
extern "C" {
#endif

/* Measures where the heap block ends. Call once at start-up, before the
 * network and TLS are running. */
void kdc_mem_start(void);
/* Cheap; call as often as you like. Takes a sample every few seconds while
 * logging is on and writes failed-allocation reports. */
void kdc_mem_poll(void);

#ifdef __cplusplus
}
#endif
#endif
