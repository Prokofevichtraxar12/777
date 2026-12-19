#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/../firmware"
binary=$(mktemp)
trap 'rm -f "$binary"' EXIT
flags=$(python3 -c 'print(",".join(map(str, b"12,5000,3,2000,5,2000,0,0,0,0")))')
shopt -s nullglob
"${CXX:-g++}" -std=c++11 -Wall -Werror -DTARGET_NATIVE -DTARGET_RX -DZARNITSA_RATES \
  -DFAILSAFE="$flags" -Iinclude -Ilib/{FAILSAFE,DEVICE,logging,SX12xxDriverCommon,SX1280Driver} \
  ../tests/rx_failsafe.cpp lib/FAILSAFE/*.cpp -o "$binary"
"$binary"
echo 'RX failsafe: no synthetic frames or ARM/throttle overrides passed'
