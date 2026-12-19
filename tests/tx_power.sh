#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/../firmware"
binary=$(mktemp)
trap 'rm -f "$binary"' EXIT
check() {
  local flags
  flags=$(python3 -c 'import sys; print(",".join(map(str, sys.argv[1].encode())))' "$1")
  shift
  "${CXX:-g++}" -std=c++11 -Wall -Werror -DTARGET_NATIVE -DTARGET_TX -DZARNITSA_RATES \
    -DMinPower=PWR_10mW -DMaxPower=PWR_250mW -DTX_POWER="$flags" "$@" \
    -Iinclude -Ilib/{TXPOWER,POWERMGNT,Handset,DEVICE,logging,OPTIONS,SX12xxDriverCommon,SX1280Driver,LBT,LQCALC} \
    ../tests/tx_power.cpp -o "$binary"
  "$binary"
}
check '12,25,-90,2000,0,0,0'
check '12,25,-90,2000,0,0,0' -DRegulatory_Domain_EU_CE_2400
check '16,25,-90,2000,0,0,0' -DRegulatory_Domain_EU_CE_2400
check '268,25,100' -DINVALID_SWITCH
check '5,25,100' -DINVALID_SWITCH
check '12,25,0,100' -DINVALID_SWITCH
check '12,25,-65586' -DINVALID_SWITCH
echo 'TX_POWER: input freshness, switch range, configuration and power limits passed'
