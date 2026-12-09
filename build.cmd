@echo off
setlocal
cd /d "%~dp0" || exit /b 1
set "PATH=C:\msys64\ucrt64\bin;%PATH%"

git pull --ff-only || exit /b 1
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Debug || exit /b 1
cmake --build build || exit /b 1
build\proctest.exe
