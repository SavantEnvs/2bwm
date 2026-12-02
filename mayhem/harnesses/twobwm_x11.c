/* twobwm_x11: runs the real 2bwm (2bwm.c compiled with -Dmain=twobwm_main)
 * against a private Xvfb, and drives it from a second X client (a thread with
 * its own connection) that turns the input file into X requests: windows
 * created/mapped/configured/destroyed, properties set on them (WM_NAME,
 * WM_HINTS, _NET_WM_STATE, _NET_WM_DESKTOP, ...), ClientMessages to the root
 * (_NET_CURRENT_DESKTOP, _NET_WM_STATE, _NET_ACTIVE_WINDOW, WM_CHANGE_STATE...)
 * and SendEvent'd structure events. That is exactly the traffic another,
 * untrusted client on the display can send a window manager.
 *
 * Input: a sequence of ops, each one opcode byte followed by its arguments
 * (little endian; bytes past the end read as 0). At most MAX_OPS ops.
 *
 * Start of run: the driver maps a sentinel window and waits for its MapNotify,
 * so the ops start once 2bwm is in its event loop. End of run: the same with
 * a second sentinel, which the WM causes only after it handled every
 * earlier event (X delivers events in order). Then it sets 2bwm's sigcode,
 * as its SIGTERM handler would, and wakes the event loop; 2bwm returns from
 * run() and exits normally.
 *
 * Keyboard and pointer events (KeyPress..MotionNotify) are not sent: they are
 * the local user's input, and 2bwm's bindings execvp programs or exit/re-exec
 * the WM.
 *
 * Kept across execs: nothing. main() makes the driver's connection with
 * xfix_connect_fresh() before 2bwm starts, which waits until Xvfb has reset
 * after the previous exec's clients (no root properties, windows or atoms are
 * left), and interns the driver's atoms there, so atom ids are the same in
 * every exec. A _NET_NUMBER_OF_DESKTOPS seen later was set by this exec's 2bwm.
 *
 * If 2bwm kills the driver's client (xcb_kill_client on _NET_CLOSE_WINDOW for
 * a window without WM_DELETE_WINDOW), the driver stops 2bwm from a new
 * connection instead of syncing; see driver_lost_connection().
 *
 * Exit status: 2bwm ends with exit(sigcode). Once the driver has stopped it,
 * it sets xfix_clean_stop and the fixture's atexit handler turns that
 * exit(SIGTERM) into 0; any other exit (e.g. 2bwm's exit(1) when it cannot
 * become the WM) keeps its status. */
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xcb/xcb.h>
#include "xfixture.h"

int twobwm_main(int argc, char **argv);
extern int sigcode;   /* 2bwm.c: non-zero ends run() */

#define MAX_INPUT 8192
#define MAX_OPS   64
#define NWIN      8

static uint8_t input[MAX_INPUT];
static size_t input_len;

static const char *atom_names[] = {
	"WM_NAME", "WM_ICON_NAME", "WM_HINTS", "WM_NORMAL_HINTS", "WM_SIZE_HINTS",
	"WM_TRANSIENT_FOR", "WM_CLASS", "WM_STATE", "WM_CHANGE_STATE",
	"WM_PROTOCOLS", "WM_DELETE_WINDOW", "WM_TAKE_FOCUS", "WM_CLIENT_LEADER",
	"_NET_WM_NAME", "_NET_WM_ICON_NAME", "_NET_WM_ICON", "_NET_WM_PID",
	"_NET_WM_DESKTOP", "_NET_WM_STATE", "_NET_WM_STATE_FULLSCREEN",
	"_NET_WM_STATE_MAXIMIZED_VERT", "_NET_WM_STATE_MAXIMIZED_HORZ",
	"_NET_WM_STATE_HIDDEN", "_NET_WM_STATE_STICKY", "_NET_WM_STATE_ABOVE",
	"_NET_WM_STATE_MODAL", "_NET_WM_STATE_DEMANDS_ATTENTION",
	"_NET_WM_STATE_SKIP_TASKBAR", "_NET_WM_WINDOW_TYPE",
	"_NET_WM_WINDOW_TYPE_DOCK", "_NET_WM_WINDOW_TYPE_DESKTOP",
	"_NET_WM_WINDOW_TYPE_TOOLBAR", "_NET_WM_WINDOW_TYPE_DIALOG",
	"_NET_WM_WINDOW_TYPE_NOTIFICATION", "_NET_WM_WINDOW_TYPE_NORMAL",
	"_NET_ACTIVE_WINDOW", "_NET_CURRENT_DESKTOP", "_NET_CLOSE_WINDOW",
	"_NET_NUMBER_OF_DESKTOPS", "_NET_CLIENT_LIST", "_NET_CLIENT_LIST_STACKING",
	"_NET_SUPPORTED", "_NET_SUPPORTING_WM_CHECK", "_NET_WM_MOVERESIZE",
	"_NET_MOVERESIZE_WINDOW", "_NET_REQUEST_FRAME_EXTENTS", "_NET_WM_STRUT",
	"_NET_WM_STRUT_PARTIAL", "_NET_SHOWING_DESKTOP", "UTF8_STRING", "STRING",
	"CARDINAL", "ATOM", "WINDOW",
};
#define NATOMS (sizeof atom_names / sizeof atom_names[0])
static xcb_atom_t atoms[NATOMS];

static xcb_connection_t *c;
static xcb_window_t root;
static xcb_window_t win[NWIN];
static xcb_window_t sentinel, sentinel2;

static xcb_atom_t pick_atom(struct xfix_reader *r)
{
	uint8_t b = xr8(r);
	return b < NATOMS ? atoms[b] : (xcb_atom_t)(b - NATOMS);
}

static xcb_window_t pick_win(struct xfix_reader *r)
{
	uint8_t b = xr8(r);
	if (b < NWIN) return win[b];
	if (b == NWIN) return root;
	if (b == NWIN + 1) return xr32(r);   /* raw id */
	return win[b % NWIN];
}

/* A 32-bit value for a ClientMessage / event field. */
static uint32_t pick_val(struct xfix_reader *r)
{
	uint8_t b = xr8(r);
	switch (b & 3) {
	case 0: return xr32(r);                          /* raw */
	case 1: return win[(b >> 2) % NWIN];             /* one of our windows */
	case 2: return (b >> 2) < NATOMS ? atoms[b >> 2] : root;
	default: return (uint32_t)((int32_t)(b >> 2) - 8); /* small ints incl. -1 */
	}
}

static void send_to_root(const void *ev)
{
	if (getenv("XFIX_DEBUG")) {
		const uint8_t *e = ev;
		fprintf(stderr, "send_event type=%u fmt=%u win=%08x atom=%u d0=%d\n", e[0], e[1],
		        *(const uint32_t *)(e + 4), *(const uint32_t *)(e + 8), *(const int32_t *)(e + 12));
	}
	xcb_send_event(c, 0, root,
	               XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT |
	               XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY, (const char *)ev);
}

static void run_op(struct xfix_reader *r)
{
	uint8_t op = xr8(r) % 11;
	switch (op) {
	case 0: { /* create window in a slot */
		uint8_t s = xr8(r) % NWIN;
		int16_t x = (int16_t)xr16(r), y = (int16_t)xr16(r);
		uint16_t w = (uint16_t)(xr8(r) * 4 + 1), h = (uint16_t)(xr8(r) * 4 + 1);
		uint8_t flags = xr8(r);
		uint32_t vals[2] = { flags & 1, XCB_EVENT_MASK_STRUCTURE_NOTIFY };
		xcb_window_t parent = (flags & 2) && win[(flags >> 2) % NWIN]
		                    ? win[(flags >> 2) % NWIN] : root;
		win[s] = xcb_generate_id(c);
		xcb_create_window(c, XCB_COPY_FROM_PARENT, win[s], parent, x, y, w, h,
		                  (uint16_t)(flags >> 5), XCB_WINDOW_CLASS_INPUT_OUTPUT,
		                  XCB_COPY_FROM_PARENT,
		                  XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK, vals);
		break;
	}
	case 1: xcb_map_window(c, pick_win(r)); break;
	case 2: xcb_unmap_window(c, pick_win(r)); break;
	case 3: {
		uint8_t s = xr8(r) % NWIN;
		xcb_destroy_window(c, win[s]);
		break;
	}
	case 4: { /* configure */
		xcb_window_t w = pick_win(r);
		uint16_t mask = xr16(r) & 0x7f;
		uint32_t vals[7];
		int n = 0;
		for (int i = 0; i < 7; i++)
			if (mask & (1u << i)) {
				uint32_t v = (i == 5) ? pick_val(r) : xr32(r);  /* sibling */
				if (i == 6) v %= 5;                            /* stack mode */
				vals[n++] = v;
			}
		xcb_configure_window(c, w, mask, vals);
		break;
	}
	case 5: { /* change property */
		xcb_window_t w = pick_win(r);
		uint8_t mode = xr8(r) % 3;
		xcb_atom_t prop = pick_atom(r), type = pick_atom(r);
		static const uint8_t formats[3] = { 8, 16, 32 };
		uint8_t fmt = formats[xr8(r) % 3];
		size_t len = xr8(r);                 /* bytes of data */
		uint8_t data[256];
		for (size_t i = 0; i < len; i++) data[i] = xr8(r);
		len -= len % (fmt / 8);
		xcb_change_property(c, mode, w, prop, type, fmt,
		                    (uint32_t)(len / (fmt / 8)), data);
		break;
	}
	case 6: {
		xcb_window_t w = pick_win(r);
		xcb_delete_property(c, w, pick_atom(r));
		break;
	}
	case 7: { /* EWMH/ICCCM ClientMessage to the root */
		xcb_client_message_event_t ev;
		memset(&ev, 0, sizeof ev);
		ev.response_type = XCB_CLIENT_MESSAGE;
		ev.window = pick_win(r);
		ev.type = pick_atom(r);
		ev.format = 32;
		for (int i = 0; i < 5; i++) ev.data.data32[i] = pick_val(r);
		send_to_root(&ev);
		break;
	}
	case 8: { /* other structure/property events, SendEvent'd to the root */
		static const uint8_t types[] = {
			XCB_ENTER_NOTIFY, XCB_LEAVE_NOTIFY, XCB_FOCUS_IN, XCB_FOCUS_OUT,
			XCB_EXPOSE, XCB_VISIBILITY_NOTIFY, XCB_CREATE_NOTIFY,
			XCB_DESTROY_NOTIFY, XCB_UNMAP_NOTIFY, XCB_MAP_NOTIFY,
			XCB_MAP_REQUEST, XCB_REPARENT_NOTIFY, XCB_CONFIGURE_NOTIFY,
			XCB_CONFIGURE_REQUEST, XCB_GRAVITY_NOTIFY, XCB_RESIZE_REQUEST,
			XCB_CIRCULATE_NOTIFY, XCB_CIRCULATE_REQUEST, XCB_PROPERTY_NOTIFY,
			XCB_CLIENT_MESSAGE, XCB_MAPPING_NOTIFY,
		};
		uint32_t ev[8];
		ev[0] = types[xr8(r) % sizeof types] | (uint32_t)xr8(r) << 8;
		for (int i = 1; i < 8; i++) ev[i] = pick_val(r);
		send_to_root(ev);
		break;
	}
	case 9: { /* circulate */
		xcb_window_t w = pick_win(r);
		xcb_circulate_window(c, xr8(r) & 1, w);
		break;
	}
	case 10: { /* reparent */
		xcb_window_t w = pick_win(r), p = pick_win(r);
		xcb_reparent_window(c, w, p, (int16_t)xr16(r), (int16_t)xr16(r));
		break;
	}
	}
	/* round trip: the server has handled this op before the next one */
	free(xcb_get_input_focus_reply(c, xcb_get_input_focus(c), NULL));
}

/* Stop 2bwm as its SIGTERM handler would: set sigcode, then wake its event
 * loop with an event on cc. 2bwm returns from run() and exits normally. */
static void stop_wm(xcb_connection_t *cc)
{
	__atomic_store_n(&xfix_clean_stop, SIGTERM, __ATOMIC_SEQ_CST);
	__atomic_store_n(&sigcode, SIGTERM, __ATOMIC_SEQ_CST);
	xcb_client_message_event_t wake;
	memset(&wake, 0, sizeof wake);
	wake.response_type = XCB_CLIENT_MESSAGE;
	wake.window = root;
	wake.format = 32;
	xcb_send_event(cc, 0, root,
	               XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT |
	               XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY, (const char *)&wake);
	free(xcb_get_input_focus_reply(cc, xcb_get_input_focus(cc), NULL));
}

/* The driver's connection was closed. That is the WM's own doing: on
 * _NET_CLOSE_WINDOW (or its delete binding) for a window without
 * WM_DELETE_WINDOW, 2bwm calls xcb_kill_client, which disconnects the client
 * that owns the window, i.e. this driver. It is legitimate WM behaviour, not a
 * fault: stop 2bwm from a new connection. If none can be made, the server is
 * gone because the process is exiting (the fixture's atexit handler kills
 * Xvfb); let that exit, with its own status, end the run. */
static void driver_lost_connection(void)
{
	xcb_connection_t *c2 = xcb_connect(NULL, NULL);
	if (!xcb_connection_has_error(c2))
		stop_wm(c2);    /* c2 stays open until the process exits */
	for (;;) pause();
}

/* Map w and wait for its MapNotify. The WM maps it while handling its
 * MapRequest, i.e. after every event queued before it, from inside run(). */
static void wm_sync(xcb_window_t w)
{
	xcb_map_window(c, w);
	xcb_flush(c);
	for (;;) {
		xcb_generic_event_t *ev = xcb_wait_for_event(c);
		if (!ev) driver_lost_connection();
		int done = (ev->response_type & 0x7f) == XCB_MAP_NOTIFY &&
		           ((xcb_map_notify_event_t *)ev)->window == w;
		free(ev);
		if (done) break;
	}
}

static int root_has_supported(xcb_atom_t supported)
{
	xcb_get_property_reply_t *rep = xcb_get_property_reply(c,
	    xcb_get_property(c, 0, root, supported, XCB_GET_PROPERTY_TYPE_ANY, 0, 1),
	    NULL);
	int ok = rep && rep->type != XCB_NONE;
	free(rep);
	return ok;
}

static void *driver(void *arg)
{
	(void)arg;
	/* Wait for the WM to own the root: setup() sets _NET_NUMBER_OF_DESKTOPS
	 * after it selected SubstructureRedirect on it. */
	uint32_t pmask = XCB_EVENT_MASK_PROPERTY_CHANGE;
	xcb_change_window_attributes(c, root, XCB_CW_EVENT_MASK, &pmask);
	xcb_atom_t supported = atoms[38];  /* _NET_NUMBER_OF_DESKTOPS */
	while (!root_has_supported(supported)) {
		xcb_generic_event_t *ev = xcb_wait_for_event(c);
		if (!ev) driver_lost_connection();
		free(ev);
	}
	pmask = 0;
	xcb_change_window_attributes(c, root, XCB_CW_EVENT_MASK, &pmask);

	uint32_t svals[2] = { 0, XCB_EVENT_MASK_STRUCTURE_NOTIFY };
	sentinel = xcb_generate_id(c);
	xcb_create_window(c, XCB_COPY_FROM_PARENT, sentinel, root, 0, 0, 10, 10, 0,
	                  XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT,
	                  XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK, svals);
	sentinel2 = xcb_generate_id(c);
	xcb_create_window(c, XCB_COPY_FROM_PARENT, sentinel2, root, 0, 0, 10, 10, 0,
	                  XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT,
	                  XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK, svals);
	/* setup() is done and run() has started (and cleared sigcode). */
	wm_sync(sentinel);
	for (int i = 0; i < NWIN; i++) win[i] = XCB_NONE;

	struct xfix_reader r = { input, input_len, 0 };
	for (int n = 0; n < MAX_OPS && !xr_done(&r); n++)
		run_op(&r);

	/* Sync with the WM: it maps the sentinel once it gets to its MapRequest. */
	wm_sync(sentinel2);
	stop_wm(c);
	return NULL;
}

int main(int argc, char **argv)
{
	if (argc < 2) { fprintf(stderr, "usage: %s <input>\n", argv[0]); return 2; }
	xfix_start_server();
#ifdef __AFL_HAVE_MANUAL_CONTROL
	__AFL_INIT();
#endif
	input_len = xfix_read_input(argv[1], input, sizeof input);

	/* The driver's connection, made before 2bwm runs, on a freshly reset server. */
	c = xfix_connect_fresh();
	root = xcb_setup_roots_iterator(xcb_get_setup(c)).data->root;
	xcb_intern_atom_cookie_t ck[NATOMS];
	for (size_t i = 0; i < NATOMS; i++)
		ck[i] = xcb_intern_atom(c, 0, (uint16_t)strlen(atom_names[i]), atom_names[i]);
	for (size_t i = 0; i < NATOMS; i++) {
		xcb_intern_atom_reply_t *rep = xcb_intern_atom_reply(c, ck[i], NULL);
		atoms[i] = rep ? rep->atom : XCB_NONE;
		free(rep);
	}

	pthread_t t;
	if (pthread_create(&t, NULL, driver, NULL) != 0) abort();
	char *wm_argv[] = { "2bwm", NULL };
	return twobwm_main(1, wm_argv);
}
