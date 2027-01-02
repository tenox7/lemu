@echo off
setlocal
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem Idris 3.11 on a PD68 Monoboard (68000), 3.5 MB RAM. See run.sh.
rem set MONITOR=1, then run.cmd: the EPROM monitor in place of Idris
set kernel=-kernel idrisk1a
if defined MONITOR set kernel=
rem The console is this window; Ctrl-A C switches to the QEMU monitor.
bin\windows-%arch%\qemu-system-m68k.exe ^
 -name "Idris 3.11 68000 PD68" ^
 -M pd68 -bios pd68.rom %kernel% ^
 -drive if=ide,file=idris311.qcow2,format=qcow2 ^
 -display none -serial mon:stdio ^
 -serial telnet:127.0.0.1:10126,server=on,wait=off ^
 %*
