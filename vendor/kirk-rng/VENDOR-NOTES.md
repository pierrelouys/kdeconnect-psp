# Vendored kirk-rng

Used by kdeconnect-psp for the KIRK hardware random generator.

Kept: `kernel/` (kcall.prx source), `kcall-loader.c/.h`, `app/kirk-trng.h`
(user-side API), `LICENSE.md`, `scripts/attach-psp-wsl.ps1` and
`scripts/wsl-usb.sh`.

Changed: the loader always writes `./kcall.prx` (relative to the launch folder; no PSPLink/standalone defines); all logging was removed from the loader (kirk-rng does not log; the
application does). The sample app, its logger (`psp-log.*`), the top-level
build files, the analysis tooling and the sample build scripts were dropped
because they depended on that logger.
