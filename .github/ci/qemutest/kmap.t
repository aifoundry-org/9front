# kmapram marks device GiB slots Svpbmt IO and RAM slots the PMA
# memory type; the carve-out is the one non-cacheable 2MiB leaf.
# *kmapcheck has the kernel verify the split before the secondaries
# start.
APPEND='console=0 *kmapcheck=1'
script() {
	cat <<'X'
want "kmapcheck: ok"
rc
has {cat '#P/kmap'} "mmio 0x0 0x40000000 IO" \
	"mmio 0x40000000 0x80000000 IO" \
	"mmio 0xc0000000 0x100000000 IO" \
	"uncached 0x80800000 0x80a00000 NC"
X
}
