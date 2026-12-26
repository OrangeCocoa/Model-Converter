@echo off
setlocal
call "%~dp0Build.cmd"
if errorlevel 1 exit /b 1
"%~dp0bin\Release\ModelConverter.exe" %*
exit /b %errorlevel%
