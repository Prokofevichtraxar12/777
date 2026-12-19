#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/../firmware"
binary=$(mktemp)
trap 'rm -f "$binary"' EXIT
flags=(-std=c++11 -Wall -Werror -DTARGET_NATIVE -DUNIT_TEST
       -Iinclude -Ilib/{OTA,CRC,FIFO,DEVICE,logging,SX12xxDriverCommon,SX1280Driver})
for mask in stock default 0 2 64 85 106; do
    args=()
    if [[ $mask == stock ]]; then
        args+=(-DZN_FAST_MASK=85) # no effect outside Zarnitsa
    else
        args+=(-DZARNITSA_RATES)
        if [[ $mask != default ]]; then args+=("-DZN_FAST_MASK=$mask"); fi
    fi
    "${CXX:-g++}" "${flags[@]}" "${args[@]}" ../tests/fast_switch.cpp lib/OTA/OTA.cpp lib/CRC/crc.cpp -o "$binary"
    "$binary"
done
"${CXX:-g++}" "${flags[@]}" -pthread -DZARNITSA_RATES -DZN_SNAPSHOT \
    ../tests/snapshot.cpp lib/OTA/OTA.cpp lib/CRC/crc.cpp -o "$binary"
"$binary"
