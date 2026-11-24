/* Where runtime files live: next to the EBOOT (standalone) or on host0:/
 * (PSPLink build). */
#ifndef KDC_PATHS_H
#define KDC_PATHS_H

#ifdef KDC_PSPLINK
  #define KDC_BASE "host0:/"
#else
  #define KDC_BASE "./"
#endif

#endif
