#!/usr/bin/env bash
# One build script for kdeconnect-psp.
#
#   bash build.sh        build the EBOOT.PBP only            -> build/standalone/EBOOT.PBP
#   bash build.sh release   build the EBOOT and package KDECONNECT_PSP_YYYYMMDD/ at the repo root
#   bash build.sh all       build everything (EBOOT and the PSPLink PRX), package KDECONNECT_PSP_YYYYMMDD/,
#                        stage the PSPLink folder (dist/psplink/) and run the PRX through PSPLink
#   bash build.sh clean
#
# release builds with logging off by default (-DKDC_LOG_DEFAULT=0, in build-release/); psp and all leave it on.
# The release folder holds the EBOOT, README, LICENSE and THIRD_PARTY_NOTICES.md. The PRX is for PSPLink only:
# it never goes into the release folder and lives in dist/psplink/. kcall.prx is embedded in the EBOOT and written
# out by the app on first run, so it is not shipped either.
set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
WHAT="${1:-psp}"
BUILD="$ROOT/build"                 # psp and all: logging on by default
BUILD_REL="$ROOT/build-release"     # release: logging off by default (kept apart so switching never recompiles)
# Release folder: PROJECT_NAME_YYYYMMDD, never longer than 31 characters (the name part is cut to fit).
RELNAME_BASE="KDECONNECT_PSP"
RELNAME="${RELNAME_BASE:0:22}_$(date +%Y%m%d)"
RELEASE="$ROOT/$RELNAME"
JOBS="${JOBS:-$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)}"
PSPDEV="${PSPDEV:-$HOME/pspdev}"

say() { printf '\033[1;34m[build]\033[0m %s\n' "$*"; }
die() { printf '\033[1;31m[error]\033[0m %s\n' "$*" >&2; exit 1; }

configure() {
  cmake -S "$ROOT" -B "$BUILD" -DCMAKE_TOOLCHAIN_FILE="$PSPDEV/psp/share/pspdev.cmake"
}

configure_release() {
  cmake -S "$ROOT" -B "$BUILD_REL" -DCMAKE_TOOLCHAIN_FILE="$PSPDEV/psp/share/pspdev.cmake" \
    -DCMAKE_C_FLAGS="-DKDC_LOG_DEFAULT=0"
}

package_release() {
  local pbp="$1/standalone/EBOOT.PBP"
  [[ -s "$pbp" ]] || die "$pbp not found."
  (( ${#RELNAME} <= 31 )) || die "Release folder name $RELNAME is longer than 31 characters."
  rm -rf "$ROOT"/"$RELNAME_BASE"_[0-9]*/ "$RELEASE"; mkdir -p "$RELEASE"
  cp -f "$pbp" "$RELEASE/EBOOT.PBP"
  cp -f "$ROOT/tools/release/README.md" "$RELEASE/README.md"
  cp -f "$ROOT/LICENSE.md" "$RELEASE/LICENSE"
  cp -f "$ROOT/tools/release/THIRD_PARTY_NOTICES.md" "$RELEASE/THIRD_PARTY_NOTICES.md"
  say "Release: $RELEASE"
}

case "$WHAT" in
  psp)
    configure
    cmake --build "$BUILD" --target kdeconnect-psp --parallel "$JOBS"
    ;;
  release)
    configure_release
    cmake --build "$BUILD_REL" --target kdeconnect-psp --parallel "$JOBS"
    package_release "$BUILD_REL"
    ;;
  all)
    configure
    cmake --build "$BUILD" --parallel "$JOBS"
    package_release "$BUILD"
    # everything is built already: run.sh only stages and launches
    KDC_SKIP_BUILD=1 exec "$ROOT/tools/psplink/run.sh"
    ;;
  clean)
    rm -rf "$BUILD" "$BUILD_REL" "$ROOT"/"$RELNAME_BASE"_[0-9]*/ "$ROOT/build-standalone" "$ROOT/build-psplink" "$ROOT/dist"
    ;;
  *)
    echo "usage: $0 [psp|release|all|clean]" >&2; exit 2 ;;
esac
