#!/bin/sh
# build.sh ARCH AMD64.tar.gz, run from the top of a fresh checkout.
# Rebuilds ARCH's userland and kernels in an amd64 guest whose root is the
# checkout plus the amd64 binaries, and packs the result as ARCH.tar.gz.
set -e

# Make the checkout a root: binaries and the empty directories git
# cannot track, from the amd64 tarball, a time zone, and a network
# database whose entry for the launcher's NIC makes cpurc configure it.
tar -xf "$2"
# The tarball does not always carry the empty directories that
# sys/lib/rootstub creates; the build guest needs the tree skeleton
# (e.g. /tmp for buildarch's ramfs, /riscv64/bin to install into).
. sys/lib/rootstub
cp -R sys/lib/dist/ndb/. lib/ndb
echo 'sys=9 dom=front ether=525400123456' >>lib/ndb/local
cp adm/timezone/US_Pacific adm/timezone/local

# Booted as a cpu server, the guest runs buildarch from cpurc's last
# hook, /cfg/$sysname/cpustart; the ndb entry above names it 9.
mkdir -p cfg/9
echo "/usr/glenda/bin/rc/buildarch $1 && echo BATCH-PASS || echo BATCH-FAIL" >cfg/9/cpustart

# build runs a mk job per guest CPU: give the guest the host's.
# Each job linking a git-scm program takes some 360M, more than the
# launcher's default 512M leaves free even for one.
SMP=${SMP:-$(getconf _NPROCESSORS_ONLN)} MEM=${MEM:-4G} SERVICE=cpu expect <<EOF
spawn .github/ci/qemu -amd64
expect -timeout -1 BATCH-PASS {exit 0} BATCH-FAIL {exit 1} eof {exit 1}
EOF

# include and mkfile are tracked sources, not products.  rootstub's
# directories go in without their contents, so that unpacking the
# tarball over a checkout makes a root.
tar -czf "$1.tar.gz" --exclude="$1/include" --exclude="$1/mkfile" \
	"$1" "acme/bin/$1" lib/ndb adm/timezone/local \
	--no-recursion $(sed -n 's/^mkdir -p //p' sys/lib/rootstub)
