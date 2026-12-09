@echo off
rem Syntax-checks (cl /Zs) the larp-hle sources given as arguments (all of src\ if none).
setlocal enabledelayedexpansion
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "H=%~dp0"
set "SRC=%~dp0..\"
set INC=/I"%H%include" /I"%SRC%larp-pe\include" /I"%SRC%larp-game\include" /I"%SRC%larp-loader\include" /I"%SRC%larp-core\include" /I"%SRC%larp-formats\include" /I"%SRC%larp-pipeline\include" /I"%SRC%larp-tracy\include" /I"%SRC%out\deps\opus\include"
set FLAGS=/nologo /std:c++latest /W4 /WX /EHsc /permissive- /utf-8 /MD /Zs
if "%~1"=="" (
  cl %FLAGS% %INC% "%H%src\*.cpp" "%H%src\modules\*.cpp"
) else (
  cl %FLAGS% %INC% %*
)
