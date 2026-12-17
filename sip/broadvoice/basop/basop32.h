/* SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * The fixed-point basic operators BroadVoice16 and 32 use, as ITU-T G.191's
 * basop32 defines them: 16- and 32-bit arithmetic that saturates instead
 * of wrapping. Written from the operators' published definitions, not from
 * ITU-T's code; Broadcom's test vectors check that they are bit-exact.
 *
 * Overflow is set only by shl (and so by shr of a negative shift), not by
 * every operator that saturates as in ITU-T's code: the codecs read it in
 * one place, BroadVoice32's decoder, straight after shr. That lets the
 * others be the single saturating instructions ARMv6 has (QADD, QSUB,
 * SSAT, CLZ), which the phone's codecs spend most of their time in; other
 * targets use the compiler's overflow builtins.
 *
 * Shifts of negative values are arithmetic, as C compilers for every
 * target here make them; values are shifted through unsigned types where
 * C would leave a left shift undefined.
 *
 * They are defined here, static inline; basop.c has only Overflow, which
 * is per thread (baresip may encode on one thread while it decodes on
 * another, and one must not see the other's overflows).
 *
 * Every name is mapped to a bv_ one, so that add, round and the rest
 * clash with nothing else in a program that links the codec.
 */
#ifndef BV_BASOP32_H
#define BV_BASOP32_H

#include "typedef.h"

#define MAX_32 ((Word32)0x7fffffffL)
#define MIN_32 ((Word32)0x80000000L)
#define MAX_16 ((Word16)0x7fff)
#define MIN_16 ((Word16)0x8000)

#define Overflow    bv_Overflow
#define add         bv_add
#define sub         bv_sub
#define abs_s       bv_abs_s
#define negate      bv_negate
#define shl         bv_shl
#define shr         bv_shr
#define mult        bv_mult
#define mult_r      bv_mult_r
#define extract_h   bv_extract_h
#define extract_l   bv_extract_l
#define round       bv_round
#define norm_s      bv_norm_s
#define div_s       bv_div_s
#define L_mult      bv_L_mult
#define L_mult0     bv_L_mult0
#define L_mac       bv_L_mac
#define L_msu       bv_L_msu
#define L_mac0      bv_L_mac0
#define L_msu0      bv_L_msu0
#define L_add       bv_L_add
#define L_sub       bv_L_sub
#define L_negate    bv_L_negate
#define L_abs       bv_L_abs
#define L_shl       bv_L_shl
#define L_shr       bv_L_shr
#define L_shr_r     bv_L_shr_r
#define L_deposit_h bv_L_deposit_h
#define L_deposit_l bv_L_deposit_l
#define norm_l      bv_norm_l

extern _Thread_local Flag Overflow;

/* The operators themselves, inline: they are most of what the codecs do,
 * and a call for each would cost more than the operation. */

#include <stdint.h>
#if defined(__ARM_FEATURE_DSP) && defined(__ARM_FEATURE_SAT)
#include <arm_acle.h>
#define BV_ARM_DSP 1
#endif

static inline Word16 bv_sat16(Word32 v);
static inline Word16 add(Word16 var1, Word16 var2);
static inline Word16 sub(Word16 var1, Word16 var2);
static inline Word16 abs_s(Word16 var1);
static inline Word16 negate(Word16 var1);
static inline Word16 shl(Word16 var1, Word16 var2);
static inline Word16 shr(Word16 var1, Word16 var2);
static inline Word16 mult(Word16 var1, Word16 var2);
static inline Word16 mult_r(Word16 var1, Word16 var2);
static inline Word16 extract_h(Word32 L_var1);
static inline Word16 extract_l(Word32 L_var1);
static inline Word16 round(Word32 L_var1);
static inline Word16 norm_s(Word16 var1);
static inline Word16 div_s(Word16 var1, Word16 var2);
static inline Word32 L_mult(Word16 var1, Word16 var2);
static inline Word32 L_mult0(Word16 var1, Word16 var2);
static inline Word32 L_mac(Word32 L_var3, Word16 var1, Word16 var2);
static inline Word32 L_msu(Word32 L_var3, Word16 var1, Word16 var2);
static inline Word32 L_mac0(Word32 L_var3, Word16 var1, Word16 var2);
static inline Word32 L_msu0(Word32 L_var3, Word16 var1, Word16 var2);
static inline Word32 L_add(Word32 L_var1, Word32 L_var2);
static inline Word32 L_sub(Word32 L_var1, Word32 L_var2);
static inline Word32 L_negate(Word32 L_var1);
static inline Word32 L_abs(Word32 L_var1);
static inline Word32 L_shl(Word32 L_var1, Word16 var2);
static inline Word32 L_shr(Word32 L_var1, Word16 var2);
static inline Word32 L_shr_r(Word32 L_var1, Word16 var2);
static inline Word32 L_deposit_h(Word16 var1);
static inline Word32 L_deposit_l(Word16 var1);
static inline Word16 norm_l(Word32 L_var1);

static inline Word16 bv_sat16(Word32 v)
{
#ifdef BV_ARM_DSP
	return (Word16)__ssat(v, 16);
#else
	if (v > MAX_16)
		return MAX_16;
	if (v < MIN_16)
		return MIN_16;
	return (Word16)v;
#endif
}


static inline Word16 add(Word16 var1, Word16 var2)
{
	return bv_sat16((Word32)var1 + var2);
}


static inline Word16 sub(Word16 var1, Word16 var2)
{
	return bv_sat16((Word32)var1 - var2);
}


static inline Word16 abs_s(Word16 var1)
{
	if (var1 == MIN_16)
		return MAX_16;
	return var1 < 0 ? -var1 : var1;
}


static inline Word16 negate(Word16 var1)
{
	return var1 == MIN_16 ? MAX_16 : -var1;
}


static inline Word16 shl(Word16 var1, Word16 var2)
{
	Word32 r;

	if (var2 < 0) {
		if (var2 < -16)
			var2 = -16;
		return shr(var1, -var2);
	}
	if (var1 == 0)
		return 0;
	if (var2 > 15) {
		Overflow = 1;
		return var1 > 0 ? MAX_16 : MIN_16;
	}
	r = (Word32)((UWord32)(Word32)var1 << var2);
	if (r != (Word16)r) {
		Overflow = 1;
		return var1 > 0 ? MAX_16 : MIN_16;
	}
	return (Word16)r;
}


static inline Word16 shr(Word16 var1, Word16 var2)
{
	if (var2 < 0) {
		if (var2 < -16)
			var2 = -16;
		return shl(var1, -var2);
	}
	if (var2 >= 15)
		return var1 < 0 ? -1 : 0;
	return (Word16)(var1 >> var2);
}


static inline Word16 mult(Word16 var1, Word16 var2)
{
	return bv_sat16(((Word32)var1 * var2) >> 15);
}


static inline Word16 mult_r(Word16 var1, Word16 var2)
{
	return bv_sat16(((Word32)var1 * var2 + 0x4000) >> 15);
}


static inline Word16 extract_h(Word32 L_var1)
{
	return (Word16)(L_var1 >> 16);
}


static inline Word16 extract_l(Word32 L_var1)
{
	return (Word16)L_var1;
}


static inline Word16 round(Word32 L_var1)
{
	return extract_h(L_add(L_var1, 0x8000));
}


/* the left shifts that bring var1 to [0x4000, 0x7fff], or to
 * [-0x8000, -0x4001] if negative */
static inline Word16 norm_s(Word16 var1)
{
	if (var1 == 0)
		return 0;
	if (var1 == -1)
		return 15;
	if (var1 < 0)
		var1 = ~var1;
	return (Word16)(__builtin_clz((UWord32)var1) - 17);
}


/* var1 / var2 as a fraction, for 0 <= var1 <= var2 and var2 > 0. ITU's
 * code stops the program on anything else; here it gives 0. */
static inline Word16 div_s(Word16 var1, Word16 var2)
{
	Word32 num, den;
	Word16 out = 0;
	int i;

	if (var1 < 0 || var2 <= 0 || var1 > var2)
		return 0;
	if (var1 == 0)
		return 0;
	if (var1 == var2)
		return MAX_16;

	num = var1;
	den = var2;
	for (i = 0; i < 15; i++) {
		out = (Word16)(out << 1);
		num <<= 1;
		if (num >= den) {
			num = L_sub(num, den);
			out = add(out, 1);
		}
	}
	return out;
}


static inline Word32 L_mult(Word16 var1, Word16 var2)
{
	Word32 p = (Word32)var1 * var2;

#ifdef BV_ARM_DSP
	return __qadd(p, p);
#else
	return p == 0x40000000 ? MAX_32 : p * 2;
#endif
}


static inline Word32 L_mult0(Word16 var1, Word16 var2)
{
	return (Word32)var1 * var2;
}


static inline Word32 L_mac(Word32 L_var3, Word16 var1, Word16 var2)
{
	return L_add(L_var3, L_mult(var1, var2));
}


static inline Word32 L_msu(Word32 L_var3, Word16 var1, Word16 var2)
{
	return L_sub(L_var3, L_mult(var1, var2));
}


static inline Word32 L_mac0(Word32 L_var3, Word16 var1, Word16 var2)
{
	return L_add(L_var3, L_mult0(var1, var2));
}


static inline Word32 L_msu0(Word32 L_var3, Word16 var1, Word16 var2)
{
	return L_sub(L_var3, L_mult0(var1, var2));
}


static inline Word32 L_add(Word32 L_var1, Word32 L_var2)
{
#ifdef BV_ARM_DSP
	return __qadd(L_var1, L_var2);
#else
	Word32 r;

	if (__builtin_add_overflow(L_var1, L_var2, &r))
		return L_var1 < 0 ? MIN_32 : MAX_32;
	return r;
#endif
}


static inline Word32 L_sub(Word32 L_var1, Word32 L_var2)
{
#ifdef BV_ARM_DSP
	return __qsub(L_var1, L_var2);
#else
	Word32 r;

	if (__builtin_sub_overflow(L_var1, L_var2, &r))
		return L_var1 < 0 ? MIN_32 : MAX_32;
	return r;
#endif
}


static inline Word32 L_negate(Word32 L_var1)
{
	return L_var1 == MIN_32 ? MAX_32 : -L_var1;
}


static inline Word32 L_abs(Word32 L_var1)
{
	if (L_var1 == MIN_32)
		return MAX_32;
	return L_var1 < 0 ? -L_var1 : L_var1;
}


static inline Word32 L_shl(Word32 L_var1, Word16 var2)
{
	if (var2 <= 0) {
		if (var2 < -32)
			var2 = -32;
		return L_shr(L_var1, -var2);
	}
	for (; var2 > 0; var2--) {
		if (L_var1 > (Word32)0x3fffffffL)
			return MAX_32;
		if (L_var1 < (Word32)0xc0000000L)
			return MIN_32;
		L_var1 *= 2;
	}
	return L_var1;
}


static inline Word32 L_shr(Word32 L_var1, Word16 var2)
{
	if (var2 < 0) {
		if (var2 < -32)
			var2 = -32;
		return L_shl(L_var1, -var2);
	}
	if (var2 >= 31)
		return L_var1 < 0 ? -1 : 0;
	return L_var1 >> var2;
}


static inline Word32 L_shr_r(Word32 L_var1, Word16 var2)
{
	Word32 out;

	if (var2 > 31)
		return 0;
	out = L_shr(L_var1, var2);
	if (var2 > 0 && (L_var1 & ((Word32)1 << (var2 - 1))))
		out++;
	return out;
}


static inline Word32 L_deposit_h(Word16 var1)
{
	return (Word32)((UWord32)(Word32)var1 << 16);
}


static inline Word32 L_deposit_l(Word16 var1)
{
	return var1;
}


/* the same for 32 bits */
static inline Word16 norm_l(Word32 L_var1)
{
	if (L_var1 == 0)
		return 0;
	if (L_var1 == -1)
		return 31;
	if (L_var1 < 0)
		L_var1 = ~L_var1;
	return (Word16)(__builtin_clz((UWord32)L_var1) - 1);
}

#endif
