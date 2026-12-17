/* SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * The overflow flag of the basic operators (basop32.h, where they are),
 * which the BroadVoice32 decoder reads back. Per thread: baresip may encode
 * on one thread while it decodes on another, and one must not see the
 * other's overflows.
 */
#include "typedef.h"
#include "basop32.h"

_Thread_local Flag Overflow = 0;
