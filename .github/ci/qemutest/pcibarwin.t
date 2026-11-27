# BARs that overflow the 32-bit window panic before any is assigned
QEMUARGS="-netdev user,id=n0 -device virtio-net-pci,netdev=n0,disable-legacy=on,romfile="
dts() {
	sed 's/\(0x2000000 0x00 0x40000000 0x00 0x40000000 0x00\) 0x40000000/\1 0x1000/'
}
script() {
	cat <<'X'
want "panic: pci: BARs need "
want "window has 0x1000"
X
}
