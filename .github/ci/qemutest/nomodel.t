# with no root model, cpuidprint names the machine by its first root
# compatible
dts() {
	sed '/model = "riscv-virtio,qemu";/d'
}
script() {
	cat <<'X'
want "MHz riscv-virtio"
X
}
