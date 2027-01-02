@echo off
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem NeXTSTEP 3.3 on an HP 9000/715: see run.sh and README.txt.
rem set ISO=C:\path\file.iso before run.cmd fills the CD drive; set BOOT=d starts from it.
rem set SHARE=C:\path\folder gives the guest a host folder on /Net/nfs.
if "%BOOT%"=="" set BOOT=c
set cdfile=
if not "%ISO%"=="" set cdfile=,format=raw,file="%ISO%"
set sharearg=
if not "%SHARE%"=="" set sharearg=,share="%SHARE%"
bin\windows-%arch%\qemu-system-hppa.exe ^
 -name "NeXTSTEP 3.3 PA-RISC 715" ^
 -machine 715 -m 128 ^
 -boot %BOOT% -boot menu=off ^
 -drive if=scsi,bus=0,index=6,file=ns33.qcow2,format=qcow2 ^
 -drive if=scsi,bus=0,index=2,id=cd0,media=cdrom,readonly=on%cdfile% ^
 -netdev user,id=n0,hostfwd=tcp:127.0.0.1:33715-:23 ^
 -net nic,model=lasi_82596,netdev=n0 ^
 -object filter-next,id=next0,netdev=n0,system-type="HP 9000/715"%sharearg% ^
 -monitor stdio ^
 %*
