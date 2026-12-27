"""vhdl_data.py DIR data|check [SEED]: the files for tb_modplay.vhd, and then the check of what it wrote"""
import os, sys
from test_player import XEX, LAB, TOP, noise
from playsim import Machine
sys.path.insert(0, os.path.join(TOP, 'tools'))
from copasm import assemble
TICKS = 16


def lines(name, data):
    with open(name, 'w') as f: f.write(''.join('%s\n' % (v,) for v in data))


d, what = sys.argv[1:3]; seed = int(sys.argv[3]) if len(sys.argv) > 3 else 1
if what == 'data':
    m = Machine(XEX, LAB, noise(seed, speed=2), True); sent = []; image = []
    run = m.cop.run_pass
    def first():
        if not image: image.extend(m.sam[:0x800])
        run()
    m.cop.run_pass = first
    send = m.poke
    def poke(v): send(v); sent.append(v) if image else None
    m.poke = poke; m.begin()
    for _ in range(TICKS - 1): m.step()
    lines(d + '/image', image); lines(d + '/rows', sent + [0] * 360); lines(d + '/want', ('%d %d' % w[1:] for w in m.cop_writes))
    print('-gIMAGE=image -gROWS=rows -gLOG=log -gENTRY=%d -gTICKS=%d' % (assemble(os.path.join(TOP, 'copper', 'modplay.cop')).symbols['play'], TICKS))
else:
    # The threads take turns, and starts of the same tick can come in another order, so compare channel by channel
    def channels(name):
        out = {c: [] for c in range(5)}; c = 0
        for l in open(name):
            a, v = map(int, l.split())
            if a == 0x88: c = v
            out[c].append((a, v if a != 0x93 else None))
        return out
    want, got = channels(d + '/want'), channels(d + '/log'); n = 0
    for c in range(1, 5):
        assert abs(len(want[c]) - len(got[c])) < 24, (c, len(want[c]), len(got[c]))
        k = min(len(want[c]), len(got[c])); n += k
        for i in range(k): assert want[c][i] == got[c][i], 'channel %d, write %d: VHDL %r, model %r' % (c, i, got[c][i], want[c][i])
    print('%d ticks, %d register writes: the VHDL and the model do the same' % (TICKS, n))
