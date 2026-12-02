#define _GNU_SOURCE
#include "xfixture.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <xcb/xcb.h>

static pid_t xvfb_pid = -1;
static pid_t owner_pid = -1;
int xfix_clean_stop;

static void xfix_atexit(void)
{
	if (xvfb_pid > 0 && getpid() == owner_pid) {
		kill(xvfb_pid, SIGKILL);
		waitpid(xvfb_pid, NULL, 0);
	}
	/* A harness that stopped the program under test itself sets
	 * xfix_clean_stop; that end of run is success. Every other exit keeps
	 * its status. Crashes never get here. */
	if (__atomic_load_n(&xfix_clean_stop, __ATOMIC_SEQ_CST))
		_exit(0);
}

void xfix_start_server(void)
{
	int fds[2];
	if (getenv("XFIX_DISPLAY")) {       /* reuse a server (debugging) */
		setenv("DISPLAY", getenv("XFIX_DISPLAY"), 1);
		atexit(xfix_atexit);
		return;
	}
	if (pipe(fds) != 0) { perror("pipe"); exit(1); }
	pid_t parent = getpid();
	pid_t pid = fork();
	if (pid < 0) { perror("fork"); exit(1); }
	if (pid == 0) {
		char fdstr[16];
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		if (getppid() != parent) _exit(1);
		close(fds[0]);
		snprintf(fdstr, sizeof fdstr, "%d", fds[1]);
		int devnull = open("/dev/null", O_RDWR);
		if (devnull >= 0) { dup2(devnull, 0); dup2(devnull, 1); dup2(devnull, 2); }
		execlp("Xvfb", "Xvfb", "-displayfd", fdstr, "-nolisten", "tcp",
		       "-screen", "0", "1024x768x24", "-ac", (char *)NULL);
		_exit(127);
	}
	close(fds[1]);
	char buf[32];
	size_t n = 0;
	while (n < sizeof buf - 1) {
		ssize_t k = read(fds[0], buf + n, sizeof buf - 1 - n);
		if (k < 0 && errno == EINTR) continue;
		if (k <= 0) break;
		n += (size_t)k;
		if (memchr(buf, '\n', n)) break;
	}
	close(fds[0]);
	buf[n] = 0;
	if (n == 0 || buf[0] < '0' || buf[0] > '9') {
		fprintf(stderr, "xfixture: Xvfb did not report a display\n");
		exit(1);
	}
	char disp[40];
	snprintf(disp, sizeof disp, ":%d", atoi(buf));
	setenv("DISPLAY", disp, 1);
	xvfb_pid = pid;
	owner_pid = getpid();
	atexit(xfix_atexit);
}

/* Name of an atom only the fixture interns. Atoms live until the server
 * resets, so if it already exists a client of the previous exec is still
 * connected (or its EOF is not handled yet) and the server has not reset. */
#define XFIX_MARK "_XFIX_EXEC_MARK"

static int mark_exists(xcb_connection_t *c)
{
	xcb_intern_atom_reply_t *rep = xcb_intern_atom_reply(c,
	    xcb_intern_atom(c, 1, (uint16_t)strlen(XFIX_MARK), XFIX_MARK), NULL);
	int exists = !rep || rep->atom != XCB_NONE;
	free(rep);
	return exists;
}

xcb_connection_t *xfix_connect_fresh(void)
{
	/* Up to ~5 s: each failed try disconnects, so once the previous exec's
	 * clients are gone the server reaches 0 clients and resets. */
	for (int tries = 0; tries < 1000; tries++) {
		xcb_connection_t *c = xcb_connect(NULL, NULL);
		if (xcb_connection_has_error(c)) {
			fprintf(stderr, "xfixture: cannot connect to X\n");
			exit(1);
		}
		if (xvfb_pid <= 0 || !mark_exists(c)) {   /* XFIX_DISPLAY: no check */
			xcb_intern_atom_reply_t *rep = xcb_intern_atom_reply(c,
			    xcb_intern_atom(c, 0, (uint16_t)strlen(XFIX_MARK), XFIX_MARK), NULL);
			free(rep);
			return c;
		}
		xcb_disconnect(c);
		struct timespec ts = { 0, 5 * 1000 * 1000 };
		nanosleep(&ts, NULL);
	}
	fprintf(stderr, "xfixture: X server did not reset between execs\n");
	exit(1);
}

size_t xfix_read_input(const char *path, uint8_t *buf, size_t max)
{
	FILE *f = fopen(path, "rb");
	if (!f) { perror(path); _exit(1); }
	size_t n = fread(buf, 1, max, f);
	fclose(f);
	return n;
}

uint8_t xr8(struct xfix_reader *r)
{
	return r->off < r->n ? r->p[r->off++] : 0;
}
uint16_t xr16(struct xfix_reader *r)
{
	uint16_t v = xr8(r);
	return (uint16_t)(v | (uint16_t)xr8(r) << 8);
}
uint32_t xr32(struct xfix_reader *r)
{
	uint32_t v = xr16(r);
	return v | (uint32_t)xr16(r) << 16;
}
int xr_done(const struct xfix_reader *r) { return r->off >= r->n; }
