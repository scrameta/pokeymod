#!/usr/bin/env python3
"""test_fifotest.py - fifotest.xex on simatari.py (make fifotest.xex first; same PYTHONPATH as test_loader.py)"""
import os
import disks
from simatari import Atari
XEX = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'fifotest.xex'), 'rb').read()
DISK = disks.sparta(bytes(range(256)) * 20)


def run(args, good, **k):
    t = Atari(XEX, {'_load_patterns_to_banks': -1}, DISK, b'', args, **k).run().text
    print(t)
    assert t.count('6 of 6 good') == good and all(c + ': 0 wrong' in t for c in 'KLM')


run('D1:', 5)
run('D4:', 5, drive=4)
run('D1: 40', 5)
run('D1:', 0, stray=(0x20,))
run('D1:', 1, fault=lambda n: 'checksum')     # R doesn't get as far as the checksum
t = Atari(XEX, {'_load_patterns_to_banks': -1}, DISK, b'', 'D1: S', fault=lambda n: 'silent' if n % 50 == 0 else None).run().text
print(t)
assert t.count('ms: 4 unheard') == 8
t = Atari(XEX, {'_load_patterns_to_banks': -1}, DISK, b'', 'D1: S', drain=lambda: .0042).run(400).text
print(t)
assert t.count(' 0 unheard') == 4 and all('gap %d ms: 0 ' % n in t for n in (4, 6, 8, 12))
