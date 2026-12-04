# QEMU virt boots to a shell; the first free 2MiB of RAM, after the
# kernel, is uncached; virt is a SoC module; PLIC from the DT
script() {
	cat <<'X'
want "meminit: uncached 0x80800000-0x80a00000"
want "plic: 95 sources, context 1"
rc
has {cat '#P/archctl'} "soc virt riscv-virtio"
X
}
