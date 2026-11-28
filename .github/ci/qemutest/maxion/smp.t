# 9maxion on four harts: all come up, and user processes run on all
# of them, not only on cpu0.  The braces around sys & matter: without
# them rc runs the whole loop in one background process.  Reading
# /dev/random first waits out the randomseed kproc, which keeps one
# hart busy until the generator is seeded.
CPU=rv64,svpbmt=false,zicbom=false,sstc=false
SMP=4
APPEND='console=0 user=glenda *soc=maxion *uartpoll=1'
script() {
	cat <<'X'
want "maxion: Sv48 active"
want "cpu3: hart 3 online"
rc
run {dd -if /dev/random -of /dev/null -bs 8 -count 1 >[2]/dev/null}
run {fn sys { dd -if /dev/zero -of /dev/null -bs 1 -count 20000 >[2]/dev/null }}
has {{for(i in 1 2 3 4 5 6 7 8) {sys &}; wait} ; awk '$4 > 20000 { n++ } END { print "busy", n+0, "of", NR }' /dev/sysstat} "busy 4 of 4"
X
}
