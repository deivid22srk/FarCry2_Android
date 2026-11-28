#!/bin/sh
# Dirige o jogo no Termux:X11 (DISPLAY=:0) ate a tela ficar preta, parando no
# instante em que o back buffer/tela zera. Pressiona Return/clica e observa.
# usage: drive_to_black.sh <window-id> <max-steps>
W=${1:?window id}
MAX=${2:-40}
LOG=${3:-"$HOME/fc2-driver-worktree/drive.log"}
export DISPLAY=:0
: > "$LOG"
i=0
while [ $i -lt "$MAX" ]; do
    xdotool key --window "$W" Return 2>/dev/null
    sleep 1.2
    f=/data/data/com.termux/files/home/fc2-driver-worktree/shots/drv_$i.png
    import -window root "$f" 2>/dev/null
    mean=$(identify -format "%[fx:mean]" "$f" 2>/dev/null)
    colors=$(identify -format "%k" "$f" 2>/dev/null)
    printf "step %d mean=%s colors=%s\n" "$i" "$mean" "$colors" | tee -a "$LOG"
    case "$mean" in
        0|0.0*) echo "PRETO no step $i" | tee -a "$LOG"; break;;
    esac
    i=$((i+1))
done
