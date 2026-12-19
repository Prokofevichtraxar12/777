#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/../firmware"
binary=$(mktemp)
trap 'rm -f "$binary"' EXIT
for profile in plain auto dual; do
  flags=()
  if [[ $profile != plain ]]; then flags+=(-DAUTO_TUNE=49,55); fi
  if [[ $profile == dual ]]; then flags+=(-DCUSTOM_FREQ=2100,2200,0 -DCUSTOM_FREQ2=2450,2500,0,70); fi
  "${CXX:-g++}" -std=c++11 -Wall -Werror -DTARGET_NATIVE -DUNIT_TEST -DTARGET_TX -DZARNITSA_RATES \
    "${flags[@]}" -Iinclude -Ilib/{AUTOTUNE,FHSS,OTA,CRC,FIFO,DEVICE,logging,SX12xxDriverCommon,SX1280Driver} \
    -ffunction-sections -fdata-sections -Wl,--gc-sections ../tests/stats.cpp lib/OTA/OTA.cpp lib/CRC/crc.cpp -o "$binary"
  "$binary"
done
echo "Pair stats: no AUTO_TUNE, reported maps, static sentinels, frame and freshness OK"
