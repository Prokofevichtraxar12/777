#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/../firmware"
binary=$(mktemp)
trap 'rm -f "$binary"' EXIT
flags=$(python3 -c 'print(",".join(map(str, b"7,2400,2442,2457,2480")))')
for profile in -UZARNITSA_RATES -DZARNITSA_RATES; do
  "${CXX:-g++}" -std=c++11 -Wall -Werror -DTARGET_NATIVE -DUNIT_TEST "$profile" -DAUTO_TUNE="$flags" \
    -Iinclude -Ilib/{AUTOTUNE,FHSS,OTA,CRC,FIFO,DEVICE,logging,SX12xxDriverCommon,SX1280Driver} \
    ../tests/radio.cpp lib/OTA/OTA.cpp lib/CRC/crc.cpp -o "$binary"
  "$binary"
done
