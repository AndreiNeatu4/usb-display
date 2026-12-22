@echo off
call "%~dp0..\env.bat" || exit /b 1
cd /d "%~dp0"
if not exist out mkdir out
cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /DUNICODE /D_UNICODE /Foout\ /Feout\USBDisplayHelper.exe helper.cpp setupapi.lib advapi32.lib user32.lib /link /SUBSYSTEM:WINDOWS
cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /DDEV /DUNICODE /D_UNICODE /Foout\dev_ /Feout\USBDisplayHelper-dev.exe helper.cpp setupapi.lib advapi32.lib user32.lib /link /SUBSYSTEM:WINDOWS
