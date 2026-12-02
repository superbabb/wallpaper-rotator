@echo off
setlocal
cd /d "%~dp0"

rem 用 vswhere 定位 Visual Studio 的 vcvars64.bat
set "VCVARS="
set "VSDIR="
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2^>nul`) do set "VSDIR=%%i"
if defined VSDIR if exist "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%VSDIR%\VC\Auxiliary\Build\vcvars64.bat"

if not defined VCVARS (
  echo [ERROR] 未找到 Visual Studio 的 vcvars64.bat
  exit /b 1
)

call "%VCVARS%" >nul
if not exist bin mkdir bin

cl /nologo /std:c++17 /EHsc /O2 /MT /W3 /utf-8 /DUNICODE /D_UNICODE /Fe:bin\wpctl.exe src\wpctl.cpp /link /SUBSYSTEM:WINDOWS
exit /b %errorlevel%
