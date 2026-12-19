@echo off
set "PATH=C:\msys64\ucrt64\bin;%PATH%"
cmake --build "%~dp0build" --target fpv-display fpv_unit_tests wsdr_usbmode -j
