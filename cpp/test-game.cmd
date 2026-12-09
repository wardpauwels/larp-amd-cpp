@echo off
setlocal
set "ROOT=%~dp0.."
set "WORK=%TEMP%\larp-game-test-%RANDOM%-%RANDOM%"
set "SEED=%~1"
if not defined SEED set "SEED=11"
mkdir "%WORK%" || (echo FAIL: creating output directory & exit /b 1)

rem The Rust dump compiles copies of the prompts sources (they are private to the crate).
call "%~dp0gen-game-copies.cmd" || (echo FAIL: copying the prompts sources & exit /b 1)
pushd "%ROOT%" || (echo FAIL: opening repository & exit /b 1)
cargo build --locked --release -p larp-game --example game-dump >"%WORK%\rust-build.log" 2>&1
set "BUILD_STATUS=%ERRORLEVEL%"
popd
if not "%BUILD_STATUS%"=="0" (type "%WORK%\rust-build.log" & echo FAIL: Rust build & exit /b 1)
set "RUST=%ROOT%\target\release\examples\game-dump.exe"
set "CPP=%~dp0out\game-dump.exe"
rem A dedicated game-dump build can be used without rebuilding the workspace.
if defined LARP_GAME_DUMP_CPP (
    set "CPP=%LARP_GAME_DUMP_CPP%"
) else (
    call "%~dp0build.cmd" >"%WORK%\cpp-build.log" 2>&1 || (type "%WORK%\cpp-build.log" & echo FAIL: C++ build & exit /b 1)
)
call :compare tables "%SEED%" 500 || exit /b 1
call :compare sgd5 "%SEED%" 3000 || exit /b 1
call :compare prompts "%SEED%" 200 || exit /b 1
call :compare font "%SEED%" 1500 || exit /b 1
call :compare hook "%SEED%" 300 || exit /b 1
if not "%~2"=="" (
    call :compare sgd5-file "%~2" || exit /b 1
)
echo PASS: Rust and C++ outputs match byte for byte. Outputs in "%WORK%".
exit /b 0

:compare
"%RUST%" %* >"%WORK%\%~1-rust.txt" || (echo FAIL: Rust %~1 dump & exit /b 1)
"%CPP%" %* >"%WORK%\%~1-cpp.txt" || (echo FAIL: C++ %~1 dump & exit /b 1)
fc /b "%WORK%\%~1-rust.txt" "%WORK%\%~1-cpp.txt" >nul || (echo FAIL: %~1 differs. Outputs in "%WORK%". & exit /b 1)
exit /b 0
