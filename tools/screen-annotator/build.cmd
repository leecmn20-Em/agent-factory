@echo off
setlocal
pushd "%~dp0"
if errorlevel 1 exit /b 1

where cl.exe >nul 2>nul
if errorlevel 1 (
    for /f "usebackq delims=" %%I in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS_PATH=%%I"
    if not defined VS_PATH (
        echo Install Visual Studio Build Tools with the C++ workload and Windows SDK. 1>&2
        exit /b 1
    )
)
if defined VS_PATH call "%VS_PATH%\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
if not exist bin mkdir bin
for %%I in ("..\..\plugins\screen-annotator\bin") do set "plugin_bin=%%~fI"
if not exist "%plugin_bin%" mkdir "%plugin_bin%"

cl.exe /nologo /std:c++20 /permissive- /O2 /W4 /EHsc /MT /utf-8 /DNOMINMAX /DUNICODE /D_UNICODE ^
    /I "%WindowsSdkDir%Include\%WindowsSDKVersion%cppwinrt" ^
    /Fo:bin\ /Fe:bin\screen-annotator.exe src\main.cpp src\desktop.cpp ^
    /link /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup ^
    user32.lib gdi32.lib gdiplus.lib dwmapi.lib d3d11.lib dxgi.lib windowscodecs.lib ole32.lib runtimeobject.lib windowsapp.lib crypt32.lib
if not errorlevel 1 copy /y "bin\screen-annotator.exe" "%plugin_bin%\screen-annotator.exe" >nul
set "build_code=%errorlevel%"
popd
exit /b %build_code%
