#!/bin/bash
# Autonomous USB-crash test bench for TX16S
#
# Loop: wait for DFU -> flash candidate -> firmware boots (harness:
# auto power-on + auto mass-storage) -> stress-read the exposed SD
# over USB -> verdict:
#   CRASH = storage device disappears and DFU comes back early
#   PASS  = survives STRESS_MINUTES of continuous reads
# The radio powers itself off (-> DFU) after 25 min in any case.
#
# Results in bench/logs/, verdict in bench/logs/VERDICT when done.

set -u
cd "$(dirname "$0")"

DFU_ID="0483:df11"
LABEL="OPENTX"
STRESS_MINUTES=${STRESS_MINUTES:-20}
RUNS_TO_PASS=${RUNS_TO_PASS:-3}
LOGDIR="logs"
TS() { date '+%Y-%m-%d %H:%M:%S'; }
log() { echo "[$(TS)] $*" | tee -a "$LOGDIR/bench.log"; }

dfu_present()  { lsusb -d "$DFU_ID" > /dev/null 2>&1; }
disk_path()    { readlink -f "/dev/disk/by-label/$LABEL" 2>/dev/null; }

wait_dfu() { # timeout_s
  local t=$1
  while ((t-- > 0)); do dfu_present && return 0; sleep 1; done
  return 1
}

wait_disk() { # timeout_s
  local t=$1
  while ((t-- > 0)); do [ -n "$(disk_path)" ] && return 0; sleep 1; done
  return 1
}

mount_disk() {
  local dev; dev="$(disk_path)"
  [ -z "$dev" ] && return 1
  local mp; mp=$(lsblk -no MOUNTPOINT "$dev" | head -1)
  if [ -z "$mp" ]; then
    udisksctl mount -b "$dev" --no-user-interaction > /dev/null 2>&1
    sleep 2
    mp=$(lsblk -no MOUNTPOINT "$dev" | head -1)
  fi
  [ -n "$mp" ] && echo "$mp"
}

flash() { # binfile
  log "flash: $1"
  dfu-util -d "$DFU_ID" -a 0 -s 0x08000000:leave -D "$1" \
    >> "$LOGDIR/dfu.log" 2>&1
  return $?
}

collect_crashlog() { # mountpoint tag
  local mp=$1 tag=$2
  if [ -f "$mp/crash.log" ]; then
    cp "$mp/crash.log" "$LOGDIR/crash-$tag.log"
    log "crash.log collecte ($(wc -l < "$mp/crash.log") lignes)"
  fi
}

# one run; echoes CRASH / PASS / ERROR
run_once() { # binfile tag
  local bin=$1 tag=$2

  if ! wait_dfu 180; then echo ERROR; return; fi
  sleep 2
  if ! flash "$bin"; then echo ERROR; return; fi

  if ! wait_disk 120; then
    # firmware did not reach mass-storage: either it crashed at boot
    # (DFU back) or something else went wrong
    dfu_present && { echo CRASH; return; }
    echo ERROR; return
  fi

  local mp; mp=$(mount_disk)
  if [ -z "$mp" ]; then echo ERROR; return; fi
  collect_crashlog "$mp" "$tag"

  # build the stress file list (biggest files first)
  local files
  files=$(find "$mp" -type f -size +64k 2>/dev/null | head -40)
  [ -z "$files" ] && files=$(find "$mp" -type f 2>/dev/null | head -100)

  local end=$((SECONDS + STRESS_MINUTES * 60))
  while ((SECONDS < end)); do
    while IFS= read -r f; do
      md5sum "$f" > /dev/null 2>&1
      if [ ! -e "$mp" ] || ! mountpoint -q "$mp" 2>/dev/null; then
        break 2
      fi
    done <<< "$files"
    find "$mp" -type f > /dev/null 2>&1   # metadata stress
  done

  if ((SECONDS < end)); then
    # device vanished before the end of the stress window
    if wait_dfu 60; then echo CRASH; else echo ERROR; fi
    return
  fi

  # survived the stress window: unmount and wait for the radio's own
  # timed power-off to bring DFU back for the next flash
  udisksctl unmount -b "$(disk_path)" --no-user-interaction \
    > /dev/null 2>&1
  if wait_dfu 600; then echo PASS; else echo ERROR; fi
}

mkdir -p "$LOGDIR"
log "===== bench start ====="

# Phase 1: control build must reproduce the crash, otherwise the
# bench proves nothing
log "phase 1: controle (prefetch ON) - le crash doit se reproduire"
control_crashed=0
for i in 1 2 3; do
  r=$(run_once candidates/c0-control-prefetch-on.bin "c0-run$i")
  log "controle run $i: $r"
  [ "$r" = CRASH ] && { control_crashed=1; break; }
  [ "$r" = ERROR ] && sleep 10
done
if [ "$control_crashed" = 0 ]; then
  log "ECHEC DU BANC: le controle n'a pas produit de crash en 3 runs"
  echo "BENCH_INVALID: control did not crash" > "$LOGDIR/VERDICT"
  exit 2
fi

# Phase 2: candidates in order; first one with RUNS_TO_PASS clean
# runs wins
for cand in candidates/c[1-9]*.bin; do
  name=$(basename "$cand" .bin)
  log "phase 2: candidat $name"
  passes=0
  for ((i = 1; i <= RUNS_TO_PASS; i++)); do
    r=$(run_once "$cand" "$name-run$i")
    log "$name run $i: $r"
    case "$r" in
      PASS)  ((passes++)) ;;
      CRASH) break ;;
      ERROR) sleep 10; ((i--)) || true ;;
    esac
  done
  if ((passes >= RUNS_TO_PASS)); then
    log "VERDICT: $name PASSE ($passes runs propres)"
    echo "SUCCESS: $name" > "$LOGDIR/VERDICT"
    exit 0
  fi
done

log "VERDICT: aucun candidat n'a passe"
echo "ALL_FAILED" > "$LOGDIR/VERDICT"
exit 1
