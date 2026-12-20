@echo off
chcp 65001 >nul
cd /d "%~dp0"
title Mic Keypress - установка инструментов сборки

echo.
echo === Установка инструментов для сборки мода ===
echo Будут установлены: Git, CMake, Ninja, LLVM, Visual Studio Build Tools, Geode CLI.
echo Нужен интернет и около 7 ГБ места. Windows несколько раз спросит разрешение, соглашайтесь.
echo Аккаунт GitHub НЕ нужен.
echo.

where winget >nul 2>nul
if errorlevel 1 (
  echo winget не найден. Обновите приложение "Установщик приложений" в Microsoft Store
  echo или поставьте инструменты вручную, список в README.md.
  pause
  exit /b 1
)

rem Если что-то уже установлено, winget просто напишет об этом и пойдёт дальше.
winget install --id Git.Git -e --accept-package-agreements --accept-source-agreements
winget install --id Kitware.CMake -e --accept-package-agreements --accept-source-agreements
winget install --id Ninja-build.Ninja -e --accept-package-agreements --accept-source-agreements
winget install --id LLVM.LLVM -e --accept-package-agreements --accept-source-agreements
winget install --id Microsoft.VisualStudio.2022.BuildTools -e --accept-package-agreements --accept-source-agreements --override "--passive --wait --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
winget install --id GeodeSDK.GeodeCLI -e --accept-package-agreements --accept-source-agreements

echo.
echo Готово. Теперь ЗАКРОЙТЕ это окно, чтобы Windows увидела новые программы,
echo и запустите 2-build.bat.
pause
