@echo off
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem Rhapsody Developer Release 1 on a Pentium II PC: see run.sh and README.txt.
rem set ISO=C:\path\file.iso and set FLOPPY=C:\path\file.img before run.cmd fill the drives.
set cdfile=
set fdfile=
if not "%ISO%"=="" set cdfile=,format=raw,file="%ISO%"
if not "%FLOPPY%"=="" set fdfile=,format=raw,file="%FLOPPY%"
rem set SHARE=C:\path\folder gives the guest a host folder on /Net/nfs.
set sharearg=
if not "%SHARE%"=="" set sharearg=,share="%SHARE%"
bin\windows-%arch%\qemu-system-i386.exe ^
 -name "Rhapsody DR1 Pentium II PC" ^
 -M pc,usb=off -cpu pentium2 -m 128 ^
 -global i8042.mouse-throttle=on -global isa-i8259.cascade-drop=on ^
 -vga s3vision ^
 -boot order=ac,menu=off ^
 -drive file=rdr1.qcow2,if=ide,index=0,media=disk,format=qcow2 ^
 -drive if=ide,index=2,id=cd0,media=cdrom,readonly=on%cdfile% ^
 -drive if=floppy,index=0,id=fd0%fdfile% ^
 -device i82557b,netdev=n0,chip-model=on ^
 -device sb16 ^
 -netdev user,id=n0,hostfwd=tcp:127.0.0.1:51486-:23 ^
 -object filter-next,id=next0,netdev=n0%sharearg% ^
 -monitor stdio ^
 %*
