@echo off
rem OB-12 CLAP. Needs build_master.bat and build_engine.bat first.
rem SDK path: a local copy of the CLAP headers (github.com/free-audio/clap, MIT), set in OB12_CLAPSDK.
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d F:\Claude\OB-12
if "%OB12_CLAPSDK%"=="" (echo set OB12_CLAPSDK to a copy of the CLAP headers& exit /b 1)
set SDK=%OB12_CLAPSDK%
set CC="C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe"
set FLAGS=/O2 /clang:-O3 /EHsc /std:c++17 /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /w /Isrc /I"%SDK%\include"
if not exist build\clap mkdir build\clap
rem A .clap is one DLL; the rom folder (and an optional skin folder) go beside it.
rem A running host locks the file: set OB12_CLAP_ROOT to build beside it.
if "%OB12_CLAP_ROOT%"=="" set OB12_CLAP_ROOT=build\OB12-clap
if not exist %OB12_CLAP_ROOT% mkdir %OB12_CLAP_ROOT%
%CC% %FLAGS% /c src\ob12_clap.cpp /Fobuild\clap\plugin.obj
%CC% /LD build\clap\plugin.obj build\panel_view.obj build\ob12_engine.obj build\f2mc16.obj build\tms57070.obj synchronization.lib d2d1.lib user32.lib ole32.lib winmm.lib /Fe%OB12_CLAP_ROOT%\OB12.clap
%CC% %FLAGS% tools\clap_smoke.cpp user32.lib /Febuild\clap_smoke.exe
echo BUILD_EXIT=%ERRORLEVEL%
