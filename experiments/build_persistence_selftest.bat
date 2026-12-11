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
set "INC=/I ..\src /I ..\src\third_party /I ..\src\third_party\glm /I ..\src\third_party\sqlite"

rem sqlite3.obj ?????????????????? 9.5MB ? sqlite3.c
set "SQLITE_OBJ=..\.local\build\sqlite3.obj"
if not exist "%SQLITE_OBJ%" (
  echo === building sqlite3.obj ===
  cl /nologo /c /utf-8 /MD /O2 /W0 /DNDEBUG /D_CRT_SECURE_NO_WARNINGS ^
     ..\src\third_party\sqlite\sqlite3.c /Fo:"%SQLITE_OBJ%"
  if errorlevel 1 (echo SQLITE_BUILD_FAILED & exit /b 1)
)

echo === building persistence_selftest ===
cl /nologo /std:c++20 /EHsc /utf-8 /MD /O2 %INC% ^
   persistence_selftest.cpp "%SQLITE_OBJ%" ^
   /Fe:persistence_selftest.exe /Fo:..\.local\build\ ^
   /link advapi32.lib
if errorlevel 1 (echo PERSIST_BUILD_FAILED & exit /b 1)
echo PERSIST_BUILD_OK
