/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * BroadVoice32 (wideband, 32 kbit/s) as a baresip codec, "BV32". Compiled with
 * BV32's include path (sip/broadvoice/broadvoice.cmake); names.h comes after
 * baresip's headers, so that its renames touch only the codec's own.
 */
#include <re.h>
#include <rem_au.h>
#include <baresip.h>
#include "names.h"
#include "typedef.h"
#include "bvcommon.h"
#include "bv32cnst.h"
#include "bv32strct.h"
#include "bv32.h"
#include "bitpack.h"

#define BV(x)            BV32_##x
#define BV_RESET_ENCODER Reset_BV32_Encoder
#define BV_RESET_DECODER Reset_BV32_Decoder
#define BV_NAME          "BV32"
#define BV_SRATE         16000
#define BV_FRAME         80     /* FRSZ */
#define BV_BYTES         20
#define BV_CODEC         t48bv_bv32

#if BV_FRAME != FRSZ
#error "BV32's frame is not what this file says"
#endif

#include "bvcodec.h"
