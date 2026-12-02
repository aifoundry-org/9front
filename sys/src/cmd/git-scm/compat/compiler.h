#ifndef COMPILER_H
#define COMPILER_H

#include "strbuf.h"

static inline void get_compiler_info(struct strbuf *info)
{
	size_t len = info->len;

	if (len == info->len)
		strbuf_addstr(info, _("no compiler information available\n"));
}

static inline void get_libc_info(struct strbuf *info)
{
	size_t len = info->len;

	if (len == info->len)
		strbuf_addstr(info, _("no libc information available\n"));
}

#endif /* COMPILER_H */
