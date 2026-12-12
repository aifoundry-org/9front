# SBI cold-boots hart 2.  The kernel boots on that hart as logical cpu0,
# and starts harts 1 and 3 as cpu1 and cpu3; hart 0 is skipped because
# cpu0 already owns MACHP(0).  OpenSBI 1.7 honours cold-boot-harts,
# QEMU 8.2's doesn't.
SMP=4
QEMUARGS="-bios /usr/lib/riscv64-linux-gnu/opensbi/generic/fw_dynamic.bin"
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
has {cat /dev/sysstat} "          0 " "          1 " "          3 "
X
}
