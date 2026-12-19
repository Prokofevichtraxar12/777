#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/../firmware"
binary=$(mktemp)
trap 'rm -f "$binary"' EXIT
check() {
  local flags=()
  if [[ -n $3 ]]; then
    flags+=("-DRELAY=$(python3 -c 'import sys; print(",".join(map(str, sys.argv[1].encode())))' "$3")")
  fi
  "${CXX:-g++}" -std=c++11 -Wall -Werror -DTARGET_NATIVE -DTARGET_RX -DZARNITSA_RATES \
    -DEXPECT_LED="$1" -DEXPECT_BUTTON="$2" "${flags[@]}" -include ../tests/rx_gpio.h \
    -Iinclude -Ilib/{OTA,CRC,FIFO,DEVICE,logging,SX12xxDriverCommon,SX1280Driver,CONFIG,OPTIONS,elrs_eeprom,BUTTON,LED,RELAY,Handset} \
    ../tests/rx_gpio.cpp lib/RELAY/relay.cpp lib/LED/devLED.cpp lib/BUTTON/devButton.cpp -o "$binary"
  "$binary"
}
check 0 0 ''
check 1 0 '0,0,0,8,31,0'
check 1 1 '9,33,1,8,31,0'
check 0 0 '17,33,1,264,31,0'
check 0 0 '9,34,1,8,30,0'
echo 'RX GPIO: pad ownership, valid switches and inactive outputs passed'
