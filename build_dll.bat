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
set "PATH=C:\msys64\ucrt64\bin;%PATH%"

pushd "%ROOT%"
rem Fixed image base + no PE timestamp keep the output reproducible:
rem the same source and toolchain always produce the same SHA-256.
rem No -s: keep the symbol table so the DLL is readable in any PE inspector.
"%GXX%" -O2 -std=c++17 -shared -Wall -Wextra -Wno-cast-function-type ^
    -o build\itp_hook.dll dllmain.cpp ^
    -static -static-libgcc -static-libstdc++ ^
    -Wl,--image-base,0x180000000 -Wl,--no-insert-timestamp
if errorlevel 1 goto fail
popd
echo Build OK: build\itp_hook.dll
exit /b 0

:fail
popd
echo Build FAILED
exit /b 1
