/* Runtime files live next to the EBOOT.PBP (or next to the PRX under
 * PSPLink, where it is loaded from host0:/). The SDK start-up code (libcglue
 * __init_cwd) sets the working directory to the folder the module was
 * launched from, so plain relative paths resolve there in both cases. */
#ifndef KDC_PATHS_H
#define KDC_PATHS_H

#define KDC_BASE "./"

#endif
