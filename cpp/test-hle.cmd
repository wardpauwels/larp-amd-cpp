@echo off
setlocal
set LARP_DSP_CONVOLVE=1
set LARP_DSP_GAIN=1
pushd "%~dp0.." || goto failed
if "%~1"=="" (
    set "MANIFEST=cpp\out\hle-test.config"
    if not exist cpp\out mkdir cpp\out
    >cpp\out\hle-test.config echo ^<Game^>^<TitleId^>00abc123^</TitleId^>^<StoreId^>A^&amp;B^</StoreId^>^<PersistentLocalStorage^>^<SizeMB^>31^</SizeMB^>^</PersistentLocalStorage^>^</Game^>
) else (
    set "MANIFEST=%~f1"
)
set "FEATURES="
if "%LARP_DIAGNOSTICS%"=="1" set "FEATURES=--features larp-hle/diagnostics"
set "PACKET=%~f2"
if not defined PACKET (
    call :compare || goto failed
    cpp\out\hle-dump.exe --write-opus-tone cpp\out\hle-tone.packet || goto failed
    set "PACKET=cpp\out\hle-tone.packet"
)
call :compare || goto failed
echo PASS
popd
exit /b 0

:compare
set "PACKET_ARG="
if defined PACKET set PACKET_ARG="%PACKET%"
cargo run --quiet --release -p larp-hle --example hle-dump %FEATURES% -- "%MANIFEST%" %PACKET_ARG% >cpp\out\hle-rust.txt || exit /b 1
cpp\out\hle-dump.exe "%MANIFEST%" %PACKET_ARG% >cpp\out\hle-cpp.txt || exit /b 1
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\compare-hle.ps1" cpp\out\hle-rust.txt cpp\out\hle-cpp.txt
exit /b %errorlevel%

:failed
echo FAIL
popd
exit /b 1
