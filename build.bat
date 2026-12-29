@echo off
setlocal
if not exist build mkdir build

set "ROOT=%~dp0"
set "GXX="
if exist "C:\msys64\ucrt64\bin\g++.exe" set "GXX=C:\msys64\ucrt64\bin\g++.exe"
if not defined GXX (
    where g++ >nul 2>&1
    if not errorlevel 1 set "GXX=g++"
)
if not defined GXX (
    echo No C++ compiler found. Install MSYS2 ucrt64 g++.
    exit /b 1
)
set "WRES="
if exist "C:\msys64\ucrt64\bin\windres.exe" set "WRES=C:\msys64\ucrt64\bin\windres.exe"
if not defined WRES (
    where windres >nul 2>&1
    if not errorlevel 1 set "WRES=windres"
)
if not defined WRES (
    echo No windres found. Install MSYS2 binutils.
    exit /b 1
)
set "PATH=C:\msys64\ucrt64\bin;%PATH%"

pushd "%ROOT%"

rem 1. Build the hook DLL that gets embedded into the exe.
rem Fixed image base + no PE timestamp keep the output reproducible.
rem No -s: the DLL keeps its symbol table so anyone can inspect function names.
"%GXX%" -O2 -std=c++17 -shared -Wall -Wextra -Wno-cast-function-type ^
    -o build\itp_hook.dll dllmain.cpp ^
    -static -static-libgcc -static-libstdc++ ^
    -Wl,--image-base,0x180000000 -Wl,--no-insert-timestamp
if errorlevel 1 goto fail

rem 2. Pack the DLL bytes and the icon into one resource object.
"%WRES%" -I build -I . -i itp.rc -O coff -o build\itp_res.o
if errorlevel 1 goto fail

rem 3. Build the single-file GUI executable (symbols kept readable too).
"%GXX%" -O2 -std=c++17 -municode -mwindows -Wall -Wextra ^
    -o build\ITP_BYPASS.exe loader.cpp build\itp_res.o ^
    -luser32 -lgdi32 -ldwmapi -static -static-libgcc -static-libstdc++ ^
    -Wl,--image-base,0x140000000 -Wl,--no-insert-timestamp
if errorlevel 1 goto fail

del /q build\itp_res.o 2>nul
popd
echo Build OK: build\ITP_BYPASS.exe (single file) + build\itp_hook.dll
exit /b 0

:fail
popd
echo Build FAILED
exit /b 1
