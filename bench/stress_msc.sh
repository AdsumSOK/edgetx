#!/bin/bash
# Stress MSC (mode "SD" USB) de la TX16S — cote hote.
# Boucle ecriture + relecture + verification sha256 sur le volume
# monte de la radio, en journalisant chaque cycle. Une erreur d'E/S,
# une disparition du volume ou un mismatch = echec date.
#
# Reference : l'A/B d'origine crashait en 55 s avec le code en flash,
# 24 min sans faute avec le correctif RAM. Objectif ici : multi-heures.
#
# Usage: bench/stress_msc.sh [point de montage] [taille Mo, defaut 8]

set -u
MNT=${1:-}
SIZE_MB=${2:-8}
LOG="$(dirname "$0")/logs/stress_msc_$(date +%Y%m%d_%H%M%S).log"
mkdir -p "$(dirname "$LOG")"

if [ -z "$MNT" ]; then
  # detection : volume amovible le plus recent contenant RADIO/ ou MODELS/
  for d in /media/$USER/* /run/media/$USER/*; do
    [ -d "$d/RADIO" ] || [ -d "$d/MODELS" ] && MNT=$d
  done 2>/dev/null
fi
[ -n "$MNT" ] && [ -d "$MNT" ] || {
  echo "volume TX16S introuvable — brancher la radio en mode SD"; exit 1; }

echo "stress MSC sur $MNT ($SIZE_MB Mo/cycle) — log: $LOG"
SRC=$(mktemp)
dd if=/dev/urandom of="$SRC" bs=1M count="$SIZE_MB" 2>/dev/null
REF=$(sha256sum "$SRC" | cut -d' ' -f1)

cycle=0
start=$(date +%s)
while true; do
  cycle=$((cycle+1))
  t=$(( $(date +%s) - start ))
  if ! cp "$SRC" "$MNT/.stress_test.bin" 2>>"$LOG"; then
    echo "[$t s] cycle $cycle: ECHEC ecriture (radio decrochee ?)" | tee -a "$LOG"; exit 1
  fi
  sync
  # force la relecture depuis le peripherique
  sudo sh -c 'echo 1 > /proc/sys/vm/drop_caches' 2>/dev/null || true
  GOT=$(sha256sum "$MNT/.stress_test.bin" 2>>"$LOG" | cut -d' ' -f1)
  if [ "$GOT" != "$REF" ]; then
    echo "[$t s] cycle $cycle: CORRUPTION (sha256 mismatch)" | tee -a "$LOG"; exit 1
  fi
  rm -f "$MNT/.stress_test.bin"
  echo "[$t s] cycle $cycle OK" >> "$LOG"
  [ $((cycle % 20)) -eq 0 ] && echo "[$t s] $cycle cycles OK"
done
