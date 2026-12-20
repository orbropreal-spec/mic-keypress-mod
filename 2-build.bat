@echo off
chcp 65001 >nul
cd /d "%~dp0"
title Mic Keypress - сборка .geode

echo.
echo === Mic Keypress: сборка .geode для Geometry Dash 2.2091 ===
echo.

where geode >nul 2>nul
if errorlevel 1 (
  echo Geode CLI не найден. Сначала запустите 1-install-tools.bat,
  echo потом закройте окно и запустите этот файл заново.
  pause
  exit /b 1
)

if not defined GEODE_SDK (
  echo Первый запуск: устанавливаю Geode SDK.
  call geode sdk install
  echo.
  echo Теперь ЗАКРОЙТЕ это окно и запустите 2-build.bat ещё раз,
  echo чтобы Windows подхватила переменную GEODE_SDK.
  pause
  exit /b 0
)

echo Скачиваю готовые бинарники Geode...
call geode sdk install-binaries
if errorlevel 1 (
  echo Не удалось скачать бинарники Geode. Проверьте интернет и запустите снова.
  pause
  exit /b 1
)

echo.
echo Собираю мод. Первый раз это долго, 10-30 минут: скачиваются и собираются библиотеки.
if exist build rmdir /s /q build
call geode build
if errorlevel 1 (
  echo Обычная сборка не удалась, пробую через Ninja...
  call geode build --ninja
)
if errorlevel 1 (
  echo.
  echo Сборка не удалась. Прокрутите окно вверх и найдите первую строку со словом error.
  echo Если не знаете, что делать, пришлите эту строку в чат.
  pause
  exit /b 1
)

set "OUT="
for /r "build" %%f in (*.geode) do set "OUT=%%f"
if not defined OUT (
  echo Сборка прошла, но файл .geode в папке build не найден.
  pause
  exit /b 1
)

copy /y "%OUT%" "%~dp0orbrop.mic-keypress.geode" >nul

echo.
echo ГОТОВО: файл orbrop.mic-keypress.geode лежит рядом с этим скриптом.
echo Скопируйте его в папку geode\mods рядом с GeometryDash.exe и перезапустите игру.
explorer /select,"%~dp0orbrop.mic-keypress.geode"
pause
