# /dev/cputype names the port and says how idle harts wait
SMP=2
script() {
	cat <<'X'
rc
has {cat /dev/cputype} "riscv64 " "idle wfi, sending IPIs"
X
}
