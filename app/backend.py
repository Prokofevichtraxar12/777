"""Запуск сборки/прошивки через flasher/milflasher.py в отдельном потоке.

Приложение не дублирует логику флешера: оно гоняет его как subprocess и
стримит stdout/stderr в консоль UI. Для этого на ПК нужен Python с
зависимостями из flasher/requirements.txt (platformio, esptool, requests).
"""

import os
import shutil
import subprocess
import sys
import threading

REPO_MARKERS = ("firmware/user_defines.txt", "flasher/milflasher.py")


def find_repo_root(start=None):
    """Идём вверх от start, пока не найдём корень репозитория с прошивкой."""
    here = os.path.abspath(start or os.path.dirname(__file__))
    while True:
        if all(os.path.isfile(os.path.join(here, m)) for m in REPO_MARKERS):
            return here
        parent = os.path.dirname(here)
        if parent == here:
            return None
        here = parent


def python_exe():
    if getattr(sys, "frozen", False):
        # В собранном .exe sys.executable — само приложение, нужен системный Python
        return shutil.which("python") or shutil.which("python3")
    return sys.executable


def list_ports():
    try:
        from serial.tools import list_ports as lp
        return sorted(p.device for p in lp.comports())
    except Exception:
        return []


class Runner:
    """Один активный процесс за раз; колбэки вызываются из потока-исполнителя."""

    def __init__(self, repo_root, on_line, on_done):
        self.repo_root = repo_root
        self.on_line = on_line      # fn(str)
        self.on_done = on_done      # fn(bool ok, str summary)
        self._proc = None
        self._thread = None

    @property
    def busy(self):
        return self._thread is not None and self._thread.is_alive()

    def _milflasher(self):
        return os.path.join(self.repo_root, "flasher", "milflasher.py")

    def run(self, argv, summary, *, binding_id=None):
        if self.busy:
            self.on_line("!! Дождитесь завершения текущей операции")
            return False
        cmd = [python_exe(), self._milflasher()] + argv
        self.on_line("→ " + summary)
        self._thread = threading.Thread(target=self._worker,
                                        args=(cmd, summary, binding_id), daemon=True)
        self._thread.start()
        return True

    def build(self, preset, binding_id):
        return self.run(["build", preset], "Сборка %s" % preset, binding_id=binding_id)

    def flash_uart(self, preset, port, erase=False):
        argv = ["flash", preset, "--port", port]
        if erase:
            argv.append("--erase")
        return self.run(argv, "Прошивка %s по UART" % preset)

    def flash_wifi(self, preset, address, force=False):
        argv = ["flash", preset, "--wifi", "--address", address]
        if force:
            argv.append("--force")
        return self.run(argv, "Прошивка %s по WiFi" % preset)

    def _worker(self, cmd, summary, binding_id):
        ok = False
        try:
            env = dict(os.environ, PYTHONIOENCODING="utf-8")
            env.pop("ZARNITSA_BINDING_ID", None)
            if binding_id:
                env["ZARNITSA_BINDING_ID"] = binding_id
            self._proc = subprocess.Popen(
                cmd, cwd=self.repo_root, env=env, stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                text=True, encoding="utf-8", errors="replace", bufsize=1)
            for line in self._proc.stdout:
                if any(field in line.lower() for field in (
                        "uid bytes:", "build flags:", "my_binding_phrase", "my_uid",
                        "uid_obf_salt", "zarnitsa_binding_id", "wifi-password",
                        "home_wifi_", "--options", '"uid"')):
                    continue
                self.on_line(line.rstrip())
            self._proc.wait()
            ok = self._proc.returncode == 0
        except FileNotFoundError:
            self.on_line("!! Python не найден. Установите Python 3 и "
                         "зависимости: pip install -r flasher/requirements.txt")
        except Exception as exc:
            self.on_line("!! Сбой запуска: %s" % exc)
        finally:
            self._proc = None
        self.on_done(ok, summary + (" — готово" if ok else " — ошибка"))

    def cancel(self):
        if self._proc is not None:
            try:
                self._proc.terminate()
            except Exception:
                pass
