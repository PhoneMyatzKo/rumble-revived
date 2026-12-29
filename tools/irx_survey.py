"""Survey an IOP module (.irx): sections, the module info, imported libraries and their call
sites, and the constants passed to sifcmd's RPC registration.

usage: python tools/irx_survey.py disc/AUDIO.IRX
"""
import struct, sys
from collections import defaultdict
import rabbitizer as R

# sifcmd and libsd export numbers (ps2sdk iop/system/sifcmd/include/sifcmd.h, iop/sound/libsd).
SIFCMD = {4: 'sceSifInitCmd', 5: 'sceSifExitCmd', 6: 'sceSifGetSreg', 7: 'sceSifSetSreg',
          8: 'sceSifSetCmdBuffer', 9: 'sceSifSetSysCmdBuffer', 10: 'sceSifAddCmdHandler',
          11: 'sceSifRemoveCmdHandler', 12: 'sceSifSendCmd', 13: 'isceSifSendCmd',
          14: 'sceSifInitRpc', 15: 'sceSifBindRpc', 16: 'sceSifCallRpc', 17: 'sceSifRegisterRpc',
          18: 'sceSifCheckStatRpc', 19: 'sceSifSetRpcQueue', 20: 'sceSifGetNextRequest',
          21: 'sceSifExecRequest', 22: 'sceSifRpcLoop', 23: 'sceSifGetOtherData',
          24: 'sceSifRemoveRpc', 25: 'sceSifRemoveRpcQueue'}
LIBSD = {2: 'sceSdQuit', 4: 'sceSdInit', 5: 'sceSdSetParam', 6: 'sceSdGetParam',
         7: 'sceSdSetSwitch', 8: 'sceSdGetSwitch', 9: 'sceSdSetAddr', 10: 'sceSdGetAddr',
         11: 'sceSdSetCoreAttr', 12: 'sceSdGetCoreAttr', 13: 'sceSdNote2Pitch',
         14: 'sceSdPitch2Note', 15: 'sceSdProcBatch', 16: 'sceSdProcBatchEx',
         17: 'sceSdVoiceTrans', 18: 'sceSdBlockTrans', 19: 'sceSdVoiceTransStatus',
         20: 'sceSdBlockTransStatus', 21: 'sceSdSetTransCallback', 22: 'sceSdSetIRQCallback',
         23: 'sceSdSetEffectAttr', 24: 'sceSdGetEffectAttr', 25: 'sceSdClearEffectWorkArea',
         26: 'sceSdSetTransIntrHandler', 27: 'sceSdSetSpu2IntrHandler'}
THBASE = {4: 'CreateThread', 5: 'DeleteThread', 6: 'StartThread', 7: 'StartThreadArgs',
          8: 'ExitThread', 9: 'ExitDeleteThread', 10: 'TerminateThread', 14: 'ChangeThreadPriority',
          20: 'GetThreadId', 24: 'SleepThread', 25: 'WakeupThread', 26: 'iWakeupThread',
          33: 'DelayThread'}
KNOWN = {'sifcmd': SIFCMD, 'libsd': LIBSD, 'thbase': THBASE}

d = open(sys.argv[1], 'rb').read()
assert d[:4] == b'\x7fELF'
e_type, = struct.unpack_from('<H', d, 16)
e_shoff, = struct.unpack_from('<I', d, 32)
e_shentsize, e_shnum, e_shstrndx = struct.unpack_from('<HHH', d, 46)
secs = [struct.unpack_from('<10I', d, e_shoff + i * e_shentsize) for i in range(e_shnum)]
so = secs[e_shstrndx][4]
nm = lambda o: d[so + o:d.index(b'\0', so + o)].decode()
print(f'type {e_type:#x}')
text = None
for s in secs:
    print(f'  {nm(s[0]):12} type {s[1]:#x} addr {s[3]:#x} off {s[4]:#x} size {s[5]:#x}')
    if nm(s[0]) == '.text':
        text = s
    if nm(s[0]) == '.iopmod':
        mi = d[s[4]:s[4] + s[5]]
        mod_id, entry, gp, tsz, dsz, bsz, ver = struct.unpack_from('<IIIIIIH', mi)
        print(f'    iopmod: entry {entry:#x} gp {gp:#x} text {tsz:#x} data {dsz:#x} bss {bsz:#x} '
              f'version {ver >> 8}.{ver & 0xff} name {mi[26:].split(bytes(1))[0]}')

# the loadable image: program header 1 (the .iopmod one is first)
e_phoff, = struct.unpack_from('<I', d, 28)
_, e_phnum = struct.unpack_from('<HH', d, 42)
img = None
for i in range(e_phnum):
    t, off, va, pa, fs, ms = struct.unpack_from('<6I', d, e_phoff + i * 32)
    if t == 1:
        img = bytearray(d[off:off + fs]) + bytearray(ms - fs)
W = struct.unpack_from(f'<{len(img) // 4}I', img)

# import stubs: 0x41E00000, 0, version, name[8], then (jr ra; addiu zero,zero,N) pairs
stubs = {}
i = 0
while i < len(W) - 5:
    if W[i] == 0x41E00000 and W[i + 1] == 0:
        lib = bytes(img[4 * i + 12:4 * i + 20]).split(b'\0')[0].decode()
        j = i + 5
        while j + 1 < len(W) and W[j] == 0x03E00008 and (W[j + 1] >> 16) == 0x2400:
            n = W[j + 1] & 0xffff
            stubs[4 * j] = (lib, n, KNOWN.get(lib, {}).get(n, f'{lib}_{n}'))
            j += 2
        i = j
    else:
        i += 1
libs = defaultdict(list)
for a, (lib, n, name) in sorted(stubs.items()):
    libs[lib].append(name)
print('imports:')
for lib, names in libs.items():
    print(f'  {lib}: {", ".join(names)}')

# call sites of every import, with $a0/$a1 constants just before the call
textsz = text[5]
uses = defaultdict(list)
for k in range(textsz // 4):
    w = W[k]
    if w >> 26 == 3:
        t = (w & 0x3ffffff) << 2
        if t in stubs:
            regs = {}
            for b in range(max(0, k - 12), k + 2):
                ins = R.Instruction(W[b], vram=4 * b, category=R.InstrCategory.R3000GTE)
                txt = ins.disassemble()
                parts = txt.replace(',', ' ').split()
                if parts and parts[0] in ('addiu', 'ori', 'lui', 'li') and len(parts) >= 3 and parts[1] in ('$a0', '$a1', '$a2', '$a3'):
                    regs[parts[1]] = ' '.join(parts[2:])
            uses[stubs[t][2]].append((4 * k, regs))
for name in ('sceSifRegisterRpc', 'sceSifSetRpcQueue', 'sceSifRpcLoop', 'CreateThread',
             'sceSdInit', 'sceSdVoiceTrans', 'sceSdBlockTrans', 'sceSdSetEffectAttr'):
    for a, regs in uses.get(name, []):
        print(f'  {name} at {a:#x}: {regs}')
print('call counts per import:')
print('  ' + ', '.join(f'{k} {len(v)}' for k, v in sorted(uses.items(), key=lambda x: -len(x[1]))))
