#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd -- "$(dirname -- "$0")" && pwd)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/.." && pwd)"
export PSPDEV="${PSPDEV:-$HOME/pspdev}"
EXTRA_PATH=""
for P in /opt/homebrew/bin /usr/local/bin; do
 if [[ -d "$P" ]]; then EXTRA_PATH="$EXTRA_PATH:$P"; fi
done
export PATH="$PSPDEV/bin:$PATH$EXTRA_PATH"

SRC_ROOT="$REPO_ROOT"
if [[ "$REPO_ROOT" == *[[:space:]]* ]]; then
 SRC_ROOT="/tmp/sdlpal-psp-src"
 ln -sfn "$REPO_ROOT" "$SRC_ROOT"
fi
BUILD_DIR="${PSP_BUILD_DIR:-/tmp/sdlpal-psp-build}"

cmake -S "$SRC_ROOT/psp_build" -B "$BUILD_DIR" \
  -DCMAKE_TOOLCHAIN_FILE="$PSPDEV/psp/share/pspdev.cmake" \
  -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD_DIR" -j "${PSP_JOBS:-8}"
ls -lh "$SCRIPT_DIR/out/EBOOT.PBP"
