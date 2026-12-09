@echo off
rem Tests the C++ larp-tracy against the Rust crate: builds both tracy-dump
rem tools, each without and with Tracy, and has test-tracy.ps1 compare them:
rem without a profiler, and with one (cpp\out\tracy-catch.exe) that records
rem every zone, text, value, plot, message, frame mark, thread name and card
rem row it is sent. Prints PASS or FAIL.
rem   cpp\test-tracy.cmd
setlocal
set "ROOT=%~dp0.."

echo [1/3] Building the Rust tracy-dump...
pushd "%ROOT%"
rem First with the tracy feature (kept as tracy-dump-on.exe), then without.
cargo build -q --release -p larp-tracy --features tracy --example tracy-dump || (popd & echo FAIL: Rust build & exit /b 1)
copy /y "target\release\examples\tracy-dump.exe" "target\release\examples\tracy-dump-on.exe" >nul || (popd & echo FAIL: copy & exit /b 1)
cargo build -q --release -p larp-tracy --example tracy-dump || (popd & echo FAIL: Rust build & exit /b 1)
popd
echo [2/3] Building the C++ tracy-dump...
call "%~dp0build.cmd" >"%TEMP%\larp-tracy-build.log" 2>&1 || (type "%TEMP%\larp-tracy-build.log" & echo FAIL: C++ build & exit /b 1)

echo [3/3] Comparing...
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0test-tracy.ps1"
exit /b %ERRORLEVEL%
