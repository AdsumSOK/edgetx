#!/bin/bash
# Flash DFU du firmware "code en bank 1" sur la TX16S (EdgeTX#5899).
#
# Prerequis radio : ETEINTE puis branchee en USB (le bootloader ROM
# STM32 expose 0483:df11).
#
# IMPORTANT (piege connu) : PAS de ':leave' apres l'adresse — le saut
# DFU ROM gele le boot sur cette radio. Apres le flash : debrancher,
# batterie, allumage par le bouton.
#
# Usage: bench/flash_bank1.sh [fence|normal]   (defaut: fence)

set -e
cd "$(dirname "$0")/.."

case "${1:-fence}" in
  fence)  BIN=build-bank1-fence/arm-none-eabi/firmware.bin ;;
  normal) BIN=build-bank1/arm-none-eabi/firmware.bin ;;
  *) echo "usage: $0 [fence|normal]"; exit 1 ;;
esac
[ -f "$BIN" ] || { echo "binaire introuvable: $BIN"; exit 1; }

# garde-fou : verification du layout juste avant le flash
bench/check_bank1.sh "${BIN%.bin}.elf"

if ! lsusb -d 0483:df11 > /dev/null; then
  echo "Radio non detectee en DFU (0483:df11)."
  echo "-> radio ETEINTE, puis brancher le cable USB, puis relancer."
  exit 1
fi

echo "== flash de $BIN ($(stat -c%s "$BIN") octets, ~2 min) =="
dfu-util -d 0483:df11 -a 0 -s 0x08000000 -D "$BIN"

echo
echo "Flash termine. Debrancher l'USB, brancher la batterie,"
echo "allumer par le bouton power."
echo
echo "Post-mortem apres tout reboot inattendu (build fence) :"
echo "  CLI (serie AUX ou VCP) : print 0x40002860 8"
echo "  BKP4R = 0xB2FExxxx (xxxx = CFSR) -> la barriere a piege un"
echo "  acces bank 2 pendant l'USB ; BKP5R = adresse fautive."
