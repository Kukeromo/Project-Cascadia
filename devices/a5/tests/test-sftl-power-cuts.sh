#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Host cc only. --quick samples the long padding run but still exercises
# every data, table, context and bank-erase boundary in both geometries.
set -eu
case "$#:${1:-}" in
    0:|1:--quick) ;;
    *) echo "usage: $0 [--quick]" >&2; exit 2;;
esac
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
ap=../patches/files/drivers/mtd/nand/apple
"${CC:-cc}" -std=c11 -O2 -I"$ap" \
    sftl-power-cuts.c "$ap"/sftl_format.c "$ap"/sftl_map.c "$ap"/sftl_mount.c \
    "$ap"/sftl_write.c -o "$tmp/cuts"
if "$tmp/cuts" --negative-control >/dev/null 2>"$tmp/negative"; then
    echo 'Undetected hidden LBA mutation' >&2
    exit 1
fi
grep -q '^unexpected bytes at lba=3906265 wanted generation=1$' "$tmp/negative" || {
    cat "$tmp/negative" >&2
    exit 1
}
echo 'PASS isolated control detected a changed byte in the last hidden sector'
"$tmp/cuts" "$@" >/dev/null
