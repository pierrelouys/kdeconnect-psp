# Third-party notices

kdeconnect-psp is MIT licensed (see LICENSE). The EBOOT contains or links the following.

## kirk-rng
Copyright (c) 2025 m-c/d, MIT License. Provides the kernel helper (`kcall.prx`, embedded in the EBOOT) and the loader that expose the PSP's KIRK hardware random generator. The licence text is the one in LICENSE.

## mbedTLS
TLS, X.509 and the cryptography. Taken from the psp-packages `mbedtls` package (2.28.x), linked statically. Licensed under Apache 2.0 (or GPL-2.0-or-later, at your option).

## cJSON
JSON parsing for the KDE Connect packets. From psp-packages. MIT License.

## intraFont
Text rendering through the PSP's built-in fonts. From psp-packages. Its licence terms are not recorded in this repository; check the psp-packages `libintrafont` package before redistributing.

## PSPSDK
Start-up code, system library stubs and the build macros come from the PSPSDK / pspdev toolchain, linked statically.

## Not shipped
The app draws text with the fonts stored in the PSP's own flash (`flash0:/font/`). They are read at run time from the console and are not part of this release.
