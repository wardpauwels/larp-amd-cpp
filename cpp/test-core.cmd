@echo off
rem Tests the C++ larp-core against the Rust crate: builds both core-dump tools
rem and has test-core.ps1 run them through the same cases (gamepad keys, every
rem message in every language, repository policy, config directories, and the
rem log filter and format over many LARP_LOG values), comparing the output byte
rem for byte. Prints PASS or FAIL.
rem   cpp\test-core.cmd
setlocal
set "ROOT=%~dp0.."
set "WORK=%TEMP%\larp-core-test"
if not exist "%WORK%" mkdir "%WORK%"

echo [1/3] Building the Rust core-dump...
pushd "%ROOT%"
rem First with the diagnostics feature (kept as core-dump-diag.exe), then without.
cargo build -q --release -p larp-core --features diagnostics --example core-dump || (popd & echo FAIL: Rust build & exit /b 1)
copy /y "target\release\examples\core-dump.exe" "target\release\examples\core-dump-diag.exe" >nul || (popd & echo FAIL: copy & exit /b 1)
cargo build -q --release -p larp-core --example core-dump || (popd & echo FAIL: Rust build & exit /b 1)
popd
echo [2/3] Building the C++ core-dump...
call "%~dp0build.cmd" >"%WORK%\..\larp-core-build.log" 2>&1 || (type "%WORK%\..\larp-core-build.log" & echo FAIL: C++ build & exit /b 1)

echo [3/3] Comparing...
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0test-core.ps1"
exit /b %ERRORLEVEL%
