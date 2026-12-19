#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
json=${1:?Pass the path to ArduinoJson/src}
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
for grid in ZARNITSA_ZN2700 ZARNITSA_ZN2500 Regulatory_Domain_EU_CE_2400; do
    "${CXX:-g++}" -std=c++11 -Wall -Wextra -Werror -I"$json" -Ifirmware/include \
        -D"$grid" tests/wifi_radio.cpp -o "$build/test"
    "$build/test"
    echo "$grid OK"
done
