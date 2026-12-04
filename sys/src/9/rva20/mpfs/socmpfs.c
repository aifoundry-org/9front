/*
 * Microchip PolarFire SoC: the PLIC and UART come from the device
 * tree; reset and power-off go through SBI
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "mpfs.h"

static uintptr ncnext = NCDMABASE;

/*
 * Zeroed memory from the non-cached DMA window, for device rings
 * and bounce buffers; never freed.
 */
void*
ncalloc(usize n, usize align)
{
	uintptr p;

	p = ROUND(ncnext, align);
	if(p + n > NCDMABASE + NCDMASIZE)
		panic("ncalloc: out of non-cached memory");
	ncnext = p + n;
	memset((void*)p, 0, n);
	return (void*)p;
}

Socmod socmpfs = {
	"mpfs",
	"microchip,mpfs",
};
