"""Extract the files this project needs from your own Rumble Racing (USA) disc image.

usage: python tools/extract_disc.py "<path to Rumble Racing (USA).bin>"   (or an .iso)

Reads the ISO 9660 file system directly from a MODE2/2352 .bin (as a .cue names it) or a
2048-byte-sector .iso, read-only. Writes disc/filelist.txt, disc/SYSTEM.CNF, disc/SLUS_201.74
and the IOP modules (disc/*.IRX, disc/IOPRP213.IMG), and checks the executable's SHA-1.
disc/ is git-ignored: nothing extracted here is ever committed.
"""
import hashlib, os, struct, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'disc')
ELF_SHA1 = '877be26612f103fb7b9a42ec9329753c3f23921b'  # SLUS_201.74, USA 1.00
WANT = {'SYSTEM.CNF', 'SLUS_201.74', 'IOPRP213.IMG'}


class Image:
    def __init__(self, path):
        self.f = open(path, 'rb')
        size = os.path.getsize(path)
        for raw, off in ((2352, 24), (2352, 16), (2048, 0)):
            self.raw, self.off = raw, off
            if size % raw == 0 and self.sector(16)[1:6] == b'CD001':
                return
        raise SystemExit(f'{path}: no ISO 9660 volume found (MODE2/2352, MODE1/2352 or 2048)')

    def sector(self, lba):
        self.f.seek(lba * self.raw + self.off)
        return self.f.read(2048)

    def extent(self, lba, size):
        return b''.join(self.sector(lba + i) for i in range((size + 2047) // 2048))[:size]


def walk(img, lba, size, path, acc):
    data = img.extent(lba, size)
    i = 0
    while i < len(data):
        ln = data[i]
        if ln == 0:
            i = (i // 2048 + 1) * 2048
            continue
        rec = data[i:i + ln]
        i += ln
        elba, esize = struct.unpack_from('<I', rec, 2)[0], struct.unpack_from('<I', rec, 10)[0]
        name = rec[33:33 + rec[32]]
        if name in (b'\0', b'\1'):
            continue
        full = path + '/' + name.decode('ascii', 'replace').split(';')[0]
        if rec[25] & 2:
            walk(img, elba, esize, full, acc)
        else:
            acc.append((full, elba, esize))


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    img = Image(sys.argv[1])
    root = img.sector(16)[156:156 + 34]
    acc = []
    walk(img, struct.unpack_from('<I', root, 2)[0], struct.unpack_from('<I', root, 10)[0], '', acc)
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, 'filelist.txt'), 'w') as fl:
        for p, l, s in acc:
            fl.write(f'{s:>11} {l:>8} {p}\n')
    for p, l, s in acc:
        name = p.rsplit('/', 1)[-1]
        if name in WANT or name.endswith('.IRX'):
            with open(os.path.join(OUT, name), 'wb') as o:
                o.write(img.extent(l, s))
            print(f'{name:14} {s:>8} bytes')
    sha1 = hashlib.sha1(open(os.path.join(OUT, 'SLUS_201.74'), 'rb').read()).hexdigest()
    if sha1 != ELF_SHA1:
        raise SystemExit(f'SLUS_201.74 SHA-1 {sha1} is not the USA 1.00 executable ({ELF_SHA1})')
    print(f'{len(acc)} files on the disc; SLUS_201.74 SHA-1 OK')


main()
