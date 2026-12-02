/* complete APE inttypes.h for git */
#include "/sys/include/ape/inttypes.h"
#ifndef PRIdMAX
#define PRIdMAX "lld"
#define PRIuMAX "llu"
#define PRIoMAX "llo"
#define SCNuMAX "llu"
#endif
#ifndef PTRDIFF_MAX
#define PTRDIFF_MAX INT64_MAX
#endif
char *getpass(const char *);
