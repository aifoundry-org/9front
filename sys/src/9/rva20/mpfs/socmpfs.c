/*
 * Microchip PolarFire SoC: the PLIC and UART come from the device
 * tree; reset and power-off go through SBI
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"

Socmod socmpfs = {
	"mpfs",
	"microchip,mpfs",
};
