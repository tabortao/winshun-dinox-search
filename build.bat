@echo off
REM Builds the plugin with MSVC + Ninja. Run from anywhere: build.bat [Debug|Release]
setlocal
set CONFIG=%1
if "%CONFIG%"=="" set CONFIG=Release

set VCVARS=F:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat
if not exist "%VCVARS%" (
  echo vcvars64.bat not found. Edit build.bat and point VCVARS at your Visual Studio.
  exit /b 1
)
call "%VCVARS%" >nul || exit /b 1

set CMAKE=cmake
where cmake >nul 2>nul || for /d %%D in ("%LOCALAPPDATA%\Programs\cmake-*" "%ProgramFiles%\CMake") do if exist "%%~D\bin\cmake.exe" set CMAKE="%%~D\bin\cmake.exe"
set NINJA=F:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe
if not exist "%NINJA%" for /r "%ProgramFiles(x86)%\Microsoft Visual Studio" %%N in (ninja.exe) do if exist "%%~fN" set NINJA="%%~fN"

%CMAKE% -S "%~dp0." -B "%~dp0build" -G Ninja -DCMAKE_BUILD_TYPE=%CONFIG% ^
  -DCMAKE_MAKE_PROGRAM="%NINJA%" || exit /b 1
%CMAKE% --build "%~dp0build" || exit /b 1

echo.
echo Built:
echo   %~dp0build\bin\dinox-search.exe
echo   %~dp0build\bin\protocol-test.exe
echo   %~dp0tabortao.dinox-search\dinox-search.exe