#!/usr/bin/env python3
"""test_loader.py [CASE...] - modload.xex on simatari.py: the FIFO loader must leave the same samples as the
plain loader (/S), on every kind of disk, with bad answers from the drive, and when it can't be used.
PYTHONPATH needs py65 and atari_xl_fpga's copper_tools. Needs modload.xex and modload.map (make modload.xex)."""
import os, random, re, sys
HERE = os.path.dirname(os.path.abspath(__file__)); TOP = os.path.join(HERE, '..', '..')
from simatari import Atari, labels
import disks

XEX = open(os.path.join(TOP, 'modload.xex'), 'rb').read(); LAB = labels(os.path.join(TOP, 'modload.map'))
MOD = open(os.path.join(TOP, 'mods', 'agend.mod'), 'rb').read()
MODSIZE = 0x3E6


def make(lengths, patterns=2, loops=()):
    """a MOD of noise with these sample lengths"""
    r = random.Random(3); h = bytearray(1084); d = b''
    for i, n in enumerate(lengths):
        o = 20 + 30 * i; h[o + 22:o + 24] = (n // 2).to_bytes(2, 'big'); h[o + 25] = 64
        s, l = loops[i] if i < len(loops) else (0, 2)
        h[o + 26:o + 30] = (s // 2).to_bytes(2, 'big') + (l // 2).to_bytes(2, 'big'); d += r.randbytes(n)
    h[950] = patterns; h[952:952 + patterns] = bytes(range(patterns)); h[1080:1084] = b'M.K.'
    return bytes(h) + r.randbytes(1024 * patterns) + d


def load(disk, data, args, **k):
    a = Atari(XEX, LAB, disk, data, args, **k).run()
    b = a.struct(MODSIZE); assert '<exit>' not in a.text, a.text
    # mod.timing_mode: the copper plays, if there is one
    assert b[473] == (2 if a.fifo_core and '/S' not in args and '/6' not in args and '/T' not in args else '/T' in args), b[473]
    out = []
    for i in range(32):
        e = b[MODSIZE - 2 - 384 + 12 * i:][:12]; w = lambda o: e[o] | e[o + 1] << 8
        assert not w(0) or w(7) >= (0x800 if b[473] == 2 else 0), 'a sample in the copper\'s RAM'
        out.append((w(0), e[2], w(3), w(5), e[11], bytes(a.ram[w(7):w(7) + w(9)]) if w(0) else b''))
    return a, out


def case(name, disk, data, use=True, arg='D1:MUSIC>AGEND.MOD', **k):
    plain, want = load(disk, data, '/S ' + arg, divisor=k.get('divisor', 0), **{x: k[x] for x in ('drive', 'sdx_device') if x in k})
    a, got = load(disk, data, arg, **k)
    used = 'SIO FIFO, POKEY' in a.text and 'read error' not in a.text
    assert used == use, a.text
    for i in range(32): assert got[i] == want[i], (name, 'sample', i, got[i][:5], want[i][:5])
    if a.fifo_core: assert a.sioctl == 0 and a.border == a.default == 0x10, 'the FIFO is not as it was'
    t = [re.search(r'loaded in ([\d.]+) s', x.text).group(1) for x in (plain, a)]
    note = '' if used else ' (%s)' % re.search(r'No SIO FIFO: (.*)|SIO FIFO: (read error)', a.text).group(0)
    print('%-34s same samples; plain %5s s, FIFO %5s s%s' % (name, *t, note), flush=True)
    return a


def longboot(data):
    """an ATR that has 256 bytes in sectors 1 to 3, too"""
    d = disks.sparta(data)
    for i in 1, 2, 3: d.s[i] = d.s[i] + bytes(range(128))
    return d


def in_folder(name, data, **k):
    """the FIFO loads from a PC folder, leaves the other files' places alone, and knows the patterns' sum"""
    d = disks.Folder(data); d.pos[0] = d.prev[0] = 250
    rewinds = []; old = d.rewind; d.rewind = lambda: (rewinds.append(1), old())
    want = load(disks.Folder(data), data, '/S D1:X.MOD')[1]
    a, got = load(d, data, 'D1:X.MOD', **k)
    assert 'SIO FIFO, POKEY' in a.text and 'read error' not in a.text, a.text
    assert got == want and len(rewinds) == 1, (name, len(rewinds))
    n = max(data[952:1080]) + 1; s = a.labels['_pattern_sum']
    assert a.m[a.labels['_pattern_sum_known']] == 1 and a.m[s] | a.m[s + 1] << 8 == sum(data[1084:1084 + 1024 * n]) & 0xFFFF
    print('%-34s same samples; FIFO %5s s' % (name, re.search(r'loaded in ([\d.]+) s', a.text).group(1)), flush=True)


def gap_case():
    """a drive that misses commands up to 7 ms after its answer: the gap must grow until it hears them"""
    a = case('RespeQt busy for 1-7 ms', disks.sparta(MOD), MOD, drain=lambda: r.uniform(.001, .007))
    n = int(re.search(r'gap (\d+) ms', a.text).group(1)); print('   gap %d ms, %d commands missed' % (n, a.missed))
    assert 4 <= n <= 8 and a.missed <= 3


SMALL = make([5000, 300, 2, 9999 // 2 * 2, 4096], loops=[(0, 2), (100, 200), (0, 2), (1234, 777 * 2)])
HUGE = make([30001 * 2, 60000, 20000, 40002, 510, 3334], loops=[(0, 2), (30002, 20006), (6, 19994), (0, 40002)])
r = random.Random(1)
CASES = {
    'agend': lambda: case('agend.mod, SpartaDOS 256', disks.sparta(MOD), MOD),
    'sd': lambda: case('agend.mod, SpartaDOS 128', disks.sparta(MOD, dd=False), MOD),
    'dos2': lambda: case('PCM, DOS 2', disks.dos2(SMALL), SMALL, arg='D1:X.MOD'),
    'mydos': lambda: case('agend.mod, MyDOS 256, 16-bit links', disks.dos2(MOD, dd=True, mydos=True), MOD, arg='D1:X.MOD'),
    'sdxdos2': lambda: case('DOS 2 disk under SpartaDOS X', disks.dos2(SMALL, sdx=True), SMALL, arg='D1:X.MOD'),
    'sdxmydos': lambda: case('MyDOS folders under SpartaDOS X', disks.dos2(SMALL, True, True, ('A', 'B.DIR', 'X.MOD'), True), SMALL,
                             arg='X.MOD', cwd='>A>B.DIR'),
    'path': lambda: case('path with ".." and wildcards', disks.sparta(SMALL), SMALL, arg='D1:..>MUS*>A?EN*.M*', cwd='>MUSIC>'),
    'folder': lambda: in_folder('PC folder as a disk', SMALL),
    'foldererr': lambda: in_folder('... and one bad answer in 9', SMALL,
                                   fault=lambda n: r.choice(['checksum', 'silent']) if r.random() < 1 / 9 else None),
    'folderbig': lambda: in_folder('agend.mod in a PC folder', MOD),
    'noname': lambda: case('name not on the disk', disks.sparta(SMALL), SMALL, use=False, arg='D1:NOT.MOD'),
    'huge': lambda: case('190K: ADPCM and averaging', disks.sparta(HUGE), HUGE),
    'cwd': lambda: case('current directory', disks.sparta(SMALL), SMALL, arg='AGEND.MOD', cwd='>MUSIC'),
    'cwd2': lambda: case('current directory with D1:', disks.sparta(SMALL), SMALL, arg='D1:AGEND.MOD', cwd='>MUSIC'),
    'respeqt': lambda: case('RespeQt at 19200 after the OS', disks.sparta(SMALL), SMALL, respeqt=True),
    'onlyslow': lambda: case('high speed never works', disks.sparta(SMALL), SMALL, only_slow=True),
    'refused': lambda: case('sector 1 refused', disks.sparta(SMALL), SMALL, use=False, fault=lambda n: 'nak'),
    'noise': lambda: case('a byte of noise in each command', disks.sparta(SMALL), SMALL, noise=True),
    'drive4': lambda: case('program from D2:, current drive D4:', disks.sparta(SMALL, path=('AGEND.MOD',)), SMALL, arg='AGEND.MOD',
                           drive=4, sdx_device=2),
    'drive4d': lambda: case('the same with "D:"', disks.sparta(SMALL, path=('AGEND.MOD',)), SMALL, arg='D:AGEND.MOD', drive=4, sdx_device=2),
    'longboot': lambda: case('256 bytes in sector 1', longboot(SMALL), SMALL),
    'stray': lambda: case('a stray byte before ACK and COMPLETE', disks.sparta(SMALL), SMALL, stray=(0x20, 0xFF)),
    'status': lambda: case('the first two status commands fail', disks.sparta(SMALL), SMALL, sio_errors=2),
    'nostatus': lambda: case('no answer to status', disks.sparta(SMALL), SMALL, use=False, sio_errors=99),
    'harddisk': lambda: case('hard disk on the parallel bus', disks.sparta(SMALL), SMALL, use=False, pbi=True),
    'slow': lambda: case('drive at divisor 8', disks.sparta(SMALL), SMALL, divisor=8),
    'div2': lambda: case('drive at divisor 2', disks.sparta(MOD), MOD, divisor=2),
    'div3': lambda: case('drive at divisor 3', disks.sparta(MOD), MOD, divisor=3),
    'errors': lambda: case('one bad answer in 6', disks.sparta(SMALL), SMALL,
                           fault=lambda n: r.choice(['nak', 'checksum', 'silent']) if r.random() < 1 / 6 else None),
    'drain': lambda: gap_case(),
    'dies': lambda: case('drive stops answering', disks.sparta(SMALL), SMALL, use=False, fault=lambda n: n > 60 and 'nak'),
    'oldcore': lambda: case('core without FIFO', disks.sparta(SMALL), SMALL, use=False, fifo_core=False),
    'other': lambda: case('a file of that name, but not it', disks.sparta(SMALL[:1084] + b'x' + SMALL[1085:]), SMALL, use=False),
    'by6502': lambda: case('/6: the 6502 plays', disks.sparta(SMALL), SMALL, arg='/6 D1:MUSIC>AGEND.MOD'),
    'timer': lambda: case('/T: the 6502 plays, with a timer', disks.sparta(SMALL), SMALL, arg='/T D1:MUSIC>AGEND.MOD'),
    'full': lambda: case('62K of PCM, to the last byte', disks.sparta(FULL), FULL),
}
FULL = make([62464, 1024])
if __name__ == "__main__":
    for n in sys.argv[1:] or CASES: CASES[n]()
