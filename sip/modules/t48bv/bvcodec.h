/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * One BroadVoice codec as a baresip audio codec, for bv16.c and bv32.c,
 * which define before including it:
 *
 *   BV(x)        the codec's name for x: BV32_##x
 *   BV_RESET_ENCODER, BV_RESET_DECODER   its reset functions
 *   BV_NAME      its RTP name (RFC 4298): "BV32"
 *   BV_SRATE     samples a second, which is also the RTP clock rate
 *   BV_FRAME     samples in a frame (5 ms)
 *   BV_BYTES     bytes a frame packs into
 *   BV_CODEC     the name of the struct aucodec to define
 *
 * RFC 4298: a dynamic payload type, no fmtp, and any number of frames in a
 * packet, in time order. A 20 ms packet is 4 frames.
 */
#include <string.h>

#define BV_PACKET_FRAMES 4      /* 20 ms, when nothing says otherwise */

struct auenc_state {
	struct BV(Encoder_State) cs;
	struct BV(Bit_Stream) bs;
};

struct audec_state {
	struct BV(Decoder_State) ds;
	struct BV(Bit_Stream) bs;
	size_t frames;          /* in the last packet: what loss conceals */
};


static int encode_update(struct auenc_state **aesp, const struct aucodec *ac,
			 struct auenc_param *prm, const char *fmtp)
{
	struct auenc_state *st;
	(void)prm;
	(void)fmtp;

	if (!aesp || !ac)
		return EINVAL;
	if (*aesp)
		return 0;

	st = mem_zalloc(sizeof(*st), NULL);
	if (!st)
		return ENOMEM;
	BV_RESET_ENCODER(&st->cs);
	*aesp = st;
	return 0;
}


static int decode_update(struct audec_state **adsp, const struct aucodec *ac,
			 const char *fmtp)
{
	struct audec_state *st;
	(void)fmtp;

	if (!adsp || !ac)
		return EINVAL;
	if (*adsp)
		return 0;

	st = mem_zalloc(sizeof(*st), NULL);
	if (!st)
		return ENOMEM;
	BV_RESET_DECODER(&st->ds);
	st->frames = BV_PACKET_FRAMES;
	*adsp = st;
	return 0;
}


static int encode(struct auenc_state *st, bool *marker, uint8_t *buf,
		  size_t *len, int fmt, const void *sampv, size_t sampc)
{
	const int16_t *s = sampv;
	size_t n = sampc / BV_FRAME, i;
	(void)marker;

	if (!st || !buf || !len || !sampv)
		return EINVAL;
	if (fmt != AUFMT_S16LE)
		return ENOTSUP;
	if (sampc % BV_FRAME)
		return EINVAL;
	if (*len < n * BV_BYTES)
		return EOVERFLOW;

	for (i = 0; i < n; i++) {
		Word16 x[BV_FRAME];

		memcpy(x, s + i * BV_FRAME, sizeof(x));
		BV(Encode)(&st->bs, &st->cs, x);
		BV(BitPack)(buf + i * BV_BYTES, &st->bs);
	}
	*len = n * BV_BYTES;
	return 0;
}


static int decode(struct audec_state *st, int fmt, void *sampv,
		  size_t *sampc, bool marker, const uint8_t *buf, size_t len)
{
	Word16 *out = sampv;
	size_t n = len / BV_BYTES, i;
	(void)marker;

	if (!st || !sampv || !sampc || !buf)
		return EINVAL;
	if (fmt != AUFMT_S16LE)
		return ENOTSUP;
	if (len % BV_BYTES)
		return EBADMSG;
	if (*sampc < n * BV_FRAME)
		return EOVERFLOW;

	for (i = 0; i < n; i++) {
		/* only read, but not declared const */
		BV(BitUnPack)((UWord8 *)(buf + i * BV_BYTES), &st->bs);
		BV(Decode)(&st->bs, &st->ds, out + i * BV_FRAME);
	}
	if (n)
		st->frames = n;
	*sampc = n * BV_FRAME;
	return 0;
}


/* A packet that never came: as many frames as the last one had, made up
 * by the codec's own concealment. */
static int conceal(struct audec_state *st, int fmt, void *sampv,
		   size_t *sampc, const uint8_t *buf, size_t len)
{
	Word16 *out = sampv;
	size_t n, i;
	(void)buf;
	(void)len;

	if (!st || !sampv || !sampc)
		return EINVAL;
	if (fmt != AUFMT_S16LE)
		return ENOTSUP;

	n = st->frames;
	if (n * BV_FRAME > *sampc)
		n = *sampc / BV_FRAME;
	for (i = 0; i < n; i++)
		BV(PLC)(&st->ds, out + i * BV_FRAME);
	*sampc = n * BV_FRAME;
	return 0;
}


struct aucodec BV_CODEC = {
	.pt      = NULL,         /* dynamic */
	.name    = BV_NAME,
	.srate   = BV_SRATE,
	.crate   = BV_SRATE,
	.ch      = 1,
	.pch     = 1,
	.encupdh = encode_update,
	.ench    = encode,
	.decupdh = decode_update,
	.dech    = decode,
	.plch    = conceal,
};
