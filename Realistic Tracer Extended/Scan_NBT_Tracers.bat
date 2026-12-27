@echo off
title Tracer Customization - Auto-Scan Firearm Tracers for NBT
echo ========================================================================
echo   Tracer Customization - NBT Firearm Tracer Auto-Scanner
echo ========================================================================
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Scan_NBT_Tracers.ps1" %*
echo.
pause
