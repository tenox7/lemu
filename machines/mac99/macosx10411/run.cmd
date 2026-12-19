@echo off
setlocal
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem Mac OS X 10.4.11 on a Power Mac G4 (AGP Graphics) (mac99) with an ATI Radeon 9200. See run.sh.
rem set MODEL= before run.cmd for another card: r200 (Radeon 8500), rv250d (Radeon 9000 Pro), rv200 (Radeon 7500). MODEL=rage128 gives the Rage 128 Pro (untested).
if "%MODEL%"=="" set MODEL=rv280
set CARD=-vga none -device radeon,model=%MODEL%,vgamem_mb=64
if "%MODEL%"=="rage128" set CARD=-vga ati
bin\windows-%arch%\qemu-system-ppc.exe ^
 -name "Mac OS X 10.4.11 G4 MAC99 %MODEL%" ^
 -M mac99 -m 1G ^
 -L . ^
 -g 1024x768x32 ^
 %CARD% ^
 -netdev user,id=n0 -device sungem,netdev=n0 ^
 -drive file=macosx_10.4.11.qcow2,if=ide,index=0,format=qcow2 ^
 -monitor stdio ^
 %*
