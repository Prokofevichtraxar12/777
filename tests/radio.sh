#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/../firmware"
binary=$(mktemp)
trap 'rm -f "$binary"' EXIT
for profile in stock zn2500 zn2700 ce bind14 bind24 switch dual; do
  args=()
  plan=7,2400,2442,2457,2500
  if [[ $profile != stock ]]; then args+=(-DZARNITSA_RATES); fi
  if [[ $profile == zn2500 ]]; then args+=(-DZARNITSA_ZN2500 -DBINDING_RATE=7); fi
  if [[ $profile == zn2700 || $profile == bind* ]]; then plan=7,2100,2363,2456,2700; fi
  if [[ $profile == bind* ]]; then args+=("-DBINDING_RATE=${profile#bind}"); fi
  if [[ $profile == ce ]]; then args+=(-DRegulatory_Domain_EU_CE_2400 -DBINDING_RATE=44); fi
  if [[ $profile == switch ]]; then
    plan=17,2100,2363,2456,2700
    args+=(-DCUSTOM_FREQ=2100,2363,0 -DCUSTOM_FREQ2=2456,2700,0,0)
  elif [[ $profile == dual ]]; then
    plan=17,2400,2442,2457,2500
    args+=(-DZARNITSA_ZN2500 -DCUSTOM_FREQ=2400,2442,0 -DCUSTOM_FREQ2=2457,2500,0,70)
  fi
  flags=$(python3 -c 'import sys; print(",".join(map(str, sys.argv[1].encode())))' "$plan")
  "${CXX:-g++}" -std=c++11 -Wall -Werror -DTARGET_NATIVE -DUNIT_TEST "${args[@]}" -DAUTO_TUNE="$flags" \
    -Iinclude -Ilib/{AUTOTUNE,FHSS,OTA,CRC,FIFO,DEVICE,logging,SX12xxDriverCommon,SX1280Driver} \
    ../tests/radio.cpp lib/OTA/OTA.cpp lib/CRC/crc.cpp -o "$binary"
  "$binary"
done

"${CXX:-g++}" -std=c++11 -Wall -Werror -DTARGET_NATIVE -DUNIT_TEST -DZARNITSA_RATES \
  -DRegulatory_Domain_EU_CE_2400 -DZN_SINGLE_TX -DAUTO_TUNE=49,55 -ffunction-sections -Wl,--gc-sections \
  -Iinclude -Ilib/{FHSS,OTA,CRC,FIFO,DEVICE,logging,SX12xxDriverCommon,SX1280Driver,CONFIG,OPTIONS,elrs_eeprom,POWERMGNT,LBT,LQCALC} \
  ../tests/slow_link.cpp -o "$binary"
"$binary"

"${CXX:-g++}" -std=c++11 -Wall -Werror -DTARGET_NATIVE -DTARGET_RX -DZARNITSA_RATES \
  -Iinclude -Ilib/{AUTOTUNE,FHSS,OTA,CRC,FIFO,DEVICE,logging,SX12xxDriverCommon,SX1280Driver,CONFIG,OPTIONS,elrs_eeprom} \
  -Isrc/rx-serial -ffunction-sections -fdata-sections -Wl,--gc-sections \
  ../tests/serial_resync.cpp lib/OTA/OTA.cpp lib/CRC/crc.cpp -o "$binary"
"$binary"

for profile in stock zarnitsa snapshot; do
  args=()
  if [[ $profile != stock ]]; then args+=(-DZARNITSA_RATES); fi
  if [[ $profile == snapshot ]]; then args+=(-DZN_SNAPSHOT); fi
  "${CXX:-g++}" -std=c++11 -Wall -Werror -DTARGET_NATIVE -DTARGET_TX "${args[@]}" \
    -DMinPower=PWR_10mW -DMaxPower=PWR_250mW -DPOWER_OUTPUT_VALUES_COUNT=0 \
    -Iinclude -Ilib/{CONFIG,elrs_eeprom,OPTIONS,POWERMGNT,OTA,CRC,FIFO,DEVICE,logging,SX12xxDriverCommon,SX1280Driver,SCREEN,Handset,THERMAL,tx-crsf} \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    ../tests/tx_screen.cpp lib/SCREEN/{fsm,display}.cpp -o "$binary"
  "$binary"
done
