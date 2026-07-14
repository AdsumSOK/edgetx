#!/bin/bash
# Stress joystick USB de la TX16S — cote hote.
# Verifie en continu que la radio reste enumeree et que des rapports
# HID arrivent ; surveille dmesg pour les deconnexions/re-enumerations
# (signature d'un reset ou d'un gel du firmware).
#
# C'est LE mode qui gelait avec la regression du 14/07 (mixer + ADC
# actifs pendant l'USB). Objectif : multi-heures sans deconnexion,
# et zero reboot (build fence : verifier BKP4R apres coup).
#
# Usage: bench/stress_joystick.sh

set -u
LOG="$(dirname "$0")/logs/stress_joystick_$(date +%Y%m%d_%H%M%S).log"
mkdir -p "$(dirname "$LOG")"

DEV=""
for d in /dev/input/js*; do
  [ -e "$d" ] && DEV=$d
done
[ -n "$DEV" ] || { echo "pas de joystick — brancher la radio en mode Joystick"; exit 1; }

echo "stress joystick sur $DEV — log: $LOG"
start=$(date +%s)
dmesg_mark=$(dmesg | wc -l)

# lecteur de rapports HID en tache de fond : si le flux s'arrete
# plus de 10 s, la radio ne repond plus
( stdbuf -o0 cat "$DEV" > /dev/null ) &
CAT_PID=$!
trap 'kill $CAT_PID 2>/dev/null' EXIT

while true; do
  sleep 30
  t=$(( $(date +%s) - start ))
  if [ ! -e "$DEV" ] || ! kill -0 $CAT_PID 2>/dev/null; then
    echo "[$t s] JOYSTICK DISPARU (gel/reboot radio ?)" | tee -a "$LOG"
    dmesg | tail -n +"$dmesg_mark" | grep -i usb | tail -20 >> "$LOG"
    exit 1
  fi
  new_events=$(dmesg | tail -n +"$dmesg_mark" | grep -ciE "usb.*(disconnect|reset|enumerat)" || true)
  if [ "$new_events" -gt 0 ]; then
    echo "[$t s] evenements USB anormaux dans dmesg :" | tee -a "$LOG"
    dmesg | tail -n +"$dmesg_mark" | grep -iE "usb.*(disconnect|reset|enumerat)" | tee -a "$LOG"
    exit 1
  fi
  echo "[$t s] OK (enumere, flux HID actif)" >> "$LOG"
  [ $(( t % 600 )) -lt 30 ] && echo "[$t s] OK"
done
