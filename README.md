# kdeconnect-psp

KDE Connect file transfer for the PSP (built for a PSP-1000). Pairs with a
KDE Connect desktop or Android device on the same Wi-Fi network and sends or
receives files in both directions. Other KDE Connect plugins are not
implemented: only `kdeconnect.share.request` (files, plus shared text/URLs
saved as .txt) is advertised.

**Status: written against the SDK headers and the KDE Connect protocol, never
compiled or run.** Expect to fix a few compile errors and to tune
interoperability on real hardware; the places most likely to need it are
listed under "Things to check first".

## Build

Needs the PSP toolchain plus these packages from `psp-packages`:
`mbedtls` (2.28.x), `cjson` and `libintrafont` (the UI is drawn with the GU and
intraFont, using the PSP's built-in fonts from `flash0:/font/`). All builds use `nproc` jobs (override with
`JOBS=N`).

    make standalone     # build-standalone/EBOOT.PBP
    make psplink        # build-psplink/ (PRX, host0:/ paths)
    make run            # build both and load the PRX through PSPLink

See `tools/psplink/README.md` for the PSPLink setup (WSL2 USB passthrough via
`attach-psp-wsl.ps1`, udev rule, sudo handling).

Copy `EBOOT.PBP` to `ms0:/PSP/GAME/KDECONNECT/`. The app writes next to the
EBOOT: `kcall.prx`, `device.key.pem`, `device.crt.pem`, `settings.txt`,
`paired/` and `received/` (other files).

Requires custom firmware that can load kernel PRX modules (the embedded
`kcall.prx`, built from the vendored kirk-rng, exposes the KIRK generator, which seeds all
key generation and TLS randomness). If KIRK is unavailable the app stops
instead of falling back to weaker randomness.

## Use

1. Make sure a Wi-Fi connection is saved in the PSP network settings
   (infrastructure mode). Wi-Fi is brought up first, before the kernel helper
   or any key generation, using the same sequence as the nhpsp app
   (`pspSdkInetInit()`, disconnect, then connect to the saved profile). The
   first run lets you pick a connection; hold L at startup to pick again. If
   the connection fails, SQUARE opens the PSP's own network dialog instead.
   If the connection is lost later it reconnects the same way.
2. First run generates the device key and certificate (EC secp256r1, the same
   key type the Android app creates). It takes a moment and happens once.
3. Start KDE Connect on the other device. The PSP announces itself by UDP
   broadcast and connects when it hears the other device.
   If broadcast is blocked, put the other device's IP (one per line) in
   `peers.txt`; the PSP then sends its announcement directly to it.
4. SQUARE on the PSP requests pairing (or accept a request from the other
   side with X / reject with O). Unpairing is in the settings menu (SELECT),
   behind a confirmation.
5. TRIANGLE (when paired) opens a file browser on `ms0:/`; X selects the file.
   Everything sent from the other device is saved. Pictures (jpg, png, gif,
   bmp, tif) go to `PICTURE/` and MP4 videos to `VIDEO/` at the root of the
   memory stick (`ms0:/`, or `ef0:/` on a PSP Go, whichever the app runs from),
   where the PSP shows them itself. All other files go to `received/` next to
   the EBOOT. After each transfer the app shows the folder it saved to;
   SELECT > "Where files are saved" lists all three.
5b. SELECT opens the settings menu: unpair, where files are saved, choose a
   different Wi-Fi connection, device info.
   Hold CIRCLE to cancel a transfer.

The app writes `kdeconnect-psp.log` next to the EBOOT (or on `host0:/` under
PSPLink): every status line plus step-by-step codes for startup, Wi-Fi, discovery,
TLS and transfers. The PSPLink runner follows it live.

`settings.txt` accepts `name=` (device name shown on the other side).

## Pre-generated identity (optional)

To skip on-device key generation, place your own `device.key.pem` and
`device.crt.pem` next to the EBOOT. The certificate CN becomes the device id
(8-64 chars, `[A-Za-z0-9_]`; KDE uses 32+):

    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -sha256 -days 9000 \
      -keyout device.key.pem -out device.crt.pem \
      -subj "/CN=$(openssl rand -hex 16)/O=KDE/OU=KDE Connect"

## Protocol summary (as implemented, protocol version 7)

* UDP 1716 broadcast of an identity packet; TCP listener on the first free
  port in 1716-1764 (advertised as `tcpPort`).
* The device that opens the TCP connection sends its identity in plain text,
  then acts as the TLS **server**; the accepting device is the TLS **client**.
  Both present certificates; the certificate CN must equal the device id.
* Pairing: `kdeconnect.pair` `{pair:true|false}`; on acceptance the peer's DER
  certificate is pinned in `paired/<id>.der`. Later connections must present
  the identical certificate.
* Files: sender opens a listener in 1739-1764, sends `kdeconnect.share.request`
  with `filename`, `payloadSize`, `payloadTransferInfo.port`; the receiver
  connects, TLS runs again (listener = server), payload bytes follow. The
  payload channel's certificate is checked against the pinned one.

One link at a time; no multi-device handling.

## Things to check first

* TLS roles (server = TCP opener) are set in `kdc_link.c`
  (`link_finish(..., 1)` in `kdc_link_connect_out`, `0` in
  `kdc_link_accept_in`). If the handshake fails against every peer, swap them.
* Protocol version 8 peers are served at version 7. If a future peer refuses
  that, v8 needs the second identity exchange inside TLS and a `timestamp` in
  pair requests.
* `mbedtls_ssl_conf_cert_req_ca_list` is used only if the macro exists in your
  mbedtls build.
* A pairing request from the other side that carries a `timestamp` is
  accepted without checking the clock.

## Files

* `src/kdc_net.c` network stack start, Wi-Fi profiles and connect, sockets
* `src/kdc_tls.c` KIRK entropy, certificate generation, TLS sessions
* `src/kdc_link.c` discovery, TLS link, pairing
* `src/kdc_share.c` file send/receive
* `src/kdc_store.c` settings and trusted-device store
* `src/kdc_storage.c` memory stick device (ms0:/ef0:) and where received files go
* `src/ui.c` GU + intraFont screens, input, file browser, PSP network dialog
* `src/main.c` startup, main screen, main loop
* `tools/psplink/` PSPLink runner and WSL2/USB helpers
* `vendor/kirk-rng/` kirk-rng, vendored and trimmed (kernel helper, loader without logging, API header; see `vendor/kirk-rng/VENDOR-NOTES.md`)

kirk-rng is MIT licensed; see `vendor/kirk-rng/LICENSE.md` (copy at `LICENSE.md`).
