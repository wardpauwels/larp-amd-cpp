@echo off
setlocal
set LARP_DSP_CONVOLVE=1
set LARP_DSP_GAIN=1
pushd "%~dp0.." || goto failed
if "%~1"=="" (
    set "MANIFEST=cpp\out\hle-test.config"
    if not exist cpp\out mkdir cpp\out
    >cpp\out\hle-test.config echo ^<Game^>^<TitleId^>00abc123^</TitleId^>^<StoreId^>A^&amp;B^</StoreId^>^<PersistentLocalStorage^>^<SizeMB^>31^</SizeMB^>^</PersistentLocalStorage^>^</Game^>
) else (
    set "MANIFEST=%~f1"
)
if "%~2"=="" (
    cargo run --quiet --release -p larp-hle --example hle-dump -- "%MANIFEST%" >cpp\out\hle-rust.txt || goto failed
    cpp\out\hle-dump.exe "%MANIFEST%" >cpp\out\hle-cpp.txt || goto failed
) else (
    cargo run --quiet --release -p larp-hle --example hle-dump -- "%MANIFEST%" "%~f2" >cpp\out\hle-rust.txt || goto failed
    cpp\out\hle-dump.exe "%MANIFEST%" "%~f2" >cpp\out\hle-cpp.txt || goto failed
)
fc /b cpp\out\hle-rust.txt cpp\out\hle-cpp.txt || goto failed
echo PASS
popd
exit /b 0
:failed
echo FAIL
popd
exit /b 1
