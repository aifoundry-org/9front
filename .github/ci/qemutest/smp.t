# all harts of a 4-way virt come up; /dev/cputype, formatted on
# whichever hart runs init0, has the clock cpu0 measured
SMP=4
script() {
	cat <<'X'
rc
has {cat /dev/sysstat} "          0 " "          3 "
lacks {cat '#P/cputype'} "riscv64 0"
X
}
