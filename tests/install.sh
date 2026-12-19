#!/usr/bin/env bash
# Offline installer regression: no root, package downloads or real menu changes.
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
project="$tmp/Зарница 1"
export XDG_DATA_HOME="$tmp/menu" log="$tmp/commands"
entry="$XDG_DATA_HOME/applications/zarnitsa.desktop"
mkdir -p "$project"/{app/brand,firmware/hardware,flasher,.venv/bin}
cp install.sh "$project/"
touch "$project"/{app/milstudio.py,app/brand/zarnitsa.png,flasher/milflasher.py,firmware/platformio.ini,firmware/hardware/targets.json,.venv/pyvenv.cfg}
echo keep > "$project/app/vault.dat"
echo '{}' > "$project/app/settings.json"

function dpkg-query {
    if [[ ${ready:-no} != yes && ${!#} == python3-tk ]]; then return 1; fi
    echo installed
}
id() {
    case "$*" in
        -un) echo tester ;;
        -nG*) echo "tester ${ready:+dialout}" ;;
        *) return 1 ;;
    esac
}
sudo() { echo "$*" >> "$log"; }
export -f dpkg-query id sudo
cat > "$project/.venv/bin/python" <<'SH'
#!/usr/bin/env bash
echo "python $*" >> "$log"
if [[ $1 == - ]]; then
    cat >/dev/null
    exit "${board_status:-0}"
fi
SH
chmod +x "$project/.venv/bin/python"

run() { bash "$project/install.sh" > "$tmp/output"; }
run
diff -u - "$log" <<'EXPECTED'
apt-get update
apt-get install -y python3-tk
usermod -aG dialout tester
python -m pip install -r app/requirements.txt -r flasher/requirements.txt
python -m pip check
python -
EXPECTED
[[ $(<"$tmp/output") == *"войдите снова"* ]]
[[ $(<"$entry") == *"Exec=\"$project/.venv/bin/python\" \"$project/app/milstudio.py\""* ]]
export ready=yes
: > "$log"
run
[[ $(<"$log") != *apt-get* && $(<"$log") != *usermod* ]]
[[ $(<"$tmp/output") != *"войдите снова"* ]]

echo previous > "$entry"
if board_status=1 run; then exit 1; fi
[[ $(<"$entry") == previous && $(<"$tmp/output") != *"Готово"* ]]
[[ $(<"$project/app/vault.dat") == keep && $(<"$project/app/settings.json") == '{}' ]]
echo "Ubuntu installer: setup, rerun and failed dependency checks passed"
