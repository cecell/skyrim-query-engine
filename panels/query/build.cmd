@echo off
rem Builds skqe_panel_query.dll (Release, /MD) with MSVC 14.44 and Qt 6.8.3 msvc2022_64,
rem regenerates skqe.query.strings.json from the source, then runs the SDK harness selftest
rem against the tiny schema-17 test databases.   build.cmd [nocheck]
setlocal EnableExtensions
set "HERE=%~dp0"
if "%HERE:~-1%"=="\" set "HERE=%HERE:~0,-1%"
set "BUILD=%HERE%\.build"
set "QT=C:\skqe\tools\Qt\6.8.3\msvc2022_64"
set "VS=C:\Program Files\Microsoft Visual Studio\18\Community"
set "SDK=C:\projects\skqe-panel-sdk"
set "TINY=C:\dbwork\panels\skqe-test-data\schema17"

call "%VS%\VC\Auxiliary\Build\vcvars64.bat" -vcvars_ver=14.44 >nul
if errorlevel 1 ( echo FAIL: vcvars64 & exit /b 1 )
cl 2>&1 | findstr /c:"19.44." >nul
if errorlevel 1 ( echo FAIL: cl is not MSVC 19.44 & exit /b 1 )

python "%HERE%\gen_strings.py" "%HERE%\query_panel.cpp" "%HERE%\skqe.query.strings.json"
if errorlevel 1 ( echo FAIL: strings & exit /b 1 )

cmake -S "%HERE%" -B "%BUILD%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="%QT%" >nul
if errorlevel 1 ( echo FAIL: cmake configure & exit /b 1 )
cmake --build "%BUILD%" --target skqe_panel_query
if errorlevel 1 ( echo FAIL: cmake build & exit /b 1 )

if /i "%~1"=="nocheck" exit /b 0
set "QT_QPA_PLATFORM=offscreen"
set "SKQE_TEST_MODE=1"
"%SDK%\.build\bin\panel-harness.exe" --selftest --path plugins_db="%TINY%\tiny_plugins.db" --path assets_db="%TINY%\tiny_assets.db" "%BUILD%\bin\skqe_panel_query.dll"
exit /b %errorlevel%
