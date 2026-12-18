@echo off
setlocal
rem ---------------------------------------------------------------
rem  Builds the Color Calibration plugin for 64-bit OpenRGB 1.x and
rem  installs it. Uses the same compiler family and Qt version as
rem  the official OpenRGB 1.1 Windows build, which plugins need.
rem ---------------------------------------------------------------
set "QT_VER=6.8.3"
set "ROOT=%~dp0"
set "WORK=%ROOT%build"
set "QTBIN=%WORK%\Qt\%QT_VER%\msvc2022_64\bin"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSPATH="
if exist "%VSWHERE%" for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH goto no_vs

if not exist "%WORK%" mkdir "%WORK%"

if exist "%QTBIN%\qmake.exe" goto have_qt
echo Downloading Qt %QT_VER% (one time, into this folder)...
set "PY=py -3"
where py >nul 2>nul || set "PY=python"
%PY% -m venv "%WORK%\venv" || goto no_python
"%WORK%\venv\Scripts\python.exe" -m pip install --quiet aqtinstall || goto failed
"%WORK%\venv\Scripts\python.exe" -m aqt install-qt windows desktop %QT_VER% win64_msvc2022_64 -O "%WORK%\Qt" || goto failed

:have_qt
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" || goto failed
if not exist "%WORK%\out" mkdir "%WORK%\out"
pushd "%WORK%\out"
"%QTBIN%\qmake.exe" "%ROOT%ColorCalibrationPlugin.pro" CONFIG+=release CONFIG-=debug || goto failed
nmake /nologo || goto failed
popd

set "DLL="
for /r "%WORK%\out" %%f in (ColorCalibrationPlugin.dll) do if exist "%%f" set "DLL=%%f"
if not defined DLL goto failed

set "DEST=%APPDATA%\OpenRGB\plugins"
if not exist "%DEST%" mkdir "%DEST%"
copy /y "%DLL%" "%DEST%\" >nul || goto locked
echo.
echo Installed to %DEST%
echo Start OpenRGB and open the Color Calibration tab.
goto end

:no_vs
echo The Microsoft C++ build tools were not found. Install them with this command,
echo then run this script again:
echo.
echo   winget install Microsoft.VisualStudio.2022.BuildTools --override "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
goto end

:no_python
echo Python 3 is needed to download Qt. Install it with: winget install Python.Python.3.13
goto end

:locked
echo Built, but could not copy the plugin. Close OpenRGB completely (also in the tray)
echo and run this script again, or copy this file yourself:
echo   %DLL%
echo   to %DEST%
goto end

:failed
echo.
echo The build did not finish. The message above says why.

:end
pause
endlocal
