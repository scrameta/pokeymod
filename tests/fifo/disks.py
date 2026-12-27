"""disks.py - disk images for simatari.py: SpartaDOS, DOS 2 and MyDOS, with the file's sectors scattered"""
import random


class Disk:
    def __init__(self, dd, sectors):
        self.dd, self.n = dd, sectors; self.ss = 256 if dd else 128
        self.s = {i: bytearray(self.size(i)) for i in range(1, sectors + 1)}

    def size(self, i): return 128 if i <= 3 else self.ss


def sparta(data, dd=True, path=('MUSIC', 'AGEND.MOD'), scatter=True):
    """a SpartaDOS 2.1 disk with the file in a subdirectory, behind some other entries"""
    d = Disk(dd, len(data) // (256 if dd else 128) * 11 // 10 + 60); ss = d.ss
    free = list(range(10, d.n + 1))
    if scatter: random.shuffle(free)
    b = d.s[1]; b[7] = 0x80; b[11:13] = d.n.to_bytes(2, 'little'); b[31] = 0 if dd else 128; b[32] = 0x21

    def store(content):
        nums = []
        for i in range(0, len(content), ss):
            k = free.pop(); d.s[k][:len(content[i:i + ss])] = content[i:i + ss]; nums.append(k)
        per = (ss - 4) // 2; maps = [free.pop() for _ in range(max(1, -(-len(nums) // per)))]
        for i, m in enumerate(maps):
            w = [maps[i + 1] if i + 1 < len(maps) else 0, maps[i - 1] if i else 0] + nums[i * per:(i + 1) * per]
            for j, v in enumerate(w): d.s[m][2 * j:2 * j + 2] = v.to_bytes(2, 'little')
        return maps[0]

    def entry(status, m, size, name):
        n, _, x = name.partition('.')
        return bytes([status]) + m.to_bytes(2, 'little') + size.to_bytes(3, 'little') + n.ljust(8).encode() + x.ljust(3).encode() + bytes(6)

    m, size, status = store(data), len(data), 0x08
    for level, name in enumerate(reversed(path)):
        e = [entry(0x08, 9, 1, 'FILE%d.TXT' % i) for i in range(13)]
        e += [entry(0x10, 9, 1, name), entry(0x28 if status == 8 else 8, 9, 1, name)]   # deleted; the other kind
        e += [entry(status, m, size, name)]
        c = b''.join(e); size = len(c) + 23
        child, m = (m if level else None), store(entry(0x28, 0, size, 'MAIN') + c); status = 0x28
        if child:                                   # the directory below points back to this one
            first = int.from_bytes(d.s[child][4:6], 'little'); d.s[first][1:3] = m.to_bytes(2, 'little')
    b[9:11] = m.to_bytes(2, 'little'); d.note = None
    return d


class Folder:
    """a PC folder as AspeQt's folderimage.cpp shows it: one place in each file, whatever the sector number.
    The last sector again gives the same data. read() is the DOS, which keeps only the sector it is in."""
    def __init__(self, data):
        self.files = [b'OTHER' * 100, data]; self.s = self; self.dd = False; self.ss = 128; self.note = None
        self.rewind(); self.cur = 0

    def rewind(self): self.pos = [0, 0]; self.prev = [0, 0]; self.last = [0, 0]
    def __contains__(self, n): return 1 <= n <= 720

    def __getitem__(self, n):
        if n == 360: return bytes([2, 707 & 255, 707 >> 8] + [0] * 7 + [0x7F] + [0xFF] * 89 + [0] * 28)
        if n == 361:
            self.rewind()
            return b''.join(b'\x42\1\0' + (369 + i).to_bytes(2, 'little') + b for i, b in enumerate((b'OTHER   TXT', b'X       MOD'))) + bytes(96)
        if n < 369: return bytes(128)
        if n <= 432: self.cur = n - 369
        f = self.cur
        if f > 1: return bytes(128)
        if n == self.last[f]: self.pos[f] = self.prev[f]
        d = self.files[f][self.pos[f]:self.pos[f] + 125]; k = 433 if n <= 432 or n == 719 else n + 1
        self.prev[f] = self.pos[f]; self.pos[f] += len(d); self.last[f] = n
        if self.pos[f] >= len(self.files[f]): k = 0
        return d.ljust(125, b'\0') + bytes([f * 4 | k >> 8, k & 255, len(d)])

    def open(self): self[361]; self.next = 370; self.buf = b''

    def read(self, n):
        out = b''
        while len(out) < n:
            if not self.buf:
                if not self.next: break
                d = self[self.next]; self.next = (d[125] & 3) << 8 | d[126]; self.buf = d[:d[127]]
            k = n - len(out); out += self.buf[:k]; self.buf = self.buf[k:]
        return out


def dos2(data, dd=False, mydos=False, path=('X.MOD',), sdx=False):
    """a DOS 2 or MyDOS disk; note(pos) is what NOTE gives (SpartaDOS X gives the position, so None there)"""
    d = Disk(dd, 2000 if mydos else 720); pay = d.ss - 3
    free = [i for i in range(4, d.n + 1) if not 360 <= i <= 368]
    if mydos: free = free[900:] ; random.shuffle(free)
    d.s[360][0] = 5 if mydos else 2
    nums = [free.pop(0) for _ in range(0, len(data), pay)]
    for i, k in enumerate(nums):
        c = data[i * pay:(i + 1) * pay]; nx = nums[i + 1] if i + 1 < len(nums) else 0
        d.s[k][:len(c)] = c
        d.s[k][pay:] = bytes([nx >> 8 if mydos else 5 << 2 | nx >> 8, nx & 255, len(c)])
    def entry(flag, start, name):
        n, _, x = name.partition('.')
        return bytes([flag, 1, 0]) + start.to_bytes(2, 'little') + n.ljust(8).encode() + x.ljust(3).encode()
    here = 361
    for i, name in enumerate(path):
        last = i + 1 == len(path); start = nums[0] if last else 800 + 8 * i
        e = [entry(0x42, 9, 'OTHER%d.TXT' % k) for k in range(9)] + [entry(0x80, 9, name), entry(0x10 if last else 0x42, 9, name)]
        e += [entry((0x46 if mydos else 0x42) if last else 0x10, start, name)]
        for k, x in enumerate(e): d.s[here + k // 8][k % 8 * 16:k % 8 * 16 + 16] = x
        here = start
    if sdx: d.note = None; return d
    d.note = lambda pos: (nums[pos // pay] & 255, nums[pos // pay] >> 8, pos % pay)
    return d
