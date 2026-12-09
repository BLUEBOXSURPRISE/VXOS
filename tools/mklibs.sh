#!/bin/sh
# Shared Linux libraries for VXOS, plus programs that use them, taken
# straight from this Linux (WSL Ubuntu) machine -- nothing VXOS-specific.
# They go in extras/ (git-ignored, fingerprinted by PCsafe at build time);
# add them to a drive with tools/storeadd.py (see `make` output below).
#
# needs: gcc, g++, musl-tools
set -e
cd "$(dirname "$0")/.."
G=/lib/x86_64-linux-gnu
mkdir -p extras/lib64 extras/lib/x86_64-linux-gnu extras/linux
cp -L /lib64/ld-linux-x86-64.so.2 extras/lib64/
for l in libc.so.6 libm.so.6 libselinux.so.1 libpcre2-8.so.0 libz.so.1 \
         libstdc++.so.6 libgcc_s.so.1 libexpat.so.1; do
    cp -L $G/$l extras/lib/x86_64-linux-gnu/
done
cp -L /lib/ld-musl-x86_64.so.1 extras/lib/
T=tests/linux
gcc -O2 -o extras/linux/hello-dyn $T/hello_c.c
g++ -O2 -o extras/linux/hello-cpp $T/hello_cpp.cpp
musl-gcc -O2 -o extras/linux/hello-musl-dyn $T/hello_c.c
cp -L /bin/ls extras/linux/ls-gnu
strip extras/linux/hello-dyn extras/linux/hello-cpp extras/linux/hello-musl-dyn
find extras/lib extras/lib64 extras/linux -type f ! -name crush | sort |
while read f; do printf '%s %s ' "/${f#extras/}" "$f"; done > extras/libs.args
du -sh extras/lib extras/lib64
