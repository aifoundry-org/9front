# The card's layout: 9maxion at 0x8600200000 in sparse RAM, of which
# the tree gives it only the GiB at 0x8600000000, as the host's does.
# That RAM is out of Sv39's reach and user space starts at 1TiB.
MACHINE=virt,memory-backend=m
MEM=544G
QEMUARGS='-object memory-backend-ram,id=m,size=544G,reserve=off'
LOADADDR=0x8600200000
CPU=rv64,svpbmt=false,zicbom=false,sstc=false
APPEND='console=0 user=glenda *soc=maxion *ncpu=1 *uartpoll=1'
dts() {
	sed -e 's/memory@80000000 {/memory@8600000000 {/' \
	-e 's/reg = <0x00 0x80000000 0x88 0x00>;/reg = <0x86 0x00 0x00 0x40000000>;/'
}
script() {
	cat <<'X'
want "meminit: uzero 0x10000000000"
want "maxion: Sv48 active"
want "maxion: kernel 0x8600000000.."
want "..0x8640000000"
want "M memory: "
want "rtc: no host time sample"
rc
has {xd -b '#P/dtb' | sed 1q} "d0 0d fe ed"
has {cat '#r/rtcctl'} "cold reset"
X
}
