#include "../rva20/mem.h"

/*
 * four-level page tables, for Sv48: the RAM window at 0x8600000000
 * is out of Sv39's reach (addrmap.c)
 */
#undef EVASHIFT
#define EVASHIFT	48

/* uniprocessor */
#undef MAXMACH
#define MAXMACH		1
