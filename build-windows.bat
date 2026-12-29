@echo off
rem Builds Legaia 2: Duel Saga (USA, SLUS-20414) on Windows: double-click it, or run it from a Command Prompt.
rem
rem   build-windows.bat                 uses the disc image you put in disc\
rem   build-windows.bat "D:\Legaia 2.iso"
rem
rem The first time, it downloads the build tools (clang, CMake, Ninja, Python, Git's bash; about 300 MB) into
rem ps2-native-recomp\tools\portable with the engine's own scripts\portable.ps1: official releases, checked by SHA-256, no
rem administrator rights, nothing installed on the PC. Then it runs build.sh. When it is done, Legaia2.exe is in this folder; your
rem disc image stays in disc\. (Until v0.1.9 it used winget, which stopped players with "Missing: Kitware.CMake" whenever winget
rem itself failed or did not know a CMake that was installed another way.)
rem
rem   build-windows.bat --prepare "D:\Legaia 2.iso"   RecompLauncher's setup step (recomplauncher.json). Under RecompLauncher
rem   (RECOMPLAUNCHER=1) it never waits for a key.
setlocal
cd /d "%~dp0"

if not exist "disc\*.iso" if "%~1"=="" (
  echo No disc image found: put the .iso of your own Legaia 2: Duel Saga ^(USA^) disc in
  echo "%~dp0disc\"
  goto :fail
)

if not exist "ps2-native-recomp\scripts\portable.ps1" (
  echo ps2-native-recomp is missing or incomplete: unpack the whole download, then run this again.
  goto :fail
)
if "%~1"=="--prepare" echo progress 0.01 Getting the build tools ready
echo == getting the build tools ready ^(the first time it downloads about 300 MB^)
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "ps2-native-recomp\scripts\portable.ps1"
if errorlevel 1 (
  echo The build tools could not be made ready: the reason is above. Check the internet connection, then run this again.
  goto :fail
)

rem these tools come first, so other versions on the PC do not get in the way
set "TOOLS=%~dp0ps2-native-recomp\tools\portable"
set "PATH=%TOOLS%\llvm-mingw\bin;%TOOLS%\cmake\bin;%TOOLS%\ninja;%TOOLS%\python;%TOOLS%\mingit\cmd;%TOOLS%\mingit\usr\bin;%TOOLS%\busybox;%PATH%"

"%TOOLS%\mingit\usr\bin\bash.exe" ./build.sh %*
if errorlevel 1 goto :fail
echo.
echo Done: start Legaia2.exe in this folder.
if not defined RECOMPLAUNCHER pause
exit /b 0

:fail
echo.
echo The build did not finish.
if not defined RECOMPLAUNCHER pause
exit /b 1
