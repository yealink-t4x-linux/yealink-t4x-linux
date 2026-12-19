/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The emulator protocol: between an emulator image's programs and the
 * emulator that runs them on a PC (docs/emu-protocol.md). Host builds only;
 * nothing here is on the phone.
 *
 * T48_EMU_LEVEL works as T48_API_LEVEL does for apps. The protocol only grows:
 * each addition (a message, a field, an option the emulator passes) raises the
 * level by 1, and a side skips what it does not know. An image states its level
 * in info.json ("emu") and in the screen's S message; an emulator boots only
 * the levels it supports.
 *
 * Levels:
 *  1 the screen socket (S, F, J out; K, T, H, R in), the sound socket (16 kHz
 *    mono s16le both ways), t48-sim --emu, t48-audiod --backend web:, the
 *    image layout and info.json, and t48-app's T48_HOST_BUILD.
 *  2 bin/t48-tls, the TLS helper, which t48-sim --emu tells apps of (T48_TLS)
 *    as the phone's shell does; the emulator passes nothing new. */
#ifndef T48_EMU_PROTO_H
#define T48_EMU_PROTO_H

#define T48_EMU_LEVEL 2

/* Screen socket. Every message both ways is
 *     u32 length (little-endian, counting the type byte) | u8 type | payload */
#define T48_EMU_MAX_IN 8192     /* the longest message the shell takes, with its length */

/* shell to emulator */
#define T48_EMU_HELLO 'S'       /* JSON: the screen and the level */
#define T48_EMU_RECT 'F'        /* u16 x, y, w, h, then w*h pixels as u32 0x00RRGGBB */
#define T48_EMU_STATE 'J'       /* JSON: lamps, backlight, phone and sound, when it changes */

/* emulator to shell */
#define T48_EMU_KEY 'K'         /* u8 down, then the key's name */
#define T48_EMU_TOUCH 'T'       /* u8 T48_TOUCH_UP/DOWN/MOVE, u16 x, u16 y */
#define T48_EMU_HOOK 'H'        /* u8 off hook */
#define T48_EMU_REFRESH 'R'     /* send S, the whole screen and J again */

/* Sound socket: no framing, 16-bit little-endian samples at this rate, one channel */
#define T48_EMU_RATE 16000

#endif
