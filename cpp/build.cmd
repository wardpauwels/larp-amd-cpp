@echo off
rem Builds the C++ port with MSVC: cpp\out\*.lib and the tools. Run from anywhere.
setlocal
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (echo No Visual Studio with the C++ tools found. & exit /b 1)
rem vcvars64.bat runs vswhere.exe from PATH ("not recognized" otherwise).
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

set "SRC=%~dp0"
set "OUT=%~dp0out"
if not exist "%OUT%\obj" mkdir "%OUT%\obj"
rem /GL with /LTCG: whole-program optimization, as the Rust release profile's
rem thin LTO (the link.exe of every cl line below reads LINK).
set LINK=/LTCG
set CXXFLAGS=/nologo /std:c++latest /O2 /GL /W4 /WX /EHsc /permissive- /utf-8 /MD /Zi /I"%SRC%larp-pe\include"
set LARPDIAG=
if /i "%LARP_DIAGNOSTICS%"=="1" set LARPDIAG=/DLARP_DIAGNOSTICS
if /i "%~1"=="hle" goto build_hle

rem --- larp-pe ---
cl %CXXFLAGS% /c "%SRC%larp-pe\src\image.cpp" "%SRC%larp-pe\src\implib.cpp" "%SRC%larp-pe\src\layout.cpp" /Fo"%OUT%\obj\\" /Fd"%OUT%\larp-pe.pdb" || exit /b 1
lib /nologo /LTCG /OUT:"%OUT%\larp-pe.lib" "%OUT%\obj\image.obj" "%OUT%\obj\implib.obj" "%OUT%\obj\layout.obj" || exit /b 1

rem --- larp-formats ---
rem bcpack.cpp embeds the BCPack tables and its own source (its identity).
if not exist "%OUT%\obj\formats" mkdir "%OUT%\obj\formats"
if not exist "%OUT%\gen" mkdir "%OUT%\gen"
cl %CXXFLAGS% "%SRC%tools\embed.cpp" /Fo"%OUT%\obj\\" /Fd"%OUT%\embed.pdb" /Fe"%OUT%\embed.exe" >nul || exit /b 1
"%OUT%\embed.exe" "%SRC%..\crates\larp-formats\src\bcpack-tables.bin" "%OUT%\gen\bcpack_tables.inc" || exit /b 1
"%OUT%\embed.exe" "%SRC%larp-formats\src\bcpack.cpp" "%OUT%\gen\bcpack_source.inc" || exit /b 1
set "F=%SRC%larp-formats\src"
set "FO=%OUT%\obj\formats"
cl %CXXFLAGS% /I"%SRC%larp-formats\include" /I"%OUT%\gen" /c "%F%\bcpack.cpp" "%F%\gfx.cpp" "%F%\texture.cpp" "%F%\xma.cpp" /Fo"%FO%\\" /Fd"%OUT%\larp-formats.pdb" || exit /b 1
lib /nologo /LTCG /OUT:"%OUT%\larp-formats.lib" "%FO%\bcpack.obj" "%FO%\gfx.obj" "%FO%\texture.obj" "%FO%\xma.obj" || exit /b 1

rem --- larp-core ---
rem i18n.cpp includes the message catalogs, generated from locales\*.json.
if not exist "%OUT%\obj\core" mkdir "%OUT%\obj\core"
cl %CXXFLAGS% "%SRC%tools\locales-gen.cpp" /Fo"%OUT%\obj\\" /Fd"%OUT%\locales-gen.pdb" /Fe"%OUT%\locales-gen.exe" >nul || exit /b 1
"%OUT%\locales-gen.exe" "%SRC%..\locales" "%OUT%\gen\locales.inc" || exit /b 1
set "C=%SRC%larp-core\src"
set "CO=%OUT%\obj\core"
rem /FC: policy.cpp finds the source tree from its own path.
cl %CXXFLAGS% /FC /I"%SRC%larp-core\include" /I"%OUT%\gen" /c "%C%\rust.cpp" "%C%\path.cpp" "%C%\policy.cpp" "%C%\config.cpp" "%C%\i18n.cpp" "%C%\logging.cpp" /Fo"%CO%\\" /Fd"%OUT%\larp-core.pdb" || exit /b 1
lib /nologo /LTCG /OUT:"%OUT%\larp-core.lib" "%CO%\rust.obj" "%CO%\path.obj" "%CO%\policy.obj" "%CO%\config.obj" "%CO%\i18n.obj" "%CO%\logging.obj" || exit /b 1

rem --- larp-tracy ---
rem larp-tracy.lib: without LARP_TRACY (the Rust crate without its `tracy`
rem feature), every call does nothing. larp-tracy-on.lib: with it, a Tracy
rem client. That client is the one the Rust crate builds, Tracy 0.14.1 from
rem tracy-client-sys 0.30.1 in Cargo's registry (TRACY_DIR to use another
rem copy), with the same defines: on demand, 127.0.0.1 only, none of the
rem system tracing, sampling, call stacks, code transfer or crash handler.
rem A program built with LARP_TRACY defines it, and TRACYDEFS, everywhere.
if not exist "%OUT%\obj\tracy" mkdir "%OUT%\obj\tracy"
set "T=%SRC%larp-tracy\src"
set "TO=%OUT%\obj\tracy"
set TRACYINC=/I"%SRC%larp-tracy\include" /I"%SRC%larp-core\include"
cl %CXXFLAGS% %TRACYINC% /c "%T%\tracy.cpp" /Fo"%TO%\tracy.obj" /Fd"%OUT%\larp-tracy.pdb" || exit /b 1
lib /nologo /LTCG /OUT:"%OUT%\larp-tracy.lib" "%TO%\tracy.obj" || exit /b 1
if defined TRACY_DIR goto tracy_found
set "CARGO_DIR=%USERPROFILE%\.cargo"
if defined CARGO_HOME set "CARGO_DIR=%CARGO_HOME%"
for /d %%d in ("%CARGO_DIR%\registry\src\*") do if exist "%%d\tracy-client-sys-0.30.1\tracy\TracyClient.cpp" set "TRACY_DIR=%%d\tracy-client-sys-0.30.1\tracy"
:tracy_found
if not defined TRACY_DIR (echo Tracy 0.14.1 not found: run "cargo fetch" or set TRACY_DIR. & exit /b 1)
set TRACYDEFS=/DLARP_TRACY /DTRACY_ENABLE /DTRACY_ON_DEMAND /DTRACY_ONLY_LOCALHOST /DTRACY_NO_SYSTEM_TRACING /DTRACY_NO_CONTEXT_SWITCH /DTRACY_NO_WAIT_STACKS /DTRACY_NO_SAMPLING /DTRACY_NO_CODE_TRANSFER /DTRACY_NO_CALLSTACK_INLINES /DTRACY_NO_VERIFY /DTRACY_NO_CRASH_HANDLER /I"%TRACY_DIR%"
rem Tracy's own code is built as Tracy builds it, its warnings not ours.
cl /nologo /std:c++17 /O2 /EHsc /MD /Zi /W0 %TRACYDEFS% /c "%TRACY_DIR%\TracyClient.cpp" /Fo"%TO%\TracyClient.obj" /Fd"%OUT%\tracy-client.pdb" || exit /b 1
cl %CXXFLAGS% %TRACYDEFS% %TRACYINC% /c "%T%\tracy.cpp" /Fo"%TO%\tracy-on.obj" /Fd"%OUT%\larp-tracy-on.pdb" || exit /b 1
lib /nologo /LTCG /OUT:"%OUT%\larp-tracy-on.lib" "%TO%\tracy-on.obj" "%TO%\TracyClient.obj" || exit /b 1
set TRACYLIBS=ws2_32.lib dbghelp.lib advapi32.lib user32.lib

rem --- larp-gpu ---
set "GPUTRACYDEFS="
set "GPUTRACYLIBS="
if /i "%LARP_GPU_TRACY%"=="1" set GPUTRACYDEFS=%TRACYDEFS%
if /i "%LARP_GPU_TRACY%"=="1" set GPUTRACYLIBS="%OUT%\larp-tracy-on.lib" "%OUT%\larp-core.lib" %TRACYLIBS%
if not exist "%OUT%\obj\gpu" mkdir "%OUT%\obj\gpu"
set "GPUOBJ=%OUT%\obj\gpu"
set "GPUINC=%SRC%larp-gpu\include"
set "D3D12MA=%SRC%..\crates\larp-gpu\d3d12ma"
cl %CXXFLAGS:/Zi=/Z7% %LARPDIAG% %GPUTRACYDEFS% %TRACYINC% /I"%GPUINC%" /I"%D3D12MA%" /I"%SRC%larp-formats\include" /c "%SRC%larp-gpu\src\*.cpp" /Fo"%GPUOBJ%\\" || exit /b 1
cl /nologo /std:c++17 /O2 /MD /EHsc /W0 /c "%D3D12MA%\D3D12MemAlloc.cpp" "%D3D12MA%\shim.cpp" /Fo"%GPUOBJ%\\" || exit /b 1
cl /nologo /O2 /MD /W0 /TC /c "%D3D12MA%\seh_guard.c" /Fo"%GPUOBJ%\seh_guard.obj" || exit /b 1
lib /nologo /LTCG /OUT:"%OUT%\larp-gpu.lib" "%GPUOBJ%\allocators.obj" "%GPUOBJ%\barriers.obj" "%GPUOBJ%\cardmem.obj" "%GPUOBJ%\descriptor.obj" "%GPUOBJ%\device.obj" "%GPUOBJ%\dxgi.obj" "%GPUOBJ%\fence.obj" "%GPUOBJ%\frame.obj" "%GPUOBJ%\heapfeed.obj" "%GPUOBJ%\heapfeed_transfer.obj" "%GPUOBJ%\host.obj" "%GPUOBJ%\list.obj" "%GPUOBJ%\native_descriptor.obj" "%GPUOBJ%\object.obj" "%GPUOBJ%\pager.obj" "%GPUOBJ%\pager_arena.obj" "%GPUOBJ%\pager_title.obj" "%GPUOBJ%\query.obj" "%GPUOBJ%\queue.obj" "%GPUOBJ%\regions.obj" "%GPUOBJ%\resource.obj" "%GPUOBJ%\resource_layout.obj" "%GPUOBJ%\root.obj" "%GPUOBJ%\signature.obj" "%GPUOBJ%\slotfree.obj" "%GPUOBJ%\sparse.obj" "%GPUOBJ%\texheap.obj" "%GPUOBJ%\title_descriptor.obj" "%GPUOBJ%\title_list.obj" "%GPUOBJ%\title_resource.obj" "%GPUOBJ%\D3D12MemAlloc.obj" "%GPUOBJ%\shim.obj" "%GPUOBJ%\seh_guard.obj" || exit /b 1
set "GPUAGILITY="
if /i "%LARP_GPU_AGILITY%"=="1" set GPUAGILITY="%SRC%apps\larp\src\agility.cpp"
if /i "%~1"=="gpu" (
    cl %CXXFLAGS% %GPUTRACYDEFS% %TRACYINC% /I"%GPUINC%" "%SRC%tools\gpu-dump.cpp" "%OUT%\larp-gpu.lib" "%OUT%\larp-formats.lib" d3d12.lib dxgi.lib %GPUTRACYLIBS% /Fo"%GPUOBJ%\\" /Fd"%OUT%\gpu-dump.pdb" /Fe"%OUT%\gpu-dump.exe" || exit /b 1
    cl %CXXFLAGS% %GPUTRACYDEFS% %TRACYINC% /I"%GPUINC%" "%SRC%tools\gpu-smoke.cpp" %GPUAGILITY% "%OUT%\larp-gpu.lib" "%OUT%\larp-formats.lib" d3d12.lib dxgi.lib d3dcompiler.lib %GPUTRACYLIBS% /Fo"%GPUOBJ%\\" /Fd"%OUT%\gpu-smoke.pdb" /Fe"%OUT%\gpu-smoke.exe" || exit /b 1
    exit /b 0
)

rem --- the downloaded libraries (fetch-deps.ps1: zlib, Zydis, libopus) ---
powershell -NoProfile -ExecutionPolicy Bypass -File "%SRC%fetch-deps.ps1" || exit /b 1
set "DEPS=%OUT%\deps"
rem zlib: inflate only, which is all larp uses (zlib-rs in Rust).
if not exist "%OUT%\obj\zlib" mkdir "%OUT%\obj\zlib"
set "Z=%DEPS%\zlib"
cl /nologo /O2 /MD /Zi /W0 /c "%Z%\adler32.c" "%Z%\crc32.c" "%Z%\inffast.c" "%Z%\inflate.c" "%Z%\inftrees.c" "%Z%\zutil.c" /Fo"%OUT%\obj\zlib\\" /Fd"%OUT%\zlib.pdb" || exit /b 1
lib /nologo /LTCG /OUT:"%OUT%\zlib.lib" "%OUT%\obj\zlib\*.obj" || exit /b 1

rem --- BLAKE3 ---
rem The official C implementation, from the blake3 1.8.7 crate in Cargo's
rem registry (BLAKE3_DIR to use another copy). It picks SSE2, SSE4.1, AVX2
rem or AVX-512 at run time; each of those files is built for its own set.
if defined BLAKE3_DIR goto blake3_found
set "CARGO_DIR=%USERPROFILE%\.cargo"
if defined CARGO_HOME set "CARGO_DIR=%CARGO_HOME%"
for /d %%d in ("%CARGO_DIR%\registry\src\*") do if exist "%%d\blake3-1.8.7\c\blake3.c" set "BLAKE3_DIR=%%d\blake3-1.8.7\c"
:blake3_found
if not defined BLAKE3_DIR (echo BLAKE3 1.8.7 not found: run "cargo fetch" or set BLAKE3_DIR. & exit /b 1)
if not exist "%OUT%\obj\blake3" mkdir "%OUT%\obj\blake3"
set "BO=%OUT%\obj\blake3"
set BLAKE3FLAGS=/nologo /O2 /MD /Zi /W0 /c /Fd"%OUT%\blake3.pdb"
cl %BLAKE3FLAGS% "%BLAKE3_DIR%\blake3.c" "%BLAKE3_DIR%\blake3_dispatch.c" "%BLAKE3_DIR%\blake3_portable.c" "%BLAKE3_DIR%\blake3_sse2.c" "%BLAKE3_DIR%\blake3_sse41.c" /Fo"%BO%\\" || exit /b 1
cl %BLAKE3FLAGS% /arch:AVX2 "%BLAKE3_DIR%\blake3_avx2.c" /Fo"%BO%\\" || exit /b 1
cl %BLAKE3FLAGS% /arch:AVX512 "%BLAKE3_DIR%\blake3_avx512.c" /Fo"%BO%\\" || exit /b 1
lib /nologo /LTCG /OUT:"%OUT%\blake3.lib" "%BO%\blake3.obj" "%BO%\blake3_dispatch.obj" "%BO%\blake3_portable.obj" "%BO%\blake3_sse2.obj" "%BO%\blake3_sse41.obj" "%BO%\blake3_avx2.obj" "%BO%\blake3_avx512.obj" || exit /b 1

rem --- larp-loader ---
rem Zydis (with Zycore) for iced-x86; replay.asm and after.asm are the Rust global_asm.
if not exist "%OUT%\obj\zydis" mkdir "%OUT%\obj\zydis"
if not exist "%OUT%\obj\zycore" mkdir "%OUT%\obj\zycore"
set ZYDEFS=/DZYDIS_STATIC_BUILD /DZYCORE_STATIC_BUILD
if not exist "%OUT%\zycore.lib" (
cl /nologo /O2 /MD /W0 /DZYCORE_STATIC_BUILD /I"%DEPS%\zycore\include" /c "%DEPS%\zycore\src\*.c" "%DEPS%\zycore\src\API\*.c" /Fo"%OUT%\obj\zycore\\" || exit /b 1
lib /nologo /OUT:"%OUT%\zycore.lib" "%OUT%\obj\zycore\*.obj" || exit /b 1
)
if not exist "%OUT%\zydis-decoder.lib" (
cl /nologo /O2 /MD /Zi /W0 %ZYDEFS% /I"%DEPS%\zydis\include" /I"%DEPS%\zydis\src" /I"%DEPS%\zycore\include" /c "%DEPS%\zydis\src\*.c" /Fo"%OUT%\obj\zydis\\" /Fd"%OUT%\zydis.pdb" || exit /b 1
lib /nologo /LTCG /OUT:"%OUT%\zydis-decoder.lib" "%OUT%\obj\zydis\*.obj" || exit /b 1
)
if not exist "%OUT%\obj\loader" mkdir "%OUT%\obj\loader"
set "LD=%SRC%larp-loader\src"
set "LDO=%OUT%\obj\loader"
set LOADERINC=/I"%SRC%larp-loader\include" /I"%SRC%larp-core\include" /I"%DEPS%\zydis\include" /I"%DEPS%\zycore\include" /I"%BLAKE3_DIR%"
cl %CXXFLAGS:/Zi=/Z7% /MP %ZYDEFS% %LARPDIAG% %LOADERINC% /c "%LD%\*.cpp" /Fo"%LDO%\\" /Fd"%OUT%\larp-loader.pdb" || exit /b 1
ml64 /nologo /c /Fo"%LDO%\replay.asm.obj" "%LD%\replay.asm" || exit /b 1
ml64 /nologo /c /Fo"%LDO%\after.asm.obj" "%LD%\after.asm" || exit /b 1
lib /nologo /LTCG /OUT:"%OUT%\larp-loader.lib" "%LDO%\*.obj" || exit /b 1
cl %CXXFLAGS:/Zi=/Z7% %ZYDEFS% %LARPDIAG% %LOADERINC% "%SRC%tools\loader-dump.cpp" "%OUT%\larp-loader.lib" "%OUT%\larp-pe.lib" "%OUT%\zydis-decoder.lib" "%OUT%\zycore.lib" "%OUT%\blake3.lib" "%OUT%\larp-tracy.lib" "%OUT%\larp-core.lib" /Fo"%OUT%\obj\\" /Fd"%OUT%\loader-dump.pdb" /Fe"%OUT%\loader-dump.exe" /link /WHOLEARCHIVE:"%OUT%\larp-loader.lib" || exit /b 1
if /i "%~1"=="loader" exit /b 0

rem --- larp-pipeline ---
rem Built without LARP_TRACY; a program with Tracy builds cache.cpp again.
if not exist "%OUT%\obj\pipeline" mkdir "%OUT%\obj\pipeline"
set "P=%SRC%larp-pipeline\src"
set "PO=%OUT%\obj\pipeline"
set PIPEINC=/I"%SRC%larp-pipeline\include" %TRACYINC% /I"%BLAKE3_DIR%"
cl %CXXFLAGS% %PIPEINC% /c "%P%\cache.cpp" /Fo"%PO%\\" /Fd"%OUT%\larp-pipeline.pdb" || exit /b 1
lib /nologo /LTCG /OUT:"%OUT%\larp-pipeline.lib" "%PO%\cache.obj" || exit /b 1

rem --- larp-shader ---
rem Being ported module by module; see README.md.
if not exist "%OUT%\obj\shader" mkdir "%OUT%\obj\shader"
set "SH=%SRC%larp-shader\src"
set "SHO=%OUT%\obj\shader"
set SHADERINC=/I"%SRC%larp-shader\include" /I"%SRC%larp-shader\src" /I"%SRC%larp-core\include" /I"%SRC%larp-tracy\include" /I"%DEPS%\zlib" /I"%BLAKE3_DIR%"
rem One object folder per source folder, so equal file names cannot clash.
if not exist "%SHO%\gfx10" mkdir "%SHO%\gfx10"
if not exist "%SHO%\emit" mkdir "%SHO%\emit"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0gen-sources.ps1" -Root "%~dp0." -Out "%SHO%\sources.gen.cpp" || exit /b 1
cl %CXXFLAGS:/Zi=/Z7% /c "%SHO%\sources.gen.cpp" /Fo"%SHO%\sources.gen.obj" /Fd"%OUT%\larp-shader.pdb" || exit /b 1
cl %CXXFLAGS:/Zi=/Z7% /MP %SHADERINC% /c "%SH%\*.cpp" /Fo"%SHO%\\" /Fd"%OUT%\larp-shader.pdb" || exit /b 1
cl %CXXFLAGS:/Zi=/Z7% /MP %SHADERINC% /c "%SH%\gfx10\*.cpp" /Fo"%SHO%\gfx10\\" /Fd"%OUT%\larp-shader.pdb" || exit /b 1
cl %CXXFLAGS:/Zi=/Z7% /MP %SHADERINC% /c "%SH%\emit\*.cpp" /Fo"%SHO%\emit\\" /Fd"%OUT%\larp-shader.pdb" || exit /b 1
lib /nologo /LTCG /OUT:"%OUT%\larp-shader.lib" "%SHO%\*.obj" "%SHO%\gfx10\*.obj" "%SHO%\emit\*.obj" || exit /b 1

rem --- larp-game ---
rem hook.cpp and install.cpp need larp-loader's headers; only install.cpp calls into
rem it (LoadedImage), so programs that do not place the hook link without it.
if not exist "%OUT%\obj\game" mkdir "%OUT%\obj\game"
set "G=%SRC%larp-game\src"
set "GO=%OUT%\obj\game"
set GAMEINC=/I"%SRC%larp-game\include" /I"%SRC%larp-loader\include" /I"%SRC%larp-formats\include" /I"%SRC%larp-core\include" /I"%DEPS%\zlib"
cl %CXXFLAGS:/Zi=/Z7% /MP %GAMEINC% /c "%G%\game.cpp" "%G%\hooks.cpp" "%G%\mips.cpp" "%G%\subrender.cpp" "%G%\settings.cpp" "%G%\sgd5.cpp" "%G%\prompts.cpp" "%G%\playstation.cpp" "%G%\font.cpp" "%G%\hook.cpp" "%G%\install.cpp" /Fo"%GO%\\" /Fd"%OUT%\larp-game.pdb" || exit /b 1
lib /nologo /LTCG /OUT:"%OUT%\larp-game.lib" "%GO%\*.obj" || exit /b 1

rem --- larp-hle ---
:build_hle
powershell -NoProfile -ExecutionPolicy Bypass -File "%SRC%larp-hle\build-opus.ps1" "%OUT%\deps\opus" "%OUT%" || exit /b 1
if not exist "%OUT%\obj\hle" mkdir "%OUT%\obj\hle"
set "HS=%SRC%larp-hle\src"
set "HO=%OUT%\obj\hle"
set HLEINC=/I"%SRC%larp-game\include" /I"%SRC%larp-loader\include" /I"%SRC%larp-tracy\include" /I"%SRC%larp-core\include" /I"%SRC%larp-hle\include" /I"%SRC%larp-formats\include" /I"%OUT%\deps\opus\include"
cl %CXXFLAGS% %LARPDIAG% %HLEINC% /c "%HS%\runtime.cpp" "%HS%\firstperson.cpp" "%HS%\rainrange.cpp" "%HS%\modules\lifecycle.cpp" "%HS%\registry.cpp" "%HS%\host.cpp" "%HS%\modules.cpp" "%HS%\modules\apu.cpp" "%HS%\modules\audio.cpp" "%HS%\modules\display.cpp" "%HS%\modules\d3d12x.cpp" "%HS%\modules\dsp.cpp" "%HS%\modules\files.cpp" "%HS%\modules\placement.cpp" "%HS%\modules\speech.cpp" "%HS%\modules\storage.cpp" "%HS%\modules\theme.cpp" "%HS%\modules\waits.cpp" "%HS%\modules\xasync.cpp" "%HS%\modules\xasync-provider.cpp" "%HS%\modules\xgame.cpp" "%HS%\modules\xgameruntime.cpp" "%HS%\modules\xgameui.cpp" "%HS%\modules\xnetworking.cpp" "%HS%\modules\xpackage.cpp" "%HS%\modules\xstore.cpp" "%HS%\modules\xsystem.cpp" "%HS%\modules\xuser.cpp" /Fo"%HO%\\" /Fd"%OUT%\larp-hle.pdb" || exit /b 1
lib /nologo /LTCG /OUT:"%OUT%\larp-hle.lib" "%HO%\runtime.obj" "%HO%\firstperson.obj" "%HO%\rainrange.obj" "%HO%\lifecycle.obj" "%HO%\registry.obj" "%HO%\host.obj" "%HO%\modules.obj" "%HO%\apu.obj" "%HO%\audio.obj" "%HO%\display.obj" "%HO%\d3d12x.obj" "%HO%\dsp.obj" "%HO%\files.obj" "%HO%\placement.obj" "%HO%\speech.obj" "%HO%\storage.obj" "%HO%\theme.obj" "%HO%\waits.obj" "%HO%\xasync.obj" "%HO%\xasync-provider.obj" "%HO%\xgame.obj" "%HO%\xgameruntime.obj" "%HO%\xgameui.obj" "%HO%\xnetworking.obj" "%HO%\xpackage.obj" "%HO%\xstore.obj" "%HO%\xsystem.obj" "%HO%\xuser.obj" || exit /b 1
cl %CXXFLAGS% %HLEINC% "%SRC%tools\hle-dump.cpp" "%OUT%\larp-hle.lib" "%OUT%\opus.lib" "%OUT%\larp-formats.lib" "%OUT%\larp-core.lib" "%OUT%\larp-tracy.lib" winmm.lib /Fo"%HO%\\" /Fd"%OUT%\hle-dump.pdb" /Fe"%OUT%\hle-dump.exe" || exit /b 1

if /i "%~1"=="hle" exit /b 0

rem --- tools ---
cl %CXXFLAGS% "%SRC%tools\pe-dump.cpp" "%OUT%\larp-pe.lib" /Fo"%OUT%\obj\\" /Fd"%OUT%\pe-dump.pdb" /Fe"%OUT%\pe-dump.exe" || exit /b 1

cl %CXXFLAGS% /I"%SRC%larp-formats\include" "%SRC%tools\formats-dump.cpp" "%OUT%\larp-formats.lib" /Fo"%OUT%\obj\\" /Fd"%OUT%\formats-dump.pdb" /Fe"%OUT%\formats-dump.exe" || exit /b 1

cl %CXXFLAGS% /I"%SRC%larp-core\include" "%SRC%tools\core-dump.cpp" "%OUT%\larp-core.lib" /Fo"%OUT%\obj\\" /Fd"%OUT%\core-dump.pdb" /Fe"%OUT%\core-dump.exe" || exit /b 1
rem The same tool with a diagnostics build of the logger (Rust: --features diagnostics).
cl %CXXFLAGS% /FC /DLARP_DIAGNOSTICS /I"%SRC%larp-core\include" /c "%C%\logging.cpp" /Fo"%CO%\logging-diag.obj" /Fd"%OUT%\larp-core.pdb" || exit /b 1
cl %CXXFLAGS% /I"%SRC%larp-core\include" "%SRC%tools\core-dump.cpp" "%CO%\logging-diag.obj" "%OUT%\larp-core.lib" /Fo"%OUT%\obj\\" /Fd"%OUT%\core-dump.pdb" /Fe"%OUT%\core-dump-diag.exe" || exit /b 1

cl %CXXFLAGS% %TRACYINC% "%SRC%tools\tracy-dump.cpp" "%OUT%\larp-tracy.lib" "%OUT%\larp-core.lib" /Fo"%OUT%\obj\\" /Fd"%OUT%\tracy-dump.pdb" /Fe"%OUT%\tracy-dump.exe" || exit /b 1
cl %CXXFLAGS% %TRACYDEFS% %TRACYINC% "%SRC%tools\tracy-dump.cpp" "%OUT%\larp-tracy-on.lib" "%OUT%\larp-core.lib" %TRACYLIBS% /Fo"%OUT%\obj\\" /Fd"%OUT%\tracy-dump-on.pdb" /Fe"%OUT%\tracy-dump-on.exe" || exit /b 1
rem A small profiler of our own that prints what a Tracy client sends.
cl /nologo /std:c++latest /O2 /EHsc /MD /Zi /W3 /utf-8 /I"%TRACY_DIR%" "%SRC%tools\tracy-catch.cpp" "%TRACY_DIR%\common\tracy_lz4.cpp" ws2_32.lib /Fo"%OUT%\obj\\" /Fd"%OUT%\tracy-catch.pdb" /Fe"%OUT%\tracy-catch.exe" || exit /b 1

cl %CXXFLAGS% %PIPEINC% "%SRC%tools\pipeline-dump.cpp" "%OUT%\larp-pipeline.lib" "%OUT%\blake3.lib" "%OUT%\larp-tracy.lib" "%OUT%\larp-core.lib" /Fo"%OUT%\obj\\" /Fd"%OUT%\pipeline-dump.pdb" /Fe"%OUT%\pipeline-dump.exe" || exit /b 1
rem With the diagnostics logger, which lets the trace events through.
cl %CXXFLAGS% %PIPEINC% "%SRC%tools\pipeline-dump.cpp" "%CO%\logging-diag.obj" "%OUT%\larp-pipeline.lib" "%OUT%\blake3.lib" "%OUT%\larp-tracy.lib" "%OUT%\larp-core.lib" /Fo"%OUT%\obj\\" /Fd"%OUT%\pipeline-dump.pdb" /Fe"%OUT%\pipeline-dump-diag.exe" || exit /b 1

cl %CXXFLAGS% %SHADERINC% "%SRC%tools\shader-dump.cpp" "%OUT%\larp-shader.lib" "%OUT%\zlib.lib" "%OUT%\blake3.lib" "%OUT%\larp-tracy.lib" "%OUT%\larp-core.lib" /Fo"%OUT%\obj\\" /Fd"%OUT%\shader-dump.pdb" /Fe"%OUT%\shader-dump.exe" || exit /b 1

cl %CXXFLAGS% %GAMEINC% "%SRC%tools\game-dump.cpp" "%SRC%tools\game-dump-prompts.cpp" "%OUT%\larp-game.lib" "%OUT%\larp-formats.lib" "%OUT%\zlib.lib" "%OUT%\larp-tracy.lib" "%OUT%\larp-core.lib" gdi32.lib user32.lib /Fo"%OUT%\obj\\" /Fd"%OUT%\game-dump.pdb" /Fe"%OUT%\game-dump.exe" || exit /b 1



rem --- apps/larp ---
call "%SRC%apps\larp\build.cmd" || exit /b 1

echo Built: %OUT%
