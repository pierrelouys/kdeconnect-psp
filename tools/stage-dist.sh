#!/usr/bin/env bash
# Stage build outputs into dist/ (no compiling happens here).
#
#   dist/psplink/                        host0:/ for PSPLink: PRX, ELF, EBOOT.PBP, kcall.prx
#   dist/memstick/PSP/GAME/KDECONNECT/   EBOOT.PBP, kcall.prx, README.md, LICENSE.md
#
#   tools/stage-dist.sh [BUILD_DIR]      (default: <repo>/build)
set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
APP="kdeconnect-psp"
BUILD_DIR="${1:-$ROOT/build}"
DIST="$ROOT/dist"
HOST_DIR="${PSPLINK_HOST_DIR:-$DIST/psplink}"
GAME_DIR="$DIST/memstick/PSP/GAME/KDECONNECT"

say() { printf '\033[1;34m[dist]\033[0m %s\n' "$*"; }
die() { printf '\033[1;31m[error]\033[0m %s\n' "$*" >&2; exit 1; }

PBP="$BUILD_DIR/standalone/EBOOT.PBP"
PRX="$BUILD_DIR/psplink/$APP.prx"
ELF="$BUILD_DIR/psplink/$APP"
KCALL="$BUILD_DIR/kernel/kcall.prx"
for f in "$PBP" "$PRX" "$ELF" "$KCALL"; do
  [[ -s "$f" ]] || die "$f not found (build first)."
done

# host0:/ for PSPLink. Runtime files (device key and certificate, paired/,
# received/, settings.ini, ...) are kept; only build artifacts are replaced.
mkdir -p "$HOST_DIR"
rm -f "$HOST_DIR/$APP.prx" "$HOST_DIR/$APP.elf" "$HOST_DIR/EBOOT.PBP" "$HOST_DIR/kcall.prx"
cp "$PRX" "$HOST_DIR/$APP.prx"
cp "$ELF" "$HOST_DIR/$APP.elf"
cp "$PBP" "$HOST_DIR/EBOOT.PBP"
cp "$KCALL" "$HOST_DIR/kcall.prx"

# Memory Stick: everything the app needs to run, plus its docs.
rm -rf "$GAME_DIR"
mkdir -p "$GAME_DIR"
cp "$PBP" "$GAME_DIR/EBOOT.PBP"
cp "$KCALL" "$GAME_DIR/kcall.prx"
cp "$ROOT/README.md" "$GAME_DIR/README.md"
cp "$ROOT/LICENSE.md" "$GAME_DIR/LICENSE.md"

say "PSPLink files:  $HOST_DIR"
say "Memory Stick:   $GAME_DIR"
