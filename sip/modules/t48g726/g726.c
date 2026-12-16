/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * G.726 at 32 kbit/s (ITU-T G.726, formerly G.721): ADPCM, 4 bits a sample
 * at 8 kHz. baresip has no G.726 of its own; t48g726.c registers this.
 *
 * The arithmetic follows the CCITT reference structure (the block names in
 * the comments are G.726's own: FMULT, QUAN, ADDA, ...), as in the
 * reference code Sun Microsystems released for unrestricted use. It is not
 * bit exact with the ITU test sequences. Against another implementation
 * (ffmpeg's) each decodes the other's speech about 3 dB below its own
 * (about 20 dB SNR against 23), as ADPCM coders in tandem do.
 *
 * Samples are 16-bit linear in and out; the algorithm works on 14 bits.
 */
#include <stdlib.h>
#include "g726.h"

static const int16_t power2[15] = {
	1, 2, 4, 8, 0x10, 0x20, 0x40, 0x80, 0x100, 0x200, 0x400, 0x800,
	0x1000, 0x2000, 0x4000
};

/* 32 kbit/s: quantizer decision levels, reconstruction levels (DQLN),
 * scale factor multipliers (W) and speed control (F) */
static const int16_t qtab[7] = {-124, 80, 178, 246, 300, 349, 400};
static const int16_t dqlntab[16] = {
	-2048, 4, 135, 213, 273, 323, 373, 425,
	425, 373, 323, 273, 213, 135, 4, -2048
};
static const int16_t witab[16] = {
	-12, 18, 41, 64, 112, 198, 355, 1122,
	1122, 355, 198, 112, 64, 41, 18, -12
};
static const int16_t fitab[16] = {
	0, 0, 0, 0x200, 0x200, 0x200, 0x600, 0xE00,
	0xE00, 0x600, 0x200, 0x200, 0x200, 0, 0, 0
};


/* The index of the first entry in table that val is below */
static int quan(int val, const int16_t *table, int size)
{
	int i;

	for (i = 0; i < size; i++)
		if (val < table[i])
			break;
	return i;
}


/* FMULT: a coefficient times a value in the internal float form */
static int fmult(int an, int srn)
{
	int16_t anmag, anexp, anmant, wanexp, wanmant, retval;

	anmag = (an > 0) ? an : ((-an) & 0x1FFF);
	anexp = quan(anmag, power2, 15) - 6;
	anmant = (anmag == 0) ? 32 :
		(anexp >= 0) ? anmag >> anexp : anmag << -anexp;
	wanexp = anexp + ((srn >> 6) & 0xF) - 13;
	wanmant = (anmant * (srn & 077) + 0x30) >> 4;
	retval = (wanexp >= 0) ? ((wanmant << wanexp) & 0x7FFF) :
		(wanmant >> -wanexp);

	return ((an ^ srn) < 0) ? -retval : retval;
}


void g726_init(struct g726_state *s)
{
	int i;

	s->yl = 34816;
	s->yu = 544;
	s->dms = 0;
	s->dml = 0;
	s->ap = 0;
	for (i = 0; i < 2; i++) {
		s->a[i] = 0;
		s->pk[i] = 0;
		s->sr[i] = 32;
	}
	for (i = 0; i < 6; i++) {
		s->b[i] = 0;
		s->dq[i] = 32;
	}
	s->td = 0;
}


/* The zero (difference) part of the predictor, SEZ before halving */
static int predictor_zero(const struct g726_state *s)
{
	int i, sezi = 0;

	for (i = 0; i < 6; i++)
		sezi += fmult(s->b[i] >> 2, s->dq[i]);
	return sezi;
}


/* The pole (signal) part of the predictor */
static int predictor_pole(const struct g726_state *s)
{
	return fmult(s->a[1] >> 2, s->sr[1]) + fmult(s->a[0] >> 2, s->sr[0]);
}


/* MIX: the step size, between the fast and slow multipliers */
static int step_size(const struct g726_state *s)
{
	int y, dif, al;

	if (s->ap >= 256)
		return s->yu;

	y = s->yl >> 6;
	dif = s->yu - y;
	al = s->ap >> 2;
	if (dif > 0)
		y += (dif * al) >> 6;
	else if (dif < 0)
		y += (dif * al + 0x3F) >> 6;
	return y;
}


/* LOG, SUBTB, QUAN: the difference d as a codeword at step size y */
static int quantize(int d, int y)
{
	int16_t dqm, exp, mant, dl, dln;
	int i;

	dqm = abs(d);
	exp = quan(dqm >> 1, power2, 15);
	mant = ((dqm << 7) >> exp) & 0x7F;
	dl = (exp << 7) + mant;
	dln = dl - (y >> 2);
	i = quan(dln, qtab, 7);
	if (d < 0)
		return 15 - i;
	if (i == 0)
		return 15;     /* a zero difference is sent as 1111, not 0000 */
	return i;
}


/* ADDA, ANTILOG: the quantized difference back as a linear value; the sign
 * is in bit 15, as G.726 keeps it */
static int reconstruct(int sign, int dqln, int y)
{
	int16_t dql, dex, dqt, dq;

	dql = dqln + (y >> 2);
	if (dql < 0)
		return sign ? -0x8000 : 0;

	dex = (dql >> 7) & 15;
	dqt = 128 + (dql & 127);
	dq = (dqt << 7) >> (14 - dex);
	return sign ? (dq - 0x8000) : dq;
}


/* Everything that adapts after each sample */
static void update(int y, int wi, int fi, int dq, int sr, int dqsez,
		   struct g726_state *s)
{
	int16_t mag, exp, a2p = 0, a1ul, pks1, fa1, ylint, thr1, thr2, dqthr;
	int16_t ylfrac, pk0;
	int tr, i;

	pk0 = (dqsez < 0) ? 1 : 0;
	mag = dq & 0x7FFF;

	/* TRANS: a large difference while a tone was seen means data */
	ylint = s->yl >> 15;
	ylfrac = (s->yl >> 10) & 0x1F;
	thr1 = (32 + ylfrac) << ylint;
	thr2 = (ylint > 9) ? 31 << 10 : thr1;
	dqthr = (thr2 + (thr2 >> 1)) >> 1;
	tr = (s->td != 0 && mag > dqthr) ? 1 : 0;

	/* FUNCTW, FILTD, LIMB: the fast multiplier; FILTE: the slow one */
	s->yu = y + ((wi - y) >> 5);
	if (s->yu < 544)
		s->yu = 544;
	else if (s->yu > 5120)
		s->yu = 5120;
	s->yl += s->yu + ((-s->yl) >> 6);

	if (tr) {
		s->a[0] = s->a[1] = 0;
		for (i = 0; i < 6; i++)
			s->b[i] = 0;
	} else {
		/* UPA2 */
		pks1 = pk0 ^ s->pk[0];
		a2p = s->a[1] - (s->a[1] >> 7);
		if (dqsez != 0) {
			fa1 = pks1 ? s->a[0] : -s->a[0];
			if (fa1 < -8191)
				a2p -= 0x100;
			else if (fa1 > 8191)
				a2p += 0xFF;
			else
				a2p += fa1 >> 5;

			if (pk0 ^ s->pk[1]) {
				/* LIMC */
				if (a2p <= -12160)
					a2p = -12288;
				else if (a2p >= 12416)
					a2p = 12288;
				else
					a2p -= 0x80;
			} else if (a2p <= -12416) {
				a2p = -12288;
			} else if (a2p >= 12160) {
				a2p = 12288;
			} else {
				a2p += 0x80;
			}
		}
		s->a[1] = a2p;

		/* UPA1, LIMD */
		s->a[0] -= s->a[0] >> 8;
		if (dqsez != 0)
			s->a[0] += pks1 ? -192 : 192;
		a1ul = 15360 - a2p;
		if (s->a[0] < -a1ul)
			s->a[0] = -a1ul;
		else if (s->a[0] > a1ul)
			s->a[0] = a1ul;

		/* UPB */
		for (i = 0; i < 6; i++) {
			s->b[i] -= s->b[i] >> 8;
			if (dq & 0x7FFF)
				s->b[i] += ((dq ^ s->dq[i]) >= 0) ? 128 : -128;
		}
	}

	for (i = 5; i > 0; i--)
		s->dq[i] = s->dq[i - 1];
	/* FLOAT A: dq as 4-bit exponent, 6-bit mantissa */
	if (mag == 0) {
		s->dq[0] = (dq >= 0) ? 0x20 : (int16_t)0xFC20;
	} else {
		exp = quan(mag, power2, 15);
		s->dq[0] = (dq >= 0) ?
			(exp << 6) + ((mag << 6) >> exp) :
			(exp << 6) + ((mag << 6) >> exp) - 0x400;
	}

	s->sr[1] = s->sr[0];
	/* FLOAT B: likewise sr */
	if (sr == 0) {
		s->sr[0] = 0x20;
	} else if (sr > 0) {
		exp = quan(sr, power2, 15);
		s->sr[0] = (exp << 6) + ((sr << 6) >> exp);
	} else if (sr > -32768) {
		mag = -sr;
		exp = quan(mag, power2, 15);
		s->sr[0] = (exp << 6) + ((mag << 6) >> exp) - 0x400;
	} else {
		s->sr[0] = (int16_t)0xFC20;
	}

	s->pk[1] = s->pk[0];
	s->pk[0] = pk0;

	/* TONE */
	if (tr)
		s->td = 0;
	else
		s->td = (a2p < -11776) ? 1 : 0;

	/* FILTA, FILTB, SUBTC, FILTC: adaptation speed */
	s->dms += (fi - s->dms) >> 5;
	s->dml += ((fi << 2) - s->dml) >> 7;
	if (tr)
		s->ap = 256;
	else if (y < 1536)
		s->ap += (0x200 - s->ap) >> 4;
	else if (s->td)
		s->ap += (0x200 - s->ap) >> 4;
	else if (abs((s->dms << 2) - s->dml) >= (s->dml >> 3))
		s->ap += (0x200 - s->ap) >> 4;
	else
		s->ap += (-s->ap) >> 4;
}


int g726_encode_one(struct g726_state *s, int16_t sample)
{
	int sezi, sez, se, d, y, i, dq, sr, dqsez;
	int sl = sample >> 2;          /* 14 bits */

	sezi = predictor_zero(s);
	sez = sezi >> 1;
	se = (sezi + predictor_pole(s)) >> 1;
	d = sl - se;
	y = step_size(s);
	i = quantize(d, y);
	dq = reconstruct(i & 8, dqlntab[i], y);
	sr = (dq < 0) ? se - (dq & 0x3FFF) : se + dq;
	dqsez = sr + sez - se;
	update(y, witab[i] << 5, fitab[i], dq, sr, dqsez, s);

	return i;
}


int16_t g726_decode_one(struct g726_state *s, int code)
{
	int sezi, sez, se, y, dq, sr, dqsez, out;
	int i = code & 0x0F;

	sezi = predictor_zero(s);
	sez = sezi >> 1;
	se = (sezi + predictor_pole(s)) >> 1;
	y = step_size(s);
	dq = reconstruct(i & 8, dqlntab[i], y);
	sr = (dq < 0) ? se - (dq & 0x3FFF) : se + dq;
	dqsez = sr - se + sez;
	update(y, witab[i] << 5, fitab[i], dq, sr, dqsez, s);

	out = sr << 2;
	if (out > 32767)
		out = 32767;
	else if (out < -32768)
		out = -32768;
	return (int16_t)out;
}


void g726_encode(struct g726_state *s, enum g726_packing p, uint8_t *out,
		 const int16_t *in, size_t n)
{
	size_t k;

	for (k = 0; k + 1 < n; k += 2) {
		int c0 = g726_encode_one(s, in[k]);
		int c1 = g726_encode_one(s, in[k + 1]);

		out[k / 2] = (p == G726_PACK_AAL2) ? (uint8_t)(c0 << 4 | c1)
						   : (uint8_t)(c1 << 4 | c0);
	}
}


void g726_decode(struct g726_state *s, enum g726_packing p, int16_t *out,
		 const uint8_t *in, size_t octets)
{
	size_t k;

	for (k = 0; k < octets; k++) {
		int hi = in[k] >> 4, lo = in[k] & 0x0F;

		out[2 * k] = g726_decode_one(s, p == G726_PACK_AAL2 ? hi : lo);
		out[2 * k + 1] = g726_decode_one(s, p == G726_PACK_AAL2 ? lo : hi);
	}
}
