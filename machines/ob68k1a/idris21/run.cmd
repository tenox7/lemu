@echo off
setlocal
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem Idris 2.1 on an Omnibyte OB68K1A (68000), 512 KB RAM. See run.sh.
rem Idris knows only 1970 to 1999: take an older year with the same calendar
for /f %%t in ('powershell -NoProfile -Command "$d = Get-Date; $y = $d.Year; while ($y -gt 1999) { $y -= 28 }; '{0}-{1:d2}-{2:d2}T{3:d2}:{4:d2}:{5:d2}' -f $y, $d.Month, $d.Day, $d.Hour, $d.Minute, $d.Second"') do set now=%%t
rem The console is this window; Ctrl-A C switches to the QEMU monitor.
bin\windows-%arch%\qemu-system-m68k.exe ^
 -name "Idris 2.1 68000 OB68K1A" ^
 -M ob68k1a -m 512K -bios ob68k1a-cboot.rom ^
 -drive if=ide,file=idris21.qcow2,format=qcow2 ^
 -drive if=floppy,file=floppies/disk0.img,format=raw,readonly=on ^
 -rtc base=%now% ^
 -display none -serial mon:stdio ^
 -serial telnet:127.0.0.1:10125,server=on,wait=off ^
 %*
