/* unit checks of liblogins' pure functions: text safety and source lists.  Built and run by test_tools.sh. */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "../liblogins/logins.h"

static int fails;

static void eq(const char *what, const char *got, const char *want)
{
	if (strcmp(got, want) != 0) {
		printf("FAIL %s: got [%s] want [%s]\n", what, got, want);
		fails++;
	}
}

static void safe(const char *what, const char *in, int nl, const char *want)
{
	struct lg_buf b = { 0 };
	lg_buf_safe(&b, in, strlen(in), nl);
	eq(what, b.p ? b.p : "", want);
	lg_buf_free(&b);
}

int main(void)
{
	unsigned m = 0;
	char s[32];

	safe("plain", "hello", 0, "hello");
	safe("ESC and BEL", "a\x1b[2J\x07z", 0, "a^[[2J^Gz");
	safe("DEL", "a\x7f", 0, "a^?");
	safe("newline as space", "a\nb", 0, "a b");
	safe("newline as CRLF", "a\nb", 1, "a\r\nb");
	safe("newline kept", "a\nb", 2, "a\nb");
	safe("tab kept", "a\tb", 0, "a\tb");
	safe("UTF-8 kept", "caf\xc3\xa9", 0, "caf\xc3\xa9");
	safe("C1 control in UTF-8", "a\xc2\x9b" "b", 0, "a?b");
	safe("byte that is not UTF-8", "a\xff" "b", 0, "a?b");
	safe("broken sequence", "a\xe2" "b", 0, "a\xe2" "b");

	if (lg_parse_sources("utmp,procs", &m) != 0 || m != (LG_SRC_UTMP | LG_SRC_PROCS)) { puts("FAIL parse utmp,procs"); fails++; }
	if (lg_parse_sources("all", &m) != 0 || m != LG_SRC_ALL) { puts("FAIL parse all"); fails++; }
	if (lg_parse_sources("auto", &m) != 0 || m != LG_SRC_AUTO) { puts("FAIL parse auto"); fails++; }
	if (lg_parse_sources("nowhere", &m) != -EINVAL) { puts("FAIL parse bad word"); fails++; }
	if (lg_parse_sources("", &m) != -EINVAL) { puts("FAIL parse empty"); fails++; }
	eq("source names", lg_source_names(LG_SRC_UTMP | LG_SRC_PROCS, s, sizeof s), "utmp+procs");
	eq("source names, all", lg_source_names(LG_SRC_ALL, s, sizeof s), "utmp+logind+procs");
	if (lg_auto_sources() & LG_SRC_AUTO) { puts("FAIL auto resolves to real sources"); fails++; }
	if (!(lg_auto_sources() & LG_SRC_UTMP)) { puts("FAIL auto includes utmp"); fails++; }

	printf("liblogins: %d failed\n", fails);
	return fails != 0;
}
