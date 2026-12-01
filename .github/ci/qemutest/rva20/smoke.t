# 9rva20 on two harts without Sstc, Svpbmt, Zicbom or Zicboz:
# both come up and the timer, set through SBI, ticks
CPU=rv64,sstc=false,svpbmt=false,zicbom=false,zicboz=false
SMP=2
script() {
	cat <<'X'
want "l2init: no Zicbom; fences only, not DMA-safe"
rc
has {cat /dev/sysstat} "          0 " "          1 "
has {sleep 2; echo slept} slept
X
}
