@echo off
rem Tests the C++ larp-loader against the Rust crate: builds both loader-dump tools
rem and compares the output byte for byte. Prints PASS or FAIL. Covered: prepare on
rem real files and damaged copies, function_ends / the data search / move_data on
rem system DLLs mapped by Windows, the console instructions' emulation on generated
rem instructions and registers, detour / replace / patch / call_site / call_stub.
rem Optional: a title executable for preparation, mapping, binding and detours.
rem   cpp\test-loader.cmd
rem   cpp\test-loader.cmd "C:\Games\Grand Theft Auto VI\game\title.exe"
setlocal DisableDelayedExpansion
set "ROOT=%~dp0.."
set "WORK=%TEMP%\larp-loader-test-%RANDOM%-%RANDOM%"
mkdir "%WORK%" || exit /b 1

echo [1/10] Building the Rust loader-dump...
pushd "%ROOT%"
set "RUST_FEATURES="
if /i "%LARP_DIAGNOSTICS%"=="1" set "RUST_FEATURES=--features diagnostics,larp-core/diagnostics"
cargo build -q --release -p larp-loader --example loader-dump %RUST_FEATURES% || (popd & echo FAIL: Rust build & exit /b 1)
popd
echo [2/10] Building the C++ loader-dump...
call "%~dp0build.cmd" loader >"%WORK%\build.log" 2>&1 || (type "%WORK%\build.log" & echo FAIL: C++ build & exit /b 1)
set "RUST=%ROOT%\target\release\examples\loader-dump.exe"
set "CPP=%~dp0out\loader-dump.exe"

set "S=%SystemRoot%\System32"
set FILES="%S%\kernel32.dll" "%S%\advapi32.dll" "%S%\d3d12.dll" "%S%\notepad.exe" "%S%\ntdll.dll" "%S%\user32.dll"
for /f %%s in ('powershell -NoProfile -Command "Get-Random -Maximum 1000000000"') do set SEED=%%s

call :compare "[3/10] prepare on real files" real %FILES% || exit /b 1
if not "%~1"=="" (
    call :compare "      prepare on the title executable" title "%~f1" || exit /b 1
    call :compare "      map the title, bind imports and install replay" title-load --load "%~f1" "%WORK%\images" || exit /b 1
    call :compare "      prepare on damaged title copies" title-fuzz --fuzz %SEED% 12 "%~f1" || exit /b 1
)
call :compare "[4/10] prepare on 6,000 damaged copies (seed %SEED%)" fuzz --fuzz %SEED% 1000 %FILES% || exit /b 1
rem Load copies under new names so move_data cannot touch system DLLs already
rem loaded in either dump process.
for %%d in (kernel32.dll KernelBase.dll ntdll.dll user32.dll d3d12.dll) do (
    copy /b "%S%\%%d" "%WORK%\probe-%%d" >nul || exit /b 1
)
call :compare "[5/10] function_ends, data search, move_data on mapped DLL copies" map --map %SEED% 40 "%WORK%\probe-kernel32.dll" "%WORK%\probe-KernelBase.dll" "%WORK%\probe-ntdll.dll" "%WORK%\probe-user32.dll" "%WORK%\probe-d3d12.dll" || exit /b 1
call :compare "[6/10] console instructions, 40,000 generated" emulate --emulate %SEED% 40000 || exit /b 1
call :compare "[7/10] detour, replace, patch, call_site, call_stub" patch --patch || exit /b 1
call :compare "[8/10] call-site matching" misc --misc %SEED% 5000 || exit /b 1
call :compare "[9/10] leaf function ends and console samples" decode --decode || exit /b 1
call :compare "      ..." console --console || exit /b 1
call :compare "[10/10] replay, callhook and after-call thunks" thunks --thunks || exit /b 1

echo.
echo PASS: the C++ larp-loader does exactly what the Rust one does on these inputs.
echo (The outputs are in %WORK%)
exit /b 0

:compare
echo %~1...
set "CASE=%~2"
shift
shift
set "ARGS="
:collect
if "%~1"=="" goto run_compare
set ARGS=%ARGS% "%~1"
shift
goto collect
:run_compare
"%RUST%" %ARGS% >"%WORK%\%CASE%-rust.txt" 2>&1 || (type "%WORK%\%CASE%-rust.txt" & echo FAIL: Rust %CASE% & exit /b 1)
"%CPP%" %ARGS% >"%WORK%\%CASE%-cpp.txt" 2>&1 || (type "%WORK%\%CASE%-cpp.txt" & echo FAIL: C++ %CASE% & exit /b 1)

fc /b "%WORK%\%CASE%-rust.txt" "%WORK%\%CASE%-cpp.txt" >nul || (echo FAIL: the outputs differ. See: & echo   fc "%WORK%\%CASE%-rust.txt" "%WORK%\%CASE%-cpp.txt" & exit /b 1)
echo       same output.
exit /b 0
