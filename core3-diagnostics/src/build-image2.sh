#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"; B=${1:-diag2}; make -s $B
K=$(uname -r); D=$(mktemp -d); trap 'rm -rf "$D"' EXIT; chmod 755 "$D"
mkdir -p "$D"/{dev,proc,sys,m,tmp,usr/bin,usr/lib}; ln -s usr/lib "$D/lib"; ln -s usr/lib "$D/lib64"; ln -s lib "$D/usr/lib64"
cp $B "$D/init"; strip "$D/init"; chmod 755 "$D/init"; [ "$B" = diag2 ] && cp corpus.zst "$D/c.zst"
for m in nvme-keyring nvme-auth nvme-core nvme; do f=$(modinfo -k "$K" -n $m); zstd -dqc "$f" > "$D/m/$m.ko"; done
if [ "$B" = diag4 ]; then # capture kernel for crash reports: same kernel, tiny initramfs with the same /init
  C=$(mktemp -d); mkdir -p "$C"/{dev,proc,sys,m,tmp}; cp "$D/init" "$C/init"; cp "$D"/m/*.ko "$C/m/"
  (cd "$C" && find . -print0 | sort -z | bsdtar --null -cf - --format newc --uid 0 --gid 0 --no-recursion -T -) | zstd -q -10 -f -o "$D/crash.img"; rm -rf "$C"
  cp "/usr/lib/modules/$K/vmlinuz" "$D/vmlinuz"
fi
if [ "$B" = diag5 ] || [ "$B" = diag6 ] || [ "$B" = diag7 ] || [ "$B" = diag8 ]; then for m in reed_solomon ramoops; do f=$(modinfo -k "$K" -n $m); zstd -dqc "$f" > "$D/m/$m.ko"; done; fi
for b in stress-ng zstd; do cp /usr/bin/$b "$D/usr/bin/"; ldd /usr/bin/$b | grep -oE '/[^ ]+' | sort -u | while read -r l; do cp -Ln "$l" "$D/usr/lib/$(basename "$l")" 2>/dev/null || true; done; done
(cd "$D" && find . -print0 | sort -z | bsdtar --null -cf - --format newc --uid 0 --gid 0 --no-recursion -T -) | zstd -q -10 -f -o "${OUT:-../core3-diag.img}"
ls -la "${OUT:-../core3-diag.img}"
