"""Download the CodeWarrior for PS2 builds nearest to the game's (finding 001) from decomp.me's
compiler collection into tools/compilers/ (git-ignored), checking each archive's SHA-256.

usage: python tools/fetch_compilers.py

The compilers need a FLEXlm licence to run (finding 004); this tool only downloads them.
"""
import hashlib, os, tarfile, urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEST = os.path.join(ROOT, 'tools', 'compilers')
URL = 'https://github.com/decompme/compilers/releases/download/compilers/{}.tar.gz'
WANT = {
    'mwcps2-2.4-001213': '0ebe09436b4163c3a109b0431517281501d2de1bd5a0b049d33057710a943e3e',
    'mwcps2-2.3.3-000906': 'c2a4e463f8f7b324350d6bfb26d6daed83f4d5cb46df8b20dcfec8617b22ad5d',
}

for name, sha in WANT.items():
    out = os.path.join(DEST, name)
    if os.path.exists(os.path.join(out, 'mwccps2.exe')):
        print(name, 'present')
        continue
    os.makedirs(os.path.join(DEST, 'dl'), exist_ok=True)
    arc = os.path.join(DEST, 'dl', name + '.tar.gz')
    urllib.request.urlretrieve(URL.format(name), arc)
    got = hashlib.sha256(open(arc, 'rb').read()).hexdigest()
    if got != sha:
        raise SystemExit(f'{name}: SHA-256 {got}, expected {sha}')
    os.makedirs(out, exist_ok=True)
    with tarfile.open(arc) as t:
        t.extractall(out, filter='data')
    print(name, 'ok')
