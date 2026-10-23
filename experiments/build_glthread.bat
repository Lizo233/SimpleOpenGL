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
cl /nologo /std:c++20 /EHsc /utf-8 /MD /O2 /I ..\src\third_party /I ..\src\third_party\glad /I ..\src\third_party\GLFW probe_glthread.cpp ..\src\third_party\glad\glad.c /Fe:probe_glthread.exe /Fo:build\ /link /LIBPATH:..\libs glfw3dll.lib opengl32.lib user32.lib gdi32.lib shell32.lib
echo PROBE_BUILD=%errorlevel%
