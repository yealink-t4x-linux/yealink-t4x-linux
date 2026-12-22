# The app protocol

API level 14. This is the contract between the shell (`t48-shell`) and an app. `libt48` wraps it for C programs, but an app in any language can speak it directly. The C definitions are in [`libt48/include/t48_proto.h`](../libt48/include/t48_proto.h). The design reasons are in [architecture.md](architecture.md#screen-and-input).

## What an app is given

The shell starts the app's program from inside the app's folder, as an unprivileged user, with:

| | |
|---|---|
| `T48_SOCKET_FD` | number of an open Unix stream socket to the shell (3 today; read the variable, do not assume) |
| `T48_BUFFER_FD` | number of an open file to map as the screen (4 today) |
| `T48_APP_ID` | the id from the manifest |
| `T48_APP_DATA` | a folder the app may write to (also `HOME`) |
| `T48_FONTS_FD` | level 2: number of an open file holding the shell's fonts (5 today), to map read-only. See [The theme](#the-theme) |
| `T48_FLIP_FD` | level 3: number of an open file holding the flip buffers (6 today). See [Flipping](#flipping) |
| `T48_SOUND_FD` | level 4, with the `audio-out` permission: number of an open file holding the sound ring (7 today). See [Sound](#sound) |
| `T48_MIC_FD` | level 7, with the `audio-in` permission: number of an open file holding the microphone ring (8 today). See [Microphone](#microphone) |
| `T48_MODULES` | level 9: the folders of the app's installed [modules](#modules), in order of id, with colons between. Not set when it has none |
| `T48_TLS` | level 12: the path of the firmware's TLS helper, which makes TLS connections for the app so that it need not carry TLS itself ([tls.md](tls.md); libt48: `t48_tls_connect()`). Not set where there is none |
| `T48_AGENT` | level 12: `1` in the app's [agent](#agents), which is given no screen buffer and none of the descriptors after the socket. Not set in the app |

The app has no access to the framebuffer, the input devices or the sound hardware and does not need any.

**Serial ports.** Level 8, with the `serial` permission: USB serial adapters are passed over the socket when the app asks for one. See [Serial ports](#serial-ports).

**USB sticks.** Each FAT or exFAT stick in the socket is at `/run/media/NAME`, read-only: NAME is the volume label with anything but `A-Za-z0-9._-` made `_`, leading `._-` and trailing `_` dropped; or the device (`sda1`) when that leaves nothing or another stick has that label. It appears within a second of going in and goes when it is taken out, so list `/run/media` again when you need it rather than once at start. No permission is needed.

## The screen

Map `T48_BUFFER_FD` shared and writable for the size the shell gives in HELLO. It is a picture of the whole screen: one 32-bit word per pixel, `0x00RRGGBB`, rows `stride` bytes apart. Draw into it whenever you like, then send DAMAGE for the rectangle that changed; the shell copies that rectangle to the real screen. Nothing reaches the screen without a DAMAGE message. The size comes from HELLO: do not build it in.

**Which size.** 800 x 480, the T48S's screen, on every phone. On a phone with a smaller screen (the T46S: 480 x 272) the shell fits that picture to the screen, each screen pixel the average of the picture's pixels under it, so an app written for the T48S runs there unchanged, small and a little soft. An app whose manifest says `"screen": "any"` (level 6) is given the screen's own size instead and must lay itself out from the width and height in HELLO; its picture is then shown pixel for pixel. The format is XRGB8888 either way: the shell packs it to the T46S's 16-bit panel, and turns it, as it copies.

**What there is to press with.** HELLO's `flags` (level 6) say whether the screen takes touches (bit 0) and whether there are four soft keys under it (bit 1); with libt48, `t48_has_touch()` and `t48_has_softkeys()`. A phone without touch has the soft keys. An app that uses them says what they do along the bottom edge, each label above its key: `t48_ui_softkeys()` draws them as the shell's own screens do. A shell older than level 6 sends HELLO without `flags`: take that as touch and no soft keys.

## Messages

Each message is a 4-byte header then the payload. All numbers are little endian.

```
u16 type
u16 len      payload bytes that follow
```

Skip any type you do not know: that is how later levels stay compatible.

Shell to app:

| Type | Name | Payload |
|---|---|---|
| 1 | HELLO | `u16 api, u16 width, u16 height, u16 format (0 = XRGB8888), u32 stride, u32 size`, and from level 6 `u32 flags` (1: touch, 2: soft keys, 4 from level 7: this app has the [phone keys](#phone-keys)). Always first. An app takes as much of it as came: 16 bytes before level 6, 20 since. |
| 2 | SETTING | `key=value` text, no terminator. One per setting in the manifest, before START. Level 13: then one per setting of each of its [modules](#modules), as `<module id>:<key>=<value>`. |
| 3 | START | none. Map the buffer, answer READY, draw. |
| 4 | KEY | `u16 code, u8 state (1 pressed, 0 released), u8 0`. To a level 3 app: `u16 code, u8 state, u8 0 x 5, u64 time` |
| 5 | TOUCH | `u8 state (0 up, 1 down, 2 move), u8 0, i16 x, i16 y` in screen pixels. To a level 3 app: the same, then `u16 0, u64 time` |
| 6 | PAUSE | none. The app is off the screen. |
| 7 | RESUME | none. The app is in front again: redraw everything. |
| 8 | QUIT | none. Exit within one second. |
| 9 | THEME | level 2: the look, as below. Before START, and again whenever the owner changes it. |
| 10 | FLIPINFO | level 3: `u16 count, u16 0, u32 size, u32 period`. Before START. See [Flipping](#flipping) |
| 11 | FLIPPED | level 3: `u16 buffer, u16 0, u32 frame, u64 time`. The answer to FLIP |
| 12 | CALL | level 7: `u8 state, u8 0 x 3, char number[64], char name[64]`. To an app that sent CALLS 1: 1 a call is ringing, 0 it has gone. See [Phone keys](#phone-keys) |
| 13 | PORT | level 8: `u16 id, u8 present, u8 interface, u16 vid, u16 pid, char name[16], char driver[16], char manufacturer[32], char product[32], char serial[32]`. A serial port came (present 1) or went (0). See [Serial ports](#serial-ports) |
| 14 | PORT_OPENED | level 8: `u16 id, u16 result`. The answer to PORT_OPEN; with result 0 the open port comes with it |
| 15 | ACCOUNT_STATE | level 11: `u8 slot, u8 state, u8 0 x 2, char aor[128], char why[64]`. One of the app's [accounts](#sip-accounts) changed |
| 16 | SIP_NOTIFY | level 11: `u8 slot, u8 0, u16 body_len, char event[64], char content_type[64]`, then the body. A NOTIFY came to one of them |
| 17 | SIP_RESPONSE | level 11: `u32 token, u16 code, u16 0, char reason[64]`. The final answer to SIP_REQUEST; code 0: not sent, and why |
| 18 | CALL_STATE | level 11: `u8 state, u8 slot, u16 code, char peer[128], char reason[64]`. The app's own [call](#calls) changed: 0 idle, 1 calling, 2 ringing, 3 up |
| 20 | OPENED | level 12: `char action[64]`, NUL padded. One of the app's [notifications](#notifications) was opened, by the owner or by the shell, and this is its action. Sent after START to an app started for it, and before RESUME to one that was waiting |
| 19 | MCAST_STATE | level 11: `u8 state, u8 receiving, u16 0, char group[24], char from[48], char reason[64]`. Its [multicast group](#multicast) changed: 0 off, 1 listening, 2 talking, 3 paused |

App to shell:

| Type | Name | Payload |
|---|---|---|
| 0x81 | READY | `u16 api`: the level the app was written for |
| 0x82 | DAMAGE | `u16 x, u16 y, u16 w, u16 h` |
| 0x83 | PAUSED | none. Optional answer to PAUSE: "freeze me now". |
| 0x84 | | not used |
| 0x85 | FLIP | level 3: `u16 buffer, u16 0`. Show this flip buffer at the next refresh |
| 0x86 | LAMPS | level 5: `u8 set, u8 release, u8 level[4]`. See [Lamps](#lamps) |
| 0x87 | LAMP_PATTERN | level 5: `u8 mask, u8 flags, u16 count`, then `count` keys of `u16 ms, u8 level, u8 0` |
| 0x88 | MIC | level 7: `u8 on, u8 0 x 3`. Start (1) or stop (0) the [microphone](#microphone) |
| 0x89 | ROUTE | level 7: `u8 route, u8 0 x 3`. Where the app is heard and hears from: 0 the loudspeaker, 1 the handset, 2 the headset. See [Phone keys](#phone-keys) |
| 0x8a | CALLS | level 7: `u8 on, u8 0 x 3`. 1: this app shows incoming calls itself ([Phone keys](#phone-keys)); 0, the default: they are turned away while it is in front |
| 0x8b | CALL_DO | level 7: `u8 act, u8 route, u8 0 x 2`. For the call it is showing: 1 answer on `route` (as ROUTE), 2 reject (the caller hears busy), 3 sound the ringer, 4 silence it |
| 0x8c | PORT_OPEN | level 8: `u16 id, u16 0`. Give me this serial port |
| 0x8d | VOLUME | level 10: `u8 level, u8 pad[3]`. Play my sound at this volume, 0 to 15, and send me the volume keys. See [The app's own volume](#the-apps-own-volume) |
| 0x8e | ACCOUNT | level 11: `u8 slot, u8 on, u8 transport, u8 0, u32 regint, char user[64], char domain[64], char auth_user[64], char password[64], char proxy[128], char codecs[64], char contact_params[64]`. Register one of my [accounts](#sip-accounts) (on 1), or remove it (0) |
| 0x8f | SIP_REQUEST | level 11: `u8 slot, u8 0, u16 headers_len, u16 body_len, u16 0, u32 token, char method[16], char uri[128]`, then the header lines and the body. Send it from that account |
| 0x90 | DIAL | level 11: `u8 slot, u8 0, u16 headers_len, char uri[128]`, then `headers_len` bytes of header lines. [Call](#calls) a number at that account's server, or a `sip:` URI, from it |
| 0x91 | HANGUP | level 11: none. End my call |
| 0x92 | DTMF | level 11: `u8 key, u8 0 x 3`. Send a tone in my call: `0`-`9`, `*`, `#`, `A`-`D` |
| 0x93 | MCAST_JOIN | level 11: `char group[24], char codec[32], u8 pt, u8 0 x 3`. Listen to a [multicast group](#multicast) |
| 0x94 | MCAST_LEAVE | level 11: none. Leave it |
| 0x95 | MCAST_TALK | level 11: `u8 on, u8 0 x 3`. Send my microphone to it (1), or stop (0) |
| 0x96 | NOTIFY | level 12: `u32 id, u8 level, u8 sound, u16 0, u32 ttl_s, char title[48], char text[96], char action[64], char picture[64]`, texts NUL padded. Something happened: a [notification](#notifications) |
| 0x97 | NOTIFY_CANCEL | level 12: `u32 id`. That one is over |

Key codes: digits, `*` and `#` are their ASCII characters; up 0x100, down 0x101, left 0x102, right 0x103, OK 0x104, back 0x105. Level 3: the four soft keys of a phone that has them, left to right, 0x110 to 0x113.

Every `time` is in microseconds on `CLOCK_MONOTONIC`, the clock the app's own `clock_gettime` reads. The shell sends the level 3 forms of KEY and TOUCH, and the soft keys, only to an app that answered READY with 3 or more.

## Flipping

Level 3, for games and anything else that draws the whole screen many times a second. `T48_FLIP_FD` holds `count` pictures of the screen, one after another, `size` bytes each, laid out as HELLO says. Map it shared and writable. Draw a whole picture into one buffer and send FLIP: the shell puts it on the screen at the next refresh, all at once, so nothing tears. FLIPPED comes back when it is there.

- On the T48S the screen is pointed at the buffer itself. Nothing is copied, and the buffers are ordinary cached memory, quick to read back.
- Do not draw in a buffer between its FLIP and the FLIPPED of the next one: it is on the screen, or about to be. With three buffers there is always one free, so the next picture can be started at once.
- One FLIP at a time. A FLIP sent before the last one's FLIPPED replaces it; both are answered.
- While an app is flipping, the screen stays bright.
- `frame` counts the screen's refreshes. A step of more than one between two FLIPPEDs is a refresh the app missed. `period` in FLIPINFO is one refresh in microseconds: 14746 on the T48S (67.8 a second), 16667 in the simulator. The rate an app can hold is that, or a half or a third of it.
- A buffer holds what was last drawn in it, two or three pictures ago, not the last picture.
- DAMAGE goes back to the shared buffer: the shell shows all of it and stops flipping. FLIP starts again.
- After PAUSE a FLIP is answered at once and not shown. When the app is back in front the shell shows its last flipped picture itself.
- `count` 0, or no FLIPINFO at all (a level 2 shell): draw in the shared buffer and send DAMAGE.

On a screen with no spare frames of its own (the T46S, the simulator, and any picture the shell has to fit) the buffers are a file in memory, a FLIP is one copy to the screen and FLIPPED comes sixty times a second. At the T46S's own 480 x 272 that copy is 130,000 pixels packed to 16 bits, a few milliseconds; a fitted 800 x 480 picture costs several times that, which is the best reason for a game to say `"screen": "any"`.

The T48S's screen is 800 x 480 at 32 bits and nothing smaller is on offer: the LCD controller cannot stretch a picture. A game that draws 400 x 240 doubles each pixel into the flip buffer itself (`t48_blit_scaled`). Why there is no 16-bit mode is in [architecture.md](architecture.md#flipping).

What it costs on the T48S, measured with `libt48/examples/fliptest`. Memory moves at about 160 MB a second, so filling the screen once is 10 ms of the 14.7 ms a refresh lasts:

| | |
|---|---|
| a bar redrawn, flipped | 67.8 a second, none missed |
| every pixel redrawn, flipped | 67.8 a second, none missed, 10.7 ms of each frame spent drawing |
| 400 x 240 made and doubled, flipped | 67.8 a second, none missed, 9.6 ms |
| every pixel redrawn where the shell must copy each flip | 43 a second, refreshes missed |

## Sound

Level 4, for an app whose manifest has the `audio-out` permission. One format: 16000 samples a second, one channel, signed 16-bit, which is what the phone's codecs run at. `T48_SOUND_FD` is a ring of samples in memory shared with the audio service ([audiod.md](audiod.md#an-apps-sound)). Map all of it shared and writable (`fstat` gives the size). Nothing is sent and nothing is copied on the way: the app writes samples, the service takes them out 20 ms at a time.

```
u32 magic       0x53383454 ("T48S")
u32 rate        16000
u32 frames      samples the ring holds: 4096
u32 data        where the samples start, in bytes
u32 rd          the service's: samples taken
u32 state       the service's: 0 off, 1 playing, 2 held
u32 delay       the service's: samples from the ring to the loudspeaker
u32 dry         the service's: times the ring ran empty while playing
u32 wr          the app's: samples written
u32 waiting     the app's: not 0 asks to be woken when rd moves
```

- **To play:** put samples at `data[wr % frames]` onwards, then add the number to `wr`. `wr` and `rd` count up for ever and wrap at 2^32; `wr - rd` is what is waiting and must not pass `frames`. The app writes the samples, `wr` and `waiting`, and nothing else.
- **To wait for room:** set `waiting` to 1 and sleep in `futex(FUTEX_WAIT)` on `rd`, with a timeout. Or look again later: the service takes 320 samples every 20 ms.
- **How much to keep waiting:** 320 samples or more whenever the service comes for them, or there is a gap. A sound starts when 320 are there, or after 60 ms if it is shorter than that.
- **Delay:** what is waiting, plus `delay`, plus 10 ms on average for the service's next take. Measured on the T48S with 640 samples waiting at most: 65 ms from a write to the loudspeaker.
- **Stop writing and there is silence.** Nothing is played twice. `dry` counts each time the ring ran out.
- **Where it is heard:** the loudspeaker, at the owner's Apps volume, unless the app holds [its own volume](#the-apps-own-volume). The volume keys change that volume while the app is in front. The [loudspeaker's limit](audiod.md#the-loudspeakers-limit) applies: a full-scale sample at volume 15 is on it, so sound from an app is quiet beside a desktop loudspeaker, and nothing an app writes can be louder.
- **Calls win.** `state` 2: the phone is ringing, playing a tone, or in a call. Samples are taken at the same rate and not played. Lifting the handset, Speaker and Headset start a call as they always do; the app is paused.
- **Off the screen is silent,** from PAUSE on, and what was waiting is dropped. `state` 0: nothing is taken. Throw samples away at the rate they would have played, so a program that keeps time by its sound still does. `state` is also 0 when there is no audio service, as in the simulator.
- **No `T48_SOUND_FD`:** no permission, a level 3 shell, or a kernel without memfd (Linux 3.6). Carry on without sound.

With libt48: `t48_sound_open()`, then `t48_sound_write()` (waits for room) or `t48_sound_put()` and `t48_sound_free()` (never wait), `t48_sound_latency_us()`, `t48_sound_buffer()` for how much may wait (1024 samples unless told), `t48_sound_close()`. They do all of the above, the throwing away included, so an app need not look at `state`. `t48_resample()` turns 8000 to 96000 Hz, mono or stereo, into the ring's format in whole numbers: a mean when going down, a straight line going up. The smallest program that plays anything is [`libt48/examples/tones`](../libt48/examples/tones/tones.c).

In the simulator there is no sound: writing keeps the right pace and the samples go nowhere. To hear or measure them, run `t48-audiod --spk out.wav` and give the simulator `--audio` with its control socket.

### The app's own volume

Level 10. An app can hold its own volume, so the volume keys change how loud that app is and nothing else, and the app decides what they do.

- **Taking it:** the app sends VOLUME with a level, 0 (silent) to 15 (a full-scale sample on the loudspeaker's limit). From then on, while it is in front, its sound plays at that level, whatever the owner's Apps volume, and the volume keys come to it as KEY `T48_KEY_VOLUP` (0x130) and `T48_KEY_VOLDOWN` (0x131), each press and release.
- **The app keeps it:** it sends VOLUME again with each change, saves the level wherever it keeps its own things (a file in `$T48_APP_DATA`), and sends it again when it starts. It shows the level itself: the shell shows nothing over an app.
- **Off the screen, or gone,** app sound is at the owner's Apps volume again, and the volume keys are the shell's. Back in front, the app's level applies again without it sending anything. The owner's Apps volume is never changed by it.
- **Until it sends VOLUME,** and for an app below level 10, nothing changes: the shell keeps the volume keys, and the app's sound plays at the owner's Apps volume. An app built with a newer libt48 does not get the keys just for that.
- **An older shell** skips VOLUME and keeps the keys. HELLO's `api` says which: below 10, it is the owner's volume.

With libt48: `t48_sound_volume(level)`, and `t48_volume_own()` says whether the shell lets the app hold it. An app that keeps a radio's or a player's volume in its own screens would call `t48_sound_volume()` at start with the saved level, then on each key.

## Microphone

Level 7, for an app whose manifest has the `audio-in` permission. The phone's base microphone, in the format of [sound](#sound): 16000 samples a second, one channel, signed 16-bit. `T48_MIC_FD` is a ring in memory shared with the audio service ([audiod.md](audiod.md#an-apps-microphone)). Map all of it shared and writable.

```
u32 magic       0x4d383454 ("T48M")
u32 rate        16000
u32 frames      samples the ring holds: 8192
u32 data        where the samples start, in bytes
u32 wr          the service's: samples written
u32 state       the service's: 0 off, 1 on, 2 held
u32 waiting     the app's: not 0 asks to be woken when wr moves
```

- **To start:** send MIC 1. While the app is in front the service writes 320 samples every 20 ms at `data[wr % frames]` onwards and then adds 320 to `wr`, which counts up for ever and wraps at 2^32. MIC 0 stops it. A permission alone does not switch the microphone on.
- **To read:** keep your own count of what you have read, and take what lies between it and `wr`. The service never waits for the app and never looks at what it has read: more than `frames` behind, and the oldest are gone.
- **To wait:** set `waiting` to 1 and sleep in `futex(FUTEX_WAIT)` on `wr`, with a timeout. The service wakes it after each write.
- **The base microphone,** with the loudspeaker as for an app's sound. Lifting the handset, Speaker and Headset start a call as they always do, and the app is paused, unless the app has taken over the [phone keys](#phone-keys): then ROUTE moves the microphone to the handset or headset.
- **Settling.** The first 0.5 s after it comes on is silence while the microphone's front end settles, with `state` 2. The DC offset is taken off.
- **Calls win.** While the phone rings or plays a tone, `state` is 2 and silence is written at the same rate.
- **Off the screen,** from PAUSE on, nothing is written and `state` is 0. It starts again by itself on RESUME if the app had asked for it. `state` is also 0 when there is no audio service, as in the simulator.
- **Never to a call.** What an app hears is not played or sent anywhere else.
- **No `T48_MIC_FD`:** no permission, a shell older than level 7, or a kernel without memfd. MIC is then ignored.

With libt48: `t48_mic_open()` (sends MIC 1), `t48_mic_read()` and `t48_mic_available()` (never wait), `t48_mic_wait()`, `t48_mic_live()` (state 1), `t48_mic_lost()` (samples lost by reading too slowly), `t48_mic_close()` (MIC 0). The smallest program that hears anything is [`libt48/examples/mic`](../libt48/examples/mic/mic.c), a level meter.

In the simulator there is no microphone unless it is given an audio service: run `t48-audiod --mic in.wav` and give the simulator `--audio` with its control socket.

## Phone keys

Level 7, for an app whose manifest has the `override-phone` permission, while it is in front. HELLO's flag 4 says it has them; with libt48, `t48_phone_keys()`. The app takes priority over the phone: a radio in the middle of a transmission is never cut off by a call.

- **The keys.** Lifting the handset and the phone keys come to the app as KEY, each press and release, in place of starting a call: `0x120` HOOK (press: the handset lifted; release: put down), `0x121` SPEAKER, `0x122` HEADSET, `0x123` MUTE, `0x124` HOLD, `0x125` TRANSFER, `0x126` REDIAL, `0x127` MESSAGE.
- **The shell keeps** Home (a long press on X), which is how the owner leaves the app to make a call, and the volume keys unless the app holds [its own volume](#the-apps-own-volume).
- **Where the handset is.** After START and RESUME a handset already lifted is sent as a HOOK press. PAUSE means every phone key is up: anything the app did because one was down ends there.
- **Leaving with the handset lifted** (Home, a crash) starts nothing: no dial tone until the handset has been put down and lifted again.
- **ROUTE** moves the app's [sound](#sound) and [microphone](#microphone) to the handset or headset, and back to the loudspeaker. Off the screen they go back to the loudspeaker by themselves and stay there: an app that wants the handset again when it is back sends ROUTE again (a handset still lifted comes as a HOOK press). The ringer always uses the loudspeaker.
- **Without the permission,** or for an app written for an older level, the keys start calls as always and ROUTE and CALLS are ignored (the shell logs it once).

**Incoming calls.** A call that comes in while the app has the phone does not pause it.

- **An app that sent CALLS 1** gets CALL, state 1, with who is calling, and shows it however suits it: a radio can wait for the end of a transmission. The ringer is silent until the app sends CALL_DO 3 (and 4 silences it again). CALL_DO 1 answers on the route given: the phone then takes the screen for the call and the app is paused until it ends. CALL_DO 2 rejects it: the caller hears busy (SIP 486). CALL, state 0, says it stopped ringing, whichever way.
- **An app that did not** has the call rejected for it at once: the caller hears busy, and the call list has it as missed.
- **If the app leaves the front** while a call it is showing still rings, the call becomes the phone's: on its screen, ringing, answered or declined as usual.
- Do not disturb and Always forwarding come first, as without an app.

With libt48: `t48_phone_keys()`; `T48_KEY_HOOK` and the others as key events; `t48_audio_route(T48_ROUTE_HANDSET)` (`T48_ROUTE_SPEAKER`, `T48_ROUTE_HEADSET`); `t48_calls_take(1)`, then `T48_EV_CALL` (state 1 ringing, 0 gone) with `t48_call_number()` and `t48_call_name()`, and `t48_call_answer(route)`, `t48_call_reject()`, `t48_call_ring(on)`. A radio, for example, keys its transmitter on HOOK pressed and releases it on HOOK released, with the handset's microphone, and shows a call once it is back to receive.

## Lamps

Level 5, for an app whose manifest has the `lamps` permission, while it is in front.

| Lamp | | |
|---|---|---|
| 0 | message | red, top right of the case. On or off: on from level 128. Slow: twenty changes a second at most, each costing the phone 7 ms |
| 1 | Headset key | green, 255 levels |
| 2 | Mute key | red, under Headset, 255 levels |
| 3 | Speaker key | green, under Mute, 255 levels |

A mask has bit `n` for lamp `n`. Levels are 0 to 255 as the eye takes them: equal steps look equal, so a fade is a plain count ([how](../kernel6/README.md#key-lamps)).

- **LAMPS** sets each lamp in `set` to its `level`, now, and gives each lamp in `release` back to the phone. Send it as often as you draw, to keep time with music.
- **LAMP_PATTERN** hands the shell a fade to run by itself, the same on every lamp in `mask`. From where the lamp is, it goes in a straight line to each key's level over that key's `ms`, one key after another; `ms` 0 is a jump. At the end the lamp stays at the last level, or with `flags` 1 goes round again from the first key. 1 to 32 keys. The shell steps it fifty times a second.
- A new LAMPS or LAMP_PATTERN for a lamp replaces what it was doing.
- **A lamp the app has set is the app's** until it is released. The phone keeps track of what it wants on it meanwhile (mute, a missed call, a message waiting) and shows that the moment it has the lamp back.
- **Calls win.** PAUSE takes every lamp back at once, and that is what a call does to an app. So do QUIT and the app's end. After RESUME the lamps are the phone's: set them again.
- Without the permission both messages are ignored. A lamp the phone has not got is ignored.

With libt48: `t48_lamp()`, `t48_lamps_set()`, `t48_lamp_pattern()`, `t48_lamp_fade()`, `t48_lamp_pulse()`, `t48_lamps_release()`; `t48_lamps_ok()` is 0 on an older shell, where the rest do nothing. [`libt48/examples/lamps`](../libt48/examples/lamps/lamps.c) uses all of them. The simulator has no lamps and says what would be lit: `lamp.headset` and so on ([shell.md](shell.md#the-simulator)).

What it costs on the T48S: a lamp at a level between off and full takes 0.5% of the processor, three at different levels 1%, 2% at worst. A pattern on three lamps takes the shell 1% more; fifty LAMPS a second, 2%.

## Serial ports

Level 8, for an app whose manifest has the `serial` permission and that answered READY with 8 or more. These are USB serial adapters in the phone's socket: FTDI, CH340 and CH341, CP210x, PL2303, and CDC-ACM devices such as STM32 and RP2040 boards. They are root's alone on the phone, so the shell opens one for the app and passes it over.

- **What is plugged in.** After READY the shell sends a PORT for each port, and another whenever one comes or goes; it looks twice a second. A port's `id` is not used again while the shell runs, so one taken out and put back has a new id, even when it is back before the shell next looks. Choose a port by what it is (`vid` and `pid`, `product`, `serial`), not by `name`: names follow the order things were plugged in. Strings are NUL padded and empty when the device does not say.
- **Getting one.** Send PORT_OPEN with its id. PORT_OPENED answers at once, with `result` 0 and the open port passed with it on the socket as `SCM_RIGHTS`, or 1 (no port has that id now), 2 (it would not open) or 3 (no `serial` permission). Read the socket with `recvmsg`, not `read`, or the port is lost. The port is opened only when asked for: opening raises DTR on most adapters, and that resets many boards.
- **What it is.** An ordinary terminal: raw, 8 bits, no parity, one stop bit, the modem lines ignored, blocking, at the speed it had. Set the speed and anything else with termios. Nobody else can open it while the app has it (`TIOCEXCL`). On an FTDI adapter the shell sets the latency timer to 1 ms, from 16, for audio over serial.
- **When it goes.** The port is the app's until the app closes it or exits. Taken out, reads return 0 or an error, and a PORT says it went.
- **Calls and Home** leave the port alone: a paused app keeps it, and is frozen with it open.
- Without the permission no PORT is sent and PORT_OPEN is answered 3.

With libt48: `t48_ports()` gives the list, kept up to date as `T48_EV_PORT` comes; `t48_port_open()` asks and waits for the answer, and gives the port or -1; `t48_ports_ok()` is 0 on an older shell. [`libt48/examples/ports`](../libt48/examples/ports/ports.c) lists the ports, opens one and shows what it sends. In the simulator the ports are whatever `T48_SYS` and `T48_DEV` point at; `tests/serial/` makes stand-ins from pseudo-terminals ([shell.md](shell.md#the-simulator)).

## SIP accounts

Level 11, for an app whose manifest has the `sip` permission and that answered READY with 11 or more. The app has up to 8 accounts of its own, numbered 0 to 7 by the app, beside the owner's: an app that stands in for a terminal of some system registers as that terminal, hears what its server tells it, and answers. baresip keeps them (t48sipmsg, [sip.md](sip.md#an-apps-accounts)).

- **They are the app's alone.** The phone never calls out from them or shows them; a call that comes to one is turned away busy: apps make calls, and do not answer them. They register while the app runs, in front or not, and the shell removes them, which unregisters them, when it ends. If baresip starts again they are registered again.
- **ACCOUNT** registers one with those details, or registers it again with new ones, and with `on` 0 removes it. Strings are zero-terminated. `domain` is the server's host, with `:port` if not the usual; `auth_user` empty is `user`; `proxy` is an outbound proxy (host, host:port, or a `sip:` or `sips:` URI), empty for none; `codecs` are baresip's names in order with commas between (`G726-32/8000/1,PCMU/8000/1`), empty for the phone's usual: Opus, G.722, PCMU and PCMA, not G.726 or BroadVoice; `transport` 0 UDP, 1 TCP, 2 TLS; `regint` 60 to 86400 seconds, 0 for 600; `contact_params` are parameters for the Contact URI of its REGISTERs, with semicolons between (`line=1`), empty for none: some servers read them. None but `contact_params` may hold `;`, `<`, `>`, `"` or spaces, as baresip's accounts have no quoting; `contact_params` has only letters, digits, `-_.!~*'%=` and the semicolons between them. The password never reaches the log.
- **ACCOUNT_STATE** follows each change: 0 off, 1 registering, 2 registered, 3 failed (`why` has the server's answer, `401 Unauthorized`, and baresip tries again), 3 also with `No service` while the phone has no SIP service, and it registers when the service is back (on a phone with no account of its own, the service starts for the app's within a few seconds); 4 refused: not taken, and `why` says why (`Bad user`, `Bad contact parameters`, `Already an account`, `Not permitted`). `aor` is its address, `sip:user@domain`.
- **SIP_NOTIFY.** A NOTIFY to one of them outside a call (a server telling its terminals something, with no subscription) is answered 200 by the phone and sent on with its Event and Content-Type, and its body up to 3072 bytes. A bigger one is answered and not sent on.
- **SIP_REQUEST** sends a request outside a call from one of them: NOTIFY, MESSAGE, INFO, OPTIONS or PUBLISH, to `uri`. The header lines are the app's (`Event: x`, each ending CRLF, no empty line); the phone adds Content-Length, and answers a challenge with the account's password. Headers and body together are at most 8192 bytes. `token` is the app's own; SIP_RESPONSE gives it back with the final answer's status and reason, or code 0 and why it was not sent (`No such account`, `Method not allowed`, `Too big`).
- A frozen app finds what came for it waiting when it is back.
- Without the permission, ACCOUNT is answered with state 4 and `Not permitted`, and SIP_REQUEST with code 0 and the same.

With libt48: `t48_account_set()` with a `t48_account`, or NULL to remove; `T48_EV_ACCOUNT` as each changes, and `t48_account_state()`, `t48_account_aor()`, `t48_account_why()`; `T48_EV_SIP_NOTIFY`, and `t48_sip_notify(&ev)` for the NOTIFY; `t48_sip_request()`, which returns the token, and `T48_EV_SIP_RESPONSE` with it as `id` and the status as `state`, the reason from `t48_sip_reason(&ev)`. `t48_sip_ok()` is 0 on an older shell. [`shell/tests/sipapp.c`](../shell/tests/sipapp.c) registers two accounts and answers what comes to them.

### Calls

The same permission lets the app make one call at a time from its accounts, and draw it itself: a terminal that dials a menu and steers it with tones. A call sends the microphone to the far end, which is why it goes with the permission and why the owner always sees it.

- **Only in front.** DIAL is refused while the app is off the screen, and the call is hung up the moment it leaves the front (Home, an owner's call it does not show) or ends. Nothing makes a call the owner cannot see.
- **CALL_STATE** follows DIAL: 1 calling, 2 the far end ringing, 3 up, and 0 when it is over, with the far end's status and reason (`486`, `Busy Here`), or code 0 and why (`Hung up`, `Not in front`). One refused before it was made is a CALL_STATE 0 with code 0 and why: `Not in front`, `Already in a call`, `Busy` (the owner is on a call), `No such account`, `Bad number`, `Bad headers`, `No service`, `Not permitted`. `peer` is what was dialled, then the far end's URI.
- **Its sound** is on the loudspeaker, with the Speaker lamp lit. Lifting the handset moves it there, and putting it down moves it back. An app that also has the [phone keys](#phone-keys) gets the handset as a key instead, and chooses with ROUTE. The volume keys set the call's volume and Mute mutes it, unless the app holds [its own volume](#the-apps-own-volume). The other phone keys do nothing while the call is up.
- **Headers.** DIAL may carry header lines of the app's for the INVITE (`Call-Info: x=1`, each ending CRLF, no empty line), up to 8 lines and 512 bytes; that INVITE only. Not the ones the phone writes itself (Via, From, To, Call-ID, CSeq, Contact, Max-Forwards, Route, Record-Route, Content-*, Allow, Supported, Require, Authorization, User-Agent, Session-Expires, Min-SE, Expires, Event): with one of those the call is not made, and CALL_STATE 0 says why. Lines that are not headers are `Bad headers`.
- **DTMF** sends `0`-`9`, `*`, `#` and `A`-`D` as RFC 2833 events, and the owner hears a key tone.
- **The phone stays out.** No call screen, no entry in the calls list. A call to the owner's accounts while it is up is turned away busy, and is in the calls list as missed.

With libt48: `t48_dial()`, or `t48_dial_headers()` with header lines, `t48_hangup()`, `t48_dtmf()`, and `T48_EV_APPCALL` with the state; `t48_appcall_peer()`, `t48_appcall_code()` and `t48_appcall_reason()` say the rest.

## Multicast

Level 11, for an app whose manifest has the `multicast` permission and that answered READY with 11 or more. Push to talk over an IPv4 multicast group, as paging and intercom systems do, with no SIP: one group at a time, half duplex. baresip does the audio (t48mcast, [sip.md](sip.md#multicast-audio)).

- **MCAST_JOIN** listens to `group`, `ADDR:PORT` (`239.1.2.3:5004`), in `codec`, baresip's name for one at 8 or 16 kHz mono (`PCMU`, `G722`, `G726-32`, `BV32`, `BV16`), with RTP payload type `pt`, or 255 for the codec's own fixed one. What comes in is heard as the app's own call would be: on the loudspeaker, or the handset while it is lifted (and talking uses the same one's microphone). Lifting the handset does not open the phone's screen, and nor do Speaker and Headset: like the other keys that would start a call, they do nothing while the app listens. The Speaker lamp stays off, as this is no call. A group already joined is left first. Groups 224.0.0.0 to 224.0.0.255, the local network's own, are refused.
- **Talking only on a press.** MCAST_TALK 1 sends the microphone to the group instead, and is taken only within a second of the owner pressing a key or touching the screen in the app: a press starts it, and it need not be held. MCAST_TALK 0 stops. The Mute lamp is lit while the app talks.
- **Only in front.** Leaving the front (Home, a call) stops talking and leaves the group; coming back joins it again. The app ending leaves it.
- **A call pauses it**, the owner's or the app's own: MCAST_STATE 3 until the call ends, then 1 again. Talking does not start again by itself.
- **MCAST_STATE** follows each change: 0 off, 1 listening, 2 talking, 3 paused (a call, or off the screen). `receiving` is 1 while a stream comes in, and `from` says who sends it. `reason` says why the last request was refused, the state staying as it was: `Bad group`, `Bad codec`, `Bad payload type`, `Not listening`, `In a call`, `Not in front`, `No key pressed`, `No service`, `Not permitted`; and when baresip cannot do it, `Cannot join` (the group is then off), `No microphone`, `No sound`.

With libt48: `t48_mcast_join()`, `t48_mcast_leave()`, `t48_mcast_talk()`, and `T48_EV_MCAST` with the state, and `id` 1 while a stream comes in; `t48_mcast_from()` and `t48_mcast_reason()` say the rest. [`shell/tests/sipapp.c`](../shell/tests/sipapp.c) joins a group and talks to it.

## Notifications

Level 12, from an app that answered READY with 12 or more, in front or not, and from its [agent](#agents). The app says what happened and how much it matters; the shell decides how it is shown, from that and what the owner allows the app (Settings, App settings, Notifications). No app picks lamps, sounds or the screen itself, so every app behaves the same way and the owner has one place to say what each may do.

![An alert's banner with the camera's picture, over the idle screen](img/notify-banner.png) ![The Notifications list](img/notify-list.png)

![The same banner on a T46S](img/notify-banner-t46s.png)

| `level` | | Shown |
|---|---|---|
| 0 | info | listed, quietly |
| 1 | notice | and a line on the idle screen, the message lamp (slow) and a soft sound |
| 2 | alert | and it lights the screen, with a banner over the shell's own screens for 10 s (OK opens it, X puts it away), and sounds |
| 3 | urgent | and it opens the app by itself, with its action, when the phone is idle (the idle screen, Apps, the call list, Notifications) |

- **`sound`** is a hint: 0 the level's own (a tick for a notice, the alert for an alert or urgent one), 1 none, 2 doorbell, 3 chime, 4 alert, 5 tick. They are built in and short, and play once on the loudspeaker at the ringer volume ([audiod.md](audiod.md)). An app's notifications make a sound at most every 3 s.
- **`id`** is the app's own: a second NOTIFY with the same id replaces the first, as the newest. NOTIFY_CANCEL takes it out of the list.
- **`action`** comes back in OPENED when the notification is opened: by the owner from the banner or the list, or by the shell for an urgent one. The app should then show what it is about (the camera that saw something). The notification is then seen and leaves the list.
- **`ttl_s`**: it leaves the list by itself after that many seconds; 0 keeps it until it is seen.
- **`picture`**, optional: the name of a binary PPM (P6, up to 4096 x 4096) the app has written in its own folder (`T48_APP_DATA`), such as a camera's still. The shell reads it when the NOTIFY comes, so the app may write the next one under the same name once it has sent this; it must be a plain file of the app's own (no links), and is fitted to 240 x 135. It is shown on the left of the banner, which grows to fit it, and small in the list. Only the newest 8 notifications keep theirs. One that cannot be read is left out, and the notification shown without it.
- **Calls always win.** While the phone rings, is in a call, or Do not disturb is on, nothing sounds, lights the screen or opens: it is listed and the lamp says so.
- **Another app in front is never interrupted.** Its notifications are listed, and sound, with no banner over it. The owner may let one app's urgent notifications open it over others (Settings, App settings, Interrupt other apps). An urgent one opens the app at most every 10 s.
- **The owner's cap.** For each app the owner chooses All, Alerts (urgent becomes alert), Quiet (notices at most) or Off (nothing is kept). The settings file `notify` holds it ([settings.md](settings.md)).
- **The list**: the Notifications screen, newest first, from the Message key (which calls voicemail when nothing is listed; the screen has a Voicemail button while messages wait) or a touch on the idle screen's line. OK or a touch opens one; Clear and Clear all; Right clears the chosen one. 32 are kept, 20 from any one app: past that, the oldest go.

With libt48: `t48_note(id, level, sound, title, text, action, ttl_s, picture)` (picture NULL for none) and `t48_note_cancel(id)`; `T48_EV_OPENED` and `t48_opened_action()`; `t48_note_ok()` is 0 on an older shell. [`shell/tests/notifier.c`](../shell/tests/notifier.c) sends them from its agent and from the front.

## Agents

Level 12. An agent is a second program in the app's folder that runs while the app is closed, to watch for something (a camera, a mailbox, a server) and send [notifications](#notifications). The manifest names it:

```json
"agent": { "exec": "cameras-agent" },
"permissions": ["network", "background"]
```

- **Only with the owner's leave.** It needs the `background` permission, and runs only once the owner has switched on Run in the background for the app (Settings, App settings; off when installed). The settings file `agents` holds it.
- **Started by the shell**, as the app's own user, from inside the app's folder, with the app's `T48_APP_DATA` and its settings. It runs whether the app is open or not, and the two may talk over a socket in the app's folder; the shell takes no part. It is started at boot, when switched on, and again when the app is updated or its settings change. When it is switched off, or the app removed, it is sent QUIT.
- **Its socket** speaks a little of the protocol: HELLO (flag 8, `T48_HELLO_AGENT`: no screen, width, height and size 0), the SETTING messages and START; it answers READY, then sends NOTIFY and NOTIFY_CANCEL. QUIT means go, within one second. Nothing else is sent to it, and anything else it sends is ignored.
- **Limits.** It runs at `nice` 10 with 8 MB of address space (`RLIMIT_AS`), and is killed if it uses more than 20 % of the CPU over a minute. One that stops is started again after 1 s, then 2, 4 and so on up to 5 minutes; a minute of running resets that. Eight agents run at most.
- **The program**: one static program like an app's, small, as it is always running. With libt48: `t48_agent_init()` in place of `t48_app_init()`, then `t48_poll()`, `t48_timer()`, `t48_watch_fd()`, `t48_setting()` and `t48_note()` as for an app; `t48_is_agent()` says which it is, so one program can be both.

## The theme

The owner picks one of three themes (Settings, Screen, Theme, or the web setup page: [design](design/README.md)). The shell tells each app which in a THEME message before START, and again at once when it changes; an app that is frozen finds the message waiting ahead of RESUME. An app that takes its colours from it looks like the rest of the phone. With libt48 that is `t48_theme_now()`, the event `T48_EV_THEME` (draw everything again), and nothing else: the fonts, the keyboard and the `t48_ui_*` parts follow by themselves.

THEME's payload (`struct t48_msg_theme`); colours are `u32 0x00RRGGBB`:

```
char name[16]        "switchboard", "directory" or "twotone", NUL padded
char font[16]        the family to use from the font file: "b612", "plex", "figtree"
u8 radius            corners of buttons and boxes, in pixels
u8 key_radius        corners of a keypad key; 100 is a round key
u8 edge              how a key or plain button is finished: 0 flat, 1 outlined, 2 a lip under it
u8 rows              rows of a list: 0 boxes, 1 ruled, 2 slightly lighter boxes
u8 head_rule         1: a rule under the header
u8 dark              1: light ink on a dark ground
u8 0, 0
u32 bg, panel, line                  the ground, a quiet box on it, a rule
u32 text, dim, faint                 ink on the ground
u32 key, on_key, on_key_dim          a key or plain button, and ink on it
u32 edge_colour                      the outline, when edge is 1
u32 accent, on_accent                lit: switched on, or wants attention
u32 good, on_good, bad, on_bad       go and stop
u32 sel, on_sel, on_sel_dim          the selected row
u32 head, on_head, on_head_dim       the header
u32 first, on_first                  the one button that matters most
u32 ground_ring, ground_call, ground_hold    the shell's own ground while a call rings, is up, is held
```

A later level may add to the end: take the part you know. `accent` is a fill, not an ink: in Directory it is the yellow of the header, which cannot be read on paper.

The font file (`T48_FONTS_FD`) holds every family the shell has, so an app need not carry them (libt48 has B612 built in and takes the others from here). Offsets are from the start of the file:

```
char magic[4]        "T48F"
u16 version          1
u16 families
then for each family:
  char name[16]
  8 faces, each:     i16 ascent, i16 height, u32 glyphs, u32 coverage
```

The faces are, in order: 12 px fixed width, 15 px, 19 px, 19 px bold, 15 px fixed width, 26 px bold, 40 px bold, 104 px bold (digits, colon, dot, minus and space only). `glyphs` is the offset of 95 records, for ASCII 32 to 126: `i16 adv, w, h, xoff, yoff, u16 0, u32 off`. A glyph is `w` x `h` bytes of coverage (0 to 255), row by row, at `coverage + off`; draw it `xoff`, `yoff` from the pen and the top of the line, then move the pen `adv`.

An app written for level 1 skips THEME and never looks at the font file: it keeps its own colours and B612. An app built with a level 2 libt48 runs on a level 1 shell as Switchboard. So `"api": 1` in the manifest is still right for an app that only follows the theme; ask for 2 only if the app cannot do without it. The same goes for level 3: an app that flips when it can and draws by DAMAGE when it cannot (`t48_flip_start()` gives NULL) may still say 1 or 2. And for level 4: an app that is content to be silent on an older phone (`t48_sound_open()` gives -1) need not ask for 4. Nor for 5, if it can do without lamps, or 7 if it can do without the microphone (`t48_mic_open()` gives -1).

## Life of an app

1. The shell sends HELLO, the settings, THEME, START. The app answers READY and sends its first DAMAGE. An app that has not answered within 5 seconds is killed.
2. While in front it gets KEY and TOUCH, each press and each release, as the kernel reports them (it reads the keys every 20 ms and the touchscreen every 10 ms). Apps get digits, `*`, `#`, arrows, OK and back, and at level 3 the soft keys. Back is a short press on X, sent when X is released. **A long press on X is Home.** It is never sent, the shell acts on it whatever the app is doing, flipping or not, and it is the one way out that an app cannot take away. The phone keys (hook, Speakerphone, Headset, Mute, Volume, Hold, Transfer, Redial, Message) are not sent, except to an app that has taken them over, which gets all but Volume ([Phone keys](#phone-keys), level 7). Volume goes to an app that holds [its own volume](#the-apps-own-volume) (level 10).
3. PAUSE arrives when the owner goes Home or a call takes the screen. Its sound stops at that moment, and its [lamps](#lamps) go back to the phone. The app should stop drawing, close network connections and forget any keys it thinks are held. One second later (or at once if it sends PAUSED) it is frozen with SIGSTOP. RESUME follows a SIGCONT; the shell repaints the whole screen from the buffer at that moment, so an app whose picture is still right has nothing to send.
4. QUIT means go. An app still there after one second is killed. An app may also just exit when it is finished: exit status 0 returns to the launcher quietly, anything else (or a crash) shows the owner a message.
5. An app that stops reading its socket for so long that the shell cannot queue more events is killed.

Only one app runs at a time. Opening another closes the first. Apps' [agents](#agents) are not apps: they run beside whichever app is open.

## Modules

Level 9. A module is a package that extends one app: support for another radio or mode in a radio app, say. It is installed, updated and removed from the app manager as an app is ([apps.md](apps.md#modules)), but the shell never starts it and the launcher never shows it. The app runs it.

- **Its manifest** names the app with `"module_of"` and asks for `"api": 9` or more, so firmware without modules refuses it rather than listing it as an app. `id`, `exec` and `api` are needed as for an app; `icon`, `screen` and `files` are not used.
- **Its settings** (level 13): a module's manifest may have `settings`, as an app's does. The owner sets them in Settings, App settings, listed after the apps, and on the web setup page's Apps page, on the module's card; they are kept in `/data/config/apps/<module id>.conf`. A module cannot read that file (the owner's settings are root's), so the shell hands them to the app: after the app's own SETTING messages come its modules', as `<module id>:<key>=<value>`. The app passes them on as it starts the module; how is the app's business. A change made while the app is open closes it, as a change to its own settings does, so it starts again with them.
- **The app is told where its modules are** in `T48_MODULES`: each module's folder, in order of id, with colons between. Each folder holds the module's `manifest.json` and its program, owned by root, readable and runnable by every app; the app reads whatever it needs from the manifest, such as its own keys for what a module does.
- **The app runs a module's program itself,** as its own user, with what it has been given: its folder, its permissions, the descriptors the shell passed it. A module is given nothing of its own. Its `permissions` are shown to the owner, but it can only use those of its app. How an app and its modules talk is the app's business.
- **The modules an app is started with stay the same while it is open.** Installing, updating or removing one of them closes the app, as changing the app itself does, so it starts again with the new set.
- **A module goes in only beside its app,** and goes when its app is removed.

![App settings: Clock, then Extra, a module of Module host](img/appsettings-module.png) ![Extra's settings](img/appconf-module.png)

![The same on a T46S](img/appsettings-module-t46s.png)

```json
{
  "id": "radio.m17",
  "name": "M17",
  "version": "0.1.0",
  "description": "M17 digital voice for Radio",
  "api": 9,
  "exec": "m17",
  "module_of": "radio",
  "permissions": []
}
```

## The manifest

An installed app is a folder holding `manifest.json`, the program and an icon. The shell looks in `/data/apps` and `/usr/share/t48/apps`.

```json
{
  "id": "clock",
  "name": "Clock",
  "version": "0.1.0",
  "description": "A clock, and the last key or touch",
  "api": 1,
  "exec": "clock",
  "icon": "icon.ppm",
  "category": "General",
  "permissions": ["network"],
  "settings": [
    { "key": "title", "label": "Title", "type": "text", "default": "Clock" }
  ]
}
```

- `id` (a-z, 0-9, `-`, `.`, `_`), `exec` (a path inside the folder) and `api` are required. An app asking for a higher API level than the shell speaks is not listed.
- `agent` (level 12): `{"exec": "PATH"}`, a program inside the folder that runs in the background ([Agents](#agents)). It needs `"api": 12` or more.
- `"screen": "any"` (level 6): the app lays itself out for whatever size HELLO gives, and gets the screen's own ([The screen](#the-screen)). Without it the app is promised 800 x 480. It needs no higher `api`: a shell older than level 6 ignores the word, and its screen is 800 x 480 anyway.
- `name`, `version` and `description` are shown to the owner; `t48-pack` (in the SDK) needs `name` and `version`, and copies `description` into the feed.
- `website`, optional: the app's own page on the internet, an `http://` or `https://` address up to 255 characters with no spaces: where its source, its manual or its author is. `t48-pack` refuses anything else and copies it into the feed, where the feed's page for people links to it. The phone does not show it: put nothing in `description` that only makes sense with the link.
- `category`: one of `General`, `Games`, `Radio`, `Tools`, `Media`, as written. The app manager groups apps by it ([apps.md](apps.md)); without one the app is General. `t48-pack` refuses any other value and copies it into the feed. Older firmware ignores it.
- `icon` is a binary PPM (P6) up to 96 x 96 for now; without one the launcher shows the name's first letter. PNG will follow when libt48 can read it.
- `permissions` is shown to the owner by the app manager ([apps.md](apps.md)). `audio-out` is enforced: without it the app is given no [sound](#sound). `lamps` is enforced: without it the app cannot set a [lamp](#lamps). `audio-in` is enforced: without it the app is given no [microphone](#microphone). `override-phone` is enforced: without it the app gets no [phone keys](#phone-keys). `serial` is enforced: without it the app is told of no [serial port](#serial-ports) and given none. `sip` is enforced: without it the app has no [accounts](#sip-accounts) of its own and makes no [calls](#calls). `multicast` is enforced: without it the app joins no [multicast group](#multicast). `background` is enforced: without it the app's [agent](#agents) is never run. `network` is not enforced yet.
- `module_of` (level 9): the id of the app this package is a [module](#modules) of. Such a package needs `api` 9 or more and is never an app itself.
- `settings`: each has a `key`, a `label`, a `type` (`text`, `number`, `bool` or `password`) and a `default`, and reaches the app as a SETTING message. The value is the manifest's default unless the owner has changed it in Settings, App settings ([settings.md](settings.md#an-apps-settings)), which keeps it in `/data/config/apps/<id>.conf`. Up to 32 (16 on older firmware, which ignores the rest); the rest are ignored. Two more words are optional, and older firmware ignores them, showing the settings in one list with the label alone:
  - `group`: the heading a setting is shown under, up to 47 characters. A heading goes where the group changes from the setting before, so keep a group's settings together; a setting with none has no heading. Labels can then be short: `"Name"` under `"Camera 1"`, not `"Camera 1 name"`. The phone's keyboard shows the two together, `Camera 1: Name`.
  - `hint`: a few words that say more, up to 159 characters: a unit, a range, a format. The web setup page puts it under the field; the phone, in quiet text after the label where it fits, so put what matters first.

  ```json
  { "key": "cam1_url", "label": "Picture URL", "group": "Camera 1", "type": "text", "default": "", "hint": "JPEG, http or https" }
  ```
- `files`: up to four files the owner may put in the app's own folder (`$T48_APP_DATA`) and take out again, from the Apps page of the [web setup page](web.md#an-apps-files): a code plug, a list of channels, a game's saves. Each has a `name` (letters, digits, `.`, `-` and `_`, not starting with a dot), a `label` shown to the owner (the name without one) and a `max` in bytes. No file may be bigger than 1 MB (`APP_FILE_MAX` in `shell/shell.h`): a `max` over that, or none, is 1 MB. Older firmware ignores it.
- `web` (level 14): `{"dir": "web", "label": "Code plug editor"}`, a folder of the package with an `index.html`, which the web setup page shows as the app's own page: a button with the `label` on the app's card on the Apps page opens it. The page can open and save the app's `files`, and nothing else of the phone's ([web.md](web.md#an-apps-page)). `dir` is inside the package, with no part starting with a dot; `label` is up to 47 characters, "Open" without one. A module has none. Older firmware ignores it.

  ```json
  "files": [{ "name": "codeplug.json", "label": "Code plug", "max": 1048576 }]
  ```

  An upload replaces the file atomically (a new file beside it, renamed over it), keeps the one before as `NAME.old`, and gives it to the app's user, mode 600. The page does not look inside it, and does not close an app that is open: an app that wants a new file at once asks the kernel to tell it (inotify on its folder, `IN_MOVED_TO`: the upload's last step is a rename into place) and checks the file before using it. The app should keep the file it writes itself under its own `max` too, or the owner cannot put it back.
