/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * BroadVoice16 (narrowband, 16 kbit/s) as a baresip codec, "BV16". Compiled with
 * BV16's include path (sip/broadvoice/broadvoice.cmake); names.h comes after
 * baresip's headers, so that its renames touch only the codec's own.
 */
#include <re.h>
#include <rem_au.h>
#include <baresip.h>
#include "names.h"
#include "typedef.h"
#include "bvcommon.h"
#include "bv16cnst.h"
#include "bv16strct.h"
#include "bv16.h"
#include "bitpack.h"

#define BV(x)            BV16_##x
#define BV_RESET_ENCODER Reset_BV16_Encoder
#define BV_RESET_DECODER Reset_BV16_Decoder
#define BV_NAME          "BV16"
#define BV_SRATE         8000
#define BV_FRAME         40     /* FRSZ */
#define BV_BYTES         10
#define BV_CODEC         t48bv_bv16

#if BV_FRAME != FRSZ
#error "BV16's frame is not what this file says"
#endif

#include "bvcodec.h"
