"""Build the function map of SLUS_201.74 from splat's per-function asm and the ELF itself.

usage: python tools/function_map.py            (after `python -m splat split config/splat.yaml`)
writes build/function_map.csv and prints a summary.

Per function: address, size, the $ra save style (sq ra = CodeWarrior game code, sd ra = Sony's
ee-gcc SDK code, leaf = no $ra save), the EE syscall it wraps, calls in/out, strings it references.
"""
import csv, os, re, struct, sys
from collections import Counter, defaultdict

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ELF = os.path.join(ROOT, 'disc', 'SLUS_201.74')
ASM = os.path.join(ROOT, 'asm', 'nonmatchings')
OUT = os.path.join(ROOT, 'build', 'function_map.csv')
BASE, FOFF, FSIZE = 0x100000, 0x100, 0xEEF80
TEXT_END = 0x1D7BB4
GP = 0x1F16F0

# EE kernel syscall numbers (ps2sdk kernel.h / ps2tek); negative numbers are the interrupt-context
# variants and are named with an i prefix by the SDK.
SYSCALLS = {
    0x01: 'ResetEE', 0x02: 'SetGsCrt', 0x04: 'Exit', 0x06: 'LoadExecPS2', 0x07: 'ExecPS2',
    0x10: 'AddIntcHandler', 0x11: 'RemoveIntcHandler', 0x12: 'AddDmacHandler',
    0x13: 'RemoveDmacHandler', 0x14: '_EnableIntc', 0x15: '_DisableIntc', 0x16: '_EnableDmac',
    0x17: '_DisableDmac', 0x18: 'SetAlarm', 0x19: 'ReleaseAlarm', 0x1A: '_iEnableIntc',
    0x1B: '_iDisableIntc', 0x1C: '_iEnableDmac', 0x1D: '_iDisableDmac', 0x1E: 'iSetAlarm',
    0x1F: 'iReleaseAlarm', 0x20: 'CreateThread', 0x21: 'DeleteThread', 0x22: 'StartThread',
    0x23: 'ExitThread', 0x24: 'ExitDeleteThread', 0x25: 'TerminateThread',
    0x26: 'iTerminateThread', 0x27: 'DisableDispatchThread', 0x28: 'EnableDispatchThread',
    0x29: 'ChangeThreadPriority', 0x2A: 'iChangeThreadPriority', 0x2B: 'RotateThreadReadyQueue',
    0x2C: 'iRotateThreadReadyQueue', 0x2D: 'ReleaseWaitThread', 0x2E: 'iReleaseWaitThread',
    0x2F: 'GetThreadId', 0x30: 'ReferThreadStatus', 0x31: 'iReferThreadStatus',
    0x32: 'SleepThread', 0x33: 'WakeupThread', 0x34: 'iWakeupThread', 0x35: 'CancelWakeupThread',
    0x36: 'iCancelWakeupThread', 0x37: 'SuspendThread', 0x38: 'iSuspendThread',
    0x39: 'ResumeThread', 0x3A: 'iResumeThread', 0x3C: 'SetupThread', 0x3D: 'SetupHeap',
    0x3E: 'EndOfHeap', 0x40: 'CreateSema', 0x41: 'DeleteSema', 0x42: 'SignalSema',
    0x43: 'iSignalSema', 0x44: 'WaitSema', 0x45: 'PollSema', 0x46: 'iPollSema',
    0x47: 'ReferSemaStatus', 0x48: 'iReferSemaStatus', 0x64: 'FlushCache', 0x70: 'GsGetIMR',
    0x71: 'GsPutIMR', 0x73: 'SetVSyncFlag', 0x74: 'SetSyscall', 0x76: 'SifDmaStat',
    0x77: 'SifSetDma', 0x78: 'SifSetDChain', 0x79: 'SifSetReg', 0x7A: 'SifGetReg',
    0x7B: 'ExecOSD', 0x7C: 'Deci2Call', 0x7D: 'PSMode', 0x7E: 'MachineType',
    0x7F: 'GetMemorySize',
}


def load_functions():
    funcs = []
    # glabel, or only `nonmatching NAME` when splat left every word raw (func_00103C48)
    rx = re.compile(r'^(?:glabel|nonmatching) (\w+)', re.M)
    for dirpath, _, files in os.walk(ASM):
        for fn in files:
            if not fn.endswith('.s'):
                continue
            with open(os.path.join(dirpath, fn)) as f:
                text = f.read()
            m = rx.search(text)
            addrs = re.findall(r'/\* [0-9A-F]+ ([0-9A-F]{8}) [0-9A-F]{8} \*/', text)
            if not m or not addrs:
                continue
            start, last = int(addrs[0], 16), int(addrs[-1], 16)
            funcs.append([m.group(1), start, last + 4 - start])
    funcs.sort(key=lambda f: f[1])
    return funcs


def main():
    d = open(ELF, 'rb').read()
    img = d[FOFF:FOFF + FSIZE]
    W = struct.unpack_from(f'<{FSIZE // 4}I', img)
    word = lambda a: W[(a - BASE) // 4]

    def cstr(a):
        if not (BASE <= a < BASE + FSIZE):
            return None
        o = a - BASE
        e = img.find(b'\0', o, o + 200)
        s = img[o:e] if e > o else b''
        if len(s) >= 4 and all(32 <= c < 127 or c in (9, 10) for c in s):
            return s.decode('ascii')
        return None

    funcs = load_functions()
    calls_out = defaultdict(set)
    calls_in = Counter()
    rows = []
    for name, start, size in funcs:
        n = size // 4
        ws = [word(start + 4 * i) for i in range(n)]
        style = 'leaf'
        for w in ws[:12]:
            if (w >> 21) & 0x1f == 29 and (w >> 16) & 0x1f == 31:
                style = {0x2B: 'sw', 0x3F: 'sd', 0x1F: 'sq'}.get(w >> 26, style)
                break
        sysc = ''
        for i, w in enumerate(ws):
            if w == 0x0000000C and i > 0:
                prev = ws[i - 1]
                if prev >> 16 == 0x2403:  # addiu $v1, $zero, imm
                    num = struct.unpack('<h', struct.pack('<H', prev & 0xffff))[0]
                    base = SYSCALLS.get(abs(num), f'syscall_{abs(num):02X}')
                    sysc = base if num >= 0 else 'i' + base.lstrip('_i') if base[0] != 'i' else base
                    if num < 0:
                        sysc = f'{base}(-{abs(num):#x})'
        # strings: lui rX,hi ; addiu rY,rX,lo  (tracked per register), and gp-relative
        hi = {}
        strs = []
        for w in ws:
            op, rs, rt, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w & 0xffff
            simm = imm - 0x10000 if imm & 0x8000 else imm
            if op == 0x0F:
                hi[rt] = imm << 16
            elif op == 0x09 and rs in hi:
                s = cstr((hi[rs] + simm) & 0xffffffff)
                if s and s not in strs:
                    strs.append(s)
            elif op == 0x03:
                t = (w & 0x3ffffff) << 2
                calls_out[start].add(t)
                calls_in[t] += 1
        rows.append(dict(addr=f'{start:08X}', name=name, size=size, ra=style, syscall=sysc,
                         strings=' | '.join(s.replace('\n', '\\n')[:60] for s in strs[:4])))
    for r in rows:
        a = int(r['addr'], 16)
        r['calls_in'] = calls_in[a]
        r['calls_out'] = len(calls_out[a])

    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, 'w', newline='') as f:
        w = csv.DictWriter(f, fieldnames=['addr', 'name', 'size', 'ra', 'syscall', 'calls_in',
                                          'calls_out', 'strings'])
        w.writeheader()
        w.writerows(rows)

    # summary
    print(f'{len(rows)} functions, {sum(r["size"] for r in rows)} bytes of code')
    print('ra save style:', dict(Counter(r['ra'] for r in rows)))
    print('syscall wrappers:', sum(1 for r in rows if r['syscall']))
    # address bands of sd-ra (gcc) vs sq-ra (MW)
    print('style bands (runs of 20+ functions with one non-leaf style):')
    band, cur, cnt, first = [], None, 0, None
    for r in rows:
        if r['ra'] == 'leaf':
            continue
        if r['ra'] != cur:
            if cur and cnt >= 20:
                band.append((first, last, cur, cnt))
            cur, cnt, first = r['ra'], 0, r['addr']
        cnt += 1
        last = r['addr']
    if cnt >= 20:
        band.append((first, last, cur, cnt))
    for b in band:
        print('   ', b)


if __name__ == '__main__':
    main()
