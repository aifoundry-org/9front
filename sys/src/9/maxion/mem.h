#include "../rva20/mem.h"

/*
 * four-level page tables, for Sv48: the card's RAM, from 0x8000000000,
 * is out of Sv39's reach (addrmap.c)
 */
#undef EVASHIFT
#define EVASHIFT	48
