@echo off
setlocal EnableExtensions

set "ROOT_DIR=%~dp0"
for %%I in ("%ROOT_DIR%.") do set "ROOT_DIR=%%~fI"
set "BUILD_ROOT=%ROOT_DIR%\build"
set "BUILD_DIR=%BUILD_ROOT%\work"
set "DIST_DIR=%BUILD_ROOT%\dist"
set "INSTALL_IMAGE_DIR=%BUILD_ROOT%\install-image"
set "CONFIG_HEADER=%BUILD_DIR%\src\config.h"
set "INSTALLER_VERSION_FILE=%BUILD_ROOT%\installer-version.txt"

set "DETECTED_MSYS2_ROOT="
if defined MSYS2_ROOT if exist "%MSYS2_ROOT%\usr\bin\bash.exe" set "DETECTED_MSYS2_ROOT=%MSYS2_ROOT%"
if not defined DETECTED_MSYS2_ROOT if exist "D:\software\msys2\usr\bin\bash.exe" set "DETECTED_MSYS2_ROOT=D:\software\msys2"
if not defined DETECTED_MSYS2_ROOT if exist "C:\msys64\usr\bin\bash.exe" set "DETECTED_MSYS2_ROOT=C:\msys64"

if not defined DETECTED_MSYS2_ROOT (
  echo Could not find MSYS2. Set MSYS2_ROOT to your MSYS2 install directory.
  exit /b 1
)

set "MSYS2_ROOT=%DETECTED_MSYS2_ROOT%"
if "%MSYS2_ROOT:~-1%"=="\" set "MSYS2_ROOT=%MSYS2_ROOT:~0,-1%"
set "BASH_EXE=%MSYS2_ROOT%\usr\bin\bash.exe"
set "POWERSHELL_EXE=powershell.exe"
set "LPC_SYSTEM=MINGW64"
set "LPC_PREFIX=mingw64"
if /i "%FLUFFOS_MSYSTEM%"=="UCRT64" (
  set "LPC_SYSTEM=UCRT64"
  set "LPC_PREFIX=ucrt64"
)
set "JOBS=%NUMBER_OF_PROCESSORS%"
if not defined JOBS set "JOBS=8"

echo Using MSYS2 from "%MSYS2_ROOT%"
echo Configuring and building driver artifacts into "%BUILD_DIR%"

rem Clear PCRE1 cache entries when an existing build upgrades to PCRE2.
"%BASH_EXE%" -lc "set -euo pipefail; export MSYSTEM=%LPC_SYSTEM%; export PATH=/%LPC_PREFIX%/bin:/usr/bin:$PATH; root=$(cygpath -m \"$1\"); build=$(cygpath -m \"$2\"); msys=$(cygpath -m \"$3\"); jobs=\"$4\"; cmake -U 'PCRE_*' -S \"$root\" -B \"$build\" -G 'MSYS Makefiles' -DCMAKE_BUILD_TYPE=RelWithDebInfo -DMARCH_NATIVE=OFF -DENABLE_LUDE_COMPILE_SERVICE=ON -DPACKAGE_CRYPTO=OFF -DPACKAGE_DB=ON -DPACKAGE_DB_MYSQL=1 -DPACKAGE_DB_SQLITE=2 -DPACKAGE_DB_DEFAULT_DB=1 -DMYSQL_INCLUDE_DIR=\"$msys/%LPC_PREFIX%/include/mysql\" -DMYSQL_LIB_DIR=\"$msys/%LPC_PREFIX%/lib\" \"-DMYSQL_EXTRA_LIBRARIES=$msys/%LPC_PREFIX%/lib/libcurl.dll.a;$msys/%LPC_PREFIX%/lib/libzstd.dll.a;secur32;shlwapi\"; cmake --build \"$build\" --target driver lpcprj lpccp lpcdbg -j \"$jobs\"" -- "%ROOT_DIR%" "%BUILD_DIR%" "%MSYS2_ROOT%" "%JOBS%"
if errorlevel 1 exit /b %errorlevel%

"%POWERSHELL_EXE%" -NoProfile -ExecutionPolicy Bypass -File "%ROOT_DIR%\scripts\export-vscode-compile-commands.ps1" -SourcePath "%BUILD_DIR%\compile_commands.json" -OutputPath "%BUILD_ROOT%\compile_commands.json"
if errorlevel 1 exit /b %errorlevel%

"%POWERSHELL_EXE%" -NoProfile -ExecutionPolicy Bypass -File "%ROOT_DIR%\scripts\stage-driver-dist.ps1" -RootDir "%ROOT_DIR%" -BuildDir "%BUILD_DIR%" -DistDir "%DIST_DIR%" -Msys2Root "%MSYS2_ROOT%" -Prefix "%LPC_PREFIX%"
if errorlevel 1 exit /b %errorlevel%

"%POWERSHELL_EXE%" -NoProfile -ExecutionPolicy Bypass -File "%ROOT_DIR%\scripts\stage-windows-install-image.ps1" -RootDir "%ROOT_DIR%" -DistDir "%DIST_DIR%" -InstallImageDir "%INSTALL_IMAGE_DIR%"
if errorlevel 1 exit /b %errorlevel%

del /q "%INSTALLER_VERSION_FILE%" 2>nul
"%POWERSHELL_EXE%" -NoProfile -ExecutionPolicy Bypass -File "%ROOT_DIR%\scripts\get-project-version-from-config.ps1" -ConfigHeaderPath "%CONFIG_HEADER%" > "%INSTALLER_VERSION_FILE%"
if errorlevel 1 exit /b %errorlevel%

set /p INSTALLER_VERSION=<"%INSTALLER_VERSION_FILE%"
if not defined INSTALLER_VERSION (
  echo Unable to determine installer version from "%CONFIG_HEADER%".
  exit /b 1
)

del /q "%BUILD_ROOT%\fluffos-*-windows-x86_64-installer.exe" 2>nul
"%POWERSHELL_EXE%" -NoProfile -ExecutionPolicy Bypass -File "%ROOT_DIR%\scripts\build-windows-installer.ps1" -InstallImageDir "%INSTALL_IMAGE_DIR%" -OutputDir "%BUILD_ROOT%" -Version "%INSTALLER_VERSION%"
if errorlevel 1 exit /b %errorlevel%

del /q "%INSTALLER_VERSION_FILE%" 2>nul
echo Dist staged at "%DIST_DIR%"
echo Install image staged at "%INSTALL_IMAGE_DIR%"
echo Installer built for version "%INSTALLER_VERSION%" in "%BUILD_ROOT%"
exit /b 0
