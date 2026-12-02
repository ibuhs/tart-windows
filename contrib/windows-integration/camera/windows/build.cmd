@echo off
setlocal
if /I not "%VSCMD_ARG_TGT_ARCH%"=="arm64" (
    echo Open a Visual Studio Developer Command Prompt targeting ARM64.
    exit /b 1
)
set "source=%~dp0"
set "output=%~dp0..\build\windows"
if not exist "%output%" mkdir "%output%"
pushd "%output%" || exit /b 1

cl /nologo /std:c++20 /EHsc /MT /LD /W4 /WX /O2 /Fe:TartCameraSource.dll ^
    "%source%MediaSource.cpp" "%source%FrameReader.cpp" /link /DEF:"%source%exports.def" ^
    mfplat.lib mf.lib mfuuid.lib ole32.lib ws2_32.lib uuid.lib ksuser.lib
if errorlevel 1 goto failure

cl /nologo /std:c++20 /EHsc /MT /W4 /WX /O2 /Fe:TartCameraCtl.exe ^
    "%source%TartCameraCtl.cpp" /link ^
    mfplat.lib mf.lib mfreadwrite.lib mfuuid.lib mfsensorgroup.lib ole32.lib uuid.lib
if errorlevel 1 goto failure

powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File "%source%build-relay.ps1" -Output "%output%\TartCameraRelay.exe"
if errorlevel 1 goto failure
echo Windows camera build finished at "%output%".
popd
exit /b 0

:failure
popd
exit /b 1
