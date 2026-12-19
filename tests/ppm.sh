#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/../firmware"
binary=$(mktemp)
trap 'rm -f "$binary"' EXIT
check() {
  "${CXX:-g++}" -std=c++11 -Wall -Werror -DTARGET_NATIVE -DUNIT_TEST -DTARGET_TX "$@" \
    -I../tests/ppm -include driver/rmt.h -Iinclude -Ilib/{Handset,CrsfProtocol,OTA,CRC,FIFO,logging,SX12xxDriverCommon} \
    ../tests/ppm.cpp lib/Handset/{AutoDetect,PPMHandset}.cpp -o "$binary"
  "$binary"
}
check
check -DZARNITSA_RATES
check -DZARNITSA_RATES -DZN_SNAPSHOT
echo 'PPM: shared-pin detection, stock, Zarnitsa and Snapshot input, timeout and recovery passed'
