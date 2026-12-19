"""Запуск сборки/прошивки через flasher/milflasher.py в отдельном потоке.

Выводим только журнал общей сборки; персонализация и запись запускаются
отдельно, с закрытым каналом stdin и без трансляции диагностики.
"""

import ipaddress
import os
import shutil
import subprocess
import sys
import threading

REPO_MARKERS = ("firmware/user_defines.txt", "flasher/milflasher.py")


def find_repo_root(start=None):
    """Идём вверх от start, пока не найдём корень репозитория с прошивкой."""
    # A one-file executable unpacks __file__ to a temporary directory.
    entrypoint = sys.executable if getattr(sys, "frozen", False) else __file__
    here = os.path.abspath(start or os.path.dirname(entrypoint))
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


def wifi_model_reset(address):
    """Сброс сохранённой модели по Wi‑Fi. Образ прошивки не стирается."""
    import requests

    ip = ipaddress.IPv4Address(str(address).strip())
    with requests.Session() as session:
        session.trust_env = False
        response = session.get("http://%s/reset" % ip, params={"model": "1"},
                               timeout=10, allow_redirects=False)
    if response.status_code != 200 or "Reset complete" not in response.text:
        raise ValueError("Модуль не подтвердил сброс")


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

    def run(self, argv, summary, *, material=None):
        if self.busy:
            self.on_line("!! Дождитесь завершения текущей операции")
            return False
        python = python_exe()
        if not python:
            self.on_line("!! Не найден Python")
            return False
        cmd = [python, self._milflasher()] + argv
        self.on_line("→ " + summary)
        self._thread = threading.Thread(target=self._worker,
                                        args=(cmd, summary, material), daemon=True)
        self._thread.start()
        return True

    def build(self, preset):
        return self.run(["build", preset, "--generic"], "Сборка без ключа: %s" % preset)

    def seal(self, preset, key, uid, expected):
        return self.run(["seal", preset], "Шифрование %s.znfw" % preset, material=key + uid + expected)

    def verify_pair(self, tx, rx, keys, settings):
        return self.run(["verify-pair", tx, "--receiver", rx],
                        "Проверка контейнеров, сетки, Bind и таблиц SF: %s + %s" % (tx, rx),
                        material=keys + settings)

    def flash_uart(self, preset, key, port, erase, expected):
        argv = ["flash-private", preset, "--port", port]
        if erase:
            argv.append("--erase")
        return self.run(argv, "Прошивка %s по UART" % preset, material=key + expected)

    def flash_wifi(self, preset, key, address, expected):
        argv = ["flash-private", preset, "--wifi", "--address", address]
        return self.run(argv, "Прошивка %s по Wi-Fi" % preset, material=key + expected)

    def reset_wifi(self, address, role):
        if self.busy:
            self.on_line("!! Дождитесь завершения текущей операции")
            return False
        self.on_line("→ Сброс %s по Wi‑Fi: %s" % (role, address))
        self._thread = threading.Thread(target=self._reset_worker, args=(address, role), daemon=True)
        self._thread.start()
        return True

    def _reset_worker(self, address, role):
        ok = False
        try:
            wifi_model_reset(address)
            if role == "RX":
                self.on_line("Сохранённый UID приёмника обнулён.")
            else:
                self.on_line("На передатчике скорость 24 Гц, телеметрия Std (1:16).")
            ok = True
        except ValueError as exc:
            self.on_line("!! " + str(exc))
        except Exception:
            self.on_line("!! Модуль не ответил. Подключитесь к его Wi‑Fi и проверьте адрес.")
        finally:
            self._proc = None
            self._thread = None
        self.on_done(ok, "Сброс %s по Wi‑Fi" % role)

    def _worker(self, cmd, summary, material):
        ok = False
        try:
            env = dict(os.environ, PYTHONIOENCODING="utf-8")
            env.pop("ZARNITSA_BINDING_ID", None)
            if material is not None:
                self._proc = subprocess.Popen(
                    cmd, cwd=self.repo_root, env=env, stdin=subprocess.PIPE,
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                self._proc.communicate(material)
                if self._proc.returncode == 3:
                    self.on_line("!! Нет подходящего образа. Проверьте пару, плату и "
                                 "хранилище или соберите заново.")
                elif self._proc.returncode == 4:
                    self.on_line("!! Образ не соответствует профилю или устарел. Сохраните параметры связи "
                                 "и пересоберите обе платы. Эта операция не записала образ.")
                elif self._proc.returncode:
                    self.on_line("!! Проверьте зависимости flasher/requirements.txt, "
                                 "сборку и подключение платы.")
            else:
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
        except Exception:
            self.on_line("!! Сбой запуска или передачи данных")
        finally:
            self._proc = None
            self._thread = None
        self.on_done(ok, summary + (" — готово" if ok else " — ошибка"))

    def cancel(self):
        if self._proc is not None:
            try:
                self._proc.terminate()
            except Exception:
                pass
