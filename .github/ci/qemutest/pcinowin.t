# a 32-bit window the CPU sees elsewhere is reported: no PCI devices
dts() {
	sed 's/0x2000000 0x00 0x40000000 0x00 0x40000000/0x2000000 0x00 0x40000000 0x00 0x50000000/'
}
script() {
	cat <<'X'
want "pci: 0x30000000: no usable 32-bit memory window"
rc
lacks {ls '#$/pci'} "ctl"
X
}
