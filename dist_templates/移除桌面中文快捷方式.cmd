@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\manage_shortcut.ps1" -Action remove
