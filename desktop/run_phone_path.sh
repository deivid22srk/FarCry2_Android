#!/bin/sh
# Igual ao run_interactive.sh, mas força o caminho de vértices do PHONE
# (LB_NOSCALED=1: UBYTE4/SHORT normalizados e reescalados no shader) e despeja
# o back buffer. Serve para reproduzir, no desktop, o que o APK faz no aparelho.
set -e
cd "$(dirname "$0")/.."
GAME="$1"
SAVE="$GAME/port"
PREFIX=${PREFIX:-/data/data/com.termux/files/usr}
XDG=${TMPDIR:-$HOME/.cache/opencode/tmp/opencode}/lb-xdg
mkdir -p "$SAVE" "$XDG"

export VK_ICD_FILENAMES=$PREFIX/share/vulkan/icd.d/freedreno_icd.aarch64.json
export XDG_RUNTIME_DIR=$XDG
export SDL_VIDEODRIVER=x11
export SDL_AUDIODRIVER=dummy
export LB_LOG=1
export DISPLAY=:0
export LB_NOSCALED=1
export LB_BB_DUMP=1

exec ./build/lb "$GAME" "$SAVE"
