#!/bin/sh
# Harness de teste nativo: Xvfb (X11) + Turnip (Adreno) + DXVK d3d9.
# Roda o mesmo build/lb do run_headless.sh, mas na GPU de verdade via Turnip,
# e tira screenshots do root da X virtual enquanto o jogo roda.
#
# usage: desktop/run_turnip_x11.sh "<game dir>" [save dir] [segundos]
set -e
cd "$(dirname "$0")/.."
GAME=${1:?usage: desktop/run_turnip_x11.sh "<game dir>" [save dir] [secs]}
SAVE=${2:-"$GAME/port"}
SECS=${3:-60}

PREFIX=${PREFIX:-/data/data/com.termux/files/usr}
TMPBASE=${TMPDIR:-$HOME/.cache/opencode/tmp/opencode}
XDG=${TMPBASE}/lb-xdg
SHOTS=$PWD/shots
mkdir -p "$SAVE" "$XDG" "$SHOTS"

# Turnip (freedreno) como ICD Vulkan.
export VK_ICD_FILENAMES=${VK_ICD_FILENAMES:-$PREFIX/share/vulkan/icd.d/freedreno_icd.aarch64.json}
export XDG_RUNTIME_DIR=$XDG
export SDL_VIDEODRIVER=${SDL_VIDEODRIVER:-x11}
export SDL_AUDIODRIVER=${SDL_AUDIODRIVER:-dummy}
export LB_LOG=${LB_LOG:-1}
# fps only: devinfo lays out a second block that the phone's letterboxed window
# clips on the left, which made the FPS unreadable in screenshots.
export DXVK_HUD=${DXVK_HUD:-fps}

# Xvfb has no DRI3, which Turnip's Xlib WSI needs for presentation ("No DRI3
# support detected - required for presentation" -> vkCreateXlibSurfaceKHR
# fails -> CreateDevice returns D3DERR_NOTAVAILABLE). Termux:X11 implements
# DRI3 over Android's AHardwareBuffer path and is the only X server on the
# phone that can present Turnip frames.
#
# The server is expected to already be running (its socket lives in
# $PREFIX/tmp/.X11-unix, the path the Termux X clients search):
#   unset TMPDIR; DISPLAY=:0 termux-x11 :0 &
# USE_XVFB=1 keeps the old software-only fallback for machines without it.
DISP=${DISPLAY_NUM:-:0}
if [ "${USE_XVFB:-0}" = "1" ]; then
    Xvfb $DISP -screen 0 1280x720x24 -ac >/dev/null 2>&1 &
    XVFB=$!
    sleep 1
fi
export DISPLAY=$DISP

echo "== X server =="; xdpyinfo -display "$DISP" 2>/dev/null | grep -iE "^name of display|DRI3" | head -3
echo "== Turnip =="; vulkaninfo --summary 2>/dev/null | grep -E "deviceName|driverName" | head -4

# Captura em background.
( i=0; while [ $i -lt $((SECS+10)) ]; do
    import -window root "$SHOTS/frame_$(printf %03d $i).png" 2>/dev/null || true
    i=$((i+1)); sleep 1
  done ) &
CAP=$!

./build/lb "$GAME" "$SAVE" > "$SAVE/x11_run.log" 2>&1 &
LB=$!

wait $LB || true
kill $CAP 2>/dev/null || true
[ "${USE_XVFB:-0}" = "1" ] && kill $XVFB 2>/dev/null || true
echo "== ultimas linhas do log =="
tail -30 "$SAVE/x11_run.log"
echo "== screenshots =="
ls -la "$SHOTS" | tail -10
