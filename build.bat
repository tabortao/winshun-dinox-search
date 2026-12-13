@echo off
REM Builds the plugin with MSVC + Ninja. Run from anywhere: build.bat [Debug|Release]
REM Nothing here is tied to one machine: Visual Studio, CMake and Ninja are looked
REM up (vswhere, PATH, the usual install folders) and the script says what to fix
REM when one is missing.
setlocal
set CONFIG=%1
if "%CONFIG%"=="" set CONFIG=Release

REM Some shells (and CI sandboxes) do not export these; real Windows always has them.
if not defined ProgramFiles set "ProgramFiles=C:\Program Files"
if not defined ProgramFiles(x86) set "ProgramFiles(x86)=C:\Program Files (x86)"

REM ---- Visual Studio 2022/2019: ask vswhere, then the usual folders ----------
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VCVARS="
if exist "%VSWHERE%" (
  for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * ^
      -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
  )
)
if not defined VCVARS (
  for %%E in (BuildTools Community Professional Enterprise) do (
    for %%R in ("%ProgramFiles%" "%ProgramFiles(x86)%") do (
      if not defined VCVARS if exist "%%~R\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat" (
        set "VCVARS=%%~R\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat"
      )
      if not defined VCVARS if exist "%%~R\Microsoft Visual Studio\2019\%%E\VC\Auxiliary\Build\vcvars64.bat" (
        set "VCVARS=%%~R\Microsoft Visual Studio\2019\%%E\VC\Auxiliary\Build\vcvars64.bat"
      )
    )
  )
)
if not defined VCVARS (
  echo vcvars64.bat not found: install Visual Studio 2022 Build Tools with the C++ workload,
  echo or point VCVARS in this file at your vcvars64.bat.
  exit /b 1
)
call "%VCVARS%" >nul || exit /b 1

REM ---- CMake: PATH first, then PerUser and Program Files installs ------------
set "CMAKE="
where cmake >nul 2>nul && set "CMAKE=cmake"
if not defined CMAKE if exist "%ProgramFiles%\CMake\bin\cmake.exe" set "CMAKE=%ProgramFiles%\CMake\bin\cmake.exe"
if not defined CMAKE for /d %%D in ("%LOCALAPPDATA%\Programs\cmake-*") do (
  if exist "%%~D\bin\cmake.exe" set "CMAKE=%%~D\bin\cmake.exe"
)
if not defined CMAKE (
  echo cmake not found: install CMake ^(winget install Kitware.CMake^) or put it on PATH.
  exit /b 1
)

REM ---- Ninja: PATH, then the copy Visual Studio ships beside CMake -----------
set "NINJA="
where ninja >nul 2>nul && set "NINJA=ninja"
if not defined NINJA (
  for %%V in ("%VCVARS%") do set "VSROOT=%%~dpV"
  for %%R in ("%VSROOT%..\..\..") do set "VSROOT=%%~fR"
  if exist "%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe" (
    set "NINJA=%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
  )
)
if not defined NINJA (
  for /r "%ProgramFiles%\Microsoft Visual Studio" %%N in (ninja.exe) do (
    if not defined NINJA if exist "%%~fN" set "NINJA=%%~fN"
  )
)
if not defined NINJA (
  echo ninja not found: install it ^(winget install Ninja-build.Ninja^) or put it on PATH.
  exit /b 1
)

"%CMAKE%" -S "%~dp0." -B "%~dp0build" -G Ninja -DCMAKE_BUILD_TYPE=%CONFIG% ^
  -DCMAKE_MAKE_PROGRAM="%NINJA%" || exit /b 1
"%CMAKE%" --build "%~dp0build" || exit /b 1

echo.
echo Built:
echo   %~dp0build\bin\dinox-search.exe
echo   %~dp0build\bin\protocol-test.exe
echo   %~dp0tabortao.dinox-search\dinox-search.exe