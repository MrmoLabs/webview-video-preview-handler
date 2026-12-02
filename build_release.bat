@echo off
setlocal

REM === WebView2 Video Preview Handler Release Build Script ===

REM Find an installed Visual Studio with the C++ x64 build tools
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VCVARS="
for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (
    echo ERROR: Visual Studio C++ x64 build tools not found.
    exit /b 1
)
call "%VCVARS%" >nul 2>&1
if errorlevel 1 (
    echo ERROR: Failed to initialize VS build environment.
    exit /b 1
)

REM Locate WebView2 SDK
set WEBVIEW2_SDK=packages\Microsoft.Web.WebView2.1.0.3856.49\build\native
if not exist "%WEBVIEW2_SDK%\include\WebView2.h" (
    echo ERROR: WebView2 SDK not found. Run: nuget install Microsoft.Web.WebView2 -Version 1.0.3856.49 -OutputDirectory packages
    exit /b 1
)

REM Use a separate output directory when Explorer still has a previous build loaded
set "OUTPUT=%~1"
if not defined OUTPUT set "OUTPUT=bin"
if not exist "%OUTPUT%" mkdir "%OUTPUT%"

REM Compile and link
echo Compiling WebViewVideoPreview.dll ...
cl /nologo /EHsc /std:c++17 /utf-8 /DNDEBUG /O2 /W3 /MT /GL ^
   /I"%WEBVIEW2_SDK%\include" ^
   src\Av1PreviewCompatibility.cpp src\NativePreviewPlayer.cpp src\dllmain.cpp src\VideoSubtitles.cpp src\WebViewVideoPreviewHandler.cpp ^
   /link /DEF:src\WebViewVideoPreview.def /LTCG /OPT:REF /OPT:ICF /RELEASE ^
   shlwapi.lib ole32.lib user32.lib uuid.lib shell32.lib oleaut32.lib advapi32.lib gdi32.lib runtimeobject.lib mfplat.lib mfuuid.lib ^
   "%WEBVIEW2_SDK%\x64\WebView2Loader.dll.lib" ^
   /OUT:"%OUTPUT%\WebViewVideoPreview.dll" /DLL

if errorlevel 1 (
    echo ERROR: Build failed.
    exit /b 1
)

REM Build the current-session keyboard relay
echo Compiling PreviewKeyboardRelay.exe ...
cl /nologo /EHsc /std:c++17 /utf-8 /DNDEBUG /O2 /W3 /MT /GL ^
   src\PreviewKeyboardRelay.cpp ^
   /link /LTCG /OPT:REF /OPT:ICF /RELEASE /SUBSYSTEM:WINDOWS user32.lib ^
   /OUT:"%OUTPUT%\PreviewKeyboardRelay.exe"
if errorlevel 1 exit /b 1

REM Copy WebView2Loader.dll to output
copy /Y "%WEBVIEW2_SDK%\x64\WebView2Loader.dll" "%OUTPUT%\WebView2Loader.dll" >nul
if errorlevel 1 exit /b 1

REM Clean up object files
del /q *.obj 2>nul

echo.
echo Build succeeded: %OUTPUT%\WebViewVideoPreview.dll
if /i "%OUTPUT%"=="bin" (
    echo To register for the current user, run Register-VideoPreview.ps1 in PowerShell.
)

endlocal
