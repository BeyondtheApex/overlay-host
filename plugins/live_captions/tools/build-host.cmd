@echo off
call "D:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
"C:\Program Files\CMake\bin\cmake.exe" --build G:\ai\build --target overlay_host overlay_core_tests -j 8
