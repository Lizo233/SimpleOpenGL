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

set "INC=/I src /I src\third_party /I src\third_party\glad /I src\third_party\GLFW /I src\third_party\glm /I src\third_party\sqlite"
set "LIBS=/link /LIBPATH:libs glfw3dll.lib opengl32.lib user32.lib gdi32.lib shell32.lib ws2_32.lib winmm.lib"

rem ---- SQLite amalgamation（单独编译并缓存）----
rem sqlite3.c 有 9.5MB，全量编译约 10 秒。它几乎不会变，
rem 所以只在 obj 不存在、或源码比 obj 新时才重编，避免每次构建都多等 10 秒。
rem /W0 是因为第三方代码不打算改，让它过 W3 只会刷一堆无关警告。
set "SQLITE_SRC=src\third_party\sqlite\sqlite3.c"
set "SQLITE_OBJ=build\sqlite3.obj"
set "NEED_SQLITE=0"
if not exist "%SQLITE_OBJ%" set "NEED_SQLITE=1"
if exist "%SQLITE_OBJ%" (
  for %%A in ("%SQLITE_SRC%") do (
    for %%B in ("%SQLITE_OBJ%") do (
      if %%~tA GTR %%~tB set "NEED_SQLITE=1"
    )
  )
)
if "%NEED_SQLITE%"=="1" (
  echo === building sqlite3.obj ===
  cl /nologo /c /utf-8 /MD /O2 /W0 /DNDEBUG /D_CRT_SECURE_NO_WARNINGS ^
     "%SQLITE_SRC%" /Fo:"%SQLITE_OBJ%"
  if errorlevel 1 (echo SQLITE_BUILD_FAILED & exit /b 1)
) else (
  echo === sqlite3.obj up to date ===
)

echo === building simplegl.exe ===
cl /nologo /std:c++20 /EHsc /utf-8 /MD /O2 /W3 %INC% ^
   src\main.cpp src\third_party\glad\glad.c "%SQLITE_OBJ%" ^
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
