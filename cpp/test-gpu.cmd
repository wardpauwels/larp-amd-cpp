@echo off
setlocal
cd /d "%~dp0.." || exit /b 1
call "%~dp0build.cmd" gpu || exit /b 1
set "RUST_FEATURES="
if /i "%LARP_DIAGNOSTICS%"=="1" set "RUST_FEATURES=--features diagnostics,larp-core/diagnostics"
cargo build --offline --release -p larp-gpu --example gpu-dump %RUST_FEATURES% || exit /b 1
if not defined CARGO_TARGET_DIR set "CARGO_TARGET_DIR=%CD%\target"
"%CARGO_TARGET_DIR%\release\examples\gpu-dump.exe" > "%~dp0out\gpu-rust.txt" || exit /b 1
"%~dp0out\gpu-dump.exe" > "%~dp0out\gpu-cpp.txt" || exit /b 1
fc /b "%~dp0out\gpu-rust.txt" "%~dp0out\gpu-cpp.txt" >nul || (
    echo FAIL: GPU ABI dump differs. See cpp\out\gpu-rust.txt and cpp\out\gpu-cpp.txt.
    exit /b 1
)
echo PASS: Rust and C++ GPU ABI dumps match
"%~dp0out\gpu-smoke.exe"
exit /b %errorlevel%
