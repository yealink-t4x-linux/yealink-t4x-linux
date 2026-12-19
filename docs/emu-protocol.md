# The emulator protocol

Emulator level 2. This is the contract between an **emulator image** and the emulator that boots it on a PC, such as [yealink-t4x-emu](https://github.com/yealink-t4x-linux/yealink-t4x-emu). An image is the firmware's own programs built for a PC, with a screen and sound that go over Unix sockets instead of to the phone's hardware. Nothing on this page is in `system.img` or the phone's kernels.

The C definitions are in [`shell/emu_proto.h`](../shell/emu_proto.h). To build an image yourself, see [developing.md](developing.md#an-emulator-image). `emu/test.sh IMAGE` boots one and checks it.

## The level

`T48_EMU_LEVEL` works the same way as the app API level ([app-protocol.md](app-protocol.md)):

- The protocol only grows. Each addition, whether a message, a field, an option the emulator passes or a file in the image, raises the level by 1.
- Each side skips what it does not know: an unknown message type, an unknown JSON field.
- An image gives its level in `info.json` (`"emu"`) and in the screen's `S` message.
- An emulator states the range of levels it boots. It refuses an image outside that range and says why: the image needs a newer emulator, or it is too old for this one.

Firmware from before level 1 has no emulator images.

| Level | Added |
|---|---|
| 1 | Everything on this page but level 2 |
| 2 | `bin/t48-tls`, the TLS helper ([tls.md](tls.md)): `t48-sim --emu` finds it beside itself and tells apps of it in `T48_TLS`, as the phone's shell does. The emulator passes nothing new |

## The image

The firmware's CI publishes `t48s-emu-linux-amd64.tar.gz` and `t48s-emu-linux-arm64.tar.gz` with each build of `main` (on `system-latest`) and each `v*` release, each built and booted on a PC of that kind. Each unpacks to one folder:

```
t48s-emu/
  info.json
  bin/    t48-shell, t48-sim, t48-app, t48-config (the last three link to t48-shell)
          t48-audiod, t48-audioctl, t48-web, t48-tls (level 2)
          sip/   baresip, t48-sip, config, licences/
  apps/   the phone's built-in apps, built for the PC
  sdk/    laid out as the app SDK is (sdk/README.md), without the phone's compiler:
          share/t48/app.mk, share/t48/libt48/ (its source), share/t48/api,
          bin/t48-pack, bin/t48-sim (a link to the image's)
```

`info.json`:

| Field | |
|---|---|
| `name` | the image's name: the version, or `local` |
| `version` | `git describe` of the firmware it was built from |
| `commit` | the firmware's full commit |
| `built` | when, as ISO 8601 UTC |
| `arch` | `amd64` or `arm64`: the PC it runs on |
| `base` | the system its programs were built on, `debian-13`. The emulator runs them on the same system, which needs only what `debian:trixie-slim` has: the C library, OpenSSL 3 and zlib |
| `emu` | the emulator level |
| `api` | the app API level ([app-protocol.md](app-protocol.md)) |

`sdk/` is what an app needs to be compiled for this image: `make T48_SDK=IMAGE/sdk O=OUT OUT/host/ID/ID` in the app's folder builds its PC program against this image's libt48, so an app installed in the emulator runs against this image's libt48 and API level. This works the same way as an app on a phone running against that phone's firmware.

## Starting it

The emulator starts these programs in this order, each with its own working folder. A profile is one emulated phone's data. Paths in capitals are the emulator's choice.

```
bin/t48-audiod --backend web:SOUND --run-dir AUDIOD
bin/sip/t48-sip                        (when the image has baresip; environment below)
bin/t48-sim --emu SCREEN --model t48s|t46s \
    --apps PROFILE/apps:IMAGE/apps --data PROFILE/appdata --config PROFILE/config \
    --state PROFILE/state --access PROFILE/access --https PROFILE/https \
    --audio AUDIOD/ctl.sock --sip SIPRUN/ctrl.sock --apply APPLY --web WEBRUN
```

The shell also reads `T48_BACKLIGHT` (a folder standing in for `/sys/class/backlight`), `T48_HOST_BUILD` ([below](#installing-apps)) and `T48_SIP_APPS` (below). All are passed on to the programs it starts.

`t48-sip` gets everything from its environment:

| Variable | |
|---|---|
| `T48_SIP_SETTINGS` | `PROFILE/config/sip` |
| `T48_SIP_CONFIG` | `bin/sip/config` with one line added: `t48audio_socket AUDIOD/call.sock` |
| `T48_SIP_RUN` | `SIPRUN`, a folder of mode 0700 |
| `T48_SIP_CERTS`, `T48_SIP_E2E` | `PROFILE/config/certs`, `PROFILE/config/e2e` |
| `BARESIP` | `bin/sip/baresip` |
| `T48_SIP_APPS` | `APPACCOUNTS`, a file in a folder only the emulator writes; the same for the shell and `t48-sip` |

**An app's accounts.** The shell keeps the file `T48_SIP_APPS` names while an app holds SIP accounts of its own, and removes it when none does ([sip.md](sip.md#an-apps-accounts)). On the phone the `sip` service then starts baresip with no account of the phone's. The emulator does the same: it starts `t48-sip` when the profile has accounts or that file is there. Images before this variable ignore it, and need an account of the profile's own; the emulator level stays 1.

The web setup page, `t48-web`, starts when the phone's settings turn it on, as on a phone ([web.md](web.md)):

```
bin/t48-web --config PROFILE/config --state PROFILE/state --apps PROFILE/apps:IMAGE/apps \
    --data PROFILE/appdata --apply APPLY --app bin/t48-app --access PROFILE/access \
    --keys PROFILE/access/keep --run WEBRUN --https PROFILE/https
```

`t48-sim --script` and `--shot` work as they always do ([shell.md](shell.md)). With either one, `--emu` is ignored, so the firmware's own simulator tests run on the image as they are.

## Installing apps

A package from a feed holds a program built for the phone. In an image, `t48-app` reads the environment variable `T48_HOST_BUILD`, which names a program that puts one for the PC in its place. `t48-app` checks the package as it does on a phone: the API level, size, SHA-256, unpacking and manifest. Then, before the app goes in, it runs:

```
$T48_HOST_BUILD DIR ID EXEC FEED_URL PACKAGE_URL
```

| Argument | |
|---|---|
| `DIR` | the unpacked app, not yet installed |
| `ID` | its id |
| `EXEC` | its program, from the manifest, relative to `DIR`. The command must replace `DIR/EXEC` |
| `FEED_URL`, `PACKAGE_URL` | the feed's `index.json` and the package it came from. Both are left out for an install from a file |

- **Output:** what the command prints goes to `t48-app`'s standard error. That ends up in the shell's log, which the emulator shows.
- **Failure:** if the command fails, nothing is installed, and its last line of output is the error the screen shows.
- **What it changes:** only the program. Icons and data files come from the package.
- **No `T48_HOST_BUILD`:** the package goes in unchanged.
- **Progress:** with `--machine`, `t48-app` reports the step as `progress build`. The Apps screen shows it as Building.

The web setup page gives an install 3 minutes, which a slow build can exceed. The phone's own Apps screen has no time limit.

## The screen socket

`t48-sim --emu SCREEN` listens on the Unix stream socket `SCREEN`. It takes one emulator at a time: a new connection replaces the old one. On each connection the shell sends `S`, the whole screen as one `F`, and `J`.

Every message, in both directions, has this form:

```
u32 length (little-endian, counting the type byte) | u8 type | payload
```

The shell drops a connection that sends a message longer than 8 KiB.

### From the shell

| Type | Payload |
|---|---|
| `S` | JSON: `{"w":800,"h":480,"touch":1,"softkeys":0,"model":"t48s","emu":1}` |
| `F` | part of the screen that changed: u16 `x`, `y`, `w`, `h`, then `w*h` pixels, each a u32 `0x00RRGGBB`, row by row |
| `J` | JSON: the phone's state, sent when it changes |

The screen is `w` by `h`, the right way up. For the T46S, that is 480x272: `F` gives only colours that its 16-bit panel can show, widened back to 24 bits. The shell sends at most one `F` every 16 ms, which covers everything drawn since the last one.

`J` has these fields, all strings:

| Field | |
|---|---|
| `screen` | the screen the shell is showing |
| `hook` | `on` or `off` |
| `lamp_message`, `lamp_speaker`, `lamp_headset`, `lamp_mute` | the lamps |
| `backlight`, `backlight_level` | the screen's light |
| `phone`, `route`, `mute`, `peer`, `name` | the call |
| `audio_route`, `audio`, `sip`, `reg` | the audio service and SIP |
| `theme` | the theme |
| `app` | the app in front |

### To the shell

| Type | Payload |
|---|---|
| `K` | u8 down (1) or up (0), then the key's name, as the simulator's scripts name keys ([shell.md](shell.md)): `0`-`9`, `star`, `hash`, `up`, `down`, `left`, `right`, `ok`, `x`, `voldown`, `volup`, `headset`, `mute`, `message`, `hold`, `redial`, `transfer`, `speaker`, `soft1`-`soft4` |
| `T` | u8 state (`T48_TOUCH_UP`, `DOWN` or `MOVE`), u16 `x`, u16 `y`. Ignored on a screen without touch |
| `H` | u8: 1 off hook, 0 on hook |
| `R` | no payload: send `S`, the whole screen and `J` again |

## The sound socket

`t48-audiod --backend web:SOUND` listens on the Unix stream socket `SOUND`, one emulator at a time. The socket has no framing. In both directions it carries 16 kHz mono signed 16-bit little-endian samples:

- **From the service:** what the loudspeaker plays, in 20 ms frames.
- **To the service:** what the microphone hears.

The service's clock is a timer, as with the null backend ([audiod.md](audiod.md)). The browser's clock is never quite the same, so the service drops microphone samples down to 60 ms when more than 250 ms are waiting. The emulator should keep its own jitter buffer for the loudspeaker. The browser has one output, so every route (handset, speaker, headset) plays there.
