# kdeconnect-psp

KDE Connect file transfer for the PSP (built for a PSP-1000). Pairs with a
KDE Connect desktop or Android device on the same Wi-Fi network and sends or
receives files in both directions. Other KDE Connect plugins are not
implemented: only `kdeconnect.share.request` (files, plus shared text/URLs
saved as .txt) is advertised.

**Status: written against the SDK headers and the KDE Connect protocol.** The
latest changes were made without a compiler available, so expect a compile
error or two; interoperability still needs tuning on real hardware, see
"Things to check first".

## Build

Needs the PSP toolchain plus these packages from `psp-packages`:
`mbedtls` (2.28.x), `cjson` and `libintrafont` (the UI is drawn with the GU and
intraFont, using the PSP's built-in fonts from `flash0:/font/`: Latin, plus
Japanese `jpn0.pgf`, Chinese `gb3s1518.bwfon` and Korean `kr0.pgf` for names and
file names in those scripts). All builds use
`nproc` jobs (override with `JOBS=N`).

    make dist           # build once, stage dist/
    make standalone     # build/standalone/EBOOT.PBP
    make psplink        # build/psplink/kdeconnect-psp.prx
    make run            # build, stage and load the PRX through PSPLink

See `tools/psplink/README.md` for the PSPLink setup (WSL2 USB passthrough via
`attach-psp-wsl.ps1`, udev rule, sudo handling).

Copy `dist/memstick/PSP/GAME/KDECONNECT/` (EBOOT.PBP, kcall.prx, README.md,
LICENSE.md) to `ms0:/PSP/GAME/`. The app writes next to the
EBOOT: `kcall.prx`, `device.key.pem`, `device.crt.pem`, `kirk.seen` (short fingerprints used to
detect a generator that repeats itself between launches), `settings.ini`,
`paired/` and `received/` (the default save folder, changeable in Settings;
pictures and MP4 videos are sorted into `PICTURE/` and `VIDEO/`, see below).

Requires custom firmware that can load kernel PRX modules (the embedded
`kcall.prx`, built from the vendored kirk-rng, exposes the KIRK generator, which seeds all
key generation and TLS randomness). KIRK is the only entropy source: the
default mbedtls platform source (a clock-seeded Mersenne Twister on the PSP) is
removed at start-up. If KIRK is unavailable the app stops; there is no fallback.

## Use

1. Make sure a Wi-Fi connection is saved in the PSP network settings
   (infrastructure mode). Wi-Fi is brought up first, before the kernel helper
   or any key generation, using the same sequence as the nhpsp app
   (`pspSdkInetInit()`, disconnect, then connect to the saved profile). The
   first run lets you pick a connection (change it later in Settings). If an
   attempt fails, it is retried until the 45 s limit; then a menu offers to try
   again, choose another connection, or use the PSP's own network dialog.
   If the connection is lost later, the recovery ladder below takes over.
2. First run generates the device key and certificate (EC secp256r1, the same
   key type the Android app creates). It takes a moment and happens once.
   > Aside: the seed comes from KIRK command 0x0F, the PSP's hardware random
   > generator (a fresh TRNG sample, SHA-1-conditioned inside KIRK, at most 160
   > bits per draw), via the vendored kirk-rng by m-c/d. It is the only
   > entropy source; draws are checked and the app stops if KIRK misbehaves.
3. Start KDE Connect on the other device. The PSP announces itself by UDP
   broadcast and connects when it hears the other device.
   If broadcast is blocked, put the other device's IP (one per line) in
   `peers.txt`; the PSP then sends its announcement directly to it.
4. The main screen is a menu: UP/DOWN to move, X to choose. "Pair with ..."
   requests pairing; when the other side asks, "Accept pairing" and "Reject
   pairing" appear. "Announce now" shows while no device is linked.
   Unpairing is in Settings, behind a confirmation.
5. "Send a file" (when paired) opens a file browser on the memory stick
   (`ms0:/`, or `ef0:/` on a PSP Go, whichever the app runs from); X selects
   the file.
   Everything sent from the other device is saved. Pictures (jpg, png, gif,
   bmp, tif) go to `PICTURE/` and MP4 videos to `VIDEO/` at the root of the
   memory stick, where the PSP shows them itself; all other files go to the
   save folder chosen in Settings (default `received/` next to the EBOOT).
   Turn "Sort pictures and videos" off to put everything in the save folder.
   The transfer screen shows the exact path each file is saved to.
6. "Settings" opens: save folder (folder browser), sort pictures and
   videos, save automatically or ask for each incoming file, keep both or
   replace on a name clash, the Wi-Fi connection (choosing another one
   reconnects at once), unpair, and device info.

The main screen shows the live Wi-Fi signal (bars, percent, network name,
channel) next to the link and pairing state, and how many discovery
announcements were sent and heard.

The transfer screen shows every phase (offer, accept, TLS, certificate check,
data, finish), the live Wi-Fi signal, pairing state, elapsed time, speed and
ETA, and where the file is saved. Pressing any button stops the transfer at
once. It also stops by itself, and says why, if the other device unpairs, the
link drops, or Wi-Fi is lost. The Wi-Fi connect screen shows state, SSID,
channel, security, signal and the last apctl event/error.

The app writes `kdeconnect-psp.log` next to the EBOOT (or on `host0:/` under
PSPLink): every status line plus step-by-step codes for startup, Wi-Fi, discovery,
TLS and transfers, and a `mem:` line every 3 s with the free heap and the
largest free block (plus a line for every failed allocation). The PSPLink runner
follows it live. Logging can be turned off in Settings.

`settings.ini` accepts `name=` (device name shown on the other side).

## Transfer speed

The PSP-1000 radio is 802.11b (11 Mbit/s), which in practice means roughly
0.5-0.7 MB/s at best, and it slows every other device on the same access point
while it transfers; a quiet 2.4 GHz channel and a short distance matter more
than anything in the app. Within that limit:

* The payload socket gets a larger buffer in the direction that carries the
  file (receive buffer when receiving, send buffer when sending). All socket
  buffers come out of the network stack's single memory pool (128 KB with
  `pspSdkInetInit()`), so the size is taken from the free pool
  (`sceNetGetMallocStat`): at most half of it and at most 64 KB (the TCP window
  field is 16 bit and window scaling is not used). The size actually granted is
  read back with `getsockopt`.
* Received data is written by a second thread (`src/kdc_wr.c`) through a 256 KB
  ring buffer, so reading and decrypting from the network overlaps the memory
  stick write. If the ring or the thread cannot be created the app writes in
  place as before.

## Wi-Fi recovery

Every 5 s the app checks that apctl is connected and that the gateway answers
a TCP connect on port 80 or 443 (a refusal counts: it proves traffic flows).
Two failed checks in a row start the recovery ladder, taken from the net
diagnostics sample, with real traffic re-checked after every step:

| Step | Action |
|------|--------|
| R0 | wait 3 s (skipped if apctl is already disconnected) |
| R1 | apctl disconnect, connect the profile again |
| R2 | apctl Term/Init, connect |
| R3 | net stack Term/Init, connect |
| R4 | unload/reload the firmware net modules, stack up, connect |

If nothing works it waits 30 s and starts again; TRIANGLE stops and drops back
to the manual connect screen. KDE Connect sockets are closed before the ladder
and reopened afterwards on the (possibly new) address. The sample's resolver
step is omitted (this app does no DNS) and so is its WLAN device detach/attach
(it needs a kernel bridge). The resolver is started and stopped with the rest of
the stack (`pspSdkInetInit()` / `pspSdkInetTerm()`), but no DNS is done. Each
step is written to the log.

## Pre-generated identity (optional)

To skip on-device key generation, place your own `device.key.pem` and
`device.crt.pem` next to the EBOOT. The certificate CN becomes the device id
(8-64 chars, `[A-Za-z0-9_-]`; KDE uses 32+). Existing RSA identities still
load:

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

* `src/kdc_net.c` network stack start, Wi-Fi profiles and connect, recovery primitives, sockets
* `src/kdc_recover.c` Wi-Fi watchdog and recovery ladder
* `src/kdc_tls.c` KIRK entropy, certificate generation, TLS sessions
* `src/kdc_link.c` discovery, TLS link, pairing
* `src/kdc_share.c` file send/receive
* `src/kdc_xfer.c` transfer screen (phases, signal, pairing, elapsed, cancel)
* `src/kdc_wr.c` write-behind for received files: a ring buffer drained to the memory stick by a second thread
* `src/kdc_mem.c` heap monitor (log lines only)
* `src/kdc_store.c` settings and trusted-device store
* `src/kdc_storage.c` memory stick device (ms0:/ef0:) and where received files go
* `src/menu.c` settings menu
* `src/ui.c` GU + intraFont screens, input, pickers, PSP network dialog
* `src/main.c` startup, main screen, main loop
* `tools/psplink/` PSPLink runner and WSL2/USB helpers
* `tools/stage-dist.sh` stages `dist/` (EBOOT + kcall.prx + README + LICENSE, PSPLink files)
* `vendor/kirk-rng/` kirk-rng, vendored and trimmed (kernel helper, loader without logging, API header; see `vendor/kirk-rng/VENDOR-NOTES.md`)

kirk-rng is MIT licensed; see `vendor/kirk-rng/LICENSE.md` (copy at `LICENSE.md`).
