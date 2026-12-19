"""Package the desktop UI on the target OS. Never bundle local pair data."""

from pathlib import Path
import subprocess
import sys

import icon_gen


def main():
    app = Path(__file__).resolve().parent
    icon_gen.main()
    subprocess.run([
        sys.executable, "-m", "PyInstaller",
        "--onefile", "--noconsole", "--name", "Zarnitsa",
        "--icon", str(app / "assets/icon.ico"), "--specpath", "build",
        "--collect-data", "customtkinter",
        # Pillow's native ImageTk bridge imports this at first photo creation.
        "--hidden-import", "PIL._tkinter_finder",
        "--add-data", f"{app / 'brand'}:brand",
        "milstudio.py",
    ], cwd=app, check=True)


if __name__ == "__main__":
    main()
