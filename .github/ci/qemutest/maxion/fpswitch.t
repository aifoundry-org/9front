# 9maxion on four harts: processes that the scheduler switches
# between, and moves between harts, keep their own floating point
# registers: eight awk sums at once must all be exact
CPU=rv64,svpbmt=false,zicbom=false,sstc=false
SMP=4
APPEND='console=0 user=glenda *soc=maxion *uartpoll=1'
script() {
	cat <<'Y'
rc
run {fn fsum { awk 'BEGIN { for(i = 1; i <= 200000; i++) s += sqrt(i); printf "%.3f\n", s }' }}
has {{for(i in 1 2 3 4 5 6 7 8) {fsum &}; wait} | awk '$1 == "59628702.799" { n++ } END { print "fp", n+0, "of", NR }'} "fp 8 of 8"
Y
}
