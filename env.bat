@echo off
rem Finds Visual Studio (any edition) and sets up the 64-bit C++ compiler.
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do call "%%i\VC\Auxiliary\Build\vcvars64.bat" >nul
where cl >nul 2>&1 || (echo Visual Studio with the C++ desktop tools was not found & exit /b 1)
