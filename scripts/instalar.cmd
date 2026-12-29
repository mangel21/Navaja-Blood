@echo off
setlocal
rem Evitar que Windows PowerShell 5.1 herede los modulos de PowerShell 7.
set "PSModulePath="
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0instalar.ps1" %*
set "CODIGO=%ERRORLEVEL%"
if "%~1"=="" pause
exit /b %CODIGO%
