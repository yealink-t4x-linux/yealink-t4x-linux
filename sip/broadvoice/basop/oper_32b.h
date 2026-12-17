/* SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * Double-precision operators (a 32-bit value as a 16-bit high and a
 * 15-bit low part), as ITU-T G.729's oper_32b defines them. Written from
 * the published definitions; see basop32.h.
 */
#ifndef BV_OPER_32B_H
#define BV_OPER_32B_H

#include "typedef.h"
#include "basop32.h"

#define L_Extract bv_L_Extract
#define L_Comp    bv_L_Comp
#define Mpy_32    bv_Mpy_32
#define Mpy_32_16 bv_Mpy_32_16
#define Div_32    bv_Div_32

/* oper_32b: a 32-bit value as hi (its top 16 bits) and lo (the next 15),
 * so that L_32 = hi << 16 + lo << 1. */

static inline void L_Extract(Word32 L_32, Word16 *hi, Word16 *lo)
{
	*hi = extract_h(L_32);
	*lo = extract_l(L_msu(L_shr(L_32, 1), *hi, 16384));
}


static inline Word32 L_Comp(Word16 hi, Word16 lo)
{
	return L_mac(L_deposit_h(hi), lo, 1);
}


static inline Word32 Mpy_32(Word16 hi1, Word16 lo1, Word16 hi2, Word16 lo2)
{
	Word32 L_32 = L_mult(hi1, hi2);

	L_32 = L_mac(L_32, mult(hi1, lo2), 1);
	return L_mac(L_32, mult(lo1, hi2), 1);
}


static inline Word32 Mpy_32_16(Word16 hi, Word16 lo, Word16 n)
{
	return L_mac(L_mult(hi, n), mult(lo, n), 1);
}


/* L_num / (denom_hi, denom_lo), for 0 <= L_num < denom and denom in
 * [0.5, 1): one Newton step from a 16-bit first guess of 1/denom. */
static inline Word32 Div_32(Word32 L_num, Word16 denom_hi, Word16 denom_lo)
{
	Word16 approx, hi, lo, n_hi, n_lo;
	Word32 L_32;

	approx = div_s((Word16)0x3fff, denom_hi);
	L_32 = Mpy_32_16(denom_hi, denom_lo, approx);
	L_32 = L_sub(MAX_32, L_32);
	L_Extract(L_32, &hi, &lo);
	L_32 = Mpy_32_16(hi, lo, approx);
	L_Extract(L_32, &hi, &lo);
	L_Extract(L_num, &n_hi, &n_lo);
	L_32 = Mpy_32(n_hi, n_lo, hi, lo);
	return L_shl(L_32, 2);
}

#endif
