/* Shared fixture for the 2bwm X11 harnesses: a private Xvfb plus an input
 * reader. The server is started once per process (before __AFL_INIT, so an AFL
 * fork server keeps one server for all its children); Xvfb resets itself when
 * its last client disconnects. That reset is asynchronous to the next fork, so
 * each exec first calls xfix_connect_fresh(), which waits for it.            */
#ifndef XFIXTURE_H
#define XFIXTURE_H
#include <stddef.h>
#include <stdint.h>
#include <xcb/xcb.h>

/* Start Xvfb on a free display (-displayfd), set $DISPLAY, register an atexit
 * handler that kills the server (only in the process that started it). The
 * exit status is kept unless the harness set xfix_clean_stop (it stopped the
 * program under test itself), then it is 0. Exits 1 if the server cannot be
 * started. */
void xfix_start_server(void);
extern int xfix_clean_stop;

/* Connect to the fixture's server once it has reset since the previous exec
 * (no clients, properties or atoms left from it); marks the new generation.
 * Exits 1 if the server does not reset within ~5 s. */
xcb_connection_t *xfix_connect_fresh(void);

/* Read the whole input file (at most max bytes). */
size_t xfix_read_input(const char *path, uint8_t *buf, size_t max);

struct xfix_reader { const uint8_t *p; size_t n, off; };
uint8_t  xr8(struct xfix_reader *r);
uint16_t xr16(struct xfix_reader *r);
uint32_t xr32(struct xfix_reader *r);
int      xr_done(const struct xfix_reader *r);
#endif
