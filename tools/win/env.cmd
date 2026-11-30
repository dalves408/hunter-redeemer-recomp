@echo off
rem Developer environment for this repo: MSVC headers and libraries, then the VS Clang, CMake and Ninja first on PATH.
rem   tools\win\env.cmd <command...>   runs the command inside it
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=amd64 -host_arch=amd64 >nul
set "VSCMAKE=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake"
set "PATH=%VSDIR%\VC\Tools\Llvm\x64\bin;%VSCMAKE%\CMake\bin;%VSCMAKE%\Ninja;%PATH%"
if not "%~1"=="" %*
