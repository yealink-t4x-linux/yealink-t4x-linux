# BroadVoice16 and BroadVoice32

Broadcom's fixed-point code for the two BroadVoice codecs, built into baresip by our module [`t48bv`](../modules/t48bv) ([sip.md](../../docs/sip.md#codecs)). The code itself is downloaded at build time; this folder has what makes it ready to build: [`prepare.sh`](prepare.sh), our basic operators, one fix, and the renames. Nothing outside it knows more than [`broadvoice.cmake`](broadvoice.cmake), and the codecs' own headers that `t48bv/bv16.c` and `bv32.c` include.

| | BroadVoice16 | BroadVoice32 |
|---|---|---|
| Audio | narrowband, 8 kHz | wideband, 16 kHz |
| Bit rate | 16 kbit/s | 32 kbit/s |
| Frame | 5 ms: 40 samples in 10 bytes | 5 ms: 80 samples in 20 bytes |
| RTP (RFC 4298) | `BV16/8000`, dynamic payload type | `BV32/16000`, dynamic payload type |

## Where it comes from

Broadcom's releases, version 1.2 (October 2012). They are no longer on Broadcom's site, so they come from a mirror, [github.com/marrold/BroadVoice](https://github.com/marrold/BroadVoice), whose `v1.2-stock` release has the two zips as Broadcom shipped them:

| File | sha256 |
|---|---|
| `BroadVoice16OpenSource.v1.2.zip` | `56bb104ff730d3d19ff179e501b0b775213975ecbd6d94eb9727980504419860` |
| `BroadVoice32OpenSource.v1.2.zip` | `6923c6aa21e445a9a3a7faec794333862b3a271ba26650f91dea161ce76d24c2` |

[`prepare.sh`](prepare.sh) makes the tree the build compiles from them:

```sh
sip/broadvoice/prepare.sh DL DEST    # zips in DL (downloaded if not there), the tree in DEST
```

`sip/build.sh` runs it with its download folder, as does Buildroot's `broadvoice` package (`buildroot/package/broadvoice`), which downloads the zips itself and checks them against the same sums; baresip's CMake is given the result as `BROADVOICE_SRC`. Of each release's `FixedPoint/` it takes the codec, the common code (`bvcommon/`) and the test vectors. Not the floating-point code (the phone has no floating-point unit), nor the Windows, MKS and Solaris project files, nor Broadcom's `BroadVoice16.doc` and `BroadVoice32.doc`. To build from somewhere else, a newer release or a fork, change the address and the sums in `prepare.sh` and `buildroot/package/broadvoice`.

## What is changed

`prepare.sh` makes these changes; the mirror is left as Broadcom shipped it.

- **Line ends** are LF; Broadcom's are CRLF.
- **The basic operators are ours.** The fixed-point code is written in ITU-T's basic operators (`add`, `L_mac`, `norm_l`, ... from G.191, and `L_Extract`, `Mpy_32_16`, ... from G.729), whose code Broadcom left out of the release, asking you to download it from ITU-T. ITU-T's terms are not ours, so [`basop/`](basop) has our own, written from the operators' published definitions: 29 and 5 small functions that saturate. `bvcommon/basop32.c`, Broadcom's `#include` of ITU-T's code, is left out, and the ITU-T folders get one-line headers pointing to `basop/`. They are `static inline` in the headers, as they are most of what the codecs do, and on ARM the saturating ones are the single instructions ARMv6 has (`QADD`, `QSUB`, `SSAT`, `CLZ`). Every operator is renamed `bv_` (`bv_add`) so that none meets another library's `add` or libm's `round`. Unlike ITU-T's, only `shl` sets the overflow flag: the codecs read it in one place, BroadVoice32's decoder, straight after a `shr`, which is a `shl` for a negative shift. The flag is per thread, as baresip may encode and decode on different threads.
- **One fix to Broadcom's code**, in both codecs ([`patches/`](patches)): the coarse pitch search keeps its filter memory, eight values, in `dfm_h[4]` and the `dfm_l[4]` that follows it in the struct, reading and writing past the end of the first. It works where the compiler lays the struct out as written, but it is undefined behaviour, and the undefined behaviour sanitizer stops on it. The two are now one array, `dfm[8]`, of the same size in the same place.
- **Every global is renamed.** The two codecs' common code shares its names but not always its contents, and they define globals like `x2`, `grid` and `Levinson`. [`names.sh`](names.sh) made `bvNN/names.h`, a `#define` of each to `bv16_` or `bv32_` in front, and each file is compiled with it. It is in git, as it changes only with a new release (`names.sh DEST 16`, `names.sh DEST 32` on a tree `prepare.sh` made).

## Tests

[`test.sh`](test.sh) prepares the code (from the zips in `$DL`, by default `sip/build.sh`'s download folder), builds each codec's test program with our operators and runs Broadcom's vectors: the encoder's bits, the decoder's samples, and the decoder's with 10% of frames lost (concealed) must match Broadcom's to the bit. Then it checks that every global the codecs define has its prefix.

```sh
sip/broadvoice/test.sh                                              # any C compiler and nm
CC="cc -fsanitize=undefined -fno-sanitize-recover=all" sip/broadvoice/test.sh
```

All pass: on the Mac and Linux, with the undefined behaviour and address sanitizers, and built for the phone (ARMv6, musl) under qemu-arm (`CC=$T/bin/armcc RUN=qemu-arm`). Broadcom's floating-point code passes the sanitizer as it is (it keeps that filter memory as one array): the bug is only in the fixed-point code.

## Licence

Broadcom's code is LGPL-2.1 ([`COPYING`](COPYING), which `prepare.sh` puts beside it): "Copyright 2000-2012 Broadcom Corporation. This software is provided under the GNU Lesser General Public License, version 2.1". Ours in this folder, the operators and the scripts, is marked in each file. baresip links it statically into the firmware, whose source is all public (AGPL-3.0-or-later), which LGPL-2.1 allows. The releases make no statement about patents.
