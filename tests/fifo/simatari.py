"""simatari.py - runs modload.xex on a simulated Atari: py65's 6502, the core's copper model, and models of
the SIO FIFO, the serial port with a disk drive, CIO and SIOV. It stops where the patterns are loaded.
Needs py65 (pip) and copper.py from atari_xl_fpga on the Python path.

Time is counted in seconds. The copper's speed is the one that tb_modload.vhd measures (31 an ADPCM
sample). The 6502 loses 32% of its cycles to a GR.0 screen and refresh."""
import re
from py65.devices.mpu6502 import MPU
from py65.memory import ObservableMemory
from copper import Model

PHI2 = 1773447.0
CPU = PHI2 * 0.68
COPPER_INSTR = 31e-6 / 96


class Atari:
    def __init__(self, xex, labels, disk, data, args, fifo_core=True, divisor=0, fault=None, latency=0.002, sdx=True, cwd='', respeqt=False, only_slow=False, noise=False, stray=(), drive=1, sdx_device=None, sio_errors=0, drain=0, pbi=False):
        self.m = m = ObservableMemory(); self.cpu = c = MPU(memory=m)
        self.disk, self.data, self.divisor, self.fault, self.latency, self.sdx = disk, data, divisor, fault, latency, sdx
        # AspeQt's and RespeQt's speed: it changes after two command frames that they can't read, and a read
        # of a frame takes up to 0.5 s
        self.drive = drive; self.sio_errors = sio_errors; self.stray = stray; self.noise = noise; self.only_slow = only_slow; self.respeqt = respeqt; self.fast = False; self.bad = 0; self.reading = 0.0
        self.fifo_core = fifo_core; self.extra = 0.0; self.text = ''; self.fpos = 0; self.is_open = False
        self.commands = 0; self.cio_bytes = 0; self.high_speed_ok = 0
        # the copper and the sample RAM
        self.ram = bytearray(65536); self.cop = Model(self.ram); self.cop.run_on = False
        self.cop.on_read[0x0B] = self.level; self.cop.on_read[0x0D] = self.serin
        self.slice_start = None; self.ptr = 0; self.cop.write = self.cop_write; self.ctime = 0.0; self.sigs = []; self.sig = 0
        self.par = []; self.reg = {}; self.base = 0; self.tick_at = None
        self.pbi = pbi                                  # the drive is a hard disk on the parallel bus
        self.drain = drain; self.deaf_until = 0.0; self.missed = 0     # like RespeQt: a COMMAND that starts this soon after an answer isn't seen
        # POKEY
        self.fifo = []; self.arrive = 0; self.border = self.default = 0x10; self.sioctl = 0; self.config = False
        self.frame = None; self.txdone = 0.0; self.txempty = 0.0; self.irqen = 0
        m.subscribe_to_read(range(0xD200, 0xD300), self.rd); m.subscribe_to_write(range(0xD200, 0xD300), self.wr)
        m.subscribe_to_write([0xD303], self.pbctl); m.subscribe_to_read([0xD40B], lambda a: int(self.now() * 15600) % 312 // 2)
        m.subscribe_to_read([0x12, 0x13, 0x14], lambda a: int(self.now() * 50) >> 8 * (0x14 - a) & 255)
        m.subscribe_to_read([0xD014], lambda a: 1)
        # the OS
        for a, v in ((0x2E5, 0xBC1F), (0x2E7, 0x1F00), (0x0E, 0x1F00), (0x58, 0xBC40), (0x0A, 0x0600)):
            m[a] = v & 255; m[a + 1] = v >> 8
        m[0x6A] = 0xC0; m[0x10] = 0xC0; m[0x232] = 0x13; m[0x52] = 0; m[0xD301] = 0xFF
        if sdx:
            m[0x700] = ord('S'); m[0x701] = 0x43; m[0x761] = sdx_device or drive
            for i, ch in enumerate(cwd): m[0x7A0 + i] = ord(ch)
        for i, ch in enumerate('MODLOAD ' + args + '\x9b'): m[0x600 + 63 + i] = ord(ch)
        for v in range(0xE450, 0xE460): m[v] = 0x60
        m[0x603] = 0x4C; m[0x604] = 0x80; m[0x605] = 0x05; m[0x580] = 0x60
        i = 2
        while i < len(xex):                            # the XEX segments, without the INITs
            a, b = xex[i] | xex[i + 1] << 8, xex[i + 2] | xex[i + 3] << 8; i += 4
            if a == 0xFFFF: i -= 2; continue
            for k in range(a, b + 1): m[k] = xex[i]; i += 1
        self.stop = labels['_load_patterns_to_banks']; self.labels = labels
        c.pc = m[0x2E0] | m[0x2E1] << 8; c.sp = 0xFF
        m[0x1FF] = 0x04; m[0x1FE] = 0xFF; c.sp = 0xFD   # RTS from main -> $0500

    def now(self): return self.cpu.processorCycles / CPU + self.extra

    # ------------------------------------------------------------ the copper runs up to the present
    def copper(self):
        m = self.cop; now = self.now()
        if self.tick_at is None and self.ctime < now and not (m.queue or m.pick() is not None and m.run_on): self.ctime = now
        while self.ctime < now:
            if self.tick_at is not None and self.ctime >= self.tick_at: m.tick_now(); self.tick_at += 0.001
            m.serve()
            t = m.pick() if m.run_on else None
            if t is None:
                if self.tick_at is None or self.tick_at >= now: self.ctime = now; break
                self.ctime = max(self.ctime, self.tick_at); continue
            m.cur = t; n = self.slice_start = m.instr; go = m.slice(t); self.slice_start = None
            self.ctime += (m.instr - n + 1) * COPPER_INSTR
            if m.sig: self.sigs.append((self.ctime, m.sig)); m.sig = 0
            if not go and bin(m.ready & m.running).count('1') == 1 and not m.queue:     # polling: on to the next byte
                nx = [b[0] for b in self.fifo if b[0] > self.ctime]
                self.ctime = max(self.ctime, min([now] + nx[:1] + ([self.tick_at] if self.tick_at is not None else [])))
        while self.sigs and self.sigs[0][0] <= now: self.sig |= self.sigs.pop(0)[1]
        assert not m.err, 'the copper stopped with an error'

    def cop_write(self, a, v):
        assert a in (0x84, 0x85, 0x87), hex(a)
        self.ramport(a, v)

    def ramport(self, a, v):
        if a == 0x84: self.ptr = self.ptr & 0xFF00 | v
        elif a == 0x85: self.ptr = self.ptr & 255 | v << 8
        else: self.poke(v); self.ptr = self.ptr + 1 & 0xFFFF

    def poke(self, v):
        self.ram[self.ptr] = v
        if self.ptr < 0x200 and self.ptr & 0x30 == 0x10: self.cop.th[self.ptr >> 6].r[self.ptr & 15] = v     # R0-R15

    def peek(self):
        if self.ptr < 0x200 and self.ptr & 0x30 == 0x10: return self.cop.th[self.ptr >> 6].r[self.ptr & 15]
        return self.ram[self.ptr]

    def quiet(self):
        """the 6502 touches the sample RAM port: thread 1 must not be using it"""
        self.copper()
        assert not self.cop.running & 2 and not any(s & 8 for _, s in self.sigs), '6502 and copper both use RAMADDR: %r' % ((self.cop.running, self.ctime, self.now(), self.sig, self.sigs, self.commands),)

    def active(self):
        r = self.reg
        return self.fifo_core and r.get(8) == 0x28 and r.get(15, 3) & 0x30 and r.get(6) == 0 and r.get(4, 0) < self.border

    def bus_time(self):
        """now, for a read by the copper in the middle of a slice"""
        return self.ctime + (0 if self.slice_start is None else (self.cop.instr - self.slice_start) * COPPER_INSTR)

    def level(self):
        assert self.sioctl & 8 and self.active(), 'LEVEL read with the FIFO off'
        return min(255, sum(1 for b in self.fifo if b[0] <= self.bus_time()))

    def serin(self):
        assert self.fifo and self.fifo[0][0] <= self.bus_time(), 'SERIN read with the FIFO empty'
        return self.fifo.pop(0)[1]

    # ------------------------------------------------------------ registers
    def rd(self, a):
        r = a & 255
        if self.config and 0x10 <= r < 0x30:
            return {0x11: 0xA0, 0x17: 0 if self.fifo_core else 0x80, 0x1A: self.default, 0x1C: 1, 0x20: 0x0F if self.fifo_core else 0,
                    0x22: self.sioctl}.get(r, 0xFF)
        if r == 0x1C: return 1
        if r == 0x0E:
            t = self.now(); return 0xFF ^ (0x10 if self.irqen & 0x10 and t >= self.txempty else 0) ^ (8 if t >= self.txdone else 0)
        if r == 0x0D: return self.fifo.pop(0)[1] if self.fifo and self.fifo[0][0] <= self.now() else 0
        if r == 0x0B: self.copper(); self.ctime = max(self.ctime, self.now()); return self.level()
        if r == 0x86:
            self.quiet()
            return self.peek()
        if r == 0x87:
            self.quiet(); v = self.peek(); self.ptr = self.ptr + 1 & 0xFFFF; return v
        if r == 0x95: self.copper(); return (1 if self.cop.run_on else 0) | (0x40 if self.cop.queue else 0)
        if r == 0x9A: self.copper(); return self.sig
        return 0xFF

    def wr(self, a, v):
        r = a & 255
        if r == 0x0C:
            self.config = v == 0x3F
            if v < 0x80 and v != 0x3F: self.fifo = [b for b in self.fifo if b[0] > self.now()]
            elif v >= 0x80:
                self.border = v & 63
                if v >= 0xC0: self.default = v & 63
        elif self.config and 0x10 <= r < 0x30:
            assert r == 0x22; self.sioctl = v
        elif r == 0x0D:
            assert self.reg[15] == 0x23; bit = 2 * (self.reg[4] + 7) / PHI2; t = max(self.now(), self.txdone)
            self.txempty = t; self.txdone = t + 10 * bit
            if self.frame is not None:
                self.frame.append(v)
                if self.noise and len(self.frame) == 3: self.fifo.append((t, 0xFF))
        elif r == 0x0E: self.irqen = v
        elif r in (0x84, 0x85, 0x87): self.quiet(); self.ramport(r, v)
        elif r == 0x86: self.quiet(); self.poke(v)
        elif 0x95 <= r <= 0x9E:
            self.copper(); m = self.cop
            if r == 0x95:
                if v & 2: m.kill(0xFF); m.queue.clear(); self.sig = 0; self.sigs = []; self.par = []
                m.run_on = bool(v & 1)
                assert not v & 8 or (self.reg[0x9B], self.reg[0x9C]) == (1, 0)
                self.tick_at = self.now() + 0.001 if v & 9 == 9 else None
            elif r == 0x98:
                assert not m.queue; m.post(v & 7, self.reg[0x96] | self.reg[0x97] << 8, self.reg[0x9D], self.par); self.par = []
            elif r == 0x99: m.kill(v)
            elif r == 0x9A: self.sig &= ~v
            elif r == 0x9E: assert not m.queue; self.par.append(v)
            self.ctime = max(self.ctime, self.now())
        self.reg[r] = v

    # ------------------------------------------------------------ the drive
    def pbctl(self, a, v):
        if v == 0x34:
            self.frame = []
            if self.now() < self.deaf_until: self.missed += 1; self.unseen = True
            else: self.unseen = False
        elif v == 0x3C and self.frame is not None:
            f, self.frame = self.frame, None
            assert self.now() >= self.txdone and self.reg[15] == 0x13
            if len(f) == 5 and not self.unseen: self.answer(f)

    @staticmethod
    def checksum(d):
        s = 0
        for b in d: s += b; s = (s & 255) + (s >> 8)
        return s

    def answer(self, f):
        assert not self.pbi, 'a command on the serial bus for a hard disk'
        self.commands += 1
        assert self.checksum(f[:4]) == f[4] and f[1] == 0x52
        if f[0] != 0x30 + self.drive or self.reg[4] not in (0x28, self.divisor if not self.only_slow else 0x28): return
        if self.respeqt:
            if self.now() < self.reading: return
            if self.fast != (self.reg[4] != 0x28):
                self.reading = self.now() + 0.5; self.bad += 1
                if self.bad == 2: self.bad = 0; self.fast = not self.fast
                return
            self.bad = 0
        n = f[2] | f[3] << 8; bit = 2 * (self.reg[4] + 7) / PHI2
        kind = self.fault(self.commands) if self.fault else None
        if kind == 'silent': return
        t = self.now() + self.latency / 2
        if kind == 'nak' or n not in self.disk.s: self.fifo.append((t, ord('N'))); return
        d = bytes(self.disk.s[n]); s = self.checksum(d); out = [(t, b) for b in self.stray[:1]] + [(t, ord('A'))] + [(t, b) for b in self.stray[1:]]; t += self.latency / 2
        for b in bytes([ord('C')]) + d + bytes([s ^ 1 if kind == 'checksum' else s]): t += 10 * bit; out.append((t, b))
        assert not self.fifo, 'a new command with the FIFO in use'
        self.fifo += out; self.deaf_until = t + (self.drain() if self.drain else 0)

    # ------------------------------------------------------------ CIO and SIOV
    def sector_time(self, n):
        """n sectors at the drive's speed: command frame, waits and the drive's latency, and the data"""
        bit = 2 * (self.divisor + 7) / PHI2
        return n * (0.0018 + 50 * bit + self.latency + (self.disk.ss + 2) * 10 * bit)

    def cio(self):
        c, m = self.cpu, self.m; io = 0x340 + c.x; cmd = m[io + 2]; st = 1
        buf = m[io + 4] | m[io + 5] << 8; n = m[io + 8] | m[io + 9] << 8
        if c.x == 0:
            if cmd == 11:
                s = [m[buf + i] for i in range(n)] if n else [c.a]
                self.text += ''.join('\n' if b == 0x9B else chr(b & 127) for b in s)
        elif cmd == 3:
            name = ''.join(chr(m[buf + i]) for i in range(3)); assert name in ('D%d:' % self.drive, 'D:M'), name
            self.is_open = True; self.fpos = 0
            if hasattr(self.disk, 'open'): self.disk.open()
        elif cmd == 12: self.is_open = False
        elif cmd == 7:
            d = self.disk.read(n) if hasattr(self.disk, 'open') else self.data[self.fpos:self.fpos + n]
            for i, b in enumerate(d): m[buf + i] = b
            per = self.disk.ss if self.sdx else self.disk.ss - 3
            self.extra += self.sector_time((self.fpos + len(d) - 1) // per - (self.fpos - 1) // per)
            self.fpos += len(d); self.cio_bytes += len(d)
            c.processorCycles += 300 + 12 * len(d)      # CIO and the DOS moving the bytes: a guess, on the low side
        elif cmd == 0x26:
            m[io + 12], m[io + 13], m[io + 14] = self.disk.note(self.fpos) if self.disk.note else (
                self.fpos & 255, self.fpos >> 8 & 255, self.fpos >> 16)
            self.noted = self.fpos
        elif cmd == 0x25:
            self.fpos = self.noted
            if hasattr(self.disk, 'open'): self.disk.open(); self.disk.read(self.noted)
        c.y = st; m[io + 3] = st; c.p = c.p & 0x7D; c.a = 0

    def sio(self):
        m = self.m; buf = m[0x304] | m[0x305] << 8; cmd = m[0x302]; m[0x303] = 1
        self.extra += 0.0004 if self.pbi else 0.02; self.fast = False
        if self.pbi:                                    # it may send a whole sector, whatever the DCB says
            for i in range(512): m[buf + i] = 0xE5
            end = self.labels.get('_pattern_buffer', buf) + 1024; assert buf + 512 <= end, 'over the end of the buffer'
            if cmd != 0x53: m[0x303] = 139; return
        if self.sio_errors: self.sio_errors -= 1; m[0x303] = 138; return
        if cmd == 0x53: d = [0x20 if self.disk.dd else 0, 255, 224, 0]
        elif cmd == 0x3F: d = [self.divisor]
        elif cmd == 0x52: d = self.disk.s[m[0x30A]]
        else: assert 0
        assert m[0x308] == len(d)
        for i, b in enumerate(d): m[buf + i] = b

    def run(self, limit=150):
        c = self.cpu; m = self.m
        while c.pc != self.stop:
            if c.pc == 0xE456: self.cio()
            elif c.pc == 0xE459: self.sio()
            elif c.pc == 0x0580:                    # ZCRNAME: the next parameter, with the current drive, in COMFNAM
                for i, ch in enumerate('D%d:X\x9b' % self.drive): m[0x600 + 33 + i] = ord(ch)
            elif c.pc in (0x0500, 0x0600): self.text += '\n<exit>'; return self
            c.step()
            assert self.now() < limit, 'too long'
        return self

    def struct(self, n): return bytes(self.m[self.labels['_mod'] + i] for i in range(n))


def labels(mapfile):
    t = open(mapfile).read(); t = t[t.index('Exports list by name'):t.index('Exports list by value')]
    return {n: int(v, 16) for n, v in re.findall(r'(\S+)\s+([0-9A-F]{6}) \w+', t)}
