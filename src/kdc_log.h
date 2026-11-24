/* Application log file (KDC_BASE "kdeconnect-psp.log"), written unbuffered so
 * it survives a crash. Safe to call from anywhere after kdc_log_init(). */
#ifndef KDC_LOG_H
#define KDC_LOG_H

#ifdef __cplusplus
extern "C" {
#endif

void kdc_log_init(void);   /* truncates the file and writes a header line; does nothing when logging is off */
int  kdc_log_enabled(void);        /* 1 while the log file is open */
int  kdc_log_setting(void);        /* 1 when logging is on (setting "log", default on) */
void kdc_log_set(int on);          /* saves the setting and opens/closes the file */
void kdc_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#ifdef __cplusplus
}
#endif
#endif
