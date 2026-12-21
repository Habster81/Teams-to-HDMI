@echo off
REM Startet build.ps1 ohne die PowerShell-Ausfuehrungsrichtlinie zu aendern
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" %*
