# kmapram marks MMIO SVpbmt IO and RAM PMA; kmapuc aliases RAM and
# the firmware framebuffer NC.  *kmapcheck has the kernel verify every
# entry before any other hart starts.
APPEND='console=0 *kmapcheck=1'
script() {
	cat <<'X'
want "kmapcheck: ok"
rc
has {cat '#P/kmap'} "mmio 0x0 0x40000000 IO" \
	"mmio 0x40000000 0x80000000 IO" \
	"mmio 0xc0000000 0x100000000 IO" "PMA alias" "NC"
X
}
