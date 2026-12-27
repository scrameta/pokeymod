#!/usr/bin/env python3
"""test_app.py - fifo.xex on simatari.py (make fifo.xex first; same PYTHONPATH as test_loader.py)"""
import os
from simatari import Atari
XEX = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'fifo.xex'), 'rb').read()


def run(args, before=0, **k):
    a = Atari(XEX, {'_load_patterns_to_banks': -1}, None, b'', args, **k)
    a.border = a.default = before; a.run()
    assert not a.config, 'the config window is still open'
    return a.border, a.default, a.text.replace('\n<exit>', '').strip().replace('\n', ' / ')


for args, before, want in (('', 0, 16), ('4', 0, 4), ('63', 16, 63), ('OFF', 16, 0), ('off', 16, 0),
                           ('64', 5, 5), ('/?', 5, 5), ('x', 5, 5)):
    b, d, t = run(args, before)
    print('FIFO %-4s %2d -> %2d  %s' % (args, before, b, t))
    assert b == d == want
b, d, t = run('', fifo_core=False)
print('no FIFO:', t)
assert b == 0 and 'no SIO FIFO' in t
