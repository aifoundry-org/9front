# 9maxion with the host's packet mailbox bootstrap and time sample in
# the device tree, loaded at 0x100200000 in 5GiB of RAM: the RAM
# below the kernel is used too, and the tree, which qemu puts below
# 3GiB, is mapped apart.  The page is in qemu's PCIe ECAM, which reads no
# firmware, so the link stops at the attach check, which is awaited
# before typing; ipconfig still binds it with the netdev medium.
MEM=5G
LOADADDR=0x100200000
CPU=rv64,svpbmt=false,zicbom=false,sstc=false
APPEND='console=0 user=glenda *soc=maxion *ncpu=1 *uartpoll=1'
dts() {
	sed -e '/chosen {/a\
		esperanto,mxpacket-page-initialized;\
		esperanto,mxpacket-abi = <1>;\
		esperanto,mxpacket-fw-id = <1 2 3 4>;\
		ainekko,rtc-sample = <0 0 0x17979cfe 0x362a0000>;' \
	-e '$i\
	packet@30001000 {\
		compatible = "esperanto,maxion-packet-v1";\
		reg = <0 0x30001000 0 0x1000>;\
	};'
}
script() {
	cat <<'X'
want "maxion: Sv48 active, satp 0x9000000000"
want "maxion: kernel 0x100000000.."
want "maxion: RAM 0x8"
want "..0x1c0000000"
want "rtc: host sample 1700000000.000000000"
# the stop message comes before or after the prompt, but not into a command
if {[string first "mxp: link stopped" [want "local!device)"]] < 0} {
	want "mxp: link stopped: attach: fault firmware"
}
send "!rc\r"
want "% "
has {xd -b '#P/dtb' | sed 1q} "d0 0d fe ed"
run {bind -a '#I' /net}
lacks {ip/ipconfig -m 1500 netdev '#E/mxp' 192.0.2.2 255.255.255.255 192.0.2.1 >[2=1]} "bind netdev"
has {cat '#E/mxpctl'} "stopped attach"
X
}
