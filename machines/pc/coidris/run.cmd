@echo off
setlocal
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem Whitesmiths Co-Idris 2.37 on a PC. See run.sh.
bin\windows-%arch%\qemu-system-i386.exe ^
 -name "Co-Idris 2.37 8086 PC" ^
 -m 16 ^
 -rtc base=localtime ^
 -drive file=coidris.qcow2,format=qcow2,index=0,media=disk ^
 -boot order=c,menu=off ^
 -global isa-serial.irq-pulse=on ^
 -serial telnet:127.0.0.1:10123,server=on,wait=off ^
 -serial telnet:127.0.0.1:10124,server=on,wait=off ^
 -nic none ^
 -monitor stdio ^
 %*
