#!/bin/bash
# Autonomous USB-crash test bench for TX16S
#
# Loop: wait for DFU -> flash candidate -> firmware boots (harness:
# auto power-on + auto mass-storage, hard power-off from the 1ms ISR
# after 27 min, crash-loop breaker after 3 consecutive faults) ->
# stress-read the exposed SD over USB -> verdict:
#   CRASH = storage disappears / DFU back before the stress window ends
#   PASS  = survives STRESS_MINUTES of continuous reads
#
# Results in bench/logs/, final verdict in bench/logs/VERDICT.

set -u
cd "$(dirname "$0")"

DFU_ID="0483:df11"
LABEL="OPENTX"
STRESS_MINUTES=${STRESS_MINUTES:-20}
RUNS_TO_PASS=${RUNS_TO_PASS:-3}
MAX_ERRORS_PER_RUN=3
LOGDIR="logs"

TS() { date '+%Y-%m-%d %H:%M:%S'; }
# log to file + stderr only: run_once's stdout is its verdict
log() { echo "[$(TS)] $*" >> "$LOGDIR/bench.log"; echo "[$(TS)] $*" >&2; }

dfu_present() { lsusb -d "$DFU_ID" > /dev/null 2>&1; }
disk_path()   { readlink -f "/dev/disk/by-label/$LABEL" 2>/dev/null; }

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

_dfu() { # retries a dfu-util download (stale interface, busy device...)
  local try
  for try in 1 2 3; do
    dfu-util -d "$DFU_ID" "$@" >> "$LOGDIR/dfu.log" 2>&1 && return 0
    log "dfu-util essai $try rate, reset USB + retry"
    pkill -x dfu-util 2>/dev/null
    # a crash-streak power-drop can leave the DFU control pipe wedged
    # ("error get_status"); a USB device reset un-wedges it
    python3 usbreset.py >> "$LOGDIR/dfu.log" 2>&1
    sleep 5
  done
  return 1
}

flash() { # binfile
  log "flash: $1"
  # stray dfu-util from an aborted run would hold the interface
  pgrep -x dfu-util > /dev/null && { pkill -x dfu-util; sleep 2; }
  # 1) fresh power-on nonce, 2) firmware with :leave (DfuSe jumps to
  # the address of the last download = 0x08000000, the normal boot
  # chain): safe now that Reset_Handler masks stale DFU interrupts.
  # dfu-util 0.9 rejects zero-length downloads, so no pure-jump step.
  head -c4 /dev/urandom > "$LOGDIR/.nonce"
  _dfu -a 0 -s 0x081E0000 -D "$LOGDIR/.nonce" || return 1
  sleep 1
  _dfu -a 0 -s 0x08000000:leave -D "$1"
}

collect_crashlog() { # mountpoint tag
  local mp=$1 tag=$2
  if [ -f "$mp/crash.log" ]; then
    cp "$mp/crash.log" "$LOGDIR/crash-$tag.log" 2>/dev/null
    log "crash.log: $(grep -c '==== crash record' "$mp/crash.log") record(s)"
  fi
}

# One run; stdout = verdict: CRASH | PASS | ERROR
run_once() { # binfile tag
  local bin=$1 tag=$2

  if ! wait_dfu 2400; then echo ERROR; return; fi
  sleep 2
  if ! flash "$bin"; then log "dfu-util a echoue"; echo ERROR; return; fi

  if ! wait_disk 180; then
    # no mass storage: boot crash-loop or stuck main loop; the
    # harness (streak breaker / ISR power-off) brings DFU back
    log "pas de stockage USB apres 180s, attente DFU (max 32 min)"
    if wait_dfu 1920; then
      # read the flight recorder over DFU: where did the boot stop?
      sleep 2
      local flog="$LOGDIR/flog-$tag.bin"
      rm -f "$flog"
      dfu-util -d "$DFU_ID" -a 0 -s 0x081C0000:2048 -U "$flog" \
        >> "$LOGDIR/dfu.log" 2>&1
      if [ -s "$flog" ]; then
        local trail
        trail=$(hexdump -v -e '1/4 "%08x\n"' "$flog" | grep -i "^b007" \
                | tail -12 | sed 's/^b007//' | tr '\n' ' ')
        log "boite noire ($tag): ...$trail"
      fi
      echo CRASH
    else
      echo ERROR
    fi
    return
  fi

  local mp; mp=$(mount_disk)
  if [ -z "$mp" ]; then log "montage impossible"; echo ERROR; return; fi
  collect_crashlog "$mp" "$tag"

  local files
  files=$(find "$mp" -type f -size +64k 2>/dev/null | head -40)
  [ -z "$files" ] && files=$(find "$mp" -type f 2>/dev/null | head -100)

  local start=$SECONDS end=$((SECONDS + STRESS_MINUTES * 60))
  local alive=1
  while ((SECONDS < end)); do
    while IFS= read -r f; do
      md5sum "$f" > /dev/null 2>&1
      if [ ! -e "$mp" ] || ! mountpoint -q "$mp" 2>/dev/null; then
        alive=0; break
      fi
    done <<< "$files"
    ((alive)) || break
    find "$mp" -type f > /dev/null 2>&1
  done

  if ((!alive)); then
    log "stockage disparu apres $((SECONDS - start))s de stress"
    if wait_dfu 120; then echo CRASH; else echo ERROR; fi
    return
  fi

  # survived: unmount, then wait for the radio's own timed power-off
  # (25 min uptime) to bring DFU back for the next flash
  udisksctl unmount -b "$(disk_path)" --no-user-interaction \
    > /dev/null 2>&1
  log "stress tenu ${STRESS_MINUTES} min, attente du power-off radio"
  if wait_dfu 900; then echo PASS; else echo ERROR; fi
}

# Runs candidate up to RUNS_TO_PASS clean runs; stdout = FAIL | OK
test_candidate() { # binfile name expect_crash(0/1)
  local bin=$1 name=$2
  local passes=0 crashes=0 errors=0
  while ((passes < RUNS_TO_PASS && errors < MAX_ERRORS_PER_RUN)); do
    local r
    r=$(run_once "$bin" "$name-p$passes-c$crashes-e$errors")
    log "$name: $r (passes=$passes crashes=$crashes errors=$errors)"
    case "$r" in
      PASS)  ((passes++)) ;;
      CRASH) ((crashes++)); echo FAIL; return ;;
      *)     ((errors++)); sleep 15 ;;
    esac
  done
  ((passes >= RUNS_TO_PASS)) && echo OK || echo FAIL
}

mkdir -p "$LOGDIR"
log "===== bench start ====="

# Phase 1 skipped: the control (prefetch ON) crash is already proven
# three times over (crash.log records + live boot-crash-loops)
log "phase 1 sautee: crash du temoin deja prouve, direct aux candidats"

# Phase 2: candidates in order
for cand in candidates/c[1-9]*.bin; do
  name=$(basename "$cand" .bin)
  log "phase 2: candidat $name"
  v=$(test_candidate "$cand" "$name")
  if [ "$v" = OK ]; then
    log "VERDICT: $name PASSE ($RUNS_TO_PASS runs propres)"
    echo "SUCCESS: $name" > "$LOGDIR/VERDICT"
    exit 0
  fi
  log "$name: elimine"
done

log "VERDICT: aucun candidat n'a passe"
echo "ALL_FAILED" > "$LOGDIR/VERDICT"
exit 1
