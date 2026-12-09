@echo off
rem Tests the C++ larp-pe against the Rust crate: builds both pe-dump tools, has
rem both read the same files (and damaged copies of some), and compares the output
rem byte for byte. Prints PASS or FAIL. Optional: one more file or folder to add.
rem   cpp\test-pe.cmd
rem   cpp\test-pe.cmd "C:\Games\Grand Theft Auto VI\game"
setlocal enabledelayedexpansion
set "ROOT=%~dp0.."
set "WORK=%TEMP%\larp-pe-test"
if exist "%WORK%" rmdir /s /q "%WORK%"
mkdir "%WORK%"

echo [1/4] Building the Rust pe-dump...
pushd "%ROOT%"
cargo build -q --release -p larp-pe --example pe-dump || (popd & echo FAIL: Rust build & exit /b 1)
popd
echo [2/4] Building the C++ pe-dump...
call "%~dp0build.cmd" >"%WORK%\build.log" 2>&1 || (type "%WORK%\build.log" & echo FAIL: C++ build & exit /b 1)
set "RUST=%ROOT%\target\release\examples\pe-dump.exe"
set "CPP=%~dp0out\pe-dump.exe"

echo [3/4] Comparing on real files...
set "LIST=%WORK%\files.txt"
dir /b /s "%SystemRoot%\System32\*.dll" "%SystemRoot%\System32\*.exe" >"%LIST%" 2>nul
for /f "delims=" %%d in ('dir /b /ad "%ProgramFiles(x86)%\Windows Kits\10\Lib" 2^>nul') do (
    dir /b /s "%ProgramFiles(x86)%\Windows Kits\10\Lib\%%d\um\x64\*.lib" >>"%LIST%" 2>nul
)
if not "%~1"=="" (
    if exist "%~1\" (dir /b /s "%~1\*.exe" "%~1\*.dll" >>"%LIST%" 2>nul) else (echo %~f1>>"%LIST%")
)
for /f %%n in ('find /c /v "" ^<"%LIST%"') do set FILES=%%n
"%RUST%" @"%LIST%" >"%WORK%\rust.txt"
"%CPP%" @"%LIST%" >"%WORK%\cpp.txt"
fc /b "%WORK%\rust.txt" "%WORK%\cpp.txt" >nul || (echo FAIL: the outputs differ on real files. See: & echo   fc "%WORK%\rust.txt" "%WORK%\cpp.txt" & exit /b 1)
echo       !FILES! files: same output.

echo [4/4] Comparing on 6,000 damaged copies...
set FUZZ="%SystemRoot%\System32\kernel32.dll" "%SystemRoot%\System32\d3d12.dll" "%SystemRoot%\System32\advapi32.dll"
for /f %%s in ('powershell -NoProfile -Command "Get-Random -Maximum 1000000000"') do set SEED=%%s
"%RUST%" --fuzz !SEED! 2000 %FUZZ% >"%WORK%\rust-fuzz.txt"
"%CPP%" --fuzz !SEED! 2000 %FUZZ% >"%WORK%\cpp-fuzz.txt"
fc /b "%WORK%\rust-fuzz.txt" "%WORK%\cpp-fuzz.txt" >nul || (echo FAIL: the outputs differ on damaged copies, seed !SEED!. See: & echo   fc "%WORK%\rust-fuzz.txt" "%WORK%\cpp-fuzz.txt" & exit /b 1)
echo       seed !SEED!: same output.

echo.
echo PASS: the C++ larp-pe reads every file exactly as the Rust one does.
echo (The outputs are in %WORK%)
