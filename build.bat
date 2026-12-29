@echo off
REM Build ddc_tool.exe.
REM
REM The compiler is found automatically - no path is tied to one machine.
REM Preference order:
REM   1. %GPP%              an explicit g++ you set yourself
REM   2. g++ on PATH
REM   3. g++ from WinGet / MSYS2 / Chocolatey / Scoop / TDM-GCC
REM   4. MSVC cl.exe from any Visual Studio with the C++ workload
REM
REM Either compiler produces a self-contained .exe: no MinGW runtime DLLs
REM (-static) and no VC redist (/MT). The NVIDIA, Intel and AMD libraries are
REM loaded at run time via LoadLibrary, never linked, so one binary starts on
REM any vendor's machine.
setlocal
cd /d "%~dp0"

set "SOURCES=src\main.cpp src\ddc_engine.cpp src\vcp_presets.cpp src\ui_layout.cpp src\gui.cpp src\gui_preset_dialog.cpp src\ddcci.cpp src\edid.cpp src\supportlist.cpp src\backend_nvapi.cpp src\backend_igcl.cpp src\backend_adl.cpp src\backend_windows.cpp"

REM ---------------------------------------------------------------- g++ ----

REM 0. An explicit GPP from the environment wins over everything.
if defined GPP (
    if exist "%GPP%" goto :build_gcc
    echo ERROR: GPP is set to "%GPP%" but no such file exists.
    exit /b 1
)

REM 1. Already on PATH.
for /f "delims=" %%I in ('where g++ 2^>nul') do (
    set "GPP=%%I"
    goto :build_gcc
)

REM 2. WinGet's shim directory.
if exist "%LOCALAPPDATA%\Microsoft\WinGet\Links\g++.exe" (
    set "GPP=%LOCALAPPDATA%\Microsoft\WinGet\Links\g++.exe"
    goto :build_gcc
)

REM 3. Any MinGW toolchain WinGet has unpacked, whichever package it came from.
for /d %%D in ("%LOCALAPPDATA%\Microsoft\WinGet\Packages\*") do (
    for %%S in (mingw64 mingw32 ucrt64 clang64) do (
        if exist "%%~D\%%S\bin\g++.exe" (
            set "GPP=%%~D\%%S\bin\g++.exe"
            goto :build_gcc
        )
    )
)

REM 4. Common standalone installs.
for %%P in (
    "C:\msys64\ucrt64\bin\g++.exe"
    "C:\msys64\mingw64\bin\g++.exe"
    "C:\mingw64\bin\g++.exe"
    "C:\MinGW\bin\g++.exe"
    "C:\TDM-GCC-64\bin\g++.exe"
    "C:\ProgramData\chocolatey\bin\g++.exe"
    "%USERPROFILE%\scoop\shims\g++.exe"
) do (
    if exist %%P (
        set "GPP=%%~P"
        goto :build_gcc
    )
)

REM --------------------------------------------------------------- MSVC ----
REM No g++ anywhere; try Visual Studio's compiler instead.

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto :no_compiler

REM vswhere's answer is captured to a file rather than read inline with a
REM backtick for/f: the "(x86)" in its own path breaks cmd's parser when it
REM appears inside a for /f command's backtick-quoted command.
set "VSTMP=vspath.tmp"
"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath > "%VSTMP%" 2>nul
set "VSPATH="
for /f "usebackq delims=" %%I in ("%VSTMP%") do set "VSPATH=%%I"
del "%VSTMP%" >nul 2>&1
if not defined VSPATH goto :no_compiler
if not exist "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" goto :no_compiler

echo Compiler: MSVC from %VSPATH%

REM Microsoft's own vcvars64.bat prints a harmless "vswhere.exe is not
REM recognized" line on stderr on some installs, so both streams are hushed
REM here. If the call genuinely fails, it is re-run once with output visible
REM so the real error is not swallowed along with the noise.
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
if errorlevel 1 (
    echo Failed to initialise the MSVC environment. Re-running to show why:
    call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat"
    exit /b 1
)

if not exist obj mkdir obj
rc /nologo /i src /fo "obj\gui.res" src\gui.rc
if errorlevel 1 (
    echo Resource compile failed.
    exit /b 1
)
cl /nologo /O2 /MT /EHsc /std:c++17 /W3 /utf-8 /I src /Fo"obj\\" /Fe:ddc_tool.exe %SOURCES% /link /MANIFEST:NO obj\gui.res user32.lib gdi32.lib comctl32.lib comdlg32.lib advapi32.lib dxva2.lib setupapi.lib
if errorlevel 1 (
    echo Build failed.
    exit /b 1
)
rmdir /s /q obj 2>nul
del ddc_tool.exe.manifest 2>nul
echo Build succeeded: ddc_tool.exe
goto :eof

:no_compiler
echo ERROR: no C++ compiler found.
echo.
echo Install one of:
echo     winget install BrechtSanders.WinLibs.POSIX.UCRT       (MinGW-w64 g++)
echo     Visual Studio with the "Desktop development with C++" workload
echo.
echo Or point at a g++ yourself:
echo     set "GPP=C:\path\to\g++.exe" ^&^& build.bat
exit /b 1

:build_gcc
echo Compiler: %GPP%
for /f "delims=" %%V in ('""%GPP%" --version" 2^>nul') do (
    echo Version:  %%V
    goto :do_gcc
)

:do_gcc
set "WINDRES="
for %%I in ("%GPP%") do (
    if exist "%%~dpIwindres.exe" set "WINDRES=%%~dpIwindres.exe"
)
if not defined WINDRES (
    for /f "delims=" %%I in ('where windres 2^>nul') do (
        set "WINDRES=%%I"
        goto :have_windres
    )
)
:have_windres
set "RESOBJ="
if defined WINDRES (
    "%WINDRES%" -I src src\gui.rc -O coff -o gui_res.o
    if errorlevel 1 (
        echo Resource compile failed.
        exit /b 1
    )
    set "RESOBJ=gui_res.o"
)
"%GPP%" -O2 -std=c++17 -Wall -Wextra -finput-charset=UTF-8 -fexec-charset=UTF-8 -static -static-libgcc -static-libstdc++ -I src -o ddc_tool.exe %SOURCES% %RESOBJ% -luser32 -lgdi32 -lcomctl32 -lcomdlg32 -ladvapi32 -ldxva2 -lsetupapi
set "BUILD_RC=%ERRORLEVEL%"
if exist gui_res.o del gui_res.o >nul 2>&1
if not "%BUILD_RC%"=="0" (
    echo Build failed.
    exit /b 1
)
echo Build succeeded: ddc_tool.exe
endlocal
