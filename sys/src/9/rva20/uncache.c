/*
 * In place of ../rva23/uncache.c, as RVA20 harts lack Svpbmt: RAM has
 * no non-cacheable alias, so ucalloc() gets no DMA memory.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

void
kmapuc(void)
{
}

void*
mmuuncache(void*, usize)
{
	return nil;
}
