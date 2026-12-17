/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * t48mcast: listen to and talk on a multicast RTP stream, as a
 * push-to-talk group does. No signalling of its own: whoever drives it
 * (the shell, for an app) says which group, which codec and when to talk.
 *
 *  - One group at a time. While listening, what arrives is decoded and
 *    played; while talking, the microphone is sent there instead and
 *    nothing is played (half duplex). Our own packets come back by
 *    multicast loopback and are known by their SSRC.
 *  - Any baresip codec at 8 or 16 kHz, mono: G726-32 (t48g726), BV32 and
 *    BV16 (t48bv), PCMU, PCMA, G722. The payload type is the codec's own,
 *    or the one given for a dynamic codec. 20 ms packets.
 *  - Any call pauses it: nothing heard, nothing sent. It comes back when
 *    the last call has gone, listening (not talking).
 *  - Audio goes through the configured player and source (t48audio on the
 *    phone, which mixes it with any call), at 16 kHz, resampled for an
 *    8 kHz codec.
 *
 * Threads: the network, commands, events and timers run on baresip's main
 * thread. The player and source call back on the audio thread: the player
 * only reads the jitter buffer (aubuf locks itself), and the source only
 * encodes and sends, with state nothing else touches while a source is
 * open. The source is opened to talk and closed after, and the group
 * cannot change while it is open (joining stops talking first).
 *
 * Commands:
 *   mcjoin ADDR:PORT CODEC [PT]   listen to a group (CODEC as baresip names
 *                                 it: G726-32, BV32, BV16, PCMU, PCMA,
 *                                 G722)
 *   mcleave                       stop
 *   mctalk on|off                 talk, or listen again
 *   mcstatus                      one line: group, codec, state
 * Events, MODULE with param "t48mcast,WHAT,DETAIL":
 *   joined,ADDR:PORT  left  talk,on|off  rx,start,SSRC,FROM  rx,stop
 *   paused  resumed  error,WHY
 *
 * Config: t48mcast_ttl (1), t48mcast_player and t48mcast_source (the
 * audio_player and audio_source).
 */
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <re.h>
#include <rem.h>
#include <baresip.h>

enum {
	SRATE = 16000,                       /* the audio device's rate */
	PTIME = 20,
	DEV_FRAME = SRATE * PTIME / 1000,    /* 320 samples */
	RX_MAX = 2 * DEV_FRAME,              /* the most samples one packet may
						decode to: 40 ms at 16 kHz */
	RX_IDLE_MS = 300,                    /* silence this long: nobody talks */
	RTP_HDR = 12,
	PKT_MAX = 1200,
	JB_MIN = 2 * DEV_FRAME * 2,          /* 40 ms, in bytes */
	JB_MAX = 10 * DEV_FRAME * 2,         /* 200 ms */
};

static struct {
	/* config */
	uint32_t ttl;
	char play_mod[16], play_dev[128], src_mod[16], src_dev[128];

	/* the group */
	struct udp_sock *us;
	struct sa group;
	const struct aucodec *ac;
	uint8_t pt;
	bool joined;
	bool paused;                         /* a call is up */

	/* listening (main thread) */
	struct auplay_st *play;
	struct aubuf *ab;
	struct audec_state *dec;
	struct auresamp up;
	uint32_t rx_ssrc;
	bool rx_active;
	uint64_t rx_last;
	struct tmr rx_tmr;

	/* talking: the audio thread's while src is open */
	struct ausrc_st *src;
	RE_ATOMIC bool talk;
	struct auenc_state *enc;
	struct auresamp down;
	uint16_t seq;
	uint32_t ts, ssrc;
	bool tx_first;
	struct sockaddr_in tx_dst;

	struct tmr call_tmr;
} mc;


/* Listening */

static void play_handler(struct auframe *af, void *arg)
{
	(void)arg;

	/* aubuf gives silence until it has enough, and when it runs dry */
	aubuf_read_auframe(mc.ab, af);
}


static void decoder_reset(void)
{
	mc.dec = mem_deref(mc.dec);
	if (mc.ac && mc.ac->decupdh)
		(void)mc.ac->decupdh(&mc.dec, mc.ac, NULL);
	auresamp_init(&mc.up);
	if (mc.ac && mc.ac->srate != SRATE)
		(void)auresamp_setup(&mc.up, mc.ac->srate, 1, SRATE, 1);
}


static void udp_recv(const struct sa *src, struct mbuf *mb, void *arg)
{
	int16_t pcm[RX_MAX], pcm16[RX_MAX * 2];
	const uint8_t *p = mbuf_buf(mb);
	size_t len = mbuf_get_left(mb), hdr, n = RX_MAX, n16 = RX_MAX * 2;
	uint32_t ssrc;
	(void)arg;

	if (len < RTP_HDR || (p[0] >> 6) != 2 || (p[1] & 0x7f) != mc.pt)
		return;

	hdr = RTP_HDR + 4 * (p[0] & 0x0f);                  /* CSRCs */
	if ((p[0] & 0x10) && len >= hdr + 4)                /* extension */
		hdr += 4 + 4 * ((size_t)p[hdr + 2] << 8 | p[hdr + 3]);
	if ((p[0] & 0x20) && len > hdr)                     /* padding */
		len -= p[len - 1];
	if (len <= hdr)
		return;

	ssrc = (uint32_t)p[8] << 24 | p[9] << 16 | p[10] << 8 | p[11];
	if (ssrc == mc.ssrc)
		return;              /* our own, looped back */

	/* half duplex, and nothing during a call */
	if (mc.paused || re_atomic_rlx(&mc.talk) || !mc.play)
		return;

	mc.rx_last = tmr_jiffies();
	if (ssrc != mc.rx_ssrc) {
		/* another talker: their encoder started from its own state */
		decoder_reset();
		mc.rx_ssrc = ssrc;
	}
	if (!mc.rx_active) {
		mc.rx_active = true;
		module_event("t48mcast", "rx", NULL, NULL, "start,%08x,%j",
			     ssrc, src);
	}

	if (mc.ac->dech(mc.dec, AUFMT_S16LE, pcm, &n, (p[1] & 0x80) != 0,
			p + hdr, len - hdr))
		return;
	if (mc.ac->srate == SRATE) {
		(void)aubuf_write_samp(mc.ab, pcm, n);
		return;
	}
	if (!auresamp(&mc.up, pcm16, &n16, pcm, n))
		(void)aubuf_write_samp(mc.ab, pcm16, n16);
}


static void rx_tick(void *arg)
{
	(void)arg;

	tmr_start(&mc.rx_tmr, 100, rx_tick, NULL);
	if (mc.rx_active && tmr_jiffies() - mc.rx_last > RX_IDLE_MS) {
		mc.rx_active = false;
		module_event("t48mcast", "rx", NULL, NULL, "stop");
	}
}


static void listen_start(void)
{
	struct auplay_prm prm = {
		.srate = SRATE, .ch = 1, .ptime = PTIME, .fmt = AUFMT_S16LE
	};
	int err;

	if (mc.play || !mc.joined || mc.paused)
		return;

	aubuf_flush(mc.ab);
	err = auplay_alloc(&mc.play, baresip_auplayl(), mc.play_mod, &prm,
			   mc.play_dev, play_handler, NULL);
	if (err) {
		warning("t48mcast: no player %s,%s: %m\n", mc.play_mod,
			mc.play_dev, err);
		module_event("t48mcast", "error", NULL, NULL, "player");
	}
}


static void listen_stop(void)
{
	mc.play = mem_deref(mc.play);
	aubuf_flush(mc.ab);
	if (mc.rx_active) {
		mc.rx_active = false;
		module_event("t48mcast", "rx", NULL, NULL, "stop");
	}
}


/* Talking (the source's handler runs on the audio thread) */

static void src_handler(struct auframe *af, void *arg)
{
	uint8_t pkt[PKT_MAX];
	int16_t pcm[DEV_FRAME];
	const int16_t *in = af->sampv;
	size_t n = DEV_FRAME, len = PKT_MAX - RTP_HDR;
	bool marker = false;
	(void)arg;

	if (!re_atomic_rlx(&mc.talk) || af->fmt != AUFMT_S16LE ||
	    af->sampc != DEV_FRAME)
		return;

	if (mc.ac->srate != SRATE) {
		if (auresamp(&mc.down, pcm, &n, af->sampv, af->sampc))
			return;
		in = pcm;
	}
	if (mc.ac->ench(mc.enc, &marker, pkt + RTP_HDR, &len, AUFMT_S16LE,
			in, n))
		return;

	pkt[0] = 0x80;
	pkt[1] = (mc.tx_first ? 0x80 : 0) | mc.pt;
	pkt[2] = mc.seq >> 8;
	pkt[3] = mc.seq & 0xff;
	pkt[4] = mc.ts >> 24;
	pkt[5] = mc.ts >> 16;
	pkt[6] = mc.ts >> 8;
	pkt[7] = mc.ts;
	pkt[8] = mc.ssrc >> 24;
	pkt[9] = mc.ssrc >> 16;
	pkt[10] = mc.ssrc >> 8;
	pkt[11] = mc.ssrc;
	mc.tx_first = false;
	mc.seq++;
	/* the RTP clock: G.722's is 8 kHz for 16 kHz audio */
	mc.ts += (uint32_t)(n * mc.ac->crate / mc.ac->srate);

	(void)sendto(udp_sock_fd(mc.us), pkt, RTP_HDR + len, 0,
		     (const struct sockaddr *)&mc.tx_dst, sizeof(mc.tx_dst));
}


static void src_error(int err, const char *str, void *arg)
{
	(void)arg;
	warning("t48mcast: microphone: %s (%m)\n", str, err);
}


static int talk_set(bool on)
{
	struct ausrc_prm prm = {
		.srate = SRATE, .ch = 1, .ptime = PTIME, .fmt = AUFMT_S16LE
	};
	struct auenc_param eprm = {0};
	int err;

	if (on == (mc.src != NULL))
		return 0;

	if (!on) {
		re_atomic_rlx_set(&mc.talk, false);
		mc.src = mem_deref(mc.src);  /* no more callbacks after this */
		mc.enc = mem_deref(mc.enc);
		module_event("t48mcast", "talk", NULL, NULL, "off");
		listen_start();
		return 0;
	}

	if (!mc.joined)
		return ENOTCONN;
	if (mc.paused)
		return EBUSY;

	/* half duplex: stop listening first */
	listen_stop();

	if (mc.ac->encupdh) {
		err = mc.ac->encupdh(&mc.enc, mc.ac, &eprm, NULL);
		if (err)
			goto fail;
	}
	auresamp_init(&mc.down);
	if (mc.ac->srate != SRATE)
		(void)auresamp_setup(&mc.down, SRATE, 1, mc.ac->srate, 1);
	mc.tx_first = true;
	memset(&mc.tx_dst, 0, sizeof(mc.tx_dst));
	mc.tx_dst.sin_family = AF_INET;
	mc.tx_dst.sin_addr = mc.group.u.in.sin_addr;
	mc.tx_dst.sin_port = htons(sa_port(&mc.group));
	re_atomic_rlx_set(&mc.talk, true);

	err = ausrc_alloc(&mc.src, baresip_ausrcl(), mc.src_mod, &prm,
			  mc.src_dev, src_handler, src_error, NULL);
	if (err) {
		re_atomic_rlx_set(&mc.talk, false);
		warning("t48mcast: no microphone %s,%s: %m\n", mc.src_mod,
			mc.src_dev, err);
		goto fail;
	}

	module_event("t48mcast", "talk", NULL, NULL, "on");
	return 0;

 fail:
	mc.enc = mem_deref(mc.enc);
	module_event("t48mcast", "error", NULL, NULL, "microphone");
	listen_start();
	return err;
}


/* The group */

static void leave(void)
{
	if (!mc.joined)
		return;

	(void)talk_set(false);
	listen_stop();
	(void)udp_multicast_leave(mc.us, &mc.group);
	mc.us = mem_deref(mc.us);
	mc.dec = mem_deref(mc.dec);
	mc.joined = false;
	module_event("t48mcast", "left", NULL, NULL, "%J", &mc.group);
}


static int open_socket(const struct sa *group)
{
	struct sockaddr_in local;
	int fd, on = 1, err;
	unsigned char ttl = (unsigned char)mc.ttl;

	fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0)
		return errno;

	/* other listeners on this machine may share the port */
	(void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
	memset(&local, 0, sizeof(local));
	local.sin_family = AF_INET;
	local.sin_port = htons(sa_port(group));
	if (bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0) {
		err = errno;
		close(fd);
		return err;
	}
	(void)setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));

	err = udp_alloc_fd(&mc.us, fd, udp_recv, NULL);
	if (err) {
		close(fd);
		return err;
	}
	err = udp_thread_attach(mc.us);
	if (!err)
		err = udp_multicast_join(mc.us, group);
	if (err)
		mc.us = mem_deref(mc.us);
	return err;
}


static int join(const struct sa *group, const struct aucodec *ac, int pt)
{
	int err;

	leave();

	err = open_socket(group);
	if (err) {
		warning("t48mcast: cannot join %J: %m\n", group, err);
		module_event("t48mcast", "error", NULL, NULL, "join");
		return err;
	}

	mc.group = *group;
	mc.ac = ac;
	mc.pt = (uint8_t)pt;
	mc.joined = true;
	mc.rx_ssrc = 0;
	decoder_reset();
	info("t48mcast: listening to %J (%s, payload type %u)\n", group,
	     ac->name, mc.pt);
	module_event("t48mcast", "joined", NULL, NULL, "%J", group);
	listen_start();
	return 0;
}


/* Calls pause it */

static void call_check(void *arg)
{
	bool calls = uag_call_count() > 0;
	(void)arg;

	if (calls == mc.paused)
		return;

	mc.paused = calls;
	if (calls) {
		(void)talk_set(false);
		listen_stop();
		module_event("t48mcast", "paused", NULL, NULL, "");
	} else {
		module_event("t48mcast", "resumed", NULL, NULL, "");
		listen_start();
	}
}


static void event_handler(enum bevent_ev ev, struct bevent *event, void *arg)
{
	(void)event;
	(void)arg;

	switch (ev) {

	case BEVENT_CALL_INCOMING:
	case BEVENT_CALL_OUTGOING:
	case BEVENT_CALL_CLOSED:
		/* after this event, when a closed call has left the list */
		tmr_start(&mc.call_tmr, 0, call_check, NULL);
		break;

	default:
		break;
	}
}


/* Commands */

/* A command refused: the answer says why, and is not ok (t48ctrl takes
 * the command's error as the answer's) */
static int refuse(struct re_printf *pf, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	(void)re_vhprintf(fmt, ap, pf->vph, pf->arg);
	va_end(ap);
	return EINVAL;
}


static int cmd_join(struct re_printf *pf, void *arg)
{
	const struct cmd_arg *carg = arg;
	struct pl a, c, p = PL_INIT;
	const struct aucodec *ac;
	struct sa group;
	char name[32];
	int pt, err;

	if (!carg->prm || re_regex(carg->prm, strlen(carg->prm),
				   "[^ ]+[ ]+[^ ]+[ ]*[0-9]*",
				   &a, NULL, &c, NULL, &p))
		return refuse(pf, "usage: mcjoin ADDR:PORT CODEC [PT]");

	if (sa_decode(&group, a.p, a.l) || sa_af(&group) != AF_INET ||
	    !sa_port(&group) || !sa_is_multicast(&group))
		return refuse(pf, "not an IPv4 multicast ADDR:PORT: %r", &a);

	pl_strcpy(&c, name, sizeof(name));
	ac = aucodec_find(baresip_aucodecl(), name, 0, 1);
	if (!ac || !ac->ench || !ac->dech || (ac->srate != 8000 &&
					      ac->srate != SRATE))
		return refuse(pf, "no codec %s at 8 or 16 kHz, mono", name);

	if (pl_isset(&p))
		pt = (int)pl_u32(&p);
	else if (ac->pt)
		pt = atoi(ac->pt);
	else
		return refuse(pf, "%s needs a payload type", name);
	if (pt < 0 || pt > 127)
		return refuse(pf, "payload type 0 to 127");

	err = join(&group, ac, pt);
	return err ? refuse(pf, "cannot join: %m", err) : 0;
}


static int cmd_leave(struct re_printf *pf, void *arg)
{
	(void)pf;
	(void)arg;
	leave();
	return 0;
}


static int cmd_talk(struct re_printf *pf, void *arg)
{
	const struct cmd_arg *carg = arg;
	int err;

	if (!carg->prm || (strcmp(carg->prm, "on") && strcmp(carg->prm, "off")))
		return refuse(pf, "usage: mctalk on|off");
	err = talk_set(!strcmp(carg->prm, "on"));
	if (err == ENOTCONN)
		return refuse(pf, "not listening to a group");
	if (err == EBUSY)
		return refuse(pf, "in a call");
	return err ? refuse(pf, "cannot talk: %m", err) : 0;
}


static int cmd_status(struct re_printf *pf, void *arg)
{
	(void)arg;

	if (!mc.joined)
		return re_hprintf(pf, "none");
	return re_hprintf(pf, "%J %s %u %s%s", &mc.group, mc.ac->name, mc.pt,
			  mc.paused ? "paused" :
			  re_atomic_rlx(&mc.talk) ? "talking" : "listening",
			  mc.rx_active ? " receiving" : "");
}


static const struct cmd cmdv[] = {
	{"mcjoin",   0, CMD_PRM, "Multicast: listen to ADDR:PORT CODEC [PT]",
	 cmd_join},
	{"mcleave",  0, 0,       "Multicast: stop",                cmd_leave},
	{"mctalk",   0, CMD_PRM, "Multicast: talk on|off",         cmd_talk},
	{"mcstatus", 0, 0,       "Multicast: status",              cmd_status},
};


static void device(const char *what, char *mod, size_t modsz, char *dev,
		   size_t devsz)
{
	char v[160];
	struct pl m, d;

	if (conf_get_str(conf_cur(), what, v, sizeof(v)))
		return;
	if (re_regex(v, strlen(v), "[^,]+[,]*[~]*", &m, NULL, &d))
		return;
	pl_strcpy(&m, mod, modsz);
	pl_strcpy(&d, dev, devsz);
}


static int module_init(void)
{
	struct config *cfg = conf_config();
	int err;

	memset(&mc, 0, sizeof(mc));
	tmr_init(&mc.rx_tmr);
	tmr_init(&mc.call_tmr);

	mc.ttl = 1;
	(void)conf_get_u32(conf_cur(), "t48mcast_ttl", &mc.ttl);
	str_ncpy(mc.play_mod, cfg->audio.play_mod, sizeof(mc.play_mod));
	str_ncpy(mc.play_dev, cfg->audio.play_dev, sizeof(mc.play_dev));
	str_ncpy(mc.src_mod, cfg->audio.src_mod, sizeof(mc.src_mod));
	str_ncpy(mc.src_dev, cfg->audio.src_dev, sizeof(mc.src_dev));
	device("t48mcast_player", mc.play_mod, sizeof(mc.play_mod),
	       mc.play_dev, sizeof(mc.play_dev));
	device("t48mcast_source", mc.src_mod, sizeof(mc.src_mod),
	       mc.src_dev, sizeof(mc.src_dev));

	mc.ssrc = rand_u32();
	mc.seq = rand_u16();
	mc.ts = rand_u32();

	err = aubuf_alloc(&mc.ab, JB_MIN, JB_MAX);
	if (err)
		return err;
	aubuf_set_live(mc.ab, true);

	err = cmd_register(baresip_commands(), cmdv, RE_ARRAY_SIZE(cmdv));
	err |= bevent_register(event_handler, NULL);
	if (err)
		return err;
	tmr_start(&mc.rx_tmr, 100, rx_tick, NULL);
	return 0;
}


static int module_close(void)
{
	bevent_unregister(event_handler);
	cmd_unregister(baresip_commands(), cmdv);
	leave();
	tmr_cancel(&mc.rx_tmr);
	tmr_cancel(&mc.call_tmr);
	mc.ab = mem_deref(mc.ab);
	return 0;
}


const struct mod_export DECL_EXPORTS(t48mcast) = {
	"t48mcast",
	"application",
	module_init,
	module_close
};
