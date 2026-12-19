#include "../git-compat-util.h"

intmax_t gitstrtoimax (const char *nptr, char **endptr, int base)
{
	return strtoll(nptr, endptr, base);
}
