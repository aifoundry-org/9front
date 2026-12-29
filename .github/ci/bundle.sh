#!/bin/sh
# bundle.sh OUT.tar.zst ARCH.tar.gz ..., run from the top of a checkout.
# Packs the committed sources with the ARCH tarballs from build.sh over
# them under 9front/: a root that 9front/qemu boots.
set -e
out=$(realpath "$1"); shift
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

git archive --prefix=9front/ HEAD | tar -x -C "$tmp"
for t; do
	tar -xzf "$t" -C "$tmp/9front"
	# lib/profile binds $home/bin/$cputype
	mkdir -p "$tmp/9front/usr/glenda/bin/$(basename "$t" .tar.gz)"
done
ln -s .github/ci/qemu "$tmp/9front/qemu"

# Fixed names, owners and times, so the same inputs give the same tar.
# A 128MiB window catches the libraries every static binary repeats
# and the near-identical kernel images; zstd unpacks it by default.
tar -c -C "$tmp" --sort=name --owner=0 --group=0 --numeric-owner \
	--mtime="@$(git log -1 --format=%ct)" 9front |
	zstd -q -19 --long=27 -T0 -f -o "$out"
