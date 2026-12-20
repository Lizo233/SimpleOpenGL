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

rem Runtime artifacts live under .local\ (see src\paths.h for the layout).
if not exist .local\build mkdir .local\build

set "INC=/I src /I src\third_party /I src\third_party\glad /I src\third_party\GLFW /I src\third_party\glm /I src\third_party\sqlite /I src\third_party\miniaudio"
set "LIBS=/link /LIBPATH:libs glfw3dll.lib opengl32.lib user32.lib gdi32.lib shell32.lib ws2_32.lib winmm.lib ole32.lib"

rem ---- Strip build-machine absolute paths from the binaries ----
rem
rem The logging macros use __FILE__, and MSVC expands it to the ABSOLUTE
rem path of the header as resolved on disk. That baked strings like
rem C:\Users\<name>\...\src\renderer.h into simplegl.exe: it leaked the
rem builder's username and directory layout into the shipped binary, and
rem made the build non-reproducible across machines.
rem
rem /d1trimfile:<prefix> makes the compiler remove that prefix from
rem __FILE__, leaving a relative path. It is an undocumented MSVC switch
rem (/d prefix means "do not advertise"), but cl accepts it and it does
rem not change any other behaviour.
rem
rem Two traps, both found by measurement:
rem
rem   1. The path contains spaces, so the whole switch must be quoted.
rem      Unquoted, it is split into two arguments and the compile fails
rem      with "unrecognized source file type".
rem
rem   2. The trailing separator must be written as TWO backslashes. With
rem      one backslash the trailing \" escapes the closing quote (the
rem      C runtime quoting rules), the argument is swallowed, and cl
rem      reports "missing source file name". With none at all the result
rem      keeps a leading backslash: __FILE__ becomes "\src\renderer.h".
rem      With \\ the result is exactly "src\renderer.h".
rem
rem %CD% is guaranteed to be the repo root by the cd /d above.
set "TRIM="/d1trimfile:%CD%\\""

rem ---- SQLite amalgamation (compiled and cached separately) ----
rem sqlite3.c is 9.5MB and takes ~10s to compile. It almost never changes,
rem so only rebuild when the obj is missing or the source is newer.
rem /W0 because this is third-party code we do not intend to modify.
set "SQLITE_SRC=src\third_party\sqlite\sqlite3.c"
set "SQLITE_OBJ=.local\build\sqlite3.obj"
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

rem ---- audio device layer (miniaudio, compiled once and cached) ----
rem miniaudio.h is a 4.16MB single-header with MA_IMPLEMENTATION, taking
rem ~15s to compile. Like sqlite it almost never changes, so cache the obj.
rem /W0 for the same reason as above.
set "AUDIO_SRC=src\audio_device.cpp"
set "AUDIO_OBJ=.local\build\audio_device.obj"
set "NEED_AUDIO=0"
if not exist "%AUDIO_OBJ%" set "NEED_AUDIO=1"
if exist "%AUDIO_OBJ%" (
  for %%A in ("%AUDIO_SRC%") do (
    for %%B in ("%AUDIO_OBJ%") do (
      if %%~tA GTR %%~tB set "NEED_AUDIO=1"
    )
  )
  for %%A in ("src\audio.h") do (
    for %%B in ("%AUDIO_OBJ%") do (
      if %%~tA GTR %%~tB set "NEED_AUDIO=1"
    )
  )
)
if "%NEED_AUDIO%"=="1" (
  echo === building audio_device.obj ===
  cl /nologo /c /std:c++20 /EHsc /utf-8 /MD /O2 /W0 %INC% ^
     "%AUDIO_SRC%" /Fo:"%AUDIO_OBJ%"
  if errorlevel 1 (echo AUDIO_BUILD_FAILED & exit /b 1)
) else (
  echo === audio_device.obj up to date ===
)

echo === building simplegl.exe ===
cl /nologo /std:c++20 /EHsc /utf-8 /MD /O2 /W3 %INC% %TRIM% ^
   src\main.cpp src\third_party\glad\glad.c "%SQLITE_OBJ%" "%AUDIO_OBJ%" ^
   /Fe:simplegl.exe /Fo:.local\build\ %LIBS%
if errorlevel 1 (echo GAME_BUILD_FAILED & exit /b 1)

echo === building gctl.exe ===
cl /nologo /std:c++20 /EHsc /utf-8 /MD /O2 /W3 %INC% %TRIM% ^
   src\gctl_cli.cpp ^
   /Fe:gctl.exe /Fo:.local\build\ %LIBS%
if errorlevel 1 (echo CLI_BUILD_FAILED & exit /b 1)

rem Copy the DLL next to the exe, otherwise it fails with 0xC0000135
rem (STATUS_DLL_NOT_FOUND) before main() runs.
copy /Y libs\glfw3.dll . >nul

echo BUILD_OK
