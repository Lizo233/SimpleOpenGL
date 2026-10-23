@echo off
setlocal
cd /d "%~dp0"
set "VS=C:\Program Files\Microsoft Visual Studio\2022\Community"
set "MSC=%VS%\VC\Tools\MSVC\14.44.35207"
set "SDK=C:\Program Files (x86)\Windows Kits\10"
set "SDKVER=10.0.26100.0"
set "PATH=%MSC%\bin\Hostx64\x64;%SDK%\bin\%SDKVER%\x64;%PATH%"
set "INCLUDE=%MSC%\include;%SDK%\Include\%SDKVER%\ucrt;%SDK%\Include\%SDKVER%\um;%SDK%\Include\%SDKVER%\shared"
set "LIB=%MSC%\lib\x64;%SDK%\Lib\%SDKVER%\ucrt\x64;%SDK%\Lib\%SDKVER%\um\x64"

if not exist build mkdir build

set "INC=/I src /I src\third_party /I src\third_party\glad /I src\third_party\GLFW /I src\third_party\glm"
set "LIBS=/link /LIBPATH:libs glfw3dll.lib opengl32.lib user32.lib gdi32.lib shell32.lib ws2_32.lib winmm.lib"

echo === building simplegl.exe ===
cl /nologo /std:c++20 /EHsc /utf-8 /MD /O2 /W3 %INC% ^
   src\main.cpp src\third_party\glad\glad.c ^
   /Fe:simplegl.exe /Fo:build\ %LIBS%
if errorlevel 1 (echo GAME_BUILD_FAILED & exit /b 1)

echo === building gctl.exe ===
cl /nologo /std:c++20 /EHsc /utf-8 /MD /O2 /W3 %INC% ^
   src\gctl_cli.cpp ^
   /Fe:gctl.exe /Fo:build\ %LIBS%
if errorlevel 1 (echo CLI_BUILD_FAILED & exit /b 1)

rem ???? DLL ??? exe ??????????? 0xC0000135??? DLL?
copy /Y libs\glfw3.dll . >nul

echo BUILD_OK
