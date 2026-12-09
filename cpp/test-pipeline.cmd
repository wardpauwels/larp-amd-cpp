@echo off
rem Tests the C++ larp-pipeline against the Rust crate: builds both
rem pipeline-dump tools and has test-pipeline.ps1 run them through the same
rem cases (cache keys of inputs up to a mebibyte, then caches opened in many
rem places, with misses, hits, failures and taken paths), comparing the
rem output byte for byte. Prints PASS or FAIL.
rem   cpp\test-pipeline.cmd
setlocal
set "ROOT=%~dp0.."
set "WORK=%TEMP%\larp-pipeline-test"
if not exist "%WORK%" mkdir "%WORK%"

echo [1/3] Building the Rust pipeline-dump...
pushd "%ROOT%"
rem First with larp-core's diagnostics feature (kept as pipeline-dump-diag.exe), then without.
cargo build -q --release -p larp-pipeline --features larp-core/diagnostics --example pipeline-dump || (popd & echo FAIL: Rust build & exit /b 1)
copy /y "target\release\examples\pipeline-dump.exe" "target\release\examples\pipeline-dump-diag.exe" >nul || (popd & echo FAIL: copy & exit /b 1)
cargo build -q --release -p larp-pipeline --example pipeline-dump || (popd & echo FAIL: Rust build & exit /b 1)
popd
echo [2/3] Building the C++ pipeline-dump...
call "%~dp0build.cmd" >"%WORK%\..\larp-pipeline-build.log" 2>&1 || (type "%WORK%\..\larp-pipeline-build.log" & echo FAIL: C++ build & exit /b 1)

echo [3/3] Comparing...
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0test-pipeline.ps1"
exit /b %ERRORLEVEL%
