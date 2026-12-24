@echo off
rem Builds dw3_dlss.dll into tools\upscaler. NVIDIA's library needs Microsoft's compiler.
rem   build.cmd <folder with the headers and nvsdk_ngx_s.lib of the NVIDIA DLSS SDK 310.6.0>
where cl >nul 2>nul || (echo Run this in an "x64 Native Tools" command prompt of Visual Studio. & exit /b 1)
cd /d "%~dp0"
if not exist "%~dp0..\tools\upscaler" mkdir "%~dp0..\tools\upscaler"
cl /nologo /std:c++20 /O2 /MT /EHsc /DNDEBUG /D_WINDOWS /I "%~1" /LD dlss.cpp /Fe:"%~dp0..\tools\upscaler\dw3_dlss.dll" /Fo:"%TEMP%\dw3_dlss.obj" /link /Brepro /NOIMPLIB "%~1\nvsdk_ngx_s.lib" d3d12.lib dxgi.lib user32.lib advapi32.lib shell32.lib ole32.lib version.lib || exit /b 1
