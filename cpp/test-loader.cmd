@echo off
rem Tests the C++ larp-loader against the Rust crate: builds both loader-dump tools
rem and compares the output byte for byte. Prints PASS or FAIL. Covered: prepare on
rem real files and damaged copies, function_ends / the data search / move_data on
rem system DLLs mapped by Windows, the console instructions' emulation on generated
rem instructions and registers, detour / replace / patch / call_site / call_stub.
rem Optional: one more PE file for the prepare comparisons.
rem   cpp\test-loader.cmd
rem   cpp\test-loader.cmd "C:\Games\Grand Theft Auto VI\game\title.exe"
setlocal enabledelayedexpansion
set "ROOT=%~dp0.."
set "WORK=%TEMP%\larp-loader-test"
if exist "%WORK%" rmdir /s /q "%WORK%"
mkdir "%WORK%"

echo [1/9] Building the Rust loader-dump...
pushd "%ROOT%"
cargo build -q --release -p larp-loader --example loader-dump || (popd & echo FAIL: Rust build & exit /b 1)
popd
echo [2/9] Building the C++ loader-dump...
call "%~dp0build.cmd" >"%WORK%\build.log" 2>&1 || (type "%WORK%\build.log" & echo FAIL: C++ build & exit /b 1)
set "RUST=%ROOT%\target\release\examples\loader-dump.exe"
set "CPP=%~dp0out\loader-dump.exe"

set "S=%SystemRoot%\System32"
set FILES="%S%\kernel32.dll" "%S%\advapi32.dll" "%S%\d3d12.dll" "%S%\notepad.exe" "%S%\ntdll.dll" "%S%\user32.dll"
if not "%~1"=="" set FILES=!FILES! "%~f1"
for /f %%s in ('powershell -NoProfile -Command "Get-Random -Maximum 1000000000"') do set SEED=%%s

call :compare "[3/9] prepare on real files" real !FILES! || exit /b 1
call :compare "[4/9] prepare on 6,000 damaged copies (seed !SEED!)" fuzz --fuzz !SEED! 1000 !FILES! || exit /b 1
call :compare "[5/9] function_ends, data search, move_data on mapped DLLs" map --map !SEED! 40 "%S%\kernel32.dll" "%S%\KernelBase.dll" "%S%\ntdll.dll" "%S%\user32.dll" "%S%\d3d12.dll" || exit /b 1
call :compare "[6/9] console instructions, 40,000 generated" emulate --emulate !SEED! 40000 || exit /b 1
call :compare "[7/9] detour, replace, patch, call_site, call_stub" patch --patch || exit /b 1
call :compare "[8/9] call-site matching" misc --misc !SEED! 5000 || exit /b 1
call :compare "[9/9] leaf function ends and console samples" decode --decode || exit /b 1
call :compare "      ..." console --console || exit /b 1

echo.
echo PASS: the C++ larp-loader does exactly what the Rust one does on these inputs.
echo (The outputs are in %WORK%)
exit /b 0

:compare
echo %~1...
set "CASE=%~2"
"%RUST%" %3 %4 %5 %6 %7 %8 %9 >"%WORK%\%CASE%-rust.txt" 2>&1
"%CPP%" %3 %4 %5 %6 %7 %8 %9 >"%WORK%\%CASE%-cpp.txt" 2>&1
fc /b "%WORK%\%CASE%-rust.txt" "%WORK%\%CASE%-cpp.txt" >nul || (echo FAIL: the outputs differ. See: & echo   fc "%WORK%\%CASE%-rust.txt" "%WORK%\%CASE%-cpp.txt" & exit /b 1)
echo       same output.
exit /b 0
