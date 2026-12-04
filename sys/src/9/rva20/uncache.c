/*
 * In place of ../rva23/uncache.c, as RVA20 harts lack Svpbmt: no
 * page can be made non-cacheable, so ucalloc() gets no DMA memory.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

void
ucreserve(void)
{
}

void
kmapuc(void)
{
}

void*
ucallocalign(usize, int, usize)
{
	return nil;
}

void*
ucalloc(usize)
{
	return nil;
}

int
ucrange(uvlong*, uvlong*)
{
	return -1;
}

void
ucfree(void*)
{
}
