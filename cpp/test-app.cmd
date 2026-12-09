@echo off
rem Tests the C++ port of apps/larp against the Rust program (command line, logic
rem and the pieces that run on their own); prints PASS or FAIL. See test-app.ps1.
rem   cpp\test-app.cmd [-BuildRust]
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0test-app.ps1" %*
exit /b %ERRORLEVEL%
