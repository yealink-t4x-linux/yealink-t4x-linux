/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The G.726-32 coder (sip/modules/t48g726/g726.c) on its own: what goes
 * through it comes out close enough, codewords are packed as RFC 3551
 * says, and no stream of codewords makes the decoder misbehave. Run by
 * sip/test/g726-test.sh. Exit 0 when every check passed.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "g726.h"

#define N 16000                  /* two seconds at 8 kHz */

static int fails;

static void check(int ok, const char *what)
{
	printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok)
		fails++;
}

/* Encode and decode in 20 ms frames; SNR in dB after the first 100 ms */
static double round_trip(const int16_t *in, int16_t *out)
{
	struct g726_state e, d;
	uint8_t pkt[80];
	double se = 0, ss = 0;
	int i;

	g726_init(&e);
	g726_init(&d);
	for (i = 0; i < N; i += 160) {
		g726_encode(&e, G726_PACK_RFC3551, pkt, in + i, 160);
		g726_decode(&d, G726_PACK_RFC3551, out + i, pkt, 80);
	}
	for (i = 800; i < N; i++) {
		double err = (double)out[i] - in[i];

		se += err * err;
		ss += (double)in[i] * in[i];
	}
	return 10 * log10(ss / (se + 1));
}

int main(void)
{
	static int16_t in[N], out[N];
	struct g726_state a, b;
	uint8_t rfc[1], aal2[1];
	int16_t two[2] = {8000, -8000};
	double snr;
	int i, peak;
	char what[96];

	/* a 1 kHz tone, 10 dB below full scale */
	for (i = 0; i < N; i++)
		in[i] = (int16_t)(10362 * sin(2 * M_PI * 1000 * i / 8000.0));
	snr = round_trip(in, out);
	snprintf(what, sizeof(what), "1 kHz tone through and back: %.1f dB (want 20 or more)", snr);
	check(snr >= 20, what);

	/* three tones together, as speech has several */
	for (i = 0; i < N; i++)
		in[i] = (int16_t)(4000 * sin(2 * M_PI * 300 * i / 8000.0) +
				  3000 * sin(2 * M_PI * 1170 * i / 8000.0) +
				  2000 * sin(2 * M_PI * 2900 * i / 8000.0));
	snr = round_trip(in, out);
	snprintf(what, sizeof(what), "three tones through and back: %.1f dB (want 15 or more)", snr);
	check(snr >= 15, what);

	/* silence stays silent */
	memset(in, 0, sizeof(in));
	round_trip(in, out);
	for (i = 800, peak = 0; i < N; i++)
		if (abs(out[i]) > peak)
			peak = abs(out[i]);
	snprintf(what, sizeof(what), "silence decodes to silence: peak %d (want 64 or less)", peak);
	check(peak <= 64, what);

	/* RFC 3551: the first codeword in the low four bits; AAL2 the high */
	g726_init(&a);
	g726_encode(&a, G726_PACK_RFC3551, rfc, two, 2);
	g726_init(&b);
	g726_encode(&b, G726_PACK_AAL2, aal2, two, 2);
	check(rfc[0] == (uint8_t)(aal2[0] << 4 | aal2[0] >> 4) && rfc[0] != aal2[0],
	      "RFC 3551 and AAL2 packings are the same codewords, nibbles swapped");
	g726_init(&a);
	check((rfc[0] & 0x0f) == g726_encode_one(&a, two[0]),
	      "the first sample's codeword is in the low four bits");

	/* any stream of codewords: the decoder stays in range and recovers */
	{
		static uint8_t junk[N / 2];
		unsigned r = 1;
		int bad = 0;

		g726_init(&a);
		for (i = 0; i < N / 2; i++) {
			r = r * 1103515245 + 12345;
			junk[i] = r >> 16;
		}
		g726_decode(&a, G726_PACK_RFC3551, out, junk, N / 2);
		/* then silence: 0xff is the codeword pair for no difference */
		memset(junk, 0xff, sizeof(junk));
		g726_decode(&a, G726_PACK_RFC3551, out, junk, N / 2);
		for (i = N - 800; i < N; i++)
			if (abs(out[i]) > 256)
				bad++;
		check(bad == 0, "after random codewords, a quiet stream decodes quietly again");
	}

	printf("%s\n", fails ? "FAIL g726-unit" : "PASS g726-unit");
	return fails ? 1 : 0;
}
