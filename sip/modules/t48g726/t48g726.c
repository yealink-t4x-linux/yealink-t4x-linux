/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * t48g726: G.726 at 32 kbit/s as a baresip audio codec, "G726-32" (RFC
 * 3551: a dynamic payload type, 8 kHz, the first sample of each octet in
 * its low four bits). baresip has none. The coder is g726.c.
 *
 * It is loaded after the other codecs, so a call offers it last and uses
 * it only with a far end that wants nothing better. Its use here is a
 * multicast stream that is G.726 (sip/modules/t48mcast).
 */
#include <re.h>
#include <rem_au.h>
#include <baresip.h>
#include "g726.h"

struct auenc_state {
	struct g726_state s;
};

struct audec_state {
	struct g726_state s;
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
	g726_init(&st->s);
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
	g726_init(&st->s);
	*adsp = st;
	return 0;
}


static int encode(struct auenc_state *st, bool *marker, uint8_t *buf,
		  size_t *len, int fmt, const void *sampv, size_t sampc)
{
	(void)marker;

	if (!st || !buf || !len || !sampv)
		return EINVAL;
	if (fmt != AUFMT_S16LE)
		return ENOTSUP;
	if (sampc & 1)
		return EINVAL;
	if (*len < sampc / 2)
		return EOVERFLOW;

	g726_encode(&st->s, G726_PACK_RFC3551, buf, sampv, sampc);
	*len = sampc / 2;
	return 0;
}


static int decode(struct audec_state *st, int fmt, void *sampv,
		  size_t *sampc, bool marker, const uint8_t *buf, size_t len)
{
	(void)marker;

	if (!st || !sampv || !sampc || !buf)
		return EINVAL;
	if (fmt != AUFMT_S16LE)
		return ENOTSUP;
	if (*sampc < len * 2)
		return EOVERFLOW;

	g726_decode(&st->s, G726_PACK_RFC3551, sampv, buf, len);
	*sampc = len * 2;
	return 0;
}


static struct aucodec g726_32 = {
	.pt      = NULL,         /* dynamic */
	.name    = "G726-32",
	.srate   = 8000,
	.crate   = 8000,
	.ch      = 1,
	.pch     = 1,
	.encupdh = encode_update,
	.ench    = encode,
	.decupdh = decode_update,
	.dech    = decode,
};


static int module_init(void)
{
	aucodec_register(baresip_aucodecl(), &g726_32);
	return 0;
}


static int module_close(void)
{
	aucodec_unregister(&g726_32);
	return 0;
}


const struct mod_export DECL_EXPORTS(t48g726) = {
	"t48g726",
	"codec",
	module_init,
	module_close
};
