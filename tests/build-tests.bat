@echo off
setlocal
pushd "%~dp0.."
if errorlevel 1 exit /b 1
set "VSWHERE_EXE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VCVARS="
if exist "%VSWHERE_EXE%" for /f "usebackq delims=" %%I in (`"%VSWHERE_EXE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find VC\Auxiliary\Build\vcvars64.bat`) do if not defined VCVARS set "VCVARS=%%I"
if not defined VCVARS (
    echo Visual C++ build tools not found.
    popd
    exit /b 1
)
call "%VCVARS%"
if errorlevel 1 goto :build_failed
if not exist build\tests mkdir build\tests
cl /nologo /std:c11 /W4 /wd4324 /wd4702 /D_CRT_SECURE_NO_WARNINGS /I src /I third_party /I third_party\chips /Fo:build\tests\ /Fe:build\tests\core-tests.exe tests\test_core.c src\disk.c src\file_util.c src\microdrive.c src\szx_inflate.c src\tape.c src\wd1772.c src\zip.c user32.lib
if errorlevel 1 goto :build_failed
build\tests\core-tests.exe
set "RESULT=%ERRORLEVEL%"
del /q build\tests\core-tests.exe build\tests\test_core.obj build\tests\disk.obj build\tests\file_util.obj build\tests\microdrive.obj build\tests\szx_inflate.obj build\tests\tape.obj build\tests\wd1772.obj build\tests\zip.obj 2>nul
if not "%RESULT%"=="0" goto :finished
cl /nologo /std:c11 /W4 /wd4324 /wd4702 /D_CRT_SECURE_NO_WARNINGS /DNEXT_WIFI_DNS_TEST /I src /I third_party /I third_party\chips /Fo:build\tests\ /Fe:build\tests\next-wifi-tests.exe tests\test_next_wifi.c src\next_wifi.c ws2_32.lib iphlpapi.lib user32.lib secur32.lib
if errorlevel 1 goto :build_failed
build\tests\next-wifi-tests.exe
set "RESULT=%ERRORLEVEL%"
del /q build\tests\next-wifi-tests.exe build\tests\test_next_wifi.obj build\tests\next_wifi.obj 2>nul
if not "%RESULT%"=="0" goto :finished
cl /nologo /std:c11 /W4 /wd4324 /wd4702 /D_CRT_SECURE_NO_WARNINGS /DNEXT_WIFI_TLS_TEST /I src /Fo:build\tests\ /Fe:build\tests\next-tls-tests.exe tests\next_tls_test.c src\next_wifi.c ws2_32.lib iphlpapi.lib user32.lib secur32.lib crypt32.lib
if errorlevel 1 goto :build_failed
powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File tests\next_tls_test.ps1 -TestExe build\tests\next-tls-tests.exe
set "RESULT=%ERRORLEVEL%"
del /q build\tests\next-tls-tests.exe build\tests\next_tls_test.obj build\tests\next_wifi.obj 2>nul
if not "%RESULT%"=="0" goto :finished
cl /nologo /std:c11 /W4 /wd4324 /wd4702 /D_CRT_SECURE_NO_WARNINGS /I src /Fo:build\tests\ /Fe:build\tests\next-uart-tests.exe tests\test_next_uart.c src\next_wifi.c ws2_32.lib iphlpapi.lib user32.lib secur32.lib
if errorlevel 1 goto :build_failed
build\tests\next-uart-tests.exe
set "RESULT=%ERRORLEVEL%"
del /q build\tests\next-uart-tests.exe build\tests\test_next_uart.obj build\tests\next_wifi.obj 2>nul
if not "%RESULT%"=="0" goto :finished
cl /nologo /std:c11 /W4 /wd4324 /wd4702 /I src /I third_party /I third_party\chips /Fo:build\tests\ /Fe:build\tests\timing-tests.exe tests\test_timing.c
if errorlevel 1 goto :build_failed
build\tests\timing-tests.exe
set "RESULT=%ERRORLEVEL%"
del /q build\tests\timing-tests.exe build\tests\test_timing.obj 2>nul
if not "%RESULT%"=="0" goto :finished
cl /nologo /std:c11 /W4 /wd4324 /wd4702 /I src /I third_party /I third_party\chips /Fo:build\tests\ /Fe:build\tests\z80-timing-tests.exe tests\test_z80_timing.c
if errorlevel 1 goto :build_failed
build\tests\z80-timing-tests.exe
set "RESULT=%ERRORLEVEL%"
del /q build\tests\z80-timing-tests.exe build\tests\test_z80_timing.obj 2>nul
if not "%RESULT%"=="0" goto :finished
cl /nologo /std:c11 /W4 /wd4324 /wd4702 /D_CRT_SECURE_NO_WARNINGS /I src /I third_party\chips /Fo:build\tests\ /Fe:build\tests\av-tests.exe tests\av_test.c src\spectrum.c src\file_util.c src\wd1772.c src\szx_inflate.c src\tape.c src\next_machine.c src\next_dma.c src\next_copper.c src\next_sprite.c src\next_sd.c src\next_rtc.c src\next_wifi.c ws2_32.lib iphlpapi.lib user32.lib secur32.lib
if errorlevel 1 goto :build_failed
build\tests\av-tests.exe
set "RESULT=%ERRORLEVEL%"
if not "%RESULT%"=="0" goto :finished
cl /nologo /std:c11 /W4 /wd4324 /wd4702 /D_CRT_SECURE_NO_WARNINGS /I src /I third_party /I third_party\chips /Fo:build\tests\ /Fe:build\tests\zx-header-tests.exe tests\test_zx_header.c user32.lib
if errorlevel 1 goto :build_failed
build\tests\zx-header-tests.exe
set "RESULT=%ERRORLEVEL%"
del /q build\tests\zx-header-tests.exe build\tests\test_zx_header.obj 2>nul
if not "%RESULT%"=="0" goto :finished
cl /nologo /std:c11 /W4 /D_CRT_SECURE_NO_WARNINGS /I src /I third_party\fatfs /Fo:build\tests\ /Fe:build\tests\next-sd-folder-tests.exe tests\next_sd_folder_test.c src\next_sd_folder.c third_party\fatfs\ff.c third_party\fatfs\ffunicode.c
if errorlevel 1 goto :build_failed
build\tests\next-sd-folder-tests.exe
set "RESULT=%ERRORLEVEL%"
del /q build\tests\next-sd-folder-tests.exe build\tests\next_sd_folder_test.obj build\tests\next_sd_folder.obj build\tests\ff.obj build\tests\ffunicode.obj 2>nul
if not "%RESULT%"=="0" goto :finished
cl /nologo /std:c11 /W4 /wd4324 /wd4702 /D_CRT_SECURE_NO_WARNINGS /I src /I third_party /I third_party\chips /I third_party\scintilla\include /I third_party\fatfs /Fo:build\tests\ /Fe:build\tests\assembler-debugger-tests.exe tests\test_assembler_debugger.c src\spectrum.c src\file_util.c src\next_machine.c src\next_dma.c src\next_copper.c src\next_sprite.c src\next_sd.c src\next_sd_folder.c src\next_rtc.c src\next_wifi.c src\szx_inflate.c src\zip.c third_party\fatfs\ff.c third_party\fatfs\ffunicode.c src\disk.c src\wd1772.c src\microdrive.c src\tape.c gdi32.lib comdlg32.lib comctl32.lib shell32.lib user32.lib winmm.lib ws2_32.lib iphlpapi.lib secur32.lib crypt32.lib
if errorlevel 1 goto :build_failed
build\tests\assembler-debugger-tests.exe
set "RESULT=%ERRORLEVEL%"
del /q build\tests\assembler-debugger-tests.exe build\tests\test_assembler_debugger.obj build\tests\spectrum.obj build\tests\file_util.obj build\tests\next_machine.obj build\tests\next_dma.obj build\tests\next_copper.obj build\tests\next_sprite.obj build\tests\next_sd.obj build\tests\next_sd_folder.obj build\tests\next_rtc.obj build\tests\next_wifi.obj build\tests\szx_inflate.obj build\tests\zip.obj build\tests\ff.obj build\tests\ffunicode.obj build\tests\disk.obj build\tests\wd1772.obj build\tests\microdrive.obj build\tests\tape.obj 2>nul
if not "%RESULT%"=="0" goto :finished
if not defined ZX_ASAN goto :finished
if not exist build\tests\asan mkdir build\tests\asan
cl /nologo /std:c11 /W4 /wd4324 /wd4702 /D_CRT_SECURE_NO_WARNINGS /fsanitize=address /Od /Zi /I src /I third_party /I third_party\chips /Fo:build\tests\asan\ /Fe:build\tests\asan\core-tests.exe tests\test_core.c src\disk.c src\file_util.c src\microdrive.c src\szx_inflate.c src\tape.c src\wd1772.c src\zip.c user32.lib
if errorlevel 1 goto :build_failed
build\tests\asan\core-tests.exe
set "RESULT=%ERRORLEVEL%"
del /q build\tests\asan\*.exe build\tests\asan\*.obj build\tests\asan\*.pdb 2>nul
if not "%RESULT%"=="0" goto :finished
cl /nologo /std:c11 /W4 /wd4324 /wd4702 /D_CRT_SECURE_NO_WARNINGS /fsanitize=address /Od /Zi /I src /I third_party\chips /Fo:build\tests\asan\ /Fe:build\tests\asan\av-tests.exe tests\av_test.c src\spectrum.c src\file_util.c src\wd1772.c src\szx_inflate.c src\tape.c src\next_machine.c src\next_dma.c src\next_copper.c src\next_sprite.c src\next_sd.c src\next_rtc.c src\next_wifi.c ws2_32.lib iphlpapi.lib user32.lib secur32.lib
if errorlevel 1 goto :build_failed
build\tests\asan\av-tests.exe
set "RESULT=%ERRORLEVEL%"
del /q build\tests\asan\*.exe build\tests\asan\*.obj build\tests\asan\*.pdb 2>nul
goto :finished

:build_failed
set "RESULT=1"
:finished
popd
exit /b %RESULT%
