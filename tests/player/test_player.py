#!/usr/bin/env python3
"""test_player.py [CASE...] - modply.xex on playsim.py: what the copper plays must be what a player written in Python
from the same rules plays, tick by tick: each channel's period and volume, the samples that start, the tempo and
the song's position. On agend.mod and on songs of random effects, with the patterns in all kinds of RAM.
Without names it runs them all, side by side. "cpu" compares the 6502's work with the 6502 player's.
PYTHONPATH needs py65 and atari_xl_fpga's copper_tools. Needs modply.xex and modply.map (make modply.xex);
MODPLY=directory takes them from elsewhere."""
import os, random, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__)); TOP = os.path.join(HERE, '..', '..')
sys.path.insert(0, HERE)
from playsim import Machine, Song, labels
WHERE = os.environ.get('MODPLY', TOP)
XEX = open(os.path.join(WHERE, 'modply.xex'), 'rb').read(); LAB = labels(os.path.join(WHERE, 'modply.map'))
SILENCE = 0x0200
RATIO = [271, 269, 267, 265, 263, 261, 259, 258, 256, 254, 253, 251, 249, 247, 245, 244]
SEMI = [0, 0xF2, 0xE4, 0xD8, 0xCB, 0xC0, 0xB5, 0xAB, 0xA1, 0x98, 0x90, 0x88, 0x80, 0x79, 0x72, 0x6C]
SINE = [0, 24, 49, 74, 97, 120, 141, 161, 180, 197, 212, 224, 235, 244, 250, 253, 255, 253, 250, 244, 235, 224, 212, 197, 180, 161,
        141, 120, 97, 74, 49, 24]


class Channel:
    def __init__(self):
        self.period = self.target = 428; self.vol = self.smp = self.pspeed = self.vpos = self.vspeed = self.vdepth = 0
        self.out = (428, 0); self.loop_row = self.loops = 0


class Reference:
    def __init__(self, song):
        self.s = song; self.ch = [Channel() for _ in range(4)]; self.order = self.row = self.tick = 0
        self.speed, self.bpm = song.speed, song.bpm; self.hold = 0; self.jump = None; self.starts = []; self.at = None

    def cells(self):
        o = self.s.orders[self.order] * 1024 + self.row * 16; b = self.s.patterns[o:o + 16]
        return [((b[i] & 0xF0 | b[i + 2] >> 4) & 31, (b[i] & 15) << 8 | b[i + 1], b[i + 2] & 15, b[i + 3]) for i in range(0, 16, 4)]

    def globals(self):
        for c, (_, _, fx, p) in zip(self.ch, self.cells()):
            x, y = p >> 4, p & 15
            if fx == 15 and p: self.speed, self.bpm = (p, self.bpm) if p < 32 else (self.speed, p)
            elif fx == 11: self.jump = [p, 0]
            elif fx == 13:
                r = x * 10 + y; self.jump = [self.jump[0] if self.jump else self.order + 1, r if r < 64 else 0]
            elif fx == 14 and x == 14: self.hold = y
            elif fx == 14 and x == 6:
                if y == 0: c.loop_row = self.row; continue
                if c.loops == 0: c.loops = y
                else:
                    c.loops -= 1
                    if c.loops == 0: continue
                self.jump = [self.order, c.loop_row]

    def trigger(self, n, c):
        c.vpos = 0; self.starts.append((n,) + self.sample(c.smp))

    def sample(self, k):
        length, _, ls, ll, addr, stored, flags = self.s.samples[k]
        if not k or not length or not stored: return SILENCE, 2, 0, SILENCE, 2
        adpcm = flags >> 1 & 1
        if flags & 1 and ll > 2:
            at = addr + ((ls + 1) // 2 if adpcm else ls)
            return addr, (ls or ll) if adpcm else length, adpcm, at, ll
        return addr, length * (1 + adpcm), adpcm, SILENCE, 2

    def step(self):
        """one tick"""
        self.starts = []; first = self.tick == 0
        if first and not self.held(): self.globals(); self.fresh = True
        else: self.fresh = False
        for n, (c, (smp, per, fx, p)) in enumerate(zip(self.ch, self.cells())):
            self.channel(n, c, smp, per, fx, p, p >> 4, p & 15)
        self.at = self.order, self.row, self.bpm
        self.tick += 1
        if self.tick >= self.speed:
            self.tick = 0
            if self.hold: self.hold -= 1; self.holding = True; return
            self.holding = False
            if self.jump: self.order, self.row = self.jump; self.jump = None
            else:
                self.row += 1
                if self.row == 64: self.row = 0; self.order += 1
            if self.order >= len(self.s.orders): self.order = 0

    holding = False
    def held(self): return self.holding

    def channel(self, n, c, smp, per, fx, p, x, y):
        t = self.tick; bend = None; flags = self.s.samples[c.smp][6]
        louder = lambda a: setattr(c, 'vol', min(64, c.vol + a))
        softer = lambda a: setattr(c, 'vol', max(0, c.vol - a))
        if self.fresh:
            if smp: c.smp = smp; c.vol = self.s.samples[smp][1]
            if per:
                r = RATIO[(self.s.samples[c.smp][6] >> 4 ^ 8)] if c.smp else 256; per = per * r >> 8
                if fx in (3, 5): c.target = per
                else:
                    c.period = c.target = per
                    if not (fx == 14 and x == 13): self.trigger(n, c)
            if fx == 3 and p: c.pspeed = p
            elif fx == 4: c.vdepth = y or c.vdepth; c.vspeed = x or c.vspeed
            elif fx == 12: c.vol = min(p, 64)
            elif fx == 14 and x == 1: c.period -= y
            elif fx == 14 and x == 2: c.period += y
            elif fx == 14 and x == 10: louder(y)
            elif fx == 14 and x == 11: softer(y)
        else:
            if fx == 0 and p:
                a = (0, x, y)[t % 3]
                if a: bend = c.period * SEMI[a] >> 8
            elif fx == 1: c.period = max(113, c.period - p)
            elif fx == 2: c.period = min(856, c.period + p)
            if fx in (3, 5):
                if c.period < c.target: c.period = min(c.target, c.period + c.pspeed)
                else: c.period = max(c.target, c.period - c.pspeed)
            if fx in (5, 6, 10):
                if x: louder(x)
                else: softer(y)
            if fx in (4, 6):
                d = SINE[c.vpos & 31] * c.vdepth >> 7
                bend = c.period + (d if c.vpos < 32 else -d); c.vpos = c.vpos + c.vspeed & 63
        if fx == 14:
            if x == 9 and t and y and t % y == 0: self.trigger(n, c)
            if x == 12 and t == y: c.vol = 0
            if x == 13:
                if t < y: return
                if t == y and per: self.trigger(n, c)
        q = (c.period if bend is None else bend) << (self.s.samples[c.smp][6] >> 2 & 3)
        c.out = min(q, 4095), max(0, c.vol - 1)


def agend():
    """agend.mod as the loader leaves it when all samples are ADPCM"""
    d = open(os.path.join(TOP, 'mods', 'agend.mod'), 'rb').read(); n = max(d[952:1080]) + 1; out = [(0,) * 7]; at = 0x800
    for i in range(31):
        h = d[20 + 30 * i:50 + 30 * i]; w = lambda o: int.from_bytes(h[o:o + 2], 'big') * 2; size, ls, ll = w(22), w(26), w(28)
        loop = ll > 2; stored = ((ls + 1) // 2 + (ll + 1) // 2 if loop else size // 2) if size else 0
        out.append((stored, h[25], ls, ll, at, stored, (h[24] & 15) << 4 | 2 | loop) if size else (0,) * 7); at += stored
    return Song(list(d[952:952 + d[950]]), d[1084:1084 + 1024 * n], out)


def noise(seed, patterns=6, speed=None):
    """a song of random notes and effects, all that the player knows"""
    r = random.Random(seed); samples = [(0,) * 7]
    for i in range(1, 32):
        n = r.randrange(2, 3000) * 2; adpcm = r.randrange(2); loop = r.randrange(2); ls = r.choice((0, r.randrange(0, n - 1)))
        ll = r.randrange(3, n - ls + 1) if n - ls > 3 else 0; loop = loop and ll > 2
        samples.append((0 if i == 7 else n, r.randrange(65), ls, ll, 0x800 + i * 1500, 0 if i == 7 else n,
                        r.randrange(16) << 4 | r.choice((0, 0, 0, 1, 2, 3)) << 2 | adpcm << 1 | loop))
    notes = [856, 808, 762, 720, 678, 640, 604, 570, 538, 508, 480, 453, 428, 404, 381, 360, 339, 320, 302, 285, 269, 254, 240,
             226, 214, 202, 190, 180, 170, 160, 151, 143, 135, 127, 120, 113, 512, 257]
    b = bytearray()
    for k in range(patterns * 256):
        smp = r.randrange(1, 32) if r.random() < .4 else 0; per = r.choice(notes) if r.random() < .4 else 0
        fx = r.choice((0, 0, 1, 2, 3, 3, 4, 4, 5, 6, 10, 12, 14, 14, 14, 7, 8, 9)); p = r.randrange(256) if r.random() < .8 else 0
        if fx in (1, 2, 3) and r.random() < .7: p &= 15
        if fx == 14:
            x = r.choice((1, 2, 9, 10, 11, 12, 13, 6, 14, 0, 5) if r.random() < .3 else (1, 2, 9, 10, 11, 12, 13)); p = x << 4 | r.randrange(1 if x != 6 else 0, 7)
            if x in (6, 14): p &= 0xF3
        q = r.random()
        if q < .012: fx, p = 15, r.choice((1, 2, 3, 4, 5, 6, 7, 31, 0, 32, 99, 125, 150, 255))
        elif q < .015: fx, p = 13, r.choice((0, 0x10, 0x63, 0x64, 0x32))
        elif q < .017: fx, p = 11, r.randrange(patterns + 3)
        b += bytes((smp & 16 | per >> 8, per & 255, (smp & 15) << 4 | fx, p))
    return Song([r.randrange(patterns) for _ in range(patterns + 1)], bytes(b), samples, speed or 6)


def compare(name, song, ticks, place):
    m = Machine(XEX, LAB, song, True, place); f = Reference(song); m.begin(); seen = set()
    for t in range(ticks):
        if t: m.step()
        f.step(); starts = []
        for c, addr, n, adpcm in m.e.log:
            r = m.e.r[c + 1]; starts.append((c, addr, n, adpcm, r[0] | r[1] << 8, (r[2] | r[3] << 8) + 1))
        m.e.log = []; got = m.channels(); want = [c.out for c in f.ch]
        if t == 0: starts = [s for s in starts if s[1] != SILENCE_AT]
        real = [(s[0],) + tuple(SILENCE_AT if v == SILENCE and i in (0, 3) else v for i, v in enumerate(s[1:])) for s in f.starts]
        if t == 0: real = [s for s in real if s[1] != SILENCE_AT]
        where = '%s tick %d (order %d, row %d, tick %d): ' % ((name, t) + f.at[:2] + (f.tick,))
        assert got == want, where + 'period, volume %r, not %r; row %r' % (got, want, f.cells())
        assert sorted(starts) == sorted(real), where + 'starts %r, not %r' % (starts, real)
        # the 6502 sets the tick when the row begins, so it is right from the row's first tick on
        assert m.period == 39000 // f.at[2], where + 'tick %d lines at BPM %d' % (m.period, f.at[2])
        assert (m.ram[LAB['_cop_now_order']], m.ram[LAB['_cop_now_row']]) == f.at[:2], where + 'position shown'
        seen.add(f.at[:2])
    rows = m.cost['row']
    print('%-12s %5d ticks, %4d rows the same; 6502: %d cycles a row (at most %d), copper: %d instructions a tick' % (
        name, ticks, len(rows), sum(rows) / len(rows), max(rows), m.cop.instr / ticks), flush=True)


def cpu():
    song = agend(); frames = 1500; total = {}
    for copper in False, True:
        m = Machine(XEX, LAB, song, copper, 'bank'); m.begin()
        for _ in range(frames): m.step()
        c = m.cost; all_ = [n for k in ('row', 'tick', 'sample') for n in c[k]]; total[copper] = sum(all_) / frames
        print('agend.mod, %s: %5.0f cycles a frame (%.1f%% of a PAL frame), at most %d at once' % (
            'copper plays' if copper else '6502 plays  ', total[copper], total[copper] / 355.68, max(all_)), flush=True)
    assert total[True] < total[False] / 20


def app():
    """app_player_run() with its screen: play, pause with SPACE, go on, and stop with another key"""
    m = Machine(XEX, LAB, agend(), True, 'bank'); rows = set(); vols = set(); before = None
    for f in m.play({80: 33, 120: 33, 200: 28}):
        row = m.ram[LAB['_cop_now_row']]; vol = [m.e.volume(c) for c in range(4)]
        if 20 < f < 78 or 125 < f < 198: rows.add(row); vols.add(any(vol))
        if f == 85: before = row, m.cop.tick
        if 85 <= f < 119: assert (row, m.cop.tick) == before and vol == [0] * 4, 'not silent and still in the pause'
    assert {4, 10, 20} <= rows and True in vols, rows
    assert 'PAUSED' in m.text and m.text.endswith('\nStopped.\n') and 'BPM:' in m.text, m.text[-200:]
    assert not m.cop.run_on and not m.cop.running and m.e.dma == 0 and m.e.irqen == 0 and m.ram[0x216:0x218] == b'\x00\x06'
    assert [m.e.volume(c) for c in range(4)] == [0] * 4
    print('app          play, pause, go on, stop: ok; last status: ' + m.text[m.text.rindex('Ord'):].split('\n')[0].strip(), flush=True)


SILENCE_AT = next(v for v in [int(l.split()[2].rstrip('u'), 16) for l in open(os.path.join(TOP, 'include', 'modplay_cop.h'))
                              if l.startswith('#define PLAY_SILENCE')])
CASES = {'agend': lambda: compare('agend', agend(), 8000, 'bank'), 'cpu': cpu, 'app': app}
for i in range(12):
    CASES['noise%d' % i] = lambda i=i: compare('noise%d' % i, noise(i), 4000, ('main', 'bank', 'os')[i % 3])

if __name__ == '__main__':
    if len(sys.argv) > 1:
        for n in sys.argv[1:]: CASES[n]()
    else:
        jobs = os.cpu_count() or 1; names = list(CASES)
        ps = [subprocess.Popen([sys.executable, __file__] + names[i::jobs]) for i in range(min(jobs, len(names)))]
        sys.exit(any([p.wait() for p in ps]))
