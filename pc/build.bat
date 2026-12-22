@echo off
call "%~dp0..\env.bat" || exit /b 1
cd /d "%~dp0"
if not exist out mkdir out
rem devconsole.exe and USBDisplay-dev.exe are development builds; USBDisplay.tray.exe is the one setup installs.
cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /DDEV /Foout\dev_ /Feout\devconsole.exe main.cpp d3d11.lib dxgi.lib mfplat.lib mf.lib mfuuid.lib ws2_32.lib ole32.lib oleaut32.lib user32.lib gdi32.lib winmm.lib strmiids.lib setupapi.lib advapi32.lib winusb.lib shell32.lib
cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /DTRAY /DDEV /Foout\devtray_ /Feout\USBDisplay-dev.exe main.cpp d3d11.lib dxgi.lib mfplat.lib mf.lib mfuuid.lib ws2_32.lib ole32.lib oleaut32.lib user32.lib gdi32.lib winmm.lib strmiids.lib setupapi.lib advapi32.lib winusb.lib shell32.lib /link /SUBSYSTEM:WINDOWS
cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /DTRAY /Foout\tray_ /Feout\USBDisplay.tray.exe main.cpp d3d11.lib dxgi.lib mfplat.lib mf.lib mfuuid.lib ws2_32.lib ole32.lib oleaut32.lib user32.lib gdi32.lib winmm.lib strmiids.lib setupapi.lib advapi32.lib winusb.lib shell32.lib /link /SUBSYSTEM:WINDOWS
