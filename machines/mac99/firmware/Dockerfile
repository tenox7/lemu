# Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Builds OpenBIOS for PowerPC: the fcode-utils image that roms/openbios's
# own docker/Dockerfile.builder starts from, with the PowerPC compiler.
FROM ghcr.io/openbios/fcode-utils:master
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y \
        --no-install-recommends make xsltproc gcc libc6-dev \
        gcc-multilib-powerpc-linux-gnu && rm -rf /var/lib/apt/lists/*
