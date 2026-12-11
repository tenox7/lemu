#!/bin/sh
# Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
# SPDX-License-Identifier: GPL-2.0-or-later
# Pack a Power Mac G4 (mac99) kit: the disk, run.sh, run.cmd, README.txt and
# qemu-system-ppc for macOS, Linux and Windows, with the firmware.
# OS is the guest folder next to this one:
# - macos904, macos91, macos922, macosx1004, macosx1015, macosx1028,
#   macosx1039 or macosx10411: an ATI card, the one its ATI drivers take
#   (the Rage 128 Pro for Mac OS 9, the first Radeon for Mac OS X 10.0,
#   the Radeon 7500 for 10.1 and the Radeon 9200 for 10.2 and later), with
#   openbios-ppc-mac99 and the Mac ROMs of the ATI cards in the kit's
#   folder. VMDIR holds the disk, as the user's VM folder does: the kit's
#   name for it (see run.sh) or, for Mac OS 9.0.4 and 9.1, disk.qc2 (the
#   installed disk, not the work.qcow2 overlay on it).
# - machten414: Power MachTen 4.1.4 on Mac OS 9.2.2, on QEMU's VGA with
#   openbios-ppc, vgabios-stdvga.bin and qemu_vga.ndrv. VMDIR holds the
#   disk disk.qcow2; the kit gets it as machten414.qcow2.
# VMDIR is only read. The pack converts the disk again, which leaves out
# the zeroed free space.
# BINDIR is STAGE/ppc from ../../release/stage.sh.
# OUT names the kit: the folder inside is its file name without .tar.lz.
# usage: mkrelease.sh OS VMDIR BINDIR OUT.tar.lz
set -e
[ $# -eq 4 ] || { echo "usage: $0 OS VMDIR BINDIR OUT.tar.lz" >&2; exit 1; }
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../../.." && pwd)
os=$1 vm=$2 bin=$3
[ -f "$here/../$os/run.sh" ] || { echo "unknown OS: $os" >&2; exit 1; }
case $os in
machten414)
    ati=
    disk=$os.qcow2
    src=$vm/disk.qcow2
    fw="openbios-ppc qemu_vga.ndrv vgabios-stdvga.bin"
    ;;
*)
    ati=1
    disk=$(sed -n 's/.*-drive file=\([^,]*\),.*/\1/p' "$here/../$os/run.sh")
    src=$vm/$disk
    [ -f "$src" ] || src=$vm/disk.qc2
    fw=openbios-ppc-mac99
    # The kits carry all the Mac ROMs (MODEL= can pick any card). They are
    # ATI's firmware, not in git: see pc-bios/README for where they come
    # from.
    for f in rage128p r100 rv100 rv200 r200 rv250d rv280 rv280b; do
        if [ ! -f "$top/pc-bios/ati-mac-$f.rom" ]; then
            echo "pc-bios/ati-mac-$f.rom is missing: see pc-bios/README" >&2
            exit 1
        fi
    done
    ;;
esac
[ -f "$src" ] || { echo "$0: no disk $src" >&2; exit 1; }
plats="macos-arm64 macos-x86_64 linux-x86_64 linux-aarch64 windows-x86_64 windows-arm64"
for p in $plats; do
    [ -d "$bin/$p" ] || { echo "$0: no $bin/$p" >&2; exit 1; }
done
case $4 in
*.tar.lz) name=$(basename "$4" .tar.lz) ;;
*) echo "OUT must end in .tar.lz" >&2; exit 1 ;;
esac
out=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")
# the macOS binaries must be signed with the Developer ID and notarized
sh "$top/machines/release/sign-mac.sh" -c "$bin/macos-arm64"
sh "$top/machines/release/sign-mac.sh" -c "$bin/macos-x86_64"
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
r=$t/$name
mkdir -p "$r/bin/share/qemu/keymaps"

# a fresh copy leaves out the space the guest freed
qemu-img convert -O qcow2 "$src" "$r/$disk"
cp "$here/../$os/run.sh" "$here/../$os/README.txt" "$r/"
sed 's/$/\r/' "$here/../$os/run.cmd" > "$r/run.cmd"
cp "$top/COPYING" "$top/COPYING.LIB" "$r/bin/"
find "$top/pc-bios/keymaps" -type f ! -name meson.build \
    -exec cp {} "$r/bin/share/qemu/keymaps/" \;
for p in $plats; do
    cp -a "$bin/$p" "$r/bin/"
done
for d in "$r/bin/share/qemu" "$r/bin/windows-x86_64/share" "$r/bin/windows-arm64/share"; do
    mkdir -p "$d"
    for f in $fw; do
        cp "$top/pc-bios/$f" "$d/"
    done
done
# MODEL= can pick any card, so all the Mac ROMs go in, in the kit's own
# folder (run.sh gives QEMU -L .): a new bin/ leaves them where they are
if [ -n "$ati" ]; then
    cp "$top"/pc-bios/ati-mac-*.rom "$r/"
fi
chmod 644 "$r/$disk"

COPYFILE_DISABLE=1 tar --no-mac-metadata --no-xattrs --uid 0 --gid 0 \
    --uname root --gname root -C "$t" -cf - "$name" | plzip -9 > "$out.tmp"
lzip -t "$out.tmp"
mv "$out.tmp" "$out"
