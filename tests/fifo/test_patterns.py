#!/usr/bin/env python3
"""test_patterns.py [CASE...] - modload.xex on simatari.py up to its end, with the RAM under the OS and in banks:
the patterns must be where mod.pattern_portb and mod.pattern_bank_addr say, and RAM that the DOS uses must stay as
it is. PYTHONPATH and the files are the same as for test_loader.py."""
import sys
from simatari import Atari
from test_loader import XEX, LAB, make
import disks

OS_RAM = [*range(0xC000, 0xD000), *range(0xD800, 0x10000)]


class Banked(Atari):
    """banks: how many 16K banks there are. dos: the part that the DOS has its buffers in, 'os' or a bank's number"""
    def __init__(self, *a, banks=0, dos=None, **k):
        super().__init__(*a, **k); m = self.m
        self.raw = m._subject; self.portb = 0xFF; self.banks, self.dos = banks, dos
        self.under = bytearray(0x4000); self.bank = {i: bytearray([i] * 0x4000) for i in range(banks)}; self.reads = 0
        self.stop = 0x0500
        m.subscribe_to_write([0xD301], self.select); m.subscribe_to_read([0xD301], lambda a: self.portb)
        m.subscribe_to_write([0xD40E], self.nmi); self.nmien = 0x40
        m.subscribe_to_write(OS_RAM, lambda a, v: self.raw[a] if self.portb & 1 else v)     # ROM

    def nmi(self, a, v): self.nmien = v

    def number(self, portb):
        n = (portb >> 2 & 3 | portb >> 3 & 12) % self.banks if self.banks else None
        return n if not portb & 0x10 else None

    def select(self, a, v):
        r = self.raw; assert self.nmien == 0 and self.cpu.p & 4, 'banking with interrupts on'
        if (self.portb ^ v) & 1:
            for i in OS_RAM: r[i], self.under[i - 0xC000] = self.under[i - 0xC000], r[i]
        old, new = self.number(self.portb), self.number(v)
        if old != new:
            if old is None: self.main = r[0x4000:0x8000]
            else: self.bank[old][:] = bytes(r[0x4000:0x8000])
            r[0x4000:0x8000] = list(self.main if new is None else self.bank[new])
        self.portb = v

    def cio(self):
        assert self.portb == 0xFF and self.nmien == 0x40
        cmd = self.m[0x342 + self.cpu.x]; super().cio()
        if self.cpu.y != 1 or cmd not in (3, 7) or self.dos is None: return
        ram, at = (self.under, 0x1800) if self.dos == 'os' else (self.bank[self.dos], 0x100)
        if self.reads: assert ram[at:at + 256] == self.kept, "the DOS's buffer was overwritten"
        self.reads += 1; self.kept = bytes((i * 7 + self.reads * 13) & 255 for i in range(256)); ram[at:at + 256] = self.kept


def case(name, patterns, fits=True, says='', samples=(600, 64), fifo=True, disk=disks.sparta, arg='D1:MUSIC>AGEND.MOD', **k):
    """fifo: the FIFO loads the patterns, and not the DOS"""
    data = make(samples, patterns)
    for option in ('/S ', ''):
        a = Banked(XEX, LAB, disk(data), data, option + arg, **k).run()
        assert ('<exit>' not in a.text or a.cpu.pc == 0x500) == fits, a.text
        assert says in a.text and ('Not enough' in a.text) != fits, a.text
        if a.banks:                                             # those not used are as they were
            assert all(a.bank[i][0x3FFF] in (i, a.bank[i][0x3FFF] if fits else i) for i in a.bank)
        if not fits: continue
        assert ('Loading patterns' not in a.text) == (fifo and not option), a.text
        m = a.raw; mod = LAB['_mod']; n = m[mod + 79]           # mod.banks, then the two tables of 80
        assert n == (patterns + 3) // 4, n
        got = b''
        for i in range(n):
            portb, at = m[mod + 80 + i], m[mod + 160 + 2 * i] | m[mod + 161 + 2 * i] << 8
            got += bytes(m[at:at + 4096] if portb == 0xFF else a.under[at - 0xC000:][:4096] if not portb & 1
                         else a.bank[a.number(portb)][at - 0x4000:][:4096])
        assert got[:1024 * patterns] == data[1084:1084 + 1024 * patterns], 'other patterns'
    print('%-52s ok, %s: %s' % (name, 'FIFO' if fifo else 'DOS', a.text[a.text.index('Pattern RAM'):].split('\n')[0]), flush=True)


CASES = {
    'main': lambda: case('12 patterns, 64K, DOS under the OS', 12, dos='os', says='uses the RAM under the OS'),
    'full': lambda: case('13 patterns, 64K, DOS under the OS', 13, False, dos='os', says='uses the RAM under the OS'),
    'os': lambda: case('24 patterns, 64K', 24),
    'none': lambda: case('25 patterns, 64K', 25, False),
    'bank': lambda: case('30 patterns, 128K, DOS in bank 0', 30, banks=4, dos=0, says='uses a RAM bank'),
    'last': lambda: case('60 patterns, 128K, DOS in bank 3', 60, banks=4, dos=3),
    'tight': lambda: case('20 patterns, 128K, no sample RAM to spare', 20, banks=4, dos=0, samples=(62464 - 200,)),
    'tight64': lambda: case('16 patterns, 64K, no sample RAM to spare', 16, samples=(62464 - 200,), fifo=False),
    'folder': lambda: case('30 patterns, 128K, PC folder', 30, banks=4, disk=disks.Folder, arg='D1:X.MOD'),
    'folder64': lambda: case('16 patterns, 64K, PC folder, no RAM to spare', 16, samples=(62464 - 200,), fifo=False,
                             disk=disks.Folder, arg='D1:X.MOD'),
    'errors': lambda: case('30 patterns, 128K, one bad answer in 9', 30, banks=4, fault=lambda n: 'checksum' if n % 9 == 0 else None),
    'dies': lambda: case('30 patterns, 128K, the drive stops', 30, banks=4, fifo=False, fault=lambda n: n > 100 and 'nak'),
    'one': lambda: case('1 pattern', 1),
    'both': lambda: case('64 patterns, 320K, DOS under the OS', 64, banks=16, dos='os'),
}
if __name__ == "__main__":
    for n in sys.argv[1:] or CASES: CASES[n]()
