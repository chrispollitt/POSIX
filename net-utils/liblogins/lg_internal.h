/* liblogins - private helpers shared by the library's own files */
#ifndef LG_INTERNAL_H
#define LG_INTERNAL_H

#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "logins.h"

/* copy S into D (SZ bytes), cutting it short if need be */
static inline void lg_scopy(char *d, size_t sz, const char *s)
{
	size_t n = strlen(s);
	if (n >= sz)
		n = sz - 1;
	memcpy(d, s, n);
	d[n] = '\0';
}

/* make room for NEED elements of ELT bytes in the array *PP (capacity *CAP).  0, or -1 (out of memory) */
int lg_grow(void *pp, size_t *cap, size_t need, size_t elt);

/* displays: add the graphical sessions to L (lg_display.c) */
int lg_scan_displays(struct lg_list *l, unsigned flags);

#endif
