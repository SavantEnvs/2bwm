/* hidden_x11: runs 2bwm's `hidden` tool (hidden.c compiled with
 * -Dmain=hidden_main) against a private Xvfb on which the input file first
 * created top-level windows with arbitrary WM_STATE, _NET_WM_STATE, WM_NAME
 * and WM_ICON_NAME properties (any type, format and length) -- what any other
 * client on the display can set. `hidden` walks the root's children and prints
 * the hidden ones.
 *
 * Input: byte 0 picks the flags (none, -c, -i, -c -i); then up to MAX_WIN
 * windows, each: flags byte (bit0 override_redirect, bit1 map it), then up to
 * 4 properties: [count byte] then per property: atom index, type index, format
 * index, length byte, data. Bytes past the end read as 0. The setup connection
 * stays open while hidden runs, so the windows exist. Kept across execs:
 * nothing: the setup connection is made with xfix_connect_fresh(), which waits
 * until Xvfb has reset after the previous exec's clients went away. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xcb/xcb.h>
#include "xfixture.h"

int hidden_main(int argc, char **argv);

#define MAX_INPUT 8192
#define MAX_WIN 8

static const char *names[] = {
	"WM_STATE", "_NET_WM_STATE", "WM_NAME", "WM_ICON_NAME",
	"_NET_WM_STATE_HIDDEN", "STRING", "UTF8_STRING", "COMPOUND_TEXT",
	"CARDINAL", "ATOM", "WINDOW", "_NET_WM_NAME",
};
#define NATOMS (sizeof names / sizeof names[0])

int main(int argc, char **argv)
{
	static uint8_t input[MAX_INPUT];
	if (argc < 2) { fprintf(stderr, "usage: %s <input>\n", argv[0]); return 2; }
	xfix_start_server();
#ifdef __AFL_HAVE_MANUAL_CONTROL
	__AFL_INIT();
#endif
	struct xfix_reader r = { input, xfix_read_input(argv[1], input, sizeof input), 0 };

	xcb_connection_t *c = xfix_connect_fresh();
	xcb_window_t root = xcb_setup_roots_iterator(xcb_get_setup(c)).data->root;
	xcb_atom_t atoms[NATOMS];
	for (size_t i = 0; i < NATOMS; i++) {
		xcb_intern_atom_reply_t *rep = xcb_intern_atom_reply(c,
		    xcb_intern_atom(c, 0, (uint16_t)strlen(names[i]), names[i]), NULL);
		atoms[i] = rep ? rep->atom : XCB_NONE;
		free(rep);
	}

	uint8_t mode = xr8(&r);
	for (int w = 0; w < MAX_WIN && !xr_done(&r); w++) {
		uint8_t flags = xr8(&r);
		uint32_t ovr = flags & 1;
		xcb_window_t id = xcb_generate_id(c);
		xcb_create_window(c, XCB_COPY_FROM_PARENT, id, root, 0, 0, 10, 10, 0,
		                  XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT,
		                  XCB_CW_OVERRIDE_REDIRECT, &ovr);
		int nprop = xr8(&r) % 5;
		for (int p = 0; p < nprop; p++) {
			uint8_t a = xr8(&r), t = xr8(&r);
			xcb_atom_t prop = a < NATOMS ? atoms[a] : (xcb_atom_t)(a - NATOMS + 1);
			xcb_atom_t type = t < NATOMS ? atoms[t] : (xcb_atom_t)(t - NATOMS);
			static const uint8_t formats[3] = { 8, 16, 32 };
			uint8_t fmt = formats[xr8(&r) % 3];
			size_t len = xr8(&r);
			uint8_t data[256];
			for (size_t i = 0; i < len; i++) data[i] = xr8(&r);
			len -= len % (fmt / 8);
			xcb_change_property(c, XCB_PROP_MODE_REPLACE, id, prop, type, fmt,
			                    (uint32_t)(len / (fmt / 8)), data);
		}
		if (flags & 2) xcb_map_window(c, id);
	}
	free(xcb_get_input_focus_reply(c, xcb_get_input_focus(c), NULL));

	char *hargv[4] = { "hidden", NULL, NULL, NULL };
	int hargc = 1;
	if (mode & 1) hargv[hargc++] = "-c";
	if (mode & 2) hargv[hargc++] = "-i";
	return hidden_main(hargc, hargv);
}
