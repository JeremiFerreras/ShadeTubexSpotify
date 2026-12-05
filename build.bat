@echo off
rem Usage: build.bat [Debug|Release|RelWithDebInfo] [target] [builddir]
rem Finds Visual Studio (vswhere), enters the x64 dev environment, configures with Ninja and builds.
setlocal
set CONFIG=%~1
if "%CONFIG%"=="" set CONFIG=Debug
set TARGET=%~2
set BUILDDIR=%~3
if "%BUILDDIR%"=="" set BUILDDIR=build\%CONFIG%

for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VSDIR=%%i
if "%VSDIR%"=="" (echo Visual Studio with C++ tools not found & exit /b 1)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

cd /d "%~dp0"
rem Windows Spotify Desktop playback requires the sparse MSIX package identity.
rem Enable it by default even for an existing CMake cache, unless the caller explicitly supplied the option.
rem   set CMAKE_EXTRA_ARGS=-DST_SPARSE_PACKAGE_NAME=ShadeTubeIdentity -DST_SPARSE_PACKAGE_PUBLISHER=CN=ShadeTubeDeveloperTesting
echo(%CMAKE_EXTRA_ARGS% | findstr /I /C:"-DST_ENABLE_SPARSE_PACKAGE_IDENTITY" >nul
if errorlevel 1 set "CMAKE_EXTRA_ARGS=%CMAKE_EXTRA_ARGS% -DST_ENABLE_SPARSE_PACKAGE_IDENTITY=ON"

if not exist "%BUILDDIR%\build.ninja" (
    cmake -S . -B "%BUILDDIR%" -G Ninja -DCMAKE_BUILD_TYPE=%CONFIG% %CMAKE_EXTRA_ARGS% || exit /b 1
) else if not "%CMAKE_EXTRA_ARGS%"=="" (
    rem Reconfigure inside vcvars64 so Windows SDK libraries such as windowsapp.lib remain on LIB.
    rem This also overwrites a stale ST_ENABLE_SPARSE_PACKAGE_IDENTITY=OFF cache by default.
    cmake -S . -B "%BUILDDIR%" -G Ninja -DCMAKE_BUILD_TYPE=%CONFIG% %CMAKE_EXTRA_ARGS% || exit /b 1
)
rem When CI explicitly requests the fast-link profile, fail before compilation if CMake did not apply it.
echo(%CMAKE_EXTRA_ARGS% | findstr /I /C:"-DST_ENABLE_LTO=OFF" >nul
if not errorlevel 1 (
    findstr /B /C:"ST_ENABLE_LTO:BOOL=OFF" "%BUILDDIR%\CMakeCache.txt" >nul
    if errorlevel 1 (
        echo Error: ST_ENABLE_LTO=OFF was requested but is not present in "%BUILDDIR%\CMakeCache.txt".
        exit /b 1
    )
)

rem If requested, validate the selected LLD executable before compiling the full application.
echo(%CMAKE_EXTRA_ARGS% | findstr /I /C:"-DST_USE_LLD=ON" >nul
if not errorlevel 1 (
if not errorlevel 1 (
    findstr /B /C:"ST_USE_LLD:BOOL=ON" "%BUILDDIR%\CMakeCache.txt" >nul
    if errorlevel 1 (
        echo Error: ST_USE_LLD=ON was requested but CMake did not enable it.
        exit /b 1
    )
    findstr /B /C:"CMAKE_LINKER_TYPE:STRING=LLD" "%BUILDDIR%\CMakeCache.txt" >nul
    if errorlevel 1 (
        echo Error: CMake did not select the LLD linker.
        exit /b 1
    )
    cmake --build "%BUILDDIR%" --target st_lld_link_smoke --verbose || exit /b 1
)
)

if "%TARGET%"=="" (
    cmake --build "%BUILDDIR%" || exit /b 1
) else (
    cmake --build "%BUILDDIR%" --target %TARGET% || exit /b 1
)
endlocal
