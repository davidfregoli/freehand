@echo off
setlocal
cd /d "%~dp0"
if not exist build mkdir build
if not defined VULKAN_HEADERS set "VULKAN_HEADERS=%VULKAN_SDK%\Include"
if not exist "%VULKAN_HEADERS%\vulkan\vulkan.h" (
    echo Set VULKAN_HEADERS to the Vulkan-Headers include directory.
    exit /b 1
)
python tools\bake_shaders.py || exit /b 1
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
if defined VSCMD_VER goto ready
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT exit /b 1
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
:ready
pushd build
lib /nologo /machine:x64 /def:..\tools\vulkan.def /out:vulkan-1.lib || exit /b 1
cl /nologo /O2 /MT /std:c11 /c ..\src\dr_cells.c ..\tests\cells.c || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /I"%VULKAN_HEADERS%" /c ..\src\dr_dx12.cpp ..\src\dr_vulkan.cpp || exit /b 1
lib /nologo /out:freehand.lib dr_cells.obj dr_dx12.obj dr_vulkan.obj || exit /b 1
link /nologo /out:cells.exe cells.obj freehand.lib || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 ..\tests\render.cpp freehand.lib d3d12.lib dxgi.lib dxguid.lib user32.lib vulkan-1.lib delayimp.lib /link /DELAYLOAD:vulkan-1.dll || exit /b 1
.\cells.exe || exit /b 1
if /i "%~1"=="test" .\render.exe || exit /b 1
popd
