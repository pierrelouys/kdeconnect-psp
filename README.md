# KDE Connect PSP

A KDE Connect client for the PSP. It talks to the Android and Windows versions of KDE Connect, and does one thing: file transfers, in both directions. No notifications, clipboard sync, remote input or anything else. Shared text and URLs from the other device are saved as `.txt` files.

It runs on a real PSP-1000.

The key and certificate generation and all TLS randomness are seeded from the PSP's KIRK hardware random generator, through kirk-rng's kernel helper (vendored in `vendor/kirk-rng/`), which is mcid's code. The default mbedTLS entropy source is removed at start-up, and if KIRK can't be used the app stops. It was done just because it could be.

![The main screen: the PSP's name and Wi-Fi signal, the paired computer, and the status lines](img/20261202020418.png)

*The main screen after pairing with a computer named DESKTOP-8D4TRS9. The top shows the PSP's IP address, its device name and id, and the Wi-Fi signal and network. Below are the paired device, "Search for devices now" with its discovery counters (heard 0, sent 9), and Settings. The two lines at the bottom are the pairing status.*

## Speed

Receiving works normally, at 300 kbps or better on average. Sending from the PSP is ridiculously slow, around 10 kbps. That may just be my PSP.

Received files are written to the memory stick by a second thread through a 256 KB ring buffer, so network reads and the write overlap (`src/kdc_wr.c`).

## Build

Needs the PSP toolchain (pspdev) and, from `psp-packages`, `mbedtls` (2.28.x), `cjson` and `libintrafont`.

    bash build.sh           EBOOT.PBP only            -> build/standalone/EBOOT.PBP
    bash build.sh release   build, then package KDECONNECT_PSP_YYYYMMDD/ at the repo root
    bash build.sh all       build everything, package KDECONNECT_PSP_YYYYMMDD/, stage dist/psplink/ and run the PRX through PSPLink
    bash build.sh clean

`KDECONNECT_PSP_YYYYMMDD/` holds the EBOOT, README, LICENSE and THIRD_PARTY_NOTICES.md. Copy it to `ms0:/PSP/GAME/`. The PRX is only for PSPLink: it is never in the release folder and is staged in `dist/psplink/`. The embedded `kcall.prx` is written out next to the EBOOT by the app on first run.

CMake does the actual build (one compile, two links: the EBOOT and the PSPLink PRX come from the same objects). The `Makefile` is a thin wrapper around it. PSPLink setup, including the WSL2 USB passthrough, is in `tools/psplink/README.md`.

## Using it

1. Save a Wi-Fi connection in the PSP network settings (infrastructure mode). The first run asks which one to use; it can be changed in Settings. If the connection drops, the app runs a recovery ladder (reconnect, apctl reinit, net stack reinit, firmware net module reload) and logs every step.
2. The first run generates the device key and certificate (EC secp256r1). It happens once.
3. Start KDE Connect on the other device. The PSP announces itself by UDP broadcast. If broadcast is blocked, put the other device's IP, one per line, in `peers.txt` next to the EBOOT.
4. Pair from the main menu (UP/DOWN to move, X to choose). The peer's certificate is pinned in `paired/` and later connections must present the same one.
5. "Send a file" opens a browser on the memory stick. Everything sent from the other device is saved: pictures go to `PICTURE/` and MP4 videos to `VIDEO/` at the memory stick root, everything else to `received/` next to the EBOOT. The save folder, the sorting, ask-or-auto-save and clash handling are in Settings, which also has a Device info screen with this PSP's name, id, address and storage. `settings.ini` also accepts `name=` for the device name shown on the other side.

Pressing any button during a transfer stops it. The app can log to `kdeconnect-psp.log` next to the EBOOT. Logging is off by default in the release build and on in the other builds; either way it is switched in Settings.

![The Settings screen: save folder, picture and video sorting, incoming files, name clashes, Wi-Fi connection, log file and device info](img/20261202020336.png)

*The Settings screen. Received files are saved in `./received` by default. Pictures and videos are sorted to `ms0:/PICTURE` and `ms0:/VIDEO`, incoming files are saved automatically, and a file that already exists is kept and the new one renamed. The Wi-Fi connection is asked for at start, and the log file is on (this is not a release build; the release starts with it off).*

To skip on-device key generation, put your own `device.key.pem` and `device.crt.pem` next to the EBOOT. The certificate CN becomes the device id (8-64 characters of `[A-Za-z0-9_-]`).

## Protocol

KDE Connect protocol version 7. Discovery is UDP on port 1716; the TCP listener takes the first free port in 1716-1764. The side that opens the TCP connection acts as the TLS server. Files use a separate listener in 1739-1764 with `kdeconnect.share.request`, and only the share plugin is advertised. One link at a time.

## Source layout

* `src/kdc_net.c`, `src/kdc_recover.c`: network stack, Wi-Fi connect, watchdog and recovery
* `src/kdc_tls.c`: KIRK entropy, certificate generation, TLS sessions
* `src/kdc_link.c`: discovery, link, pairing
* `src/kdc_share.c`, `src/kdc_wr.c`, `src/kdc_xfer.c`: file transfer, write-behind, transfer screen
* `src/kdc_store.c`, `src/kdc_storage.c`: settings, paired devices, where received files go
* `src/ui.c`, `src/menu.c`, `src/main.c`: screens (GU and intraFont), menus, main loop
* `vendor/kirk-rng/`: trimmed copy of kirk-rng (see its `VENDOR-NOTES.md`)
* `tools/`: PSPLink runner, release docs, staging

## Licence

MIT, see `LICENSE.md`. That text is mcid's (m-c/d) licence for the kernel helper and loader in `vendor/kirk-rng/`; the rest has no named copyright holder. Third-party components are listed in `tools/release/THIRD_PARTY_NOTICES.md`.
