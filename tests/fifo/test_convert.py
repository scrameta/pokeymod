#!/usr/bin/env python3
"""test_convert.py [COPPER_TOOLS] - the loader's copper program (copper/modload.cop) on the copper model:
thread 1's sample data must be byte for byte what the 6502 loader makes, with the source cut up in
pieces of any size, and thread 0 must take good sectors and refuse bad ones.
COPPER_TOOLS is atari_xl_fpga's atari_800xl/atari_chips/pokeyv2/copper_tools, for the model copper.py."""
import ctypes, os, random, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__)); TOP = os.path.join(HERE, '..', '..')
sys.path.insert(0, os.path.join(TOP, 'tools'))
sys.path.insert(0, sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    TOP, '../atari_xl_fpga/atari_800xl/atari_chips/pokeyv2/copper_tools'))
from copper import Model
from copasm import assemble
from cop2h import image

P = assemble(os.path.join(TOP, 'copper', 'modload.cop')); A = P.symbols
ORG, CODE = image(P)
lib = os.path.join(tempfile.mkdtemp(), 'adpcm.so')
subprocess.check_call(['gcc', '-shared', '-fPIC', '-O2', '-I' + os.path.join(TOP, 'include'),
                       '-o', lib, os.path.join(TOP, 'src', 'adpcm.c')])
C = ctypes.CDLL(lib)


class State(ctypes.Structure):
    _fields_ = [('p', ctypes.c_int16), ('i', ctypes.c_uint8)]


def reference(data, group, adpcm):
    """what mod_loader.c does with the 6502"""
    s = [b - 256 if b > 127 else b for b in data]
    s = [sum(s[k:k + group]) // group for k in range(0, len(s) - group + 1, group)]
    raw = bytes(v & 255 for v in s)
    if not adpcm: return raw
    out = ctypes.create_string_buffer(len(raw) // 2 + 2); st = State()
    C.adpcm_encode_block.restype = ctypes.c_uint16
    n = C.adpcm_encode_block(raw, ctypes.c_uint16(len(raw)), out, ctypes.byref(st))
    return out.raw[:n]


class Ram:
    """the sample RAM's CPU port, as the copper's register writes see it"""
    def __init__(self, m):
        self.m = m; self.a = 0; old = m.write
        def write(a, v):
            if a == 0x84: self.a = self.a & 0xFF00 | v
            elif a == 0x85: self.a = self.a & 255 | v << 8
            elif a == 0x87: m.ram[self.a] = v; self.a = (self.a + 1) & 0xFFFF
            else: old(a, v)
        m.write = write


def machine():
    ram = bytearray(65536); ram[ORG:ORG + len(CODE)] = CODE
    m = Model(ram); Ram(m); return m


def go(m, t, entry, params):
    m.sig = 0; m.post(t, A[entry], 0, params); m.run_pass()
    assert not m.err, 'the copper stopped with an error'


def convert(data, group, adpcm, cut):
    m = machine(); dest = A['samples'] + 5; pos = 0
    go(m, 1, 'cv_init', [group])
    def at(): return dest + (pos // group >> adpcm)
    while pos < len(data):
        n = min(cut(), len(data) - pos); src = A['buffer0'] + random.randrange(0, 257 - n)
        m.ram[src:src + n] = data[pos:pos + n]
        entry = 'cv_adpcm' if adpcm else 'cv_pcm' if group > 1 else 'cv_copy'
        go(m, 1, entry, [src & 255, src >> 8, n & 255, at() & 255, at() >> 8]); assert m.sig == 8
        pos += n
    if adpcm: go(m, 1, 'cv_flush', [0, 0, 0, at() & 255, at() >> 8])
    n = len(reference(data, group, adpcm))
    assert not any(m.ram[dest + n:dest + n + 300]), 'bytes past the end'
    return bytes(m.ram[dest:dest + n]), m.instr


def sector(answer, group=256):
    m = machine(); q = list(answer); m.on_read[0x0D] = lambda: q.pop(0)
    m.on_read[0x0B] = lambda: min(255, len(q))
    go(m, 0, 'rx_sector', [A['buffer1'] & 255, A['buffer1'] >> 8, group // 16, group & 255, 3])
    if m.sig & 1:                                   # the gap: 3 ticks
        for i in range(3): assert m.sig == 5; m.tick_now(); m.run_pass()
        assert m.sig == 0b10101; m.sig = 5
    return m.sig, bytes(m.ram[A['buffer1']:A['buffer1'] + group]), m


def checksum(d):
    s = 0
    for b in d: s += b; s = (s & 255) + (s >> 8)
    return s


random.seed(1)
wave = {'noise': lambda n: random.randbytes(n),
        'quiet': lambda n: bytes((random.randrange(-3, 4)) & 255 for _ in range(n)),
        'square': lambda n: bytes((127 if i // 37 & 1 else 128) for i in range(n)),
        'silence': lambda n: bytes(n)}
for name, f in wave.items():
    for group in 1, 2, 4, 8:
        for adpcm in 0, 1:
            for n in 1, 2, 7, 64, 2051:
                data = f(n); got, _ = convert(data, group, adpcm, lambda: random.choice((1, 3, 125, 253, 256)))
                assert got == reference(data, group, adpcm), (name, group, adpcm, n)
mod = open(os.path.join(TOP, 'mods', 'agend.mod'), 'rb').read()[20540:]
got, instr = convert(mod[:20000], 1, 1, lambda: 256)
assert got == reference(mod[:20000], 1, 1)
print('conversion: same bytes as the 6502; %.1f instructions a sample for ADPCM' % (instr / 20000))

for n in 128, 256:
    for f in wave.values():
        d = f(n); s, got, _ = sector(b'AC' + d + bytes([checksum(d)]), n)
        assert s == 0b101 and got == d
        assert sector(b'AC' + d + bytes([checksum(d) ^ 1]), n)[0] == 0b110
assert sector(b'N')[0] == 0b010 and sector(b'AE' + bytes(257))[0] == 0b110
assert sector(b'A')[0] == 0b100 and sector(b'')[0] == 0
print('sectors: good ones taken; bad checksum, NAK and ERROR refused')
