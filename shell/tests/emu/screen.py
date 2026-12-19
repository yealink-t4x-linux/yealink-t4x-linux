# SPDX-License-Identifier: AGPL-3.0-or-later
# screen.py SOCKET: talk to t48-sim --emu as an emulator would (docs/emu-protocol.md)
import json, os, re, socket, struct, sys

# the level this source's shell speaks (shell/emu_proto.h)
with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'emu_proto.h')) as f:
    LEVEL = int(re.search(r'#define T48_EMU_LEVEL (\d+)', f.read()).group(1))

s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.settimeout(5)


def read(n):
    b = b''
    while len(b) < n:
        c = s.recv(n - len(b))
        if not c:
            sys.exit('the shell closed the socket')
        b += c
    return b


def msg():
    n = struct.unpack('<I', read(4))[0]
    m = read(n)
    return chr(m[0]), m[1:]


def send(t, p=b''):
    s.sendall(struct.pack('<I', len(p) + 1) + t.encode() + p)


t, p = msg()
hello = json.loads(p)
assert t == 'S' and hello['emu'] == LEVEL and (hello['w'], hello['h']) == (800, 480), hello
t, p = msg()
x, y, w, h = struct.unpack('<4H', p[:8])
assert t == 'F' and (x, y, w, h) == (0, 0, 800, 480) and len(p) == 8 + w * h * 4, (t, x, y, w, h)
seen = None
for _ in range(50):
    t, p = msg()
    if t == 'J':
        seen = json.loads(p)
        break
assert seen and seen['hook'] == 'on', seen
send('H', b'\x01')
for _ in range(200):
    t, p = msg()
    if t == 'J' and json.loads(p)['hook'] == 'off':
        break
else:
    sys.exit('off hook never showed in the state')
send('R')
for _ in range(200):
    t, p = msg()
    if t == 'S':
        break
else:
    sys.exit('R did not send the hello again')
