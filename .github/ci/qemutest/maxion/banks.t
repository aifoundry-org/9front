# 9maxion maps every RAM bank, around a reserved hole, and runs
# programs in all of them
CPU=rv64,svpbmt=false,zicbom=false,sstc=false
MEM=8G
APPEND='console=0 user=glenda *soc=maxion *ncpu=1 *uartpoll=1'
dts() {
	cat
	cat <<'X'
/ {
	memory@80000000 { reg = <0x0 0x80000000 0x0 0x80000000>; };
	memory@100000000 { device_type = "memory"; reg = <0x1 0x0 0x1 0x80000000>; };
	reserved-memory {
		#address-cells = <0x02>;
		#size-cells = <0x02>;
		ranges;
		hole@140100000 { reg = <0x1 0x40100000 0x0 0x200000>; no-map; };
	};
};
X
}
script() {
	cat <<'X'
want "maxion: Sv48 active"
want "maxion: kernel 0x80000000.."
want "..0x140100000"
want "maxion: RAM 0x140300000..0x280000000"
rc
has {awk -F/ '/ user$/ { print ($2 > 1000000? "many": "few") }' /dev/swap} "many"
set timeout 900
run {fn dbl { awk 'BEGIN { s = t = "0123456789abcdef"; while(length(s) < 2^28) s = s s; while(length(t) < 2^28) t = t t; print length(s), (s == t? "same": "differ") }' }}
has {{for(i in 1 2 3) {dbl &}; wait} | awk '{ t++ } $0 == "268435456 same" { n++ } END { print "copies", n+0, "same of", t+0 }'} "copies 3 same of 3"
X
}
