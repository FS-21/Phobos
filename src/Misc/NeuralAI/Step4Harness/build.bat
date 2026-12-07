@echo off
rem Builds the step 4 harness for x86 twice, Release (/O2) and Debug (/Od), into <output folder>\Release and
rem <output folder>\Debug. It does not touch Phobos.sln or Phobos.vcxproj.
rem
rem     build.bat <output folder>

setlocal
if "%~1"=="" (
	echo usage: build.bat ^<output folder^>
	exit /b 2
)

set "OUT=%~f1"
set "SOURCE=%~dp0step4_harness.cpp"
set "PATH=C:\Program Files (x86)\Microsoft Visual Studio\Installer;%PATH%"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat" >nul
if errorlevel 1 exit /b 1

if not exist "%OUT%\Release" mkdir "%OUT%\Release"
if not exist "%OUT%\Debug" mkdir "%OUT%\Debug"

cl.exe /nologo /std:c++20 /EHsc /W4 /WX /permissive- /D_CRT_SECURE_NO_WARNINGS /O2 /DNDEBUG /MT /Fo"%OUT%\Release\step4_harness.obj" /Fe"%OUT%\Release\step4_harness.exe" "%SOURCE%"
if errorlevel 1 exit /b 1

cl.exe /nologo /std:c++20 /EHsc /W4 /WX /permissive- /D_CRT_SECURE_NO_WARNINGS /Od /RTC1 /D_DEBUG /MTd /Fo"%OUT%\Debug\step4_harness.obj" /Fe"%OUT%\Debug\step4_harness.exe" "%SOURCE%"
if errorlevel 1 exit /b 1

echo Built "%OUT%\Release\step4_harness.exe" and "%OUT%\Debug\step4_harness.exe".
