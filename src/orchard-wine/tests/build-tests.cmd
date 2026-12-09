@echo off
rem Builds the Direct3D probes (Windows programs, run under Orchard's Wine in macOS) into out\.
setlocal
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -property installationPath`) do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 1
cd /d "%~dp0"
if not exist out mkdir out
for %%s in (vs vs_full) do fxc /nologo /T vs_4_0 /E %%s /Vn g_%%s /Fh out\d3d11_probe_%%s.h d3d11_probe.hlsl >nul || exit /b 1
for %%s in (ps ps_heavy) do fxc /nologo /T ps_4_0 /E %%s /Vn g_%%s /Fh out\d3d11_probe_%%s.h d3d11_probe.hlsl >nul || exit /b 1
cl /nologo /O2 /EHsc /MT /Iout d3d11_probe.cpp /Fo:out\ /Fe:out\d3d11_probe.exe >nul || exit /b 1
cl /nologo /O2 /EHsc /MT d3d9_probe.cpp /Fo:out\ /Fe:out\d3d9_probe.exe >nul || exit /b 1
echo built
