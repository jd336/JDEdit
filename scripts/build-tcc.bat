@echo off
setlocal

set "ROOT=%~dp0.."
if not defined TCC (
  if exist "D:\Workspace\C\Runtime\tcc\tcc.exe" (
    set "TCC=D:\Workspace\C\Runtime\tcc\tcc.exe"
  ) else (
    set "TCC=tcc.exe"
  )
)
set "OUT=%ROOT%\dist"

if not exist "%OUT%" mkdir "%OUT%"
if not exist "%OUT%\lang" mkdir "%OUT%\lang"
if not exist "%OUT%\syntax" mkdir "%OUT%\syntax"

"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass ^
  -File "%ROOT%\scripts\embed-resources.ps1"
if not "%ERRORLEVEL%"=="0" (
  echo Icon generation FAILED: %ERRORLEVEL%
  exit /b %ERRORLEVEL%
)

"%TCC%" -mwindows -Wall -O2 ^
  -I"%ROOT%\src" ^
  -I"%ROOT%\src\compat" ^
  "%ROOT%\src\main.c" ^
  "%ROOT%\src\i18n.c" ^
  "%ROOT%\src\jutil.c" ^
  "%ROOT%\src\markdown.c" ^
  "%ROOT%\src\runner.c" ^
  "%ROOT%\src\term.c" ^
  "%ROOT%\src\history.c" ^
  "%ROOT%\src\highlight.c" ^
  "%ROOT%\src\menuskin.c" ^
  "%ROOT%\src\sha256.c" ^
  "%ROOT%\src\jregex.c" ^
  "%ROOT%\src\jsonfmt.c" ^
  "%ROOT%\src\explorer.c" ^
  "%ROOT%\src\compat\comdlg32.def" ^
  "%ROOT%\src\compat\comctl32.def" ^
  -o "%OUT%\JDEdit.exe"

set "ERR=%ERRORLEVEL%"
if not "%ERR%"=="0" (
  echo Build FAILED: %ERR%
  exit /b %ERR%
)

copy /Y "%ROOT%\lang\*.ini" "%OUT%\lang\" >nul
if not exist "%OUT%\syntax" mkdir "%OUT%\syntax"
copy /Y "%ROOT%\syntax\*.syn" "%OUT%\syntax\" >nul

"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass ^
  -File "%ROOT%\scripts\embed-resources.ps1" ^
  -Exe "%OUT%\JDEdit.exe"
if not "%ERRORLEVEL%"=="0" (
  echo Resource embedding FAILED: %ERRORLEVEL%
  exit /b %ERRORLEVEL%
)

"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass ^
  -File "%ROOT%\scripts\set-large-address-aware.ps1" -Exe "%OUT%\JDEdit.exe"
if not "%ERRORLEVEL%"=="0" (
  echo LAA patch FAILED: %ERRORLEVEL%
  exit /b %ERRORLEVEL%
)

echo Build OK: "%OUT%\JDEdit.exe"
exit /b 0
