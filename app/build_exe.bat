@echo off
cd /d "%~dp0"
python -m pip install -r requirements.txt || goto :err
python icon_gen.py || goto :err
pyinstaller --noconfirm --clean ^
  --onefile --noconsole ^
  --name Zarnitsa ^
  --icon assets\icon.ico ^
  --add-data "assets\icon.png;assets" ^
  milstudio.py || goto :err

echo.
echo Готово: dist\Zarnitsa.exe
echo Положите Zarnitsa.exe в корень репозитория, рядом с папками firmware и flasher.
goto :eof

:err
echo Сборка не удалась.
exit /b 1
