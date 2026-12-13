@echo off
rem ============================================================================
rem export.bat - Export the game WITHOUT the editor (the same steps as its Export panel).
rem
rem   export.bat [out_dir] [installer] [RelWithDebInfo]
rem
rem   out_dir         where the game is installed (default: export)
rem   installer       also make the NSIS setup .exe (needs NSIS) in <out_dir>-installer
rem   RelWithDebInfo  optimized with .pdb symbols (default: Release)
rem
rem Run it from "x64 Native Tools Command Prompt for VS 2022" (the libraries are downloaded and built by the engine's CMake).
rem It builds in build-export (RELEASE=ON), separate from the dev build, then installs with the
rem project's own rules: the exe, its DLL, HarukaEngine.dll and its library DLLs (SDL3, OpenAL), the MSVC runtime,
rem assets (with the shaders) and scenes.
rem ============================================================================
setlocal
cd /d "%~dp0"
set "OUT=%~1"
if "%OUT%"=="" set "OUT=export"
set "CFG=Release"
set "PACK=0"
for %%A in (%*) do (
    if /i "%%~A"=="installer" set "PACK=1"
    if /i "%%~A"=="RelWithDebInfo" set "CFG=RelWithDebInfo"
)
if /i "%OUT%"=="installer" set "OUT=export"
if /i "%OUT%"=="RelWithDebInfo" set "OUT=export"

cmake -S . -B build-export -DRELEASE=ON -DCMAKE_BUILD_TYPE=%CFG% || goto :fail
cmake --build build-export --config %CFG% --parallel || goto :fail
cmake --install build-export --config %CFG% --prefix "%OUT%" || goto :fail
if "%PACK%"=="1" (
    cpack --config build-export\CPackConfig.cmake -C %CFG% -B "%OUT%-installer" || goto :fail
)
echo.
echo OK: game exported to %OUT%
if "%PACK%"=="1" echo     installer in %OUT%-installer
exit /b 0

:fail
echo.
echo Export FAILED (see the output above).
exit /b 1
