/*
 * RVA20 harts: the rva23 memory layout, without Svpbmt, whose PTE
 * bits are reserved on them.
 */
#include "../rva23/mem.h"

#undef PTEPBMT
#undef PTECACHED
#undef PTEUNCACHED
#undef PTEIO
#define PTEPBMT		0
#define PTECACHED	0
#define PTEUNCACHED	0
#define PTEIO		0
