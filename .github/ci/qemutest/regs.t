# the kernel keeps a process's sstatus: SPP written into its
# /proc/n/regs would make sret return to supervisor mode
script() {
	cat <<'X'
rc
has {sleep 3 & sleep 1; awk 'BEGIN { printf "%c", 1 }' | dd -of /proc/$apid/regs -bs 1 -oseek 257 -count 1 -trunc 0 >[2=1]; wait; echo sleep done} "1+0 records out" "sleep done"
X
}
