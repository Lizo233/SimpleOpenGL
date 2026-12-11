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
echo === building debugcube_winding_selftest ===
cl /nologo /std:c++20 /EHsc /utf-8 /MD /O2 /I ..\src /I ..\src\third_party /I ..\src\third_party\glm debugcube_winding_selftest.cpp /Fe:debugcube_winding_selftest.exe /Fo:..\.local\build\
if errorlevel 1 (echo DCUBE_BUILD_FAILED & exit /b 1)
echo DCUBE_BUILD_OK
