#!/bin/bash
# Construit une version EdgeTX officielle + le correctif TX16S
# "code USB/SD en RAM" (branche fix/tx16s-usb-isr-ram, PR EdgeTX#7554).
#
# Usage: ./build-patched.sh <tag>      ex: ./build-patched.sh v2.13.0
#
# Produit: build-<tag>-patched/arm-none-eabi/firmware.bin
# a flasher via le bootloader EdgeTX (trims + power, "Write Firmware").
#
# Si la PR upstream est mergee un jour, ce script devient inutile.

set -e
cd "$(dirname "$0")"

TAG=${1:?usage: $0 <tag EdgeTX, ex: v2.13.0>}

# les 2 commits du correctif (presents sur le fork AdsumSOK,
# branche fix/tx16s-usb-isr-ram)
FIX_COMMITS="57f2d32a4 afa813172"

echo "== recuperation de $TAG et des commits du fix =="
git fetch upstream --tags
git fetch origin fix/tx16s-usb-isr-ram

BRANCH="patched-$TAG"
git branch -D "$BRANCH" 2>/dev/null || true
git checkout -b "$BRANCH" "$TAG"
git submodule update --init --recursive

echo "== application du correctif =="
if ! git cherry-pick $FIX_COMMITS; then
  cat <<'MSG'
!! Le cherry-pick a un conflit: EdgeTX a modifie un des 4 fichiers.
!! Resoudre a la main (les blocs a reporter sont visibles avec:
!!   git show 57f2d32a4 afa813172 )
!! puis: git cherry-pick --continue
MSG
  exit 1
fi

echo "== compilation (docker edgetx-dev) =="
BUILD="build-$TAG-patched"
docker run --rm -u $(id -u):$(id -g) -v "$(pwd)":/src -w /src \
  ghcr.io/edgetx/edgetx-dev:latest bash -c "
set -e
rm -rf $BUILD && mkdir $BUILD && cd $BUILD
cmake -DCMAKE_TOOLCHAIN_FILE=../cmake/toolchain/arm-none-eabi.cmake \
      -DPCB=X10 -DPCBREV=TX16S -DCMAKE_BUILD_TYPE=Release .. > /dev/null
make firmware -j\$(nproc) 2>&1 | tail -1
"

echo "== verification: le code USB doit etre en RAM (0x2000xxxx) =="
ADDR=$(arm-none-eabi-nm "$BUILD/arm-none-eabi/firmware.elf" \
       | awk '/ T OTG_FS_IRQHandler/ {print $1}')
echo "OTG_FS_IRQHandler @ 0x$ADDR"
case "$ADDR" in
  2000*) echo "OK: correctif actif" ;;
  *)     echo "ERREUR: le handler USB est reste en flash !"; exit 1 ;;
esac

echo
echo "Firmware pret: $BUILD/arm-none-eabi/firmware.bin"
