"""playsim.py - runs the player part of the MOD player (modply.xex) on py65's 6502, the core's copper model and a
model of the sample engine, either with the copper (mod.timing_mode 2) or with the 6502 player (0). It calls
the player's own routines and gives them the interrupts, and counts the 6502's cycles in them.
Needs py65 (pip) and copper.py from atari_xl_fpga on the Python path."""
import os, re, sys
from py65.devices.mpu6502 import MPU
from copper import Model

PAL = 3546895.0
FRAME = 312 * 114 * 2           # a PAL frame in periods of the sample clock, 2 * PHI2
RET = 0x0500


def labels(mapfile):
    t = open(mapfile).read(); t = t[t.index('Exports list by name'):t.index('Exports list by value')]
    return {n: int(v, 16) for n, v in re.findall(r'(\S+)\s+([0-9A-F]{6}) \w+', t)}


class Song:
    """What the loader leaves: samples are (length, volume, loop start, loop length, address, stored length, flags)"""
    def __init__(self, orders, patterns, samples, speed=6, bpm=125):
        self.orders, self.patterns, self.speed, self.bpm = orders, patterns, speed, bpm
        self.samples = samples + [(0,) * 7] * (32 - len(samples))

    def struct(self, copper, portb, addr):
        b = bytearray(0x3E6); w = lambda o, v: b.__setitem__(slice(o, o + 2), v.to_bytes(2, 'little'))
        n = len(self.patterns) // 1024; b[68:72] = (1084).to_bytes(4, 'little'); b[68:72] = len(self.patterns).to_bytes(4, 'little')
        b[79] = (n + 3) // 4
        for i in range(b[79]): b[80 + i] = portb[i]; w(160 + 2 * i, addr[i])
        b[336:336 + len(self.orders)] = bytes(self.orders); b[464] = len(self.orders); b[465] = n
        b[469] = self.speed; w(470, self.bpm); b[472] = 50; b[473] = 2 if copper else 0; b[997] = 1
        for i, s in enumerate(self.samples):
            o = 612 + 12 * i; w(o, s[0]); b[o + 2] = s[1]
            for k in range(4): w(o + 3 + 2 * k, s[2 + k])
            b[o + 11] = s[6]
        return b


class Engine:
    """The four sample channels: what they play, and when their samples end"""
    def __init__(self):
        self.r = [[0] * 8 for _ in range(5)]; self.sel = 0; self.dma = 0; self.cfg = 0xF0; self.irqen = 0; self.irq = 0
        self.left = [0] * 4; self.playing = [(0, 1, 0)] * 4; self.log = []; self.fetches = 0
        self.bad = []

    def write(self, a, v):
        if a == 0x88: self.sel = v & 7
        elif 0x89 <= a <= 0x8F:
            if 1 <= self.sel <= 4: self.r[self.sel][a - 0x89] = v
        elif a == 0x90:
            for c in range(4):
                if (v ^ self.dma) >> c & 1:
                    self.load(c)
                    if v >> c & 1: self.log.append((c,) + self.playing[c])
            self.dma = v & 15
        elif a == 0x91: self.irqen = v & 31; self.irq &= self.irqen
        elif a == 0x92: self.irq &= v
        elif a == 0x93: self.cfg = v

    def load(self, c):
        r = self.r[c + 1]; n = (r[2] | r[3] << 8) + 1
        self.playing[c] = (r[0] | r[1] << 8, n, self.cfg >> c & 1); self.left[c] = n * self.period(c)

    def period(self, c): return max(1, self.r[c + 1][4] | (self.r[c + 1][5] & 15) << 8)
    def volume(self, c): return self.r[c + 1][6] & 63

    def next_end(self): return min((self.left[c] for c in range(4) if self.irqen >> c & 1), default=1e9)

    def advance(self, t):
        for c in range(4):
            self.left[c] -= t; n = 0
            while self.left[c] <= 0:
                left = self.left[c]; self.load(c); self.left[c] += left; n += 1
                if n > 1000: self.left[c] = 1; break
            if n and self.irqen >> c & 1: self.irq |= 1 << c


class Machine:
    """RAM with 16K banks and the RAM under the OS, PokeyMAX's registers, and the copper"""
    def __init__(self, xex, lab, song, copper, place='main'):
        self.lab = lab; self.ram = bytearray(65536); self.portb = 0xFF; self.nmien = 0x40; self.copper = copper
        self.under = bytearray(65536); self.bank = [bytearray(0x4000) for _ in range(16)]
        self.sam = bytearray(65536); self.ptr = 0; self.e = Engine(); self.period = 312; self.new_period = False; self.lo = 0; self.run_bit = 0
        self.cop = Model(self.sam); self.cop.run_on = False; self.cop.regs = {}
        self.cop_writes = []; self.cop.write = self.cop_write; self.cop.on_read[0x93] = lambda: self.e.cfg; self.base = self.start = 0; self.colbk = 0
        i = 2
        while i < len(xex):
            a, b = xex[i] | xex[i + 1] << 8, xex[i + 2] | xex[i + 3] << 8; i += 4
            if a == 0xFFFF: i -= 2; continue
            self.ram[a:b + 1] = xex[i:i + b + 1 - a]; i += b + 1 - a
        portb, addr = [], []
        for k in range((len(song.patterns) + 4095) // 4096):
            if place == 'main': p, a, to = 0xFF, 0x8C20 + 4096 * k, self.ram; assert k < 3
            elif place == 'os': p, a, to = 0xFE, (0xC000, 0xD800, 0xE800)[k], self.under
            else: p, a, to = 0x83 | (k >> 2 & 3) << 2 | (k >> 4 & 3) << 5, 0x4000 + 4096 * (k & 3), self.bank[k >> 2]
            d = song.patterns[4096 * k:][:4096]; at = a - 0x4000 if place == 'bank' else a
            to[at:at + len(d)] = d; portb.append(p); addr.append(a)
        m = lab['_mod']; s = song.struct(copper, portb, addr); self.ram[m:m + len(s)] = s
        self.cpu = MPU(memory=self); self.irq_vector = 0x0600; self.ram[0x216:0x218] = b'\x00\x06'
        sp = lab.get('c_sp', lab.get('sp')); self.ram[sp:sp + 2] = (0xBC00).to_bytes(2, 'little')       # the C stack
        self.cost = {'start': 0, 'row': [], 'tick': [], 'sample': []}

    # -------------------------------------------------------------- memory
    def where(self, a):
        if 0x4000 <= a < 0x8000 and not self.portb & 0x10: return self.bank[self.portb >> 2 & 3 | self.portb >> 3 & 12], a - 0x4000
        if a >= 0xC000 and not 0xD000 <= a < 0xD800 and not self.portb & 1: return self.under, a
        return self.ram, a

    def __getitem__(self, a):
        if isinstance(a, slice): return self.ram[a]
        if a >> 8 == 0xD2: return self.read(a & 255)
        if a == 0xD301: return self.portb
        if a == 0xD014: return 1
        if 0x4000 <= a: m, a = self.where(a); return m[a]
        return self.ram[a]

    def __setitem__(self, a, v):
        if a >> 8 == 0xD2: self.write(a & 255, v)
        elif a == 0xD301: assert self.nmien == 0 and self.cpu.p & 4, 'banking with interrupts on'; self.portb = v
        elif a == 0xD40E: self.nmien = v
        elif a == 0xD01A: self.colbk = v
        elif a >= 0x4000: m, a = self.where(a); m[a] = v
        else: self.ram[a] = v

    def __len__(self): return 65536

    # -------------------------------------------------------------- registers
    def read(self, r):
        if r == 0x92: return self.e.irq | (0x10 if self.cop.sig and self.e.irqen & 16 else 0)
        if r == 0x95: return self.run_bit | (0 if self.run_bit else 0x20) | (0x40 if self.cop.queue else 0)
        if r == 0x9A: return self.cop.sig
        if r == 0x86: return self.sam[self.ptr]
        return 0xFF

    def cop_write(self, a, v):
        assert 0x88 <= a <= 0x93, hex(a)
        self.e.write(a, v); self.cop_writes.append((self.cop.tick, a, v))

    def poke(self, v):
        self.sam[self.ptr] = v
        if self.ptr < 0x100 and self.ptr & 0x30 == 0x10: self.cop.th[self.ptr >> 6].r[self.ptr & 15] = v

    def write(self, r, v):
        m = self.cop
        if r == 0x84: self.ptr = self.ptr & 0xFF00 | v
        elif r == 0x85: self.ptr = self.ptr & 255 | v << 8
        elif r in (0x86, 0x87):
            self.poke(v)
            if r == 0x87: self.ptr = self.ptr + 1 & 0xFFFF
        elif 0x88 <= r <= 0x93: self.e.write(r, v)
        elif r == 0x95: m.ctrl(v); self.run_bit = v & 1; m.serve()
        elif r == 0x96: self.start = self.start & 0xFF00 | v
        elif r == 0x97: self.start = self.start & 255 | v << 8
        elif r == 0x98: m.post(v, self.start, self.base); m.serve()
        elif r == 0x9A: m.sig &= ~v
        elif r == 0x9B: self.lo = v
        elif r == 0x9C: self.period = (self.lo | v << 8) or 312; self.new_period = True
        elif r == 0x9D: self.base = v

    # -------------------------------------------------------------- the 6502
    def go(self, pc, stop):
        c = self.cpu; c.pc = pc; t = c.processorCycles
        while c.pc not in stop: c.step()
        return c.processorCycles - t

    def call(self, name):
        """a C function without parameters"""
        self.ram[0x1FE:0x200] = (RET - 1).to_bytes(2, 'little'); self.cpu.sp = 0xFD; self.cpu.p = 0x20
        return self.go(self.lab[name], (RET,))

    def irq(self):
        """an IRQ through VIMIRQ. The 7 cycles of the interrupt and the OS's CLD, JMP (VIMIRQ) count, too"""
        c = self.cpu; self.ram[0x1FB:0x1FE] = bytes([0x20, RET & 255, RET >> 8]); c.sp = 0xFA; c.p = 0x24
        sample = self.e.irq
        n = self.go(self.ram[0x216] | self.ram[0x217] << 8, (RET, self.irq_vector)) + 7 + 7
        assert self.colbk == 0 and self.portb == 0xFF and self.nmien == 0x40
        if c.pc == RET: assert c.sp == 0xFD
        return n

    # -------------------------------------------------------------- one tick with the copper, one frame without
    def begin(self):
        self.cost['start'] = self.call('_cop_play' if self.copper else '_mod_play')
        if self.copper: self.period_used = self.period; self.cop.run_pass(); self.service()
        else: self.irq_vector = 0x0600; self.install()

    def install(self):
        self.ram[self.lab['_vbi_timer_enabled']] = 0
        self.ram[0xE45C] = 0x60; self.call('_vbi_install')
        # SETVBV's X and Y have the deferred VBI's address: from the code
        k = self.lab['_vbi_install']; code = self.ram[k:k + 60]; i = code.index(bytes([0x20, 0x5C, 0xE4]))
        self.vbi = code[i - 5] | code[i - 3] << 8

    def service(self):
        if self.copper:
            while self.cop.sig: self.cost['row'].append(self.irq())
        else:
            while self.e.irq: self.cost['sample'].append(self.irq())

    def step(self, late=0):
        """to the next tick. late: the IRQ comes only after this many more ticks (the test's business)"""
        if self.copper:
            self.e.advance(self.period * 228); self.cop.tick += 1; self.cop.tick_now(); self.cop.run_pass()
            assert not self.cop.err, 'the copper stopped with an error'
            if not late: self.service()
            return
        left = FRAME
        while left > 0:
            t = min(left, max(1, self.e.next_end())); self.e.advance(t); left -= t; self.service()
        self.ram[0x14] = self.ram[0x14] + 1 & 255
        c = self.cpu; c.sp = 0xF0; c.p = 0x24
        self.cost['tick'].append(self.go(self.vbi, (0xE462,)))
        self.service()

    def channels(self): return [(self.e.period(c), self.e.volume(c)) for c in range(4)]

    # -------------------------------------------------------------- the whole player, in real time
    def play(self, keys, limit=400):
        """app_player_run() from start to end. keys: {frame: key code}. Yields after each frame"""
        c, m = self.cpu, self.cop; self.text = ''; self.ram[0xE456] = 0x60; self.ram[0x216:0x218] = b'\x00\x06'; self.ram[0x2FC] = 255
        self.ram[0x1FE:0x200] = (RET - 1).to_bytes(2, 'little'); c.sp = 0xFD; c.p = 0x20; c.pc = self.lab['_app_player_run']
        frame = 0; next_frame = FRAME // 2; next_tick = None
        while c.pc != RET:
            if c.pc == 0xE456:                          # CIO: what it prints
                io = 0x340 + c.x; at = self.ram[io + 4] | self.ram[io + 5] << 8; n = self.ram[io + 8] | self.ram[io + 9] << 8
                self.text += ''.join(chr(self[at + i] & 127) if self[at + i] != 0x9B else '\n' for i in range(n)) if n else chr(c.a & 127)
                c.y = 1; c.p &= 0x7F
            t = c.processorCycles; c.step(); t = c.processorCycles - t
            if m.run_on:
                if next_tick is None or self.new_period: next_tick = c.processorCycles + self.period * 114; self.new_period = False
                if c.processorCycles >= next_tick:
                    next_tick += self.period * 114; m.tick += 1; m.tick_now()
                m.run_pass(); assert not m.err, 'the copper stopped with an error'
            else: next_tick = None
            if m.sig and self.e.irqen & 16 and not c.p & 4:
                self.ram[0x100 + c.sp] = c.pc >> 8; self.ram[0xFF + c.sp] = c.pc & 255; self.ram[0xFE + c.sp] = c.p & 0xEF | 0x20
                c.sp -= 3; c.p |= 4; c.processorCycles += 14; c.pc = self.ram[0x216] | self.ram[0x217] << 8
            if c.processorCycles >= next_frame:
                next_frame += FRAME // 2; frame += 1; self.ram[0x14] = frame & 255; assert frame < limit, 'the player does not end'
                if frame in keys: self.ram[0x2FC] = keys[frame]
                yield frame
