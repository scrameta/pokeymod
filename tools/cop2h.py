#!/usr/bin/env python3
"""cop2h.py IN.cop OUT.h: assemble a copper program into a C header, with its labels as COP_NAME.
cop2h.py IN.cop OUT.h PREFIX LABEL...: the same for a program without tables below it, with these labels.
copasm.py is a copy of the one in atari_xl_fpga (atari_800xl/atari_chips/pokeyv2/copper_tools)."""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from copasm import assemble


def image(p):
    """(address, bytes) to upload: the program, with the block at low_image moved to low_tables below it"""
    low = p.symbols['low_image'] - p.org
    assert p.symbols['low_tables'] + len(p.code) - low == p.org
    assert p.symbols['code_end'] == p.symbols['low_image']
    return p.symbols['low_tables'], p.code[low:] + p.code[:low]


def main():
    src, out, *more = sys.argv[1:]
    p = assemble(src); org, code = (p.org, p.code) if more else image(p)
    prefix = more[0] if more else 'COP'
    want = more[1:] or ('rx_sector', 'cv_init', 'cv_copy', 'cv_pcm', 'cv_adpcm', 'cv_flush', 'buffer0', 'buffer1', 'samples',
            'SIG_RX_OK', 'SIG_RX_BAD', 'SIG_RX_ACK', 'SIG_CV', 'SIG_RX_GAP')
    with open(out, 'w') as f:
        f.write('/* Made from %s by tools/%s (make copper). Do not edit. */\n' % (src, os.path.basename(__file__)))
        f.write('#define %s_ORG 0x%04Xu\n#define %s_SIZE %du\n' % (prefix, org, prefix, len(code)))
        for n in want:
            f.write('#define %s_%s %s\n' % (prefix, n.upper(), '%du' % p.symbols[n] if n[:3] == 'SIG' else '0x%04Xu' % p.symbols[n]))
        f.write('static const uint8_t %s_code[%s_SIZE] = {\n' % (prefix.lower(), prefix))
        for i in range(0, len(code), 16):
            f.write('    ' + ','.join('0x%02X' % b for b in code[i:i + 16]) + ',\n')
        f.write('};\n')


if __name__ == '__main__': main()
