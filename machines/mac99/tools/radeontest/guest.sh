#!/bin/sh
# Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
# SPDX-License-Identifier: GPL-2.0-or-later
#
# In the guest: fetches radeontest's sources from an HTTP server on the
# host (QEMU's user network reaches it at 10.0.2.2), builds it, runs it,
# and puts the report and the pictures back with HTTP PUT.
#   curl -s http://10.0.2.2:PORT/guest.sh | sh -s PORT TAG [radeontest args]
port=${1:-8765}
tag=${2:-run}
shift 2
url=http://10.0.2.2:$port
mkdir -p ~/radeontest && cd ~/radeontest || exit 1
for f in Makefile rt.h main.m util.m gl.c glrun.m d2.m; do
    curl -s -f -o $f $url/$f || { echo "cannot fetch $f"; exit 1; }
done
rm -rf out radeontest
mkdir out
make > out/build.log 2>&1
tail -20 out/build.log
./radeontest out "$@"
echo "radeontest exit status $?"
for f in out/*; do
    curl -s -T "$f" "$url/${tag}_$(basename "$f")"
done
echo done | curl -s -T - "$url/${tag}_done"
echo uploaded
