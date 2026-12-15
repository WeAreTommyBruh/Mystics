@echo off
rem Builds Legaia 2: Duel Saga (USA, SLUS-20414) on Windows: double-click it, or run it from a Command Prompt.
rem
rem   build-windows.bat                 uses the disc image you put in disc\
rem   build-windows.bat "D:\Legaia 2.iso"
rem
rem Installs what the build needs the first time: llvm-mingw into deps\llvm-mingw, and with winget CMake, Ninja, Python, Git for Windows, 7-Zip),
rem then runs build.sh in Git Bash. When it is done, Legaia2.exe is in this folder; your disc image stays in disc\.
rem
rem   build-windows.bat --prepare "D:\Legaia 2.iso"   RecompLauncher's setup step (recomplauncher.json). Under RecompLauncher
rem   (RECOMPLAUNCHER=1) it installs nothing and never waits for a key: a missing tool is named, and the player installs it.
setlocal
cd /d "%~dp0"

if not exist "disc\*.iso" if "%~1"=="" (
  echo No disc image found: put the .iso of your own Legaia 2: Duel Saga ^(USA^) disc in
  echo %~dp0disc\
  goto :fail
)

where winget >nul 2>nul || (
  echo winget was not found. Install "App Installer" from the Microsoft Store, then run this again.
  goto :fail
)
for %%T in (Kitware.CMake Ninja-build.Ninja Python.Python.3.12 Git.Git 7zip.7zip) do (
  winget list --id %%T -e --accept-source-agreements >nul 2>nul || (
    if defined RECOMPLAUNCHER (
      echo Missing: %%T ^(the build needs it^).
      echo Double-click build-windows.bat in the game's folder once to install what the build needs, then press Set Up again.
      goto :fail
    )
    echo == installing %%T
    winget install --id %%T -e --accept-package-agreements --accept-source-agreements || (
      echo winget could not install %%T
      goto :fail
    )
  )
)

rem the installs above change PATH for new programs only: take it again from the registry for this window
for /f "usebackq delims=" %%P in (`powershell -NoProfile -Command "[Environment]::GetEnvironmentVariable('Path','Machine') + ';' + [Environment]::GetEnvironmentVariable('Path','User')"`) do set "PATH=%%P"

rem llvm-mingw (the compiler): its own zip from GitHub into deps\llvm-mingw. winget's install of it unpacks tens of thousands
rem of files very slowly (it can look stuck for a long time), and a closed window leaves it half done
set "LLVM_TAG=20261202"
set "LLVM_DIR=%~dp0deps\llvm-mingw"
if not exist "%LLVM_DIR%\bin\clang.exe" (
  echo == downloading llvm-mingw %LLVM_TAG% ^(about 170 MB^)
  if not exist deps mkdir deps
  if exist "%LLVM_DIR%" rmdir /s /q "%LLVM_DIR%"
  if exist "deps\llvm-mingw-%LLVM_TAG%-ucrt-x86_64" rmdir /s /q "deps\llvm-mingw-%LLVM_TAG%-ucrt-x86_64"
  curl.exe -L --fail -o "deps\llvm-mingw.zip" "https://github.com/mstorsjo/llvm-mingw/releases/download/%LLVM_TAG%/llvm-mingw-%LLVM_TAG%-ucrt-x86_64.zip" || (
    echo The download of llvm-mingw failed. Check the internet connection, then run this again.
    goto :fail
  )
  echo == unpacking llvm-mingw ^(a few minutes; the window shows nothing meanwhile^)
  tar.exe -xf "deps\llvm-mingw.zip" -C deps || (
    echo llvm-mingw could not be unpacked. Run this again.
    goto :fail
  )
  move "deps\llvm-mingw-%LLVM_TAG%-ucrt-x86_64" "%LLVM_DIR%" >nul || goto :fail
  del "deps\llvm-mingw.zip"
)
set "PATH=%LLVM_DIR%\bin;%PATH%"

set "BASH="
for %%B in ("%ProgramFiles%\Git\bin\bash.exe" "%LocalAppData%\Programs\Git\bin\bash.exe") do if not defined BASH if exist %%B set "BASH=%%~B"
if not defined BASH (
  echo Git Bash was not found. Install Git for Windows ^(https://git-scm.com^), then run this again.
  goto :fail
)

"%BASH%" ./build.sh %*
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
