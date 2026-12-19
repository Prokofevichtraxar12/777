#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/../firmware"
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
# The test provides the ESP32 APIs; no SDK or flash device is needed.
mkdir -p "$build"/{soc,mbedtls}
touch "$build"/{soc/uart_pins.h,mbedtls/md5.h,nvs.h,nvs_flash.h}
for profile in zarnitsa stock; do
    args=()
    if [[ $profile == zarnitsa ]]; then args+=(-DZARNITSA_RATES); fi
    "${CXX:-g++}" -std=c++11 -Wall -Werror -DTARGET_NATIVE -DTARGET_TX -DPLATFORM_ESP32 \
        -DMinPower=PWR_10mW -DMaxPower=PWR_250mW -DPOWER_OUTPUT_VALUES_COUNT=0 "${args[@]}" \
        -I"$build" -Iinclude -Ilib/{CONFIG,elrs_eeprom,OPTIONS,POWERMGNT,OTA,CRC,FIFO,DEVICE,logging,SX12xxDriverCommon,SX1280Driver} \
        ../tests/tx_model_save.cpp -o "$build/test"
    "$build/test"
    echo "TX model save: $profile OK"
done
