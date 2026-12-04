/*
 * DDR the HSS maps non-cached at 0xc0000000: the DTB's
 * non-cached-low-buffer, a no-map pool, so not RAM to the kernel.
 * The U54s have no cache-block operations or Svpbmt, so device
 * DMA goes through here (ncalloc).
 */
#define NCDMABASE	0xc4000000ULL
#define NCDMASIZE	(64*MiB)

void*	ncalloc(usize, usize);
