# PSPLink workflow

Builds kdeconnect-psp as a PSPLink PRX (and the standalone EBOOT), exposes
`dist/psplink/` as `host0:/`, and starts the PRX with `ldstart`.

## Requirements

- A PSP running PSPLINK, connected by USB Type-B.
- PSPDEV/PSPSDK with `cmake`, `psp-gcc`, `psp-prxgen`, `psp-build-exports`,
  `psp-fixup-imports`, `mksfoex`, `pack-pbp`, `xxd`, `usbhostfs_pc`, `pspsh`.
- On WSL2, `usbipd-win` on Windows. `attach-psp-wsl.ps1` (kept alongside the
  runner) is called automatically; it performs the one-time privileged
  `usbipd bind` when needed and attaches the PSP to WSL.
- On Linux/WSL, `usbhostfs_pc` runs without sudo when the PSP USB node is
  accessible; otherwise sudo is requested. Install the udev rule once with
  `bash tools/psplink/install-udev-rule.sh` to avoid it.

## Run

    bash tools/psplink/run.sh --build-only
    bash tools/psplink/run.sh

Build parallelism defaults to `nproc`; override with `JOBS=N`. Other overrides:
`PSPDEV`, `PSPLINK_PORT`, `USBHOSTFS_SUDO`, `PSPLINK_HOST_DIR`.

In the PSPLink build, runtime files (`device.key.pem`, `device.crt.pem`,
`settings.ini`, `peers.txt`, `paired/`, `received/`, and the extracted
`kcall.prx`, `kdeconnect-psp.log`) live on `host0:/`, i.e. in `dist/psplink/`, and survive relaunches.
The release folder (`KDECONNECT_PSP_YYYYMMDD/`, 31 characters at most) is packaged by `bash build.sh release`, not by this runner.
