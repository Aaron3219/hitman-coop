@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0paired.ps1" %*
if "%~1"=="" pause
