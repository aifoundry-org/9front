#include "../git-compat-util.h"

uintmax_t gitstrtoumax (const char *nptr, char **endptr, int base)
{
	return strtoull(nptr, endptr, base);
}
