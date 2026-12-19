/* Extended regular expression matching and search library.
   Copyright (C) 2002, 2003, 2005 Free Software Foundation, Inc.
   This file is part of the GNU C Library.
   Contributed by Isamu Hasegawa <isamu@yamato.ibm.com>.

   The GNU C Library is free software; you can redistribute it and/or
   modify it under the terms of the GNU Lesser General Public
   License as published by the Free Software Foundation; either
   version 2.1 of the License, or (at your option) any later version.

   The GNU C Library is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with the GNU C Library; if not, see
   <http://www.gnu.org/licenses/>.  */

#pragma GCC diagnostic ignored "-Wsign-compare"

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

/* Make sure no one compiles this code with a C++ compiler.  */

/* On some systems, limits.h sets RE_DUP_MAX to a lower value than
   GNU regex allows.  Include it before <regex.h>, which correctly
   #undefs RE_DUP_MAX and sets it to the right value.  */
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>

#undef alloca
#define alloca alloca_is_bad_you_should_never_use_it
#include <regex.h>
#include "regex_internal.h"

#include "regex_internal.c"
#define bool int
#define true (1)
#define false (0)
#include "regcomp.c"
#include "regexec.c"

/* Binary backward compatibility.  */
