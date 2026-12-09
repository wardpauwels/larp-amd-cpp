@echo off
rem Copies the sources of larp-game's prompts into the game-dump example (the
rem Rust dump reaches what is private there, so it compiles copies), each with
rem a `dump` module added. Nothing in crates\larp-game\src is changed.
setlocal
set "SRC=%~dp0..\crates\larp-game\src"
set "EX=%~dp0..\crates\larp-game\examples\game-dump"
if not exist "%EX%\gen" mkdir "%EX%\gen"
copy /y "%SRC%\prompts.rs" "%EX%\gen\prompts.rs" >nul || exit /b 1
copy /y "%SRC%\prompts\font.rs" "%EX%\gen\font.rs" >nul || exit /b 1
copy /y "%SRC%\prompts\hook.rs" "%EX%\gen\hook.rs" >nul || exit /b 1
copy /y "%SRC%\prompts\playstation.rs" "%EX%\gen\playstation.rs" >nul || exit /b 1
for %%m in (prompts font hook) do (
    (echo.& echo #[path = "../%%m_dump.rs"] & echo pub mod dump;) >> "%EX%\gen\%%m.rs"
)
exit /b 0
