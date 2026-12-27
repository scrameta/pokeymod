"""vhdl_data.py DIR COPPER_TOOLS: the program, a sector and its ADPCM for tb_modload.vhd, and its generics"""
import contextlib, io, os, sys
d = sys.argv[1]; sys.argv = [sys.argv[0], sys.argv[2]]
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
with contextlib.redirect_stdout(io.StringIO()): import test_convert as c
s = c.mod[4200:4456]
for n, b in ('prog', c.CODE), ('sector', s), ('expect', c.reference(s, 1, 1)):
    open(os.path.join(d, n), 'w').write('\n'.join(map(str, b)) + '\n')
print('-gPROG=prog -gSECTOR=sector -gEXPECT=expect -gORG=%d ' % c.ORG + ' '.join('-g%s=%d' % (g, c.A[k]) for g, k in (
    ('BUF0', 'buffer0'), ('BUF1', 'buffer1'), ('RX', 'rx_sector'), ('CVINIT', 'cv_init'), ('CV', 'cv_adpcm'))))
