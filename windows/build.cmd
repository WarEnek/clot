@echo off
setlocal
cd /d "%~dp0.."
if not defined VCToolsInstallDir (
    for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
)
if not defined VCToolsInstallDir (
    if not defined VSROOT (
        echo Install Visual Studio 2022 with Desktop development with C++ and a Windows SDK.
        exit /b 1
    )
    call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" || exit /b 1
)
if /i not "%VSCMD_ARG_TGT_ARCH%" == "x64" (
    echo Please use a standard terminal or an x64 Native Tools command prompt.
    exit /b 1
)
if not exist .build\win mkdir .build\win
if not exist dist mkdir dist
powershell.exe -NoProfile -NonInteractive -File windows\version.ps1 || exit /b 1
for %%s in (reduce4 gaussian composite nv12) do (
    fxc /nologo /O3 /T cs_5_0 /E %%s /Vn shader_%%s /Fh .build\win\%%s.h windows\composite.hlsl || exit /b 1
)
rc /nologo /i .build\win /fo .build\win\clot.res windows\clot.rc || exit /b 1
cl /nologo /std:c++17 /utf-8 /O2 /EHsc /MT /permissive- /W3 /MP /DNOMINMAX /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /I.build\win /Fo.build\win\ /Fe:dist\clot.exe windows\*.cpp .build\win\clot.res /link /incremental:no /opt:ref /opt:icf windowsapp.lib user32.lib gdi32.lib ole32.lib dwmapi.lib d3d11.lib mfreadwrite.lib mf.lib mfplat.lib mfuuid.lib winmm.lib
exit /b %errorlevel%
