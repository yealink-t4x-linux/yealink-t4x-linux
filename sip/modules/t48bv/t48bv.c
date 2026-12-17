/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * t48bv: BroadVoice32 and BroadVoice16 as baresip audio codecs, "BV32"
 * (wideband, 16 kHz, 32 kbit/s) and "BV16" (narrowband, 8 kHz, 16 kbit/s),
 * RFC 4298. baresip has neither. The codecs are Broadcom's fixed-point
 * code (LGPL-2.1), made ready by sip/broadvoice; bv32.c and bv16.c fit
 * each to baresip.
 *
 * A call offers them only from an account that names them (t48-sip, and
 * an app's account); then last unless it puts them first. Their use here
 * is a multicast stream in one of them (sip/modules/t48mcast).
 */
#include <re.h>
#include <baresip.h>

extern struct aucodec t48bv_bv32, t48bv_bv16;


static int module_init(void)
{
	aucodec_register(baresip_aucodecl(), &t48bv_bv32);
	aucodec_register(baresip_aucodecl(), &t48bv_bv16);
	return 0;
}


static int module_close(void)
{
	aucodec_unregister(&t48bv_bv16);
	aucodec_unregister(&t48bv_bv32);
	return 0;
}


const struct mod_export DECL_EXPORTS(t48bv) = {
	"t48bv",
	"codec",
	module_init,
	module_close
};
