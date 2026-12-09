#!/usr/bin/env python3
"""storeadd: put files straight onto a VXOS drive image (the v2 store).

Big programs (Crush is ~100 MB) don't fit the boot image's seed, so they
go onto the store drive directly. The drive must already be in the v2
format (boot VXOS with it once).

usage:
  storeadd.py IMAGE grow MEGABYTES          make the drive bigger
  storeadd.py IMAGE add /vxos/path hostfile [/vxos/path hostfile ...]
  storeadd.py IMAGE ls
"""
import os
import struct
import sys
import time

SECT = 512
OPENOS_TYPE = 0x7F
NAME_MAX = 96
ROW = 112
TABLE_SECT = (512 * ROW + 511) // SECT      # RAMFS_MAX_FILES rows
HDR = 14


def part(img):
    img.seek(0)
    mbr = img.read(SECT)
    for i in range(4):
        e = mbr[446 + i * 16:446 + i * 16 + 16]
        if e[4] == OPENOS_TYPE:
            base, count = struct.unpack("<II", e[8:16])
            return base, count, i
    raise SystemExit("storeadd: no VXOS partition on this image")


def find_store(img, base):
    for rel in (2048, 4224):
        img.seek((base + rel) * SECT)
        sb = img.read(16)
        if sb[:8] == b"OPENOSST":
            ver, n = struct.unpack("<II", sb[8:16])
            return rel, ver, n
    raise SystemExit("storeadd: no store found (boot VXOS with this drive once)")


def read_rows(img, base, rel, n):
    img.seek((base + rel + 1) * SECT)
    raw = img.read(TABLE_SECT * SECT)
    rows = []
    for i in range(n):
        r = raw[i * ROW:(i + 1) * ROW]
        name = r[:NAME_MAX].split(b"\0")[0].decode("latin-1")
        lba, size, sect, mtime = struct.unpack("<IIII", r[NAME_MAX:NAME_MAX + 16])
        rows.append([name, lba, size, sect, mtime])
    return rows


def write_rows(img, base, rel, rows):
    raw = bytearray(TABLE_SECT * SECT)
    for i, (name, lba, size, sect, mtime) in enumerate(rows):
        nb = name.encode("latin-1")[:NAME_MAX - 1]
        raw[i * ROW:i * ROW + len(nb)] = nb
        raw[i * ROW + NAME_MAX:i * ROW + NAME_MAX + 16] = struct.pack(
            "<IIII", lba, size, sect, mtime)
    img.seek((base + rel + 1) * SECT)
    img.write(raw)
    img.seek((base + rel) * SECT)
    img.write(b"OPENOSST" + struct.pack("<II", 2, len(rows)) + bytes(SECT - 16))


def stamp_now():
    t = time.localtime()
    return ((t.tm_year - 2000) << 26 | t.tm_mon << 22 | t.tm_mday << 17 |
            t.tm_hour << 12 | t.tm_min << 6 | min(t.tm_sec, 59))


def grow(path, mb):
    size = mb * 1024 * 1024
    with open(path, "r+b") as img:
        base, count, idx = part(img)
        img.seek(0, 2)
        if img.tell() < size:
            img.truncate(size)
        total = size // SECT
        img.seek(446 + idx * 16 + 12)
        img.write(struct.pack("<I", total - base))
    print(f"storeadd: {path} is now {mb} MiB ({total - base} sectors for VXOS)")


def add(path, pairs):
    with open(path, "r+b") as img:
        base, count, _ = part(img)
        rel, ver, n = find_store(img, base)
        if ver != 2:
            raise SystemExit("storeadd: old store format -- boot VXOS with it once")
        rows = read_rows(img, base, rel, n)
        lo, hi = rel + 1 + TABLE_SECT, count
        for vpath, host in pairs:
            data = open(host, "rb").read()
            rows = [r for r in rows if r[0] != vpath]
            need = (HDR + len(data) + SECT - 1) // SECT
            used = sorted((r[1], r[3]) for r in rows)
            at = lo
            for lba, sect in used:
                if lba >= at + need:
                    break
                at = max(at, lba + sect)
            if at + need > hi:
                raise SystemExit(f"storeadd: no room for {vpath} "
                                 f"({len(data) // 1048576} MiB) -- grow the drive")
            img.seek((base + at) * SECT)
            img.write(b"WMBG" + bytes([1, 0]) + struct.pack("<Q", len(data)) + data)
            pad = need * SECT - HDR - len(data)
            img.write(bytes(pad))
            if len(rows) >= 512:
                raise SystemExit("storeadd: the store is full (512 files)")
            rows.append([vpath, at, len(data), need, stamp_now()])
            print(f"storeadd: {vpath} <- {host} ({len(data)} bytes at sector {at})")
        write_rows(img, base, rel, rows)


def ls(path):
    with open(path, "rb") as img:
        base, count, _ = part(img)
        rel, ver, n = find_store(img, base)
        print(f"store v{ver} at +{rel}, {n} files, partition {count} sectors")
        if ver == 2:
            for r in read_rows(img, base, rel, n):
                print(f"  {r[0]:50} {r[2]:>10} bytes  @{r[1]}")


if __name__ == "__main__":
    if len(sys.argv) >= 3 and sys.argv[2] == "ls":
        ls(sys.argv[1])
    elif len(sys.argv) == 4 and sys.argv[2] == "grow":
        grow(sys.argv[1], int(sys.argv[3]))
    elif len(sys.argv) >= 5 and sys.argv[2] == "add" and len(sys.argv) % 2 == 1:
        add(sys.argv[1], list(zip(sys.argv[3::2], sys.argv[4::2])))
    else:
        raise SystemExit(__doc__)
