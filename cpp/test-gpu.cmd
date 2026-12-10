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
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0gen-gpu-reference.ps1" -Out "%~dp0out\gpu-bookkeeping-ref.rs" || exit /b 1
rustc --edition 2024 --crate-name gpu_bookkeeping_ref "%~dp0out\gpu-bookkeeping-ref.rs" -o "%~dp0out\gpu-bookkeeping-ref.exe" || exit /b 1
"%~dp0out\gpu-bookkeeping-ref.exe" > "%~dp0out\gpu-bookkeeping-rust.txt" || exit /b 1
"%~dp0out\gpu-dump.exe" --bookkeeping > "%~dp0out\gpu-bookkeeping-cpp.txt" || exit /b 1
fc /b "%~dp0out\gpu-bookkeeping-rust.txt" "%~dp0out\gpu-bookkeeping-cpp.txt" >nul || (
    echo FAIL: GPU bookkeeping differs. See cpp\out\gpu-bookkeeping-rust.txt and cpp\out\gpu-bookkeeping-cpp.txt.
    exit /b 1
)
echo PASS: Rust and C++ GPU bookkeeping dumps match
"%~dp0out\gpu-smoke.exe"
exit /b %errorlevel%
