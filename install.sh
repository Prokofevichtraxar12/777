#!/usr/bin/env bash
# Install in place: the UI, firmware sources and local data stay together.
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
root=$(pwd -P)

fail() { echo "Зарница: $*" >&2; exit 1; }
(( EUID != 0 )) || fail "запустите bash install.sh без sudo."
[[ -f app/milstudio.py && -f flasher/milflasher.py && -f firmware/platformio.ini &&
   -f firmware/hardware/targets.json && -f app/brand/zarnitsa.png ]] ||
    fail "распакуйте проект целиком, включая app, flasher и firmware."
# Keep the desktop Exec line literal, including when the directory contains spaces.
case "$root" in
    *['"$`%\\']*|*[[:cntrl:]]*) fail "перенесите проект в простой путь, например ~/Zarnitsa." ;;
esac

echo "[1/4] Системные пакеты Ubuntu и доступ к USB"
missing=()
for pkg in ca-certificates git build-essential python3 python3-venv python3-tk \
           libusb-1.0-0 fonts-dejavu-core desktop-file-utils; do
    if [[ $(dpkg-query -W -f='${db:Status-Status}' "$pkg" 2>/dev/null) != installed ]]; then
        missing+=("$pkg")
    fi
done
if (( ${#missing[@]} )); then
    sudo apt-get update
    sudo apt-get install -y "${missing[@]}"
fi
user=$(id -un)
if [[ " $(id -nG "$user") " != *" dialout "* ]]; then
    sudo usermod -aG dialout "$user"
fi

echo "[2/4] Программа и прошивальщик"
if [[ ! -f .venv/pyvenv.cfg ]]; then
    /usr/bin/python3 -m venv .venv
fi
python="$root/.venv/bin/python"
[[ -x "$python" ]] || fail "неисправное окружение .venv. Переместите его и повторите установку."
unset PYTHONHOME PYTHONPATH
export PATH="$root/.venv/bin:$PATH"
"$python" -m pip install -r app/requirements.txt -r flasher/requirements.txt
"$python" -m pip check

echo "[3/4] Проверка модулей и загрузка инструментов для всех плат"
"$python" - <<'PY'
import subprocess
import sys

import customtkinter, cryptography, esptool, requests, serial, tkinter
from PIL import ImageTk, _imagingtk
from flasher.milflasher import PRESETS

cmd = [sys.executable, "-m", "platformio", "pkg", "install", "-d", "firmware", "--no-save"]
for preset in PRESETS.values():
    cmd.extend(["-e", preset["pio_env"]])
sys.exit(subprocess.call(cmd))
PY

echo "[4/4] Добавление в меню приложений"
apps="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
mkdir -p "$apps"
tmp=$(mktemp -d "$apps/.zarnitsa.XXXXXXXX")
trap 'rm -f "$tmp/zarnitsa.desktop"; rmdir "$tmp"' EXIT
cat > "$tmp/zarnitsa.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Зарница
Comment=Зарница 1 — конфигуратор и прошивальщик
Exec="$python" "$root/app/milstudio.py"
Path=$root
Icon=$root/app/brand/zarnitsa.png
Terminal=false
Categories=Utility;
EOF
desktop-file-validate "$tmp/zarnitsa.desktop"
mv -fT "$tmp/zarnitsa.desktop" "$apps/zarnitsa.desktop"
echo "Готово. Откройте «Зарница» в меню приложений."
if [[ " $(id -nG) " != *" dialout "* ]]; then
    echo "Для доступа к USB выйдите из учётной записи Ubuntu и войдите снова."
fi
