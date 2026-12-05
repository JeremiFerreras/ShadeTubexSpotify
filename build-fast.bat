@echo off
rem Fast Windows x64 developer build: app only, no LTO, no developer test targets.
rem Usage: build-fast.bat            (Release -> build\fast)
rem        build-fast.bat Debug      (Debug   -> build\fast-debug)
setlocal

set "CONFIG=%~1"
if "%CONFIG%"=="" set "CONFIG=Release"

set "BDIR=build\fast"
if /I "%CONFIG%"=="Debug" set "BDIR=build\fast-debug"

rem Preserve caller-supplied CMake options, then force the fast profile for this build directory.
set "FAST_ARGS=-DST_ENABLE_LTO=OFF -DST_USE_LLD=OFF -DST_BUILD_TESTS=OFF"
if exist "%ProgramFiles%\LLVM\bin\lld-link.exe" (
    set "FAST_ARGS=-DST_ENABLE_LTO=OFF -DST_USE_LLD=ON -DST_BUILD_TESTS=OFF"
    echo [build-fast] using LLVM lld-link
) else (
    echo [build-fast] lld-link not found in "%ProgramFiles%\LLVM\bin"; using the MSVC linker
)

if defined CMAKE_EXTRA_ARGS (
    set "CMAKE_EXTRA_ARGS=%CMAKE_EXTRA_ARGS% %FAST_ARGS%"
) else (
    set "CMAKE_EXTRA_ARGS=%FAST_ARGS%"
)

call "%~dp0build.bat" "%CONFIG%" ShadeTube "%BDIR%"
exit /b %ERRORLEVEL%
