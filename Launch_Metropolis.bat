@echo off
rem MAGE - Project Metropolis one-click launcher (Windows).
rem Looks for MAGE_Runtime.exe next to this script (packaged build) or in build\bin\Release / Debug (source tree).
rem Extra arguments are passed through, e.g.  Launch_Metropolis.bat --city-mode showcase --city-hour 19
setlocal
set "HERE=%~dp0"
set "EXE="
for %%P in ("%HERE%MAGE_Runtime.exe" "%HERE%bin\MAGE_Runtime.exe" "%HERE%build\bin\Release\MAGE_Runtime.exe" "%HERE%build\bin\Debug\MAGE_Runtime.exe") do (
  if not defined EXE if exist %%P set "EXE=%%~P"
)
if not defined EXE (
  echo MAGE_Runtime.exe was not found. Build it first:
  echo   cmake -S . -B build ^&^& cmake --build build --config Release --target MAGE_Runtime
  pause
  exit /b 1
)
for %%I in ("%EXE%") do set "EXEDIR=%%~dpI"
pushd "%EXEDIR%"
rem Vulkan display path (falls back to OpenGL by itself when no Vulkan device is available); main menu opens first.
"%EXE%" --city --vulkan --raster %*
set "RC=%ERRORLEVEL%"
popd
if not "%RC%"=="0" (
  echo MAGE exited with code %RC%. Retrying on the OpenGL display path...
  pushd "%EXEDIR%"
  "%EXE%" --city --gl --raster %*
  popd
)
endlocal
