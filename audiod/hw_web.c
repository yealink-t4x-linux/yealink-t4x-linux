// SPDX-License-Identifier: AGPL-3.0-or-later
/* t48-audiod's emulator backend: the loudspeaker and microphone over a Unix
 * socket, for an emulator on a PC (docs/emu-protocol.md). Chosen with
 * --backend web:SOCKET; built only when EMU=1 (the default on a PC, never for
 * the phone).
 *
 * The socket carries raw 16 kHz mono 16-bit little-endian samples both ways:
 * what the loudspeaker plays out, what the microphone hears in. A timerfd is
 * the clock, as in the null backend; the emulator's own clock is absorbed by a
 * small buffer here and a jitter buffer on its side.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include "dsp.h"
#include "hw.h"

#define RING (SRATE / 2)          /* half a second of microphone */
#define MIC_MAX (SRATE / 4)       /* more than this waiting: the browser runs fast, drop down to... */
#define MIC_KEEP (SRATE * 6 / 100) /* ...60 ms */

struct hw_web {
	struct hw hw;
	int tfd, lfd, cfd;
	unsigned due;
	int16_t ring[RING];
	unsigned r, n;                 /* where the oldest sample is, how many */
	unsigned char odd; int has_odd; /* half a sample read */
	unsigned char pend[FRAME * 2]; /* the end of a loudspeaker frame not yet sent */
	size_t pend_len, pend_off;
};

static void drop(struct hw_web *w)
{
	if (w->cfd >= 0)
		close(w->cfd);
	w->cfd = -1;
	w->has_odd = 0;
	w->pend_len = w->pend_off = 0;
}

static void put_sample(struct hw_web *w, int16_t s)
{
	if (w->n == RING) {
		w->r = (w->r + 1) % RING;
		w->n--;
	}
	w->ring[(w->r + w->n) % RING] = s;
	w->n++;
}

/* accept the emulator, read what the microphone sent */
static void service(struct hw_web *w)
{
	int c;
	unsigned char b[4096];

	while ((c = accept4(w->lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC)) >= 0) {
		drop(w);
		w->cfd = c;
		fprintf(stderr, "t48-audiod: web: connected\n");
	}
	while (w->cfd >= 0) {
		ssize_t k = recv(w->cfd, b, sizeof b, MSG_DONTWAIT);
		if (k == 0 || (k < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
			fprintf(stderr, "t48-audiod: web: disconnected\n");
			drop(w);
			return;
		}
		if (k < 0)
			return;
		ssize_t i = 0;
		if (w->has_odd) {
			put_sample(w, (int16_t)(w->odd | b[0] << 8));
			w->has_odd = 0;
			i = 1;
		}
		for (; i + 1 < k; i += 2)
			put_sample(w, (int16_t)(b[i] | b[i + 1] << 8));
		if (i < k) {
			w->odd = b[i];
			w->has_odd = 1;
		}
	}
}

static int web_start(struct hw *hw, const struct route *r)
{
	struct hw_web *w = (struct hw_web *)hw;
	struct itimerspec its = { { 0, FRAME_MS * 1000000L }, { 0, FRAME_MS * 1000000L } };

	(void)r;
	if (w->tfd >= 0)
		return 0;	/* a route change: the browser has one output, keep going */
	service(w);
	w->n = 0;		/* what came while stopped is stale */
	w->tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
	if (w->tfd < 0 || timerfd_settime(w->tfd, 0, &its, 0) < 0) {
		perror("t48-audiod: timerfd");
		return -1;
	}
	w->due = 0;
	return 0;
}

static void web_stop(struct hw *hw)
{
	struct hw_web *w = (struct hw_web *)hw;
	if (w->tfd >= 0)
		close(w->tfd);
	w->tfd = -1;
}

static int web_tick_fd(struct hw *hw)
{
	return ((struct hw_web *)hw)->tfd;
}

static int web_capture(struct hw *hw, int16_t *mic)
{
	struct hw_web *w = (struct hw_web *)hw;
	uint64_t expired;
	int i;

	if (w->tfd < 0)
		return -1;
	if (!w->due && read(w->tfd, &expired, sizeof(expired)) == sizeof(expired)) {
		if (expired > 5) {
			hw->cap_xruns++;
			expired = 1;
		}
		w->due = (unsigned)expired;
	}
	if (!w->due)
		return 0;
	w->due--;
	service(w);
	if (w->n > MIC_MAX) {
		unsigned skip = w->n - MIC_KEEP;
		w->r = (w->r + skip) % RING;
		w->n -= skip;
		hw->cap_xruns++;
	}
	if (w->n >= FRAME) {
		for (i = 0; i < FRAME; i++) {
			mic[i] = w->ring[w->r];
			w->r = (w->r + 1) % RING;
		}
		w->n -= FRAME;
	} else {
		memset(mic, 0, FRAME * sizeof(int16_t));
	}
	return 1;
}

static void web_playback(struct hw *hw, const int16_t *spk)
{
	struct hw_web *w = (struct hw_web *)hw;
	ssize_t k;

	if (w->cfd < 0)
		return;
	/* finish the last frame first, so the stream stays whole samples */
	while (w->pend_off < w->pend_len) {
		k = send(w->cfd, w->pend + w->pend_off, w->pend_len - w->pend_off, MSG_NOSIGNAL | MSG_DONTWAIT);
		if (k > 0) {
			w->pend_off += (size_t)k;
			continue;
		}
		if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
			hw->play_dropped++;
			return;
		}
		drop(w);
		return;
	}
	k = send(w->cfd, spk, FRAME * sizeof(int16_t), MSG_NOSIGNAL | MSG_DONTWAIT);
	if (k < 0) {
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
			hw->play_dropped++;
		else
			drop(w);
		return;
	}
	w->pend_len = w->pend_off = 0;
	if ((size_t)k < FRAME * sizeof(int16_t)) {
		w->pend_len = FRAME * sizeof(int16_t) - (size_t)k;
		memcpy(w->pend, (const unsigned char *)spk + k, w->pend_len);
	}
}

static void web_destroy(struct hw *hw)
{
	struct hw_web *w = (struct hw_web *)hw;
	web_stop(hw);
	drop(w);
	if (w->lfd >= 0)
		close(w->lfd);
	free(w);
}

struct hw *hw_web_new(const char *path)
{
	struct hw_web *w = calloc(1, sizeof(*w));
	struct sockaddr_un a = { .sun_family = AF_UNIX };

	if (!w)
		return 0;
	if (strlen(path) >= sizeof(a.sun_path)) {
		fprintf(stderr, "t48-audiod: web: socket path too long\n");
		free(w);
		return 0;
	}
	strcpy(a.sun_path, path);
	w->tfd = w->cfd = -1;
	unlink(path);
	w->lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (w->lfd < 0 || bind(w->lfd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(w->lfd, 2) < 0) {
		perror(path);
		if (w->lfd >= 0)
			close(w->lfd);
		free(w);
		return 0;
	}
	w->hw.name = "web";
	w->hw.start = web_start;
	w->hw.stop = web_stop;
	w->hw.tick_fd = web_tick_fd;
	w->hw.capture = web_capture;
	w->hw.playback = web_playback;
	w->hw.destroy = web_destroy;
	w->hw.caps = T48AC_HW_CAPTURE | T48AC_HW_PLAYBACK;
	w->hw.play_delay = FRAME * 4;
	fprintf(stderr, "t48-audiod: web: sound on %s\n", path);
	return &w->hw;
}
