/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * G.726 at 32 kbit/s (4 bits a sample, 8 kHz). baresip has no G.726, and
 * t48g726.c registers this as its G726-32 codec.
 */
#ifndef T48_G726_H
#define T48_G726_H

#include <stddef.h>
#include <stdint.h>

struct g726_state {
	int32_t yl;       /* step size multiplier, locked (slow) */
	int16_t yu;       /* step size multiplier, unlocked (fast) */
	int16_t dms;      /* short-term energy */
	int16_t dml;      /* long-term energy */
	int16_t ap;       /* how much of yl against yu */
	int16_t a[2];     /* pole coefficients */
	int16_t b[6];     /* zero coefficients */
	int16_t pk[2];    /* signs of the last two partial signals */
	int16_t dq[6];    /* last six differences, in the internal float form */
	int16_t sr[2];    /* last two reconstructed samples, likewise */
	int8_t td;        /* tone detected */
};

/* How codewords sit in an octet. RFC 3551 (G726-32): the first sample in
 * the low four bits. ITU-T I.366.2 (AAL2-G726-32): in the high four. */
enum g726_packing {
	G726_PACK_RFC3551 = 0,
	G726_PACK_AAL2 = 1,
};

void g726_init(struct g726_state *s);
int g726_encode_one(struct g726_state *s, int16_t sample);
int16_t g726_decode_one(struct g726_state *s, int code);

/* A block: n samples (even) to or from n / 2 octets */
void g726_encode(struct g726_state *s, enum g726_packing p, uint8_t *out,
		 const int16_t *in, size_t n);
void g726_decode(struct g726_state *s, enum g726_packing p, int16_t *out,
		 const uint8_t *in, size_t octets);

#endif
