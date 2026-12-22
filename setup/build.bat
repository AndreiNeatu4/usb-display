@echo off
call "%~dp0..\env.bat" || exit /b 1
cd /d "%~dp0"
if not exist ..\dist mkdir ..\dist
if not exist out mkdir out
rc /nologo /fo out\setup.res setup.rc || exit /b 1
cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /utf-8 /DUNICODE /D_UNICODE /Foout\ /Fe..\dist\USBDisplay-PC-Setup-0.6.1.exe setup.cpp out\setup.res setupapi.lib newdev.lib cfgmgr32.lib winusb.lib advapi32.lib user32.lib shell32.lib ole32.lib uuid.lib /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTUAC:"level='requireAdministrator' uiAccess='false'"
