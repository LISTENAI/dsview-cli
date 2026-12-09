/*
 * Windows stand-in for libusb_get_pollfds().
 *
 * The libusb 1.x Windows backend has no pollable file descriptors, so
 * libusb_get_pollfds() returns NULL there. The DSL driver in
 * DSView/libsigrok4DSL/hardware/DSL/dslogic.c walks that array
 * unconditionally:
 *
 *     lupfd = libusb_get_pollfds(drvc->sr_ctx->libusb_ctx);
 *     for (i = 0; lupfd[i]; i++);
 *
 * which dereferences NULL and kills the capture runtime inside
 * dev_acquisition_start() as soon as a DSLogic device is armed. The upstream
 * libsigrok sources never grew a Windows branch for this, because the official
 * DSView application links a libusb that hands back ready-made descriptors.
 *
 * Windows has a workable substitute: GPollFD.fd carries a full pointer-sized
 * value on 64-bit and g_poll() passes it straight to WaitForMultipleObjectsEx(),
 * so a waitable kernel object registered as a session source behaves like the
 * "dummy source" libsigrok already understands (session.c: fd == -1 means
 * freewheel over the source). We hand the driver a manual-reset event that is
 * never signalled, which makes every g_poll() wait time out after
 * dsl_get_timeout() milliseconds; the timeout callback is receive_data(), and
 * that function drives libusb_handle_events_timeout_completed() itself, so the
 * transfers are drained either way. This is the shape the official Windows
 * build relies on, minus the fd == -1 bookkeeping that leaves remove_sources()
 * (dslogic.c:1315) walking past the end of the array and frees the pollfd array
 * twice at teardown.
 *
 * The array is malloc()ed and returned through the normal libusb API because
 * dslogic.c releases it with free(); the event object lives for the whole
 * process, so no handle is created per capture.
 */

#include <libusb.h>
#include <windows.h>

#include <limits.h>
#include <stdlib.h>

static INIT_ONCE g_event_once = INIT_ONCE_STATIC_INIT;
static HANDLE g_timeout_event = NULL;

static BOOL CALLBACK create_timeout_event(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
	(void)once;
	(void)parameter;
	(void)context;

	/*
	 * Manual-reset and never set: its only job is to make g_poll() wait for
	 * the timeout. libsigrok polls pollfd->fd as a HANDLE, so the value has
	 * to survive the trip through the GPollFD integer field.
	 */
	g_timeout_event = CreateEventW(NULL, TRUE, FALSE, NULL);
	return TRUE;
}

const struct libusb_pollfd ** LIBUSB_CALL
libusb_get_pollfds(struct libusb_context *ctx)
{
	const struct libusb_pollfd **table;
	struct libusb_pollfd *pollfd;
	int fd;

	(void)ctx;

	if (!InitOnceExecuteOnce(&g_event_once, create_timeout_event, NULL, NULL))
		return NULL;
	if (g_timeout_event == NULL)
		return NULL;

	fd = (int)(intptr_t)g_timeout_event;
	if ((HANDLE)(intptr_t)fd != g_timeout_event)
		return NULL;

	/*
	 * One block holds the NULL-terminated table plus the single pollfd it
	 * points at, because callers free() the table alone.
	 */
	table = malloc(2 * sizeof(*table) + sizeof(*pollfd));
	if (table == NULL)
		return NULL;

	pollfd = (struct libusb_pollfd *)(table + 2);
	pollfd->fd = fd;
	pollfd->events = 0;

	table[0] = pollfd;
	table[1] = NULL;
	return table;
}
