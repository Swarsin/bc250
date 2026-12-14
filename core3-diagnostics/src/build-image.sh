#!/usr/bin/env bash
# Builds core3-diag.img (initramfs). No root needed.
set -euo pipefail
cd "$(dirname "$0")"; make -s diag
K=$(uname -r); D=$(mktemp -d); trap 'rm -rf "$D"' EXIT
chmod 755 "$D"; mkdir -p "$D"/{dev,proc,sys,m}; cp diag "$D/init"; strip "$D/init"; chmod 755 "$D/init"
for m in nvme-keyring nvme-auth nvme-core nvme; do f=$(modinfo -k "$K" -n $m); zstd -dqc "$f" > "$D/m/$m.ko"; done
(cd "$D" && find . -print0 | sort -z | bsdtar --null -cf - --format newc --uid 0 --gid 0 --no-recursion -T -) | zstd -q -19 -f -o ../core3-diag.img
ls -la ../core3-diag.img; zstd -dqc ../core3-diag.img | bsdtar -tvf -
