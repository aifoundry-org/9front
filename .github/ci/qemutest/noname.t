# with neither a root model nor a compatible, cpuidprint says so
dts() {
	sed '/model = "riscv-virtio,qemu";/d; /compatible = "riscv-virtio";/d'
}
script() {
	cat <<'X'
want "MHz RISC-V (dtb has no model - FIX IT!)"
X
}
