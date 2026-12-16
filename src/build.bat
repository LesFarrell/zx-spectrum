@echo off
setlocal

pushd "%~dp0.."
if errorlevel 1 exit /b 1

where premake5 >nul 2>nul
if errorlevel 1 goto :direct_build

premake5 vs2022
if errorlevel 1 goto :direct_build

set "MSBUILD_EXE="
set "VSWHERE_EXE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE_EXE%" for /f "usebackq delims=" %%I in (`"%VSWHERE_EXE%" -latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe`) do if not defined MSBUILD_EXE set "MSBUILD_EXE=%%I"
if not defined MSBUILD_EXE for /f "delims=" %%I in ('where msbuild 2^>nul') do if not defined MSBUILD_EXE set "MSBUILD_EXE=%%I"
if not defined MSBUILD_EXE goto :direct_build

"%MSBUILD_EXE%" "build\msvc\zx-spectrum.sln" /nologo /m /p:Configuration=Release /p:Platform=x64 /verbosity:minimal
if errorlevel 1 goto :direct_build
if exist "redist\zx-spectrum.pdb" del /q "redist\zx-spectrum.pdb"

:success
REM The Premake post-build copy only runs when MSBuild relinks, so an
REM incremental no-op build after redist\roms was cleaned would leave
REM the exe (and tests expecting ROMs beside it) without its ROM set.
if not exist "redist\roms" mkdir "redist\roms"
xcopy /q /e /y /i "src\roms" "redist\roms" >nul
if errorlevel 1 goto :failed
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "src\build-help.ps1"
if errorlevel 1 goto :failed
if not exist "redist\sdcard\" mkdir "redist\sdcard"
if not exist "redist\sdcard\" goto :failed
popd
exit /b 0

:direct_build
echo Building directly with the installed MSVC toolchain.
set "VCVARS="
set "VSWHERE_EXE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE_EXE%" for /f "usebackq delims=" %%I in (`"%VSWHERE_EXE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find VC\Auxiliary\Build\vcvars64.bat`) do if not defined VCVARS set "VCVARS=%%I"
if defined VCVARS call "%VCVARS%"
where cl >nul 2>nul
if errorlevel 1 goto :missing_compiler
if not exist "build\direct" mkdir "build\direct"
if not exist "redist\roms" mkdir "redist\roms"

rc /nologo /fo "build\direct\resources.res" "src\resources.rc"
if errorlevel 1 goto :failed
cl /nologo /std:c11 /O2 /MT /W4 /wd4324 /wd4702 /DNDEBUG /D_CRT_SECURE_NO_WARNINGS ^
    /I src /I third_party\chips /I third_party\scintilla\include /I third_party\fatfs /Fo:build\direct\ ^
    /Fe:redist\zx-spectrum.exe src\main.c src\spectrum.c src\file_util.c ^
    src\next_machine.c src\next_dma.c src\next_copper.c src\next_sprite.c ^
    src\next_sd.c src\next_sd_folder.c src\next_rtc.c src\next_wifi.c src\szx_inflate.c src\zip.c ^
    third_party\fatfs\ff.c third_party\fatfs\ffunicode.c ^
    src\disk.c src\wd1772.c src\microdrive.c src\tape.c build\direct\resources.res ^
    /link /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /STACK:16777216 ^
    gdi32.lib comdlg32.lib comctl32.lib shell32.lib user32.lib winmm.lib ^
    ws2_32.lib iphlpapi.lib secur32.lib
if errorlevel 1 goto :failed
copy /b /y "third_party\scintilla\bin\Scintilla.dll" "redist\Scintilla.dll" >nul
if errorlevel 1 goto :failed
xcopy /q /e /y /i "src\roms" "redist\roms" >nul
if errorlevel 1 goto :failed
goto :success

:missing_compiler
echo MSVC was not found. Install Visual Studio with Desktop development with C++.
goto :failed

:failed
popd
exit /b 1
