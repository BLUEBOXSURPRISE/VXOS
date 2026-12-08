#!/bin/sh
# Real Linux programs for VXOS's Linux compatibility tests, built the
# normal Linux way (nothing VXOS-specific) and dropped into initrd/linux,
# which seeds them onto the VXOS drive as /linux/... Binaries stay out of
# git (.gitignore); run this (in WSL/Linux) to make them.
#
# needs: gcc, musl-tools, golang-go, busybox-static
set -e
cd "$(dirname "$0")/.."
mkdir -p initrd/linux
T=tests/linux
musl-gcc -static -O2 -o initrd/linux/hello-musl $T/hello_c.c
gcc -static -O2 -o initrd/linux/hello-glibc $T/hello_c.c
(cd $T && CGO_ENABLED=0 go build -ldflags='-s -w' -o ../../initrd/linux/hello-go hello_go.go)
cp /bin/busybox initrd/linux/busybox
strip initrd/linux/hello-musl initrd/linux/hello-glibc 2>/dev/null || true
ls -la initrd/linux
(cd $T && CGO_ENABLED=0 go build -ldflags='-s -w' -o ../../initrd/linux/fetch fetch_go.go)
mkdir -p initrd/etc/ssl/certs
cp /etc/ssl/certs/ca-certificates.crt initrd/etc/ssl/certs/
