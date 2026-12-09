@echo off
rem Builds the C++ port of apps/larp: cpp\out\larp.exe (or larp-partial.exe while
rem larp-loader, larp-game, larp-hle and larp-gpu are not in C++ yet: the
rem commands that need them say so) and the app-dump tool the checks use.
rem Called by cpp\build.cmd, which has built the libraries; run alone, it
rem needs those built already (cpp\build.cmd).
setlocal
if defined OUT goto env_ready
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (echo No Visual Studio with the C++ tools found. & exit /b 1)
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "SRC=%~dp0..\..\"
set "OUT=%~dp0..\..\out"
set LINK=/LTCG
set CXXFLAGS=/nologo /std:c++latest /O2 /GL /W4 /WX /EHsc /permissive- /utf-8 /MD /Zi /I"%SRC%larp-pe\include"
set "CARGO_DIR=%USERPROFILE%\.cargo"
if defined CARGO_HOME set "CARGO_DIR=%CARGO_HOME%"
if not defined BLAKE3_DIR for /d %%d in ("%CARGO_DIR%\registry\src\*") do if exist "%%d\blake3-1.8.7\c\blake3.c" set "BLAKE3_DIR=%%d\blake3-1.8.7\c"
if not defined BLAKE3_DIR (echo BLAKE3 1.8.7 not found: run "cargo fetch" or set BLAKE3_DIR. & exit /b 1)
set "TRACYINC=/I"%SRC%larp-tracy\include" /I"%SRC%larp-core\include""
:env_ready

powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build-shaders.ps1" || exit /b 1

rem The build the command line and zip-logs name: LARP_RELEASE_VERSION, else the
rem tag the checkout is at, with -dirty for local changes (build.rs of apps/larp).
set "VERSION=%LARP_RELEASE_VERSION%"
if not defined VERSION for /f "delims=" %%v in ('git -C "%~dp0..\.." describe --tags --always --dirty 2^>nul') do set "VERSION=%%v"
set VERSIONDEF=
if defined VERSION set VERSIONDEF=/DLARP_VERSION=\"%VERSION%\"

set "A=%~dp0src"
set "AO=%OUT%\obj\app"
if not exist "%AO%" mkdir "%AO%"
set APPINC=/I"%SRC%larp-formats\include" /I"%SRC%larp-game\include" /I"%SRC%larp-shader\include" /I"%SRC%larp-shader\src" /I"%A%" /I"%SRC%larp-core\include" /I"%SRC%larp-tracy\include" /I"%SRC%larp-pe\include" /I"%BLAKE3_DIR%"
set APPLIBS="%OUT%\larp-pe.lib" "%OUT%\blake3.lib" "%OUT%\larp-tracy.lib" "%OUT%\larp-core.lib" advapi32.lib user32.lib
set APPSRC="%A%\app_logic.cpp" "%A%\out.cpp" "%A%\ziplogs.cpp" "%A%\inspect.cpp" "%A%\nvprofile.cpp" "%A%\advisor.cpp" "%A%\mods.cpp"

rem The application (the Rust crate's bin): the pure parts, the command line and main.
cl %CXXFLAGS% %APPINC% %VERSIONDEF% /Fo"%AO%\\" /Fd"%OUT%\larp-app.pdb" %APPSRC% "%A%\cli.cpp" "%A%\main.cpp" "%A%\agility.cpp" "%A%\shader.cpp" "%A%\shader_source.cpp" %APPLIBS% "%OUT%\larp-game.lib" "%OUT%\larp-shader.lib" "%OUT%\zlib.lib" /Fe"%OUT%\larp-partial.exe" || exit /b 1
rem The tool that prints what the application's own logic does (Rust: examples/app-dump.rs).
cl %CXXFLAGS% %APPINC% %VERSIONDEF% /Fo"%AO%\\" /Fd"%OUT%\app-dump.pdb" /I"%A%" "%SRC%tools\app-dump.cpp" "%A%\ultrawide.cpp" %APPSRC% /I"%SRC%larp-loader\include" %APPLIBS% "%OUT%\larp-loader.lib" "%OUT%\zydis-decoder.lib" "%OUT%\zycore.lib" /Fe"%OUT%\app-dump.exe" || exit /b 1

rem Compile the modules that await linkage into the full runtime.
cl %CXXFLAGS% %APPINC% /I"%SRC%larp-hle\include" /I"%SRC%larp-loader\include" /c "%A%\census.cpp" "%A%\hooks.cpp" "%A%\run.cpp" "%A%\title_dlls.cpp" "%A%\translate.cpp" "%A%\ultrawide.cpp" /Fo"%AO%\\" /Fd"%OUT%\larp-app.pdb" || exit /b 1
exit /b 0
