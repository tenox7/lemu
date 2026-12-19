@echo off
setlocal
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem Mac OS 9.2.2 on a Power Mac G4 (AGP Graphics) (mac99) with an ATI Rage 128 Pro. See run.sh.
rem set MODEL= before run.cmd for another card: rv100 (Radeon 7000), rv280 (Radeon 9200).
if "%MODEL%"=="" set MODEL=rage128
set CARD=-vga none -device radeon,model=%MODEL%,vgamem_mb=64
if "%MODEL%"=="rage128" set CARD=-vga ati
bin\windows-%arch%\qemu-system-ppc.exe ^
 -name "Mac OS 9.2.2 G4 MAC99 %MODEL%" ^
 -M mac99 -m 512M ^
 -L . ^
 -g 1024x768x32 ^
 %CARD% ^
 -netdev user,id=n0 -device sungem,netdev=n0 ^
 -drive file=macos_922.qcow2,if=ide,index=0,format=qcow2 ^
 -monitor stdio ^
 %*
