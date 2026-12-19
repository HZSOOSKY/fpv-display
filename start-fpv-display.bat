@echo off
cd /d "%~dp0build"
start "" "%~dp0build\fpv-display.exe" --rate 40 --no-strips %*
