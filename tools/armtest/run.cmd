@echo off
rem Tests Deneb on this PC and packs a report. Options go to run.ps1 (-Quick: no timings).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0run.ps1" %*
pause
