@echo off
rem Tests the C++ larp-shader (the parts ported so far: dxbc, dxil, bvh, gfx10,
rem native, ir)
rem against the Rust crate: builds both shader-dump tools, has both read the
rem same shaders (and damaged copies of some), and compares the output byte for
rem byte. Prints PASS or FAIL. The shaders are those of a larp install's shader
rem cache (each a host DXBC container after a short header), or any folder of
rem shaders given. The native programs and their SSA form are compared on the
rem game's own shaders: the created-shaders.bin a larp install keeps of every
rem shader the game made (or the one given second).
rem   cpp\test-shader.cmd
rem   cpp\test-shader.cmd "C:\Games\Grand Theft Auto VI\larp-amd\cache\shaders" "...\created-shaders.bin"
setlocal enabledelayedexpansion
set "ROOT=%~dp0.."
set "WORK=%TEMP%\larp-shader-test"
if exist "%WORK%" rmdir /s /q "%WORK%"
mkdir "%WORK%"
set "CORPUS=%~1"
if "%CORPUS%"=="" set "CORPUS=C:\Games\Grand Theft Auto VI\larp-amd\cache\shaders"
if not exist "%CORPUS%\" (echo FAIL: no shaders in "%CORPUS%": give a folder. & exit /b 1)
set "BUNDLE=%~2"
if "%BUNDLE%"=="" set "BUNDLE=C:\Games\Grand Theft Auto VI\larp-amd\cache\pipelines\created-shaders.bin"

echo [1/7] Building the Rust shader-dump...
pushd "%ROOT%"
cargo build -q --release -p larp-shader --example shader-dump || (popd & echo FAIL: Rust build & exit /b 1)
popd
echo [2/7] Building the C++ shader-dump...
call "%~dp0build.cmd" >"%WORK%\build.log" 2>&1 || (type "%WORK%\build.log" & echo FAIL: C++ build & exit /b 1)
set "RUST=%ROOT%\target\release\examples\shader-dump.exe"
set "CPP=%~dp0out\shader-dump.exe"

echo [3/7] Comparing the constants...
"%RUST%" --constants >"%WORK%\rust-constants.txt"
"%CPP%" --constants >"%WORK%\cpp-constants.txt"
fc /b "%WORK%\rust-constants.txt" "%WORK%\cpp-constants.txt" >nul || (echo FAIL: the constants differ. See: & echo   fc "%WORK%\rust-constants.txt" "%WORK%\cpp-constants.txt" & exit /b 1)
echo       same output.

echo [4/7] Comparing on the shaders in %CORPUS%...
set "LIST=%WORK%\files.txt"
dir /b /s /a-d "%CORPUS%" >"%LIST%" 2>nul
for /f %%n in ('find /c /v "" ^<"%LIST%"') do set FILES=%%n
"%RUST%" @"%LIST%" >"%WORK%\rust.txt"
"%CPP%" @"%LIST%" >"%WORK%\cpp.txt"
fc /b "%WORK%\rust.txt" "%WORK%\cpp.txt" >nul || (echo FAIL: the outputs differ on real shaders. See: & echo   fc "%WORK%\rust.txt" "%WORK%\cpp.txt" & exit /b 1)
echo       !FILES! files: same output.

echo [5/7] Comparing on 20,000 damaged copies of 40 of them...
set FUZZ=
for /f "delims=" %%f in ('powershell -NoProfile -Command "$l = Get-Content -LiteralPath '%LIST%'; $s = [math]::Max(1, [int]($l.Count / 40)); for ($i = 0; $i -lt $l.Count -and $i / $s -lt 40; $i += $s) { $l[$i] }"') do set FUZZ=!FUZZ! "%%f"
for /f %%s in ('powershell -NoProfile -Command "Get-Random -Maximum 1000000000"') do set SEED=%%s
"%RUST%" --fuzz !SEED! 500 !FUZZ! >"%WORK%\rust-fuzz.txt"
"%CPP%" --fuzz !SEED! 500 !FUZZ! >"%WORK%\cpp-fuzz.txt"
fc /b "%WORK%\rust-fuzz.txt" "%WORK%\cpp-fuzz.txt" >nul || (echo FAIL: the outputs differ on damaged copies, seed !SEED!. See: & echo   fc "%WORK%\rust-fuzz.txt" "%WORK%\cpp-fuzz.txt" & exit /b 1)
echo       seed !SEED!: same output.

echo [6/7] Comparing GFX10 decoding, fields and text on 57,000 generated instructions and 3,000 programs...
"%RUST%" --gfx10 !SEED! 3000 >"%WORK%\rust-gfx10.txt"
"%CPP%" --gfx10 !SEED! 3000 >"%WORK%\cpp-gfx10.txt"
fc /b "%WORK%\rust-gfx10.txt" "%WORK%\cpp-gfx10.txt" >nul || (echo FAIL: the GFX10 outputs differ, seed !SEED!. See: & echo   fc "%WORK%\rust-gfx10.txt" "%WORK%\cpp-gfx10.txt" & exit /b 1)
echo       seed !SEED!: same output.

echo [7/7] Comparing native programs and SSA form on the game's shaders...
if not exist "%BUNDLE%" (echo FAIL: no "%BUNDLE%": give the created-shaders.bin of an install that has run the game. & exit /b 1)
"%RUST%" --ir "%BUNDLE%" 0 1000000 0 >"%WORK%\rust-ir.txt"
"%CPP%" --ir "%BUNDLE%" 0 1000000 0 >"%WORK%\cpp-ir.txt"
fc /b "%WORK%\rust-ir.txt" "%WORK%\cpp-ir.txt" >nul || (echo FAIL: the native programs or SSA forms differ. See: & echo   fc "%WORK%\rust-ir.txt" "%WORK%\cpp-ir.txt" & exit /b 1)
for /f %%n in ('findstr /r /c:"^[0-9]* programs" "%WORK%\rust-ir.txt" ^| find /c /v ""') do set SHADERS=%%n
echo       !SHADERS! shaders: same output.

echo.
echo PASS: the C++ larp-shader reads every shader exactly as the Rust one does.
echo (The outputs are in %WORK%)
