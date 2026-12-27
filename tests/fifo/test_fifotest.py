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
    assert t.count('8 of 8 good') == good


run('D1:', 5)
run('D4:', 5, drive=4)
run('D1: 40', 5)
run('D1:', 2, stray=(0x20,))           # the copper skips it (its count of them isn't in the model's RAM)
run('D1:', 0, fault=lambda n: 'checksum')
