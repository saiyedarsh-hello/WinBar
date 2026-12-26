@echo off
setlocal enabledelayedexpansion

set "ROOT=%~dp0"
set "OUT=%ROOT%build"
if not exist "%OUT%" mkdir "%OUT%"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo [ERROR] vswhere.exe not found. Please install Visual Studio 2022 Build Tools with C++.
    exit /b 1
)

for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    set "VSINSTALL=%%i"
)

if "%VSINSTALL%"=="" (
    echo [ERROR] Visual Studio C++ tools not found.
    exit /b 1
)

call "%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
    echo [ERROR] Failed to initialize MSVC x64 environment.
    exit /b 1
)

echo [1/4] Compiling app resources (icon)...
rc /nologo /I"%ROOT%resources" /fo"%OUT%\app.res" "%ROOT%resources\app.rc"
if errorlevel 1 (
    echo [ERROR] Resource compilation failed.
    exit /b 1
)

echo [2/4] Building winBar (Release x64)...
cl /nologo /std:c++20 /O2 /GL /Gy /Gw /MT /W4 /permissive- /utf-8 /EHsc /bigobj ^
    /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX ^
    /I"%ROOT%src" /I"%ROOT%resources" ^
    /Fo"%OUT%\\" ^
    /Fe"%OUT%\winBar.exe" ^
    "%ROOT%src\main.cpp" ^
    "%ROOT%src\core\graphics.cpp" ^
    "%ROOT%src\core\config.cpp" ^
    "%ROOT%src\core\audio_mixer.cpp" ^
    "%ROOT%src\core\weather_service.cpp" ^
    "%ROOT%src\core\popup_menu.cpp" ^
    "%ROOT%src\core\widget_host.cpp" ^
    "%ROOT%src\core\top_bar.cpp" ^
    "%ROOT%src\core\tray.cpp" ^
    "%ROOT%src\core\app.cpp" ^
    "%ROOT%src\widgets\registry.cpp" ^
    "%ROOT%src\widgets\clock_widget.cpp" ^
    "%ROOT%src\widgets\sysstats_widget.cpp" ^
    "%ROOT%src\widgets\media_widget.cpp" ^
    "%ROOT%src\widgets\calendar_widget.cpp" ^
    "%OUT%\app.res" ^
    /link /LTCG /OPT:REF /OPT:ICF /SUBSYSTEM:WINDOWS ^
    d2d1.lib dwrite.lib user32.lib gdi32.lib shell32.lib ole32.lib advapi32.lib iphlpapi.lib dwmapi.lib windowscodecs.lib windowsapp.lib winmm.lib winhttp.lib

if errorlevel 1 (
    echo [ERROR] winBar build failed.
    exit /b 1
)

echo [3/4] Packing winBar.exe into installer resources...
rc /nologo /I"%ROOT%installer" /fo"%OUT%\setup.res" "%ROOT%installer\setup.rc"
if errorlevel 1 (
    echo [ERROR] Setup resource compilation failed.
    exit /b 1
)

echo [4/4] Building standalone winBar-Setup.exe...
cl /nologo /std:c++20 /O2 /GL /Gy /Gw /MT /W4 /permissive- /utf-8 /EHsc ^
    /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX ^
    /I"%ROOT%installer" ^
    /Fo"%OUT%\\" ^
    /Fe"%OUT%\winBar-Setup.exe" ^
    "%ROOT%installer\setup.cpp" ^
    "%OUT%\setup.res" ^
    /link /LTCG /OPT:REF /OPT:ICF /SUBSYSTEM:WINDOWS ^
    d2d1.lib dwrite.lib user32.lib gdi32.lib shell32.lib ole32.lib advapi32.lib dwmapi.lib

if errorlevel 1 (
    echo [ERROR] winBar-Setup build failed.
    exit /b 1
)

echo.
echo Build succeeded:
for %%F in ("%OUT%\winBar.exe")       do echo   winBar.exe       : %%~zF bytes
for %%F in ("%OUT%\winBar-Setup.exe") do echo   winBar-Setup.exe : %%~zF bytes
