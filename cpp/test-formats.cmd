@echo off
rem Tests the C++ larp-formats against the Rust crate: builds both formats-dump
rem tools, has both work through the same generated cases (texture layouts and
rem tile/detile copies, BCPack streams and damaged tables, GFx movies and shapes,
rem XMA packets and frames) with a random seed, and compares the output byte for
rem byte. Prints PASS or FAIL. Optional: a seed to repeat a run.
rem   cpp\test-formats.cmd
rem   cpp\test-formats.cmd 12345
setlocal enabledelayedexpansion
set "ROOT=%~dp0.."
set "WORK=%TEMP%\larp-formats-test"
if exist "%WORK%" rmdir /s /q "%WORK%"
mkdir "%WORK%"

echo [1/3] Building the Rust formats-dump...
pushd "%ROOT%"
cargo build -q --release -p larp-formats --example formats-dump || (popd & echo FAIL: Rust build & exit /b 1)
popd
echo [2/3] Building the C++ formats-dump...
call "%~dp0build.cmd" >"%WORK%\build.log" 2>&1 || (type "%WORK%\build.log" & echo FAIL: C++ build & exit /b 1)
set "RUST=%ROOT%\target\release\examples\formats-dump.exe"
set "CPP=%~dp0out\formats-dump.exe"

if "%~1"=="" (
    for /f %%s in ('powershell -NoProfile -Command "Get-Random -Maximum 1000000000"') do set SEED=%%s
) else (
    set "SEED=%~1"
)
echo [3/3] Comparing, seed !SEED!...
for %%m in ("texture 2000" "bcpack 20000" "bcpack-tables 3000" "gfx 20000" "xma 3000") do (
    for /f "tokens=1,2" %%a in (%%m) do (
        "%RUST%" %%a !SEED! %%b >"%WORK%\%%a-rust.txt"
        "%CPP%" %%a !SEED! %%b >"%WORK%\%%a-cpp.txt"
        fc /b "%WORK%\%%a-rust.txt" "%WORK%\%%a-cpp.txt" >nul || (echo FAIL: %%a differs, seed !SEED!. See: & echo   fc "%WORK%\%%a-rust.txt" "%WORK%\%%a-cpp.txt" & exit /b 1)
        for /f %%n in ('find /c /v "" ^<"%WORK%\%%a-rust.txt"') do echo       %%a: %%b cases, %%n lines, same output.
    )
)

echo.
echo PASS: the C++ larp-formats gives exactly what the Rust one gives.
echo (The outputs are in %WORK%)
