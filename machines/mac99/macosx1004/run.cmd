@echo off
setlocal
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem Mac OS X 10.0.4 on a Power Mac G4 (AGP Graphics) (mac99) with an ATI Radeon 7200 (the first Radeon). See run.sh.
rem Mac OS X 10.0 knows no other Radeon. MODEL=rage128 gives the Rage 128 Pro (untested).
if "%MODEL%"=="" set MODEL=r100
set CARD=-vga none -device radeon,model=%MODEL%,vgamem_mb=64
if "%MODEL%"=="rage128" set CARD=-vga ati
bin\windows-%arch%\qemu-system-ppc.exe ^
 -name "Mac OS X 10.0.4 G4 MAC99 %MODEL%" ^
 -M mac99 -m 1G ^
 -L . ^
 -g 1024x768x32 ^
 %CARD% ^
 -netdev user,id=n0 -device sungem,netdev=n0 ^
 -drive file=macosx_10.0.4.qcow2,if=ide,index=0,format=qcow2 ^
 -monitor stdio ^
 %*
