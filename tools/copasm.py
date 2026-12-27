#!/usr/bin/env python3
"""copasm.py - an assembler for the PokeyMAX copper (sample/copper_spec.md v0.14). See copasm.md.

  python3 copasm.py prog.cop -o prog.bin [-l prog.lst] [-s prog.inc] [-I DIR] [-D NAME=VALUE]

From Python: p = assemble('prog.cop'), or assemble(text='...'); then p.org, p.code (the bytes) and
p.symbols ({name: value}; p.labels has the names that are labels)."""
import sys, os, re, argparse

# (instruction, its operands, opcode). The operand kinds:
#   io6, count6, thread    go in the low bits of the opcode (a count as n - 1)
#   io, byte, #byte        one byte
#   count8                 one byte, n - 1
#   Rn                     one byte, 0-15
#   addr                   two bytes, low first
#   TICK                   the word itself, no byte
#   (R14)+                 the same, where R14 can be a name for it
OPCODES = [
    ('MOVE', 'io6,byte', 0x00), ('WAIT', 'count6', 0x40), ('REF', 'addr,count6', 0x80),
    ('BASE', 'byte', 0xCC), ('LOCK', '', 0xD0), ('UNLOCK', '', 0xD1), ('WAITL', 'count8', 0xCE),
    ('REFL', 'addr,count8', 0xF9), ('JUMP', 'addr', 0xF0), ('CALL', 'addr', 0xF1), ('RET', '', 0xD2),
    ('WAITBIT', 'io,byte', 0xD6), ('WAITCLR', 'io,byte', 0xD7),
    ('STORE', 'io', 0xCA), ('INC', 'Rn', 0xCB), ('RSUB', '#byte', 0xC6), ('RSUB', 'Rn', 0xC7),
    ('SIGNAL', 'thread', 0xD8), ('FORK', 'thread,addr', 0xE0), ('KILL', 'thread', 0xE8),
    ('MOVA', 'io', 0xC8), ('STA', 'Rn', 0xC9),
    ('LDA', '#byte', 0xC0), ('LDA', 'Rn', 0xC1), ('LDA', 'TICK', 0xD4), ('LDA', '(R14)+', 0xD5),
    ('SPLIT', 'Rn', 0xCD), ('MUL', 'Rn', 0xCF),
    ('ADD', '#byte', 0xC2), ('ADD', 'Rn', 0xC3), ('SUB', '#byte', 0xC4), ('SUB', 'Rn', 0xC5),
    ('LDT', 'addr', 0xF6), ('LDT', 'addr,Rn', 0xFE),
    ('JZ', 'addr', 0xF2), ('JZ', 'addr,Rn', 0xFA), ('JNZ', 'addr', 0xF3), ('JNZ', 'addr,Rn', 0xFB),
    ('JC', 'addr', 0xF4), ('JNC', 'addr', 0xF5), ('DJNZ', 'addr,Rn', 0xF8), ('STOP', '', 0xD3)]
RANGES = {'io6': (0, 63), 'io': (0, 255), 'byte': (-128, 255), '#byte': (-128, 255), 'thread': (0, 7),
          'count6': (1, 64), 'count8': (1, 256), 'addr': (0, 0xFFFF)}
FORMS = {}
for _name, _ops, _code in OPCODES:
    FORMS.setdefault(_name, []).append((_ops.split(',') if _ops else [], _code))

CONTEXT_END = 0x200                       # $0000-$01FF belongs to the copper (spec section 7)
IDENT = r'[A-Za-z_]\w*'
TOKEN = re.compile(r"\s*(?:(\$[0-9A-Fa-f]+|%%[01]+|\d+)|'(.)'|((?:::)?%s(?:::%s)*|@\w+)|(<<|>>|<=|>=|<>|[-+*/&|^~<>=()]))"
                   % (IDENT, IDENT))
BINARY = [('=', '<>', '<', '>', '<=', '>='), ('|',), ('^',), ('&',), ('<<', '>>'), ('+', '-'), ('*', '/')]
APPLY = {'=': lambda a, b: int(a == b), '<>': lambda a, b: int(a != b), '<': lambda a, b: int(a < b),
         '>': lambda a, b: int(a > b), '<=': lambda a, b: int(a <= b), '>=': lambda a, b: int(a >= b),
         '|': lambda a, b: a | b, '^': lambda a, b: a ^ b, '&': lambda a, b: a & b,
         '<<': lambda a, b: a << b, '>>': lambda a, b: a >> b,
         '+': lambda a, b: a + b, '-': lambda a, b: a - b, '*': lambda a, b: a * b, '/': lambda a, b: a // b}
BLOCKS = {'.if': '.endif', '.macro': '.endmacro', '.repeat': '.endrepeat'}


class AsmError(Exception):
    pass


class Undefined(Exception):
    """a symbol that isn't known (yet)"""


class Reg(int):
    """R0-R15, or a name for one"""


class Line:
    def __init__(self, file, number, text, depth=0):
        self.file, self.number, self.text, self.depth = file, number, text, depth


def strip_comment(s):
    for m in re.finditer(r"\"[^\"]*\"|'.'|;", s):
        if m.group() == ';': return s[:m.start()]
    return s


def split_operands(s):
    """at the commas, but not those in quotes or parentheses"""
    out = []; start = depth = 0
    for m in re.finditer(r"\"[^\"]*\"|'.'|[(),]", s):
        c = m.group()
        if c == '(': depth += 1
        elif c == ')': depth -= 1
        elif c == ',' and depth == 0:
            out.append(s[start:m.start()].strip()); start = m.end()
    out.append(s[start:].strip())
    return [] if out == [''] else out


def substitute(text, names, values):
    """replace whole words (a macro's parameters, .repeat's counter)"""
    if not names: return text
    code = strip_comment(text); table = dict(zip(names, values))
    pat = r"\"[^\"]*\"|'.'|(?<![\w@$.:])(?:%s)(?![\w:])" % '|'.join(map(re.escape, names))
    return re.sub(pat, lambda m: table.get(m.group(), m.group()), code) + text[len(code):]


class Program:
    def __init__(self, org, code, symbols, labels, listing):
        self.org, self.code, self.symbols, self.labels, self.listing = org, code, symbols, labels, listing


class Assembler:
    def __init__(self, include=(), defines=None, files=None):
        self.include = list(include); self.defines = dict(defines or {})
        self.symbols = {}; self.files = {k: v.splitlines() for k, v in (files or {}).items()}

    # ---------------------------------------------------------------- symbols and expressions
    def key(self, name):
        """a name being defined, with its scopes; @names belong to the label above them"""
        return '::'.join(self.scopes + [self.last + name if name[0] == '@' else name])

    def lookup(self, name):
        if re.fullmatch(r'[Rr](\d|1[0-5])', name): return Reg(name[1:])
        if name.startswith('::'): keys = [name[2:]]
        elif name[0] == '@': keys = [self.key(name)]
        else: keys = ['::'.join(self.scopes[:n] + [name]) for n in range(len(self.scopes), -1, -1)]
        for k in keys:
            if k in self.symbols: return self.symbols[k]
        raise Undefined(name)

    def define(self, name, value):
        if name.upper() in FORMS or name.upper() == 'TICK' or re.fullmatch(r'[Rr](\d|1[0-5])', name):
            self.error('%s is a reserved word' % name)
        k = self.key(name)
        if k in self.defined: self.error('%s is already defined' % name)
        self.defined.add(k)
        if self.final and self.symbols.get(k) != value:
            self.error('%s differs between the passes (does an .if or = use something defined later?)' % name)
        self.symbols[k] = value

    def evaluate(self, text):
        tokens = []; pos = 0; text = text.rstrip()
        while pos < len(text):
            m = TOKEN.match(text, pos)
            if not m: self.error('cannot read the expression at "%s"' % text[pos:].strip())
            tokens.append(m.groups()); pos = m.end()
        tokens.append((None,) * 4)
        at = [0]

        def unary():
            num, char, name, op = tokens[at[0]]; at[0] += 1
            if num: return int(num[1:], 16) if num[0] == '$' else int(num[1:], 2) if num[0] == '%' else int(num)
            if char: return ord(char)
            if name:
                v = self.lookup(name)
                if isinstance(v, Reg): self.error('%s is a register, not a number' % name)
                return v
            if op == '*': return self.pc
            if op == '-': return -unary()
            if op == '~': return ~unary()
            if op == '<': return unary() & 255
            if op == '>': return unary() >> 8 & 255
            if op == '(':
                v = binary(0)
                if tokens[at[0]][3] != ')': self.error('missing ) in "%s"' % text)
                at[0] += 1
                return v
            self.error('"%s" is not a complete expression' % text)

        def binary(level):
            if level == len(BINARY): return unary()
            v = binary(level + 1)
            while tokens[at[0]][3] in BINARY[level]:
                op = tokens[at[0]][3]; at[0] += 1
                w = binary(level + 1)
                if op == '/' and w == 0: self.error('division by 0')
                if op in ('<<', '>>') and w < 0: self.error('negative shift')
                v = APPLY[op](v, w)
            return v

        v = binary(0)
        if at[0] != len(tokens) - 1: self.error('cannot read "%s"' % text)
        return v

    def value(self, text, lo, hi, what='value'):
        """an operand; in the first pass one that isn't known yet counts as lo"""
        try: v = self.evaluate(text)
        except Undefined as e:
            if self.final: self.error('%s is not defined' % e)
            return lo
        if not lo <= v <= hi: self.error('%s %d is not in %d to %d' % (what, v, lo, hi))
        return v

    def now(self, text):
        """a value that decides what gets assembled, so it must be known already"""
        try: return self.evaluate(text)
        except Undefined as e: self.error('%s must be defined before this line' % e)

    def register(self, text):
        """the register that an operand names, or None"""
        if not re.fullmatch(r'(::)?%s(::%s)*' % (IDENT, IDENT), text): return None
        try: v = self.lookup(text)
        except Undefined: return None
        return v if isinstance(v, Reg) else None

    # ---------------------------------------------------------------- output
    def error(self, msg):
        raise AsmError('%s:%d: %s' % (self.line.file, self.line.number, msg))

    def emit(self, data):
        end = self.pc + len(data)
        if data and self.pc < CONTEXT_END: self.error("$%04X is in the copper's context area ($0000-$01FF)" % self.pc)
        if end > 0x10000: self.error('past the end of the sample RAM ($FFFF)')
        if self.final and data:
            if any(self.used[self.pc:end]): self.error('$%04X-$%04X overlaps earlier code' % (self.pc, end - 1))
            self.mem[self.pc:end] = data; self.used[self.pc:end] = b'\1' * len(data)
            self.shown += data
        self.pc = end

    def instruction(self, name, ops):
        for kinds, code in FORMS[name]:
            if len(kinds) == len(ops) and all(self.fits(k, o) for k, o in zip(kinds, ops)): break
        else:
            self.error('%s takes %s' % (name, ' or '.join(', '.join(k) or 'no operands' for k, _ in FORMS[name])))
        out = [code]
        for kind, op in zip(kinds, ops):
            if kind == 'Rn': out.append(int(self.register(op))); continue
            if kind in ('TICK', '(R14)+'): continue
            v = self.value(op.lstrip('#'), *RANGES[kind], what=kind.strip('#0123456789'))
            if kind.startswith('count'): v -= 1
            if kind in ('io6', 'count6', 'thread'): out[0] |= v
            elif kind == 'addr': out += [v & 255, v >> 8]
            else: out.append(v & 255)
        self.emit(bytes(out))

    def fits(self, kind, op):
        if op.upper() == 'TICK' or kind == 'TICK': return op.upper() == kind
        m = re.fullmatch(r'\(\s*(\S+?)\s*\)\s*\+', op)
        if m or kind == '(R14)+': return kind == '(R14)+' and m is not None and self.register(m.group(1)) == 14
        if self.register(op) is not None or kind == 'Rn': return kind == 'Rn' and self.register(op) is not None
        return op.startswith('#') == kind.startswith('#')

    # ---------------------------------------------------------------- source
    def read(self, name):
        for d in [None, os.path.dirname(self.line.file)] + self.include:
            p = name if d is None else os.path.join(d, name)
            if p in self.files or d is not None and os.path.isfile(p): break
        else: self.error('cannot find %s' % name)
        if p not in self.files:
            with open(p, encoding='utf-8') as f: self.files[p] = f.read().splitlines()
        return [Line(p, i + 1, t, self.line.depth) for i, t in enumerate(self.files[p])]

    def block(self, lines, i, word):
        """the lines from i to the end of the block that .if, .macro or .repeat opened there:
        (the lines before .else, those after it, the index of the closing line)"""
        parts = [[]]; stack = [BLOCKS[word]]
        for j in range(i + 1, len(lines)):
            w = (strip_comment(lines[j].text).split() or [''])[0].lower()
            if w in BLOCKS: stack.append(BLOCKS[w])
            elif w == stack[-1]:
                stack.pop()
                if not stack: return parts[0], parts[1] if len(parts) > 1 else [], j
            elif w == '.else' and stack == ['.endif']:
                if len(parts) > 1: self.error('a second .else')
                parts.append([]); continue
            parts[-1].append(lines[j])
        self.error('%s without %s' % (word, BLOCKS[word]))

    def expand(self, body, names, values):
        d = self.line.depth + 1
        if d > 50: self.error('macros nested too deep')
        here = self.line
        self.run([Line(l.file, l.number, substitute(l.text, names, values), d) for l in body])
        self.line = here

    def run(self, lines):
        i = 0
        while i < len(lines):
            self.line = lines[i]; start = self.pc; self.shown = bytearray()
            text = strip_comment(self.line.text).strip()
            m = re.match(r'(@\w+|%s)\s*:(?!:)' % IDENT, text)
            if m:
                name = m.group(1)
                self.define(name, self.pc)
                if name[0] != '@': self.labels[self.key(name)] = self.pc
                if name[0] != '@': self.last = name
                text = text[m.end():].strip()
            word, rest = (text.split(None, 1) + ['', ''])[:2]
            low = word.lower()
            m = re.match(r'(%s)\s*=\s*(.+)' % IDENT, text)
            if low in BLOCKS:
                a, b, end = self.block(lines, i, low)
                self.show(start)
                if low == '.if': self.run(a if self.now(rest) else b)
                elif low == '.macro':
                    name, *params = rest.replace(',', ' ').split() or self.error('.macro needs a name')
                    if name.upper() in FORMS or name in self.macros: self.error('%s is already defined' % name)
                    self.macros[name] = (params, a)
                else:
                    ops = split_operands(rest)
                    if len(ops) not in (1, 2): self.error('.repeat takes count[, name]')
                    for n in range(self.now(ops[0])): self.expand(a, ops[1:], [str(n)])
                i = end + 1
                continue
            if low == '.include':
                self.show(start); here = self.line
                self.run(self.read(self.string(rest))); self.line = here
            elif word in self.macros:
                params, body = self.macros[word]; ops = split_operands(rest)
                if len(ops) != len(params): self.error('%s takes %d operands' % (word, len(params)))
                self.show(start); self.expand(body, params, ops)
            else:
                if m:
                    r = self.register(m.group(2))
                    self.define(m.group(1), r if r is not None else self.now(m.group(2)))
                elif low.startswith('.'):
                    self.directive(low, rest)
                    if low == '.org': start = self.pc
                elif word.upper() in FORMS: self.instruction(word.upper(), split_operands(rest))
                elif word: self.error('unknown instruction %s' % word)
                self.show(start)
            i += 1

    def string(self, s):
        if len(s) < 2 or s[0] != '"' or s[-1] != '"': self.error('a "string" is needed')
        return s[1:-1]

    def directive(self, word, rest):
        ops = split_operands(rest)
        if word == '.org' and len(ops) == 1:
            self.pc = self.now(ops[0])
            if not 0 <= self.pc <= 0xFFFF: self.error('address out of range')
        elif word == '.align' and len(ops) == 1:
            n = self.now(ops[0])
            if n < 1: self.error('.align needs a number from 1')
            self.emit(bytes(-self.pc % n))
        elif word == '.res' and len(ops) in (1, 2):
            n = self.now(ops[0])
            if n < 0: self.error('.res needs a number from 0')
            self.emit(bytes([self.value(ops[1], -128, 255) & 255 if len(ops) > 1 else 0]) * n)
        elif word == '.byte' and ops:
            for o in ops:
                self.emit(self.string(o).encode('latin-1') if o.startswith('"') else bytes([self.value(o, -128, 255) & 255]))
        elif word == '.word' and ops:
            for o in ops: v = self.value(o, -32768, 65535) & 0xFFFF; self.emit(bytes([v & 255, v >> 8]))
        elif word == '.scope' and re.fullmatch(IDENT, rest):
            self.scopes.append(rest); self.last = ''
        elif word == '.endscope' and not ops:
            if not self.scopes: self.error('.endscope without .scope')
            self.scopes.pop(); self.last = ''
        elif word == '.assert' and len(ops) == 2:
            if self.final and not self.value(ops[0], -1 << 32, 1 << 32): self.error(self.string(ops[1]))
        else: self.error('cannot read %s %s' % (word, rest))

    def show(self, start):
        if not self.final: return
        d = bytes(self.shown); text = '+' * self.line.depth + self.line.text
        code = strip_comment(self.line.text).strip()
        self.listing.append((('%04X  %-12s ' % (start, d[:4].hex(' ').upper()) if code else ' ' * 19) + ' ' + text).rstrip())
        for k in range(4, len(d), 4): self.listing.append('%04X  %s' % (start + k, d[k:k + 4].hex(' ').upper()))

    # ---------------------------------------------------------------- the two passes
    def assemble(self, file, lines):
        self.mem = bytearray(65536); self.used = bytearray(65536); self.listing = []
        for self.final in (False, True):
            self.pc = CONTEXT_END; self.scopes = []; self.last = ''; self.macros = {}; self.defined = set(); self.labels = {}
            self.line = Line('command line', 0, '')
            for k, v in self.defines.items(): self.define(k, v)
            self.line = Line(file, 0, '')
            self.run([Line(file, i + 1, t) for i, t in enumerate(lines)])
            if self.scopes: self.error('.scope %s has no .endscope' % self.scopes[-1])
        org = self.used.find(1); end = self.used.rfind(1) + 1
        if org < 0: org = end = self.pc
        return Program(org, bytes(self.mem[org:end]), dict(self.symbols), self.labels, self.listing)


def assemble(file='text', text=None, include=(), defines=None, files=None):
    """assemble a file, or text -> Program. defines: {name: value}; files: {name: text} for .include"""
    if text is None:
        with open(file, encoding='utf-8') as f: text = f.read()
    return Assembler(include, defines, files).assemble(file, text.splitlines())


def main():
    ap = argparse.ArgumentParser(description='Assembler for the PokeyMAX copper (see copasm.md)')
    ap.add_argument('source')
    ap.add_argument('-o', metavar='BIN', help='the assembled bytes, from the lowest address used to the highest')
    ap.add_argument('-l', metavar='LST', help='a listing: address, bytes, source')
    ap.add_argument('-s', metavar='INC', help='the labels, as a file ca65 can include (a::b becomes a__b)')
    ap.add_argument('-I', metavar='DIR', action='append', default=[], help='where else to look for .include files')
    ap.add_argument('-D', metavar='NAME=VALUE', action='append', default=[], help='define a constant')
    a = ap.parse_args()
    try:
        defines = {}
        for d in a.D:
            m = re.fullmatch(r'(%s)=(\$[0-9A-Fa-f]+|\d+)' % IDENT, d)
            if not m: ap.error('-D %s: use NAME=number' % d)
            defines[m.group(1)] = int(m.group(2)[1:], 16) if m.group(2)[0] == '$' else int(m.group(2))
        p = assemble(a.source, include=a.I, defines=defines)
    except (AsmError, OSError) as e:
        sys.exit('copasm: %s' % e)
    if a.o:
        with open(a.o, 'wb') as f: f.write(p.code)
    if a.l:
        with open(a.l, 'w', encoding='utf-8') as f: f.write('\n'.join(p.listing) + '\n')
    if a.s:
        with open(a.s, 'w') as f:
            for k, v in p.labels.items(): f.write('%s = $%04X\n' % (k.replace('::', '__'), v))
    print('%s: %d bytes at $%04X-$%04X' % (a.source, len(p.code), p.org, p.org + max(len(p.code), 1) - 1))


if __name__ == '__main__':
    main()
