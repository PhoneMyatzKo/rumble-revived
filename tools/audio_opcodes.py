"""Map AUDIO.IRX's command opcodes (finding 003): for each opcode of the dispatch at 0x8568, its
handler, the parameter bytes it reads from the command stream ($s0 = stream + 1) and the calls it
makes (imports by name, internal functions by address).

usage: python tools/audio_opcodes.py disc/AUDIO.IRX
"""
import struct, sys
import rabbitizer as R

sys.path.insert(0, __import__('os').path.dirname(__file__))
from irx_survey_lib import load_irx  # noqa: E402

irx = load_irx(sys.argv[1])
W, stubs = irx['W'], irx['stubs']
TABLE, COUNT = 0xEFE0, 0x21
DISPATCH_END = 0x8578 + 4 * 0xB6 + 4  # the default target of the bounds check

dis = lambda a: R.Instruction(W[a // 4], vram=a, category=R.InstrCategory.R3000GTE)
handlers = [struct.unpack_from('<I', irx['img'], TABLE + 4 * i)[0] for i in range(COUNT)]
targets = sorted(set(handlers))
for op, h in enumerate(handlers, 1):
    # a handler runs until the next handler's start or a jump to the loop tail
    nxt = min([t for t in targets if t > h] + [h + 0x200])
    reads, calls = set(), []
    a = h
    while a < nxt:
        ins = dis(a)
        txt = ins.disassemble()
        p = txt.replace(',', ' ').replace('(', ' ').replace(')', ' ').split()
        if p and p[0] in ('lb', 'lbu', 'lh', 'lhu', 'lw', 'lwl', 'lwr') and p[-1] == '$s0':
            size = {'lb': 1, 'lbu': 1, 'lh': 2, 'lhu': 2, 'lw': 4, 'lwl': 4, 'lwr': 4}[p[0]]
            off = int(p[2], 16) if p[2].startswith(('0x', '-0x')) else int(p[2])
            reads.add((off + 1, size))  # $s0 = command + 1
        if ins.isJal() if hasattr(ins, 'isJal') else p[0] == 'jal':
            t = (W[a // 4] & 0x3ffffff) << 2
            calls.append(stubs[t][2] if t in stubs else f'{t:05x}')
        a += 4
    span = max((o + s for o, s in reads), default=1)
    print(f'op {op:02X} -> {h:05x}  params bytes 1..{span - 1:<3} reads {sorted(reads)}  calls {calls}')
