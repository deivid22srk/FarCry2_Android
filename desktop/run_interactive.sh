#!/bin/sh
# Sessao interativa: sobe o jogo no Termux:X11 (DISPLAY=:0) e deixa rodando.
# O log vai para <game dir>/port/log.txt. Cliques via xdotool no DISPLAY :0.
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

exec ./build/lb "$GAME" "$SAVE"
