/*
 * msg - send a message box to the users of a Windows machine.
 *
 * A stand-in for msg.exe, which Windows Home editions do not ship.  msg.exe is only a thin wrapper
 * around WTSSendMessage, and that API is in every edition, so this does the same job with the same
 * command line (plus a few extras), for wall2 -G or by hand:
 *
 *   msg {USERNAME | SESSIONNAME | SESSIONID | @FILE | *} [/SERVER:name] [/TIME:seconds] [/V] [/W] [MESSAGE]
 *
 *   USERNAME     every session of that user (DOMAIN\user is accepted)
 *   SESSIONNAME  a session by name (Console, rdp-tcp#0 ...)
 *   SESSIONID    a session by number
 *   @FILE        a file with one of the above per line
 *   *            every session that has a user
 *   /SERVER:     another machine (default: this one)
 *   /TIME:       seconds the box stays up (default 60); 0 = until it is clicked
 *   /V           say what is being sent where
 *   /W           wait until the user clicks OK (or the time is up)
 *   MESSAGE      the text; with none, it is read from standard input
 *
 * Extras: /L lists the sessions that would get the message and sends nothing; --help, --version.
 * Showing a box in another user's session takes an administrator, as with msg.exe.
 *
 * Build (Cygwin):  gcc -O2 -Wall -Wextra -o msg msg.c -lwtsapi32
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wtsapi32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define VERSION        "0.1"
#define DEF_TIME       60
#define MAX_CHARS      4096

struct sess { DWORD id; WCHAR name[64]; WTS_CONNECTSTATE_CLASS state; WCHAR user[128]; };

static struct sess *sessions;
static DWORD nsessions;
static int verbose;

static WCHAR *to_w(const char *s)
{
	int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
	WCHAR *w = malloc((size_t)(n > 0 ? n : 1) * sizeof *w);
	if (!w)
		exit(1);
	if (n <= 0 || !MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n))
		w[0] = 0;
	return w;
}

static const char *to_u8(const WCHAR *w)
{
	static char buf[4][512];
	static int k;
	char *b = buf[k++ & 3];
	if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, b, 512, NULL, NULL))
		b[0] = '\0';
	return b;
}

static void win_error(DWORD code)
{
	char text[256] = "";
	DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0, text, sizeof text, NULL);
	while (n && (text[n - 1] == '\r' || text[n - 1] == '\n' || text[n - 1] == ' '))
		text[--n] = '\0';
	fprintf(stderr, "Error [%lu]:%s\n", (unsigned long)code, text);
}

static void usage(FILE *to)
{
	fprintf(to,
"Send a message to a user of this machine, in a message box (a msg.exe for Windows Home).\n"
"\n"
"msg {username | sessionname | sessionid | @filename | *} [/SERVER:servername]\n"
"    [/TIME:seconds] [/V] [/W] [/L] [message]\n"
"\n"
"  username        every session of that user\n"
"  sessionname     the session of that name (Console, rdp-tcp#0 ...)\n"
"  sessionid       the session of that number\n"
"  @filename       a file listing the above, one per line\n"
"  *               every session that has a user\n"
"  /SERVER:name    another server (default: this machine)\n"
"  /TIME:seconds   how long the box stays up (default %d; 0 = until clicked)\n"
"  /V              verbose: say what is sent where\n"
"  /W              wait for the user to click OK (or the time to run out)\n"
"  /L              list the sessions that would get the message; send nothing\n"
"  message         the text; if none, it is read from standard input\n", DEF_TIME);
}

static int is_all_digits(const WCHAR *s)
{
	if (!*s)
		return 0;
	for (; *s; s++)
		if (*s < L'0' || *s > L'9')
			return 0;
	return 1;
}

static DWORD w_number(const WCHAR *s)
{
	DWORD v = 0;
	for (; *s >= L'0' && *s <= L'9'; s++)
		v = v * 10 + (DWORD)(*s - L'0');
	return v;
}

/* the part after the last backslash, or NULL */
static const WCHAR *w_after_backslash(const WCHAR *s)
{
	const WCHAR *last = NULL;
	for (; *s; s++)
		if (*s == L'\\')
			last = s + 1;
	return last;
}

static int matches(const struct sess *s, const WCHAR *t)
{
	const WCHAR *bs;
	if (!lstrcmpW(t, L"*"))
		return s->user[0] && (s->state == WTSActive || s->state == WTSConnected);
	if (is_all_digits(t))
		return s->id == w_number(t);
	if (!lstrcmpiW(s->name, t))
		return 1;
	bs = w_after_backslash(t);		/* DOMAIN\user: the session list holds the user name alone */
	return s->user[0] && (!lstrcmpiW(s->user, t) || (bs && !lstrcmpiW(s->user, bs)));
}

static void load_sessions(HANDLE server)
{
	PWTS_SESSION_INFOW si = NULL;
	DWORD n = 0;

	if (!WTSEnumerateSessionsW(server, 0, 1, &si, &n)) {
		win_error(GetLastError());
		exit(1);
	}
	sessions = calloc(n ? n : 1, sizeof *sessions);
	if (!sessions)
		exit(1);
	for (DWORD i = 0; i < n; i++) {
		LPWSTR user = NULL;
		DWORD len = 0;
		sessions[i].id = si[i].SessionId;
		sessions[i].state = si[i].State;
		lstrcpynW(sessions[i].name, si[i].pWinStationName ? si[i].pWinStationName : L"", 64);
		if (WTSQuerySessionInformationW(server, si[i].SessionId, WTSUserName, &user, &len) && user) {
			lstrcpynW(sessions[i].user, user, 128);
			WTSFreeMemory(user);
		}
	}
	nsessions = n;
	WTSFreeMemory(si);
}

/* the session numbers picked so far, without repeats */
static DWORD *picked;
static size_t npicked;

static int pick(const WCHAR *target)
{
	int found = 0;
	for (DWORD i = 0; i < nsessions; i++) {
		size_t k;
		if (!matches(&sessions[i], target))
			continue;
		found = 1;
		for (k = 0; k < npicked && picked[k] != i; k++)
			;
		if (k == npicked) {
			picked = realloc(picked, (npicked + 1) * sizeof *picked);
			if (!picked)
				exit(1);
			picked[npicked++] = i;
		}
	}
	return found;
}

static int pick_target(const char *target)
{
	if (target[0] == '@') {
		FILE *f = fopen(target + 1, "r");
		char line[256];
		int ok = 1;
		if (!f) {
			fprintf(stderr, "msg: %s: cannot open\n", target + 1);
			return 0;
		}
		while (fgets(line, sizeof line, f)) {
			WCHAR *w;
			line[strcspn(line, "\r\n")] = '\0';
			if (!line[0])
				continue;
			w = to_w(line);
			if (!pick(w)) {
				win_error(ERROR_NOT_FOUND);
				ok = 0;
			}
			free(w);
		}
		fclose(f);
		return ok;
	} else {
		WCHAR *w = to_w(target);
		int ok = pick(w);
		free(w);
		if (!ok)
			win_error(ERROR_NOT_FOUND);
		return ok;
	}
}

static const char *state_name(WTS_CONNECTSTATE_CLASS s)
{
	switch (s) {
	case WTSActive: return "active";
	case WTSConnected: return "connected";
	case WTSDisconnected: return "disconnected";
	case WTSListen: return "listen";
	default: return "other";
	}
}

int main(int argc, char **argv)
{
	const char *target = NULL, *server = NULL;
	char *text = NULL;
	size_t tlen = 0;
	long seconds = DEF_TIME;
	int wait = 0, list = 0, rc = 0, i;
	HANDLE hserver = WTS_CURRENT_SERVER_HANDLE;
	WCHAR *wtext, title[256];
	SYSTEMTIME now;

	for (i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (!strcmp(a, "/?") || !strcmp(a, "-?") || !strcmp(a, "--help")) {
			usage(stdout);
			return 0;
		} else if (!strcmp(a, "--version")) {
			printf("msg (net-utils) " VERSION "\n");
			return 0;
		} else if (!strncasecmp(a, "/SERVER:", 8)) {
			server = a + 8;
		} else if (!strncasecmp(a, "/TIME:", 6)) {
			char *end;
			seconds = strtol(a + 6, &end, 10);
			if (!a[6] || *end || seconds < 0 || seconds > 86400) {
				fprintf(stderr, "msg: invalid /TIME value '%s'\n", a + 6);
				return 1;
			}
		} else if (!strcasecmp(a, "/V")) {
			verbose = 1;
		} else if (!strcasecmp(a, "/W")) {
			wait = 1;
		} else if (!strcasecmp(a, "/L")) {
			list = 1;
		} else if (!target) {
			target = a;
		} else {	/* the rest is the message, words joined by a space */
			size_t n = strlen(a);
			text = realloc(text, tlen + n + 2);
			if (!text)
				return 1;
			if (tlen)
				text[tlen++] = ' ';
			memcpy(text + tlen, a, n + 1);
			tlen += n;
		}
	}
	if (!target) {
		usage(stderr);
		return 1;
	}

	if (server && *server) {
		WCHAR *ws = to_w(server);
		hserver = WTSOpenServerW(ws);
		free(ws);
		if (!hserver) {
			win_error(GetLastError());
			return 1;
		}
	}
	load_sessions(hserver);
	if (!pick_target(target))
		return 1;

	if (list) {
		for (size_t k = 0; k < npicked; k++) {
			struct sess *s = &sessions[picked[k]];
			printf("%-8lu %-16s %-12s %s\n", (unsigned long)s->id, to_u8(s->name), state_name(s->state), to_u8(s->user));
		}
		return 0;
	}

	if (!text) {			/* no message on the command line: standard input */
		char chunk[1024];
		size_t n;
		if (isatty(STDIN_FILENO))
			fprintf(stderr, "Enter your message, end with Ctrl-Z / Ctrl-D:\n");
		while ((n = fread(chunk, 1, sizeof chunk, stdin)) > 0) {
			text = realloc(text, tlen + n + 1);
			if (!text)
				return 1;
			memcpy(text + tlen, chunk, n);
			tlen += n;
			text[tlen] = '\0';
		}
		while (tlen && (text[tlen - 1] == '\n' || text[tlen - 1] == '\r'))
			text[--tlen] = '\0';
	}
	if (!text || !tlen) {
		fprintf(stderr, "msg: no message\n");
		return 1;
	}
	wtext = to_w(text);
	if (lstrlenW(wtext) > MAX_CHARS) {
		fprintf(stderr, "msg: message too long (more than %d characters)\n", MAX_CHARS);
		return 1;
	}

	/* the title: "Message from USER on HOST HH:MM" */
	{
		WCHAR host[MAX_COMPUTERNAME_LENGTH + 1] = L"", name[128] = L"";
		DWORD hl = MAX_COMPUTERNAME_LENGTH + 1, nl = 128;
		GetComputerNameW(host, &hl);
		GetUserNameW(name, &nl);
		GetLocalTime(&now);
		wsprintfW(title, L"Message from %s on %s %02d:%02d", name[0] ? name : L"?", host, now.wHour, now.wMinute);
	}

	for (size_t k = 0; k < npicked; k++) {
		struct sess *s = &sessions[picked[k]];
		DWORD response = 0;
		if (verbose)
			printf("Sending message to session %s, display time %ld\n", to_u8(s->name), seconds);
		if (!WTSSendMessageW(hserver, s->id, title, (DWORD)(lstrlenW(title) * sizeof(WCHAR)), wtext,
				     (DWORD)(lstrlenW(wtext) * sizeof(WCHAR)), MB_OK | MB_ICONINFORMATION,
				     (DWORD)seconds, &response, wait)) {
			win_error(GetLastError());
			rc = 1;
		} else if (verbose && wait) {
			printf("Response from session %s: %s\n", to_u8(s->name), response == IDOK ? "OK" : response == IDTIMEOUT ? "timeout" : "other");
		}
	}
	if (hserver != WTS_CURRENT_SERVER_HANDLE)
		WTSCloseServer(hserver);
	return rc;
}
