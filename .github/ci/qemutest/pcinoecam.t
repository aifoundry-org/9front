# a PCIe host whose reg gives no ECAM is refused, not guessed at
dts() {
	sed 's/reg = <0x00 0x30000000 0x00 0x10000000>/reg = <0x00 0x30000000 0x00 0x00>/'
}
script() {
	cat <<'X'
want "panic: pci: 0x30000000: ecam size 0x0"
X
}
