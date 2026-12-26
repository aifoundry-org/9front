# SBI cold-boots hart 2.  The kernel runs on that hart as cpu2 and brings
# up harts 0, 1 and 3 as cpu0, cpu1 and cpu3.  OpenSBI 1.7 honours
# cold-boot-harts, QEMU 8.2's doesn't.
SMP=4
# The distro path for OpenSBI's dynamic firmware varies; use the first
# one present, or QEMU_OPENSBI if the caller knows better.
bios=${QEMU_OPENSBI:-}
for f in \
	/usr/lib/riscv64-linux-gnu/opensbi/generic/fw_dynamic.bin \
	/usr/share/qemu/opensbi-riscv64-generic-fw_dynamic.bin \
	/usr/share/opensbi/generic/firmware/fw_dynamic.bin
do
	if [ -z "$bios" ] && [ -f "$f" ]; then
		bios=$f
	fi
done
QEMUARGS="${bios:+-bios $bios}"
dts() {
	sed 's/^\t\tcpu@2 {/\t\tcpu2: cpu@2 {/'
	cat <<'X'
/ {
	chosen {
		opensbi-config {
			compatible = "opensbi,config";
			cold-boot-harts = <&cpu2>;
		};
	};
};
X
}
script() {
	cat <<'X'
want "Boot HART ID"
wantnot "\n" ": 2\r"
want "hartid 2 dtb"
rc
has {cat /dev/sysstat} "          0 " "          1 " "          2 " "          3 "
X
}
