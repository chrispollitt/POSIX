/*
 * lgtool.h - small helpers the command-line tools (who2, w2, users2, write2) share.  Header only; PROGRAM must be
 * defined before it is included.  Not part of the library proper.
 */
#ifndef LGTOOL_H
#define LGTOOL_H

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct tool_list { char **v; size_t n; };

static inline void tool_die(int status, const char *fmt, ...)
{
	va_list ap;
	fprintf(stderr, PROGRAM ": ");
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(status);
}

static inline void *tool_xrealloc(void *p, size_t n)
{
	p = realloc(p, n ? n : 1);
	if (!p)
		tool_die(1, "out of memory");
	return p;
}

/* add the comma separated words of CSV to L */
static inline void tool_list_add(struct tool_list *l, const char *csv)
{
	char *copy = strdup(csv), *save = NULL;
	if (!copy)
		tool_die(1, "out of memory");
	for (char *t = strtok_r(copy, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
		l->v = tool_xrealloc(l->v, (l->n + 1) * sizeof *l->v);
		l->v[l->n] = strdup(t);
		if (!l->v[l->n++])
			tool_die(1, "out of memory");
	}
	free(copy);
}

/* an empty list matches everything */
static inline int tool_list_match(const struct tool_list *l, const char *s)
{
	if (!l->n)
		return 1;
	for (size_t i = 0; i < l->n; i++)
		if (strcmp(l->v[i], s) == 0)
			return 1;
	return 0;
}

/* "2026-12-07 22:56", or "-" for 0 */
static inline void tool_when(time_t t, char *out, size_t sz)
{
	struct tm tm;
	if (!t) {
		snprintf(out, sz, "-");
		return;
	}
	localtime_r(&t, &tm);
	strftime(out, sz, "%Y-%m-%d %H:%M", &tm);
}

/* idle time the way who(1) shows it: "." under a minute, HH:MM, "old" past a day, "?" if not known */
static inline void tool_idle(time_t active, time_t now, char *out, size_t sz)
{
	long s;
	if (!active) {
		snprintf(out, sz, "?");
		return;
	}
	s = (long)(now - active);
	if (s < 60)
		snprintf(out, sz, ".");
	else if (s >= 86400)
		snprintf(out, sz, "old");
	else
		snprintf(out, sz, "%02ld:%02ld", s / 3600, (s % 3600) / 60);
}

#endif
