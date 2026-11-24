/* Application log file (KDC_BASE "kdeconnect-psp.log"), written unbuffered so
 * it survives a crash. Safe to call from anywhere after kdc_log_init(). */
#ifndef KDC_LOG_H
#define KDC_LOG_H

#ifdef __cplusplus
extern "C" {
#endif

void kdc_log_init(void);   /* truncates the file and writes a header line */
void kdc_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#ifdef __cplusplus
}
#endif
#endif
