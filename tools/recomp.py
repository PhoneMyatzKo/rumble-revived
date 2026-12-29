"""Recompile every function of SLUS_201.74 to C (finding 006).

usage: python tools/recomp.py            (after splat and tools/function_map.py)
writes build/recomp/rr_funcs.h, build/recomp/part_NNN.c and build/recomp/rr_table.c, and
prints a report: functions, instructions, any word it could not translate.

Each function becomes `void F_<name>(void)` running on the register file of runtime/rr.h.
- Delay slots: a branch's condition is taken before its delay slot runs; a branch-likely runs
  its delay slot only when taken. An instruction in a delay slot that is also a branch target is
  emitted a second time behind its label (`if (0) { L: ...; }`).
- Calls: `jal` to a function start calls it ($ra is set too, for code that reads it); `jalr`,
  and `jal` or `j` to an address that is no function start, go through rr_call (rr_table.c).
- `jr $ra` returns. `jr` on another register is a jump table: a switch over the function's
  labels and the data words that point into it; anything else leaves through rr_call.
- A jump or branch out of the function to a function start is a tail call.

The approach (whole-program translation onto an emulated register file) is the one of
Downhill Revived's port/tools/recomp.py (GPL-3.0-or-later), its finding 018; this tool is a new
implementation for a program with no decompiled C, decoding with rabbitizer.
"""
import csv, os, re, struct, sys
from collections import Counter

import rabbitizer as R

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ELF = os.path.join(ROOT, 'disc', 'SLUS_201.74')
MAP = os.path.join(ROOT, 'build', 'function_map.csv')
OUT = os.path.join(ROOT, 'build', 'recomp')
BASE, FOFF, FSIZE = 0x100000, 0x100, 0xEEF80
TEXT_END = 0x1D7BB4
DATA = (0x1DBED0, 0x1EEF80)
PER_FILE = 120

data = open(ELF, 'rb').read()[FOFF:FOFF + FSIZE]
WORDS = struct.unpack_from(f'<{FSIZE // 4}I', data)
word = lambda a: WORDS[(a - BASE) // 4]

funcs = []
for r in csv.DictReader(open(MAP)):
    a = int(r['addr'], 16)
    funcs.append((a, min(int(r['size']), TEXT_END - a), r['name']))
funcs.sort()
START = {a: n for a, s, n in funcs}


def cname(name):
    return 'F_' + re.sub(r'\W', '_', name)


# words in the data that point into the code: jump table entries and code pointers
data_ptrs = set()
for a in range(DATA[0], DATA[1], 4):
    w = word(a)
    if BASE <= w < TEXT_END and w % 4 == 0:
        data_ptrs.add(w)

stats = Counter()
unhandled = Counter()


class Fail(Exception):
    pass


def s16(x):
    return x - 0x10000 if x & 0x8000 else x


def decode(pc):
    w = word(pc)
    ins = R.Instruction(w, vram=pc, category=R.InstrCategory.R5900)
    name = ins.getOpcodeName()
    # EE words the disassembler leaves raw (finding 006)
    if w >> 26 == 0x11 and (w >> 21) & 31 == 0x10:
        f = w & 63
        if f == 0x04:
            name = 'sqrt.s'
        elif f == 0x24:
            name = 'cvt.w.s'
    if w >> 26 == 0x12 and (w >> 25) & 1 and (w & 0x7ff) == 0x1ff:
        name = 'vclipw'
    return w, name, ins


def fields(w):
    return dict(rs=(w >> 21) & 31, rt=(w >> 16) & 31, rd=(w >> 11) & 31, sa=(w >> 6) & 31,
                imm=w & 0xffff, simm=s16(w & 0xffff), ft=(w >> 16) & 31, fs=(w >> 11) & 31,
                fd=(w >> 6) & 31)


def dest_mask(w):
    # encoding: bit 24 x, 23 y, 22 z, 21 w -> mask bit 0 x .. bit 3 w
    return ((w >> 24) & 1) | ((w >> 23) & 1) << 1 | ((w >> 22) & 1) << 2 | ((w >> 21) & 1) << 3


VU_RE = re.compile(r'^v(add|sub|mul|madd|msub|max|mini)(a?)([xyzwqi]?)$')
VU_OP = dict(add='RR_VADD', sub='RR_VSUB', mul='RR_VMUL', madd='RR_VMADD', msub='RR_VMSUB',
             max='RR_VMAX', mini='RR_VMINI')
LOADS = dict(lb=('rr_lb', 'SX'), lbu=('rr_lbu', 'ZX'), lh=('rr_lh', 'SX'), lhu=('rr_lhu', 'ZX'),
             lw=('rr_lw', 'W'), lwu=('rr_lw', 'ZX'), ld=('rr_ld', 'D'))
STORES = dict(sb=('rr_sb', 'GW'), sh=('rr_sh', 'GW'), sw=('rr_sw', 'GW'), sd=('rr_sd', 'G'))


def stmt(pc):
    """C for one instruction that is not a branch or jump."""
    w, op, ins = decode(pc)
    f = fields(w)
    rs, rt, rd, sa, imm, simm = f['rs'], f['rt'], f['rd'], f['sa'], f['imm'], f['simm']
    fs, ft, fd = f['fs'], f['ft'], f['fd']
    stats[op] += 1

    def set_(reg, expr):
        return f'G({reg}) = {expr};' if reg else ''

    if op in ('nop', 'sync', 'sync.p', 'sync.l', 'pref', 'cache', 'vnop', 'vwaitq', 'ssnop'):
        return ''
    if op in ('addu', 'add'):
        return set_(rd, f'SX32(GW({rs}) + GW({rt}))')
    if op in ('subu', 'sub'):
        return set_(rd, f'SX32(GW({rs}) - GW({rt}))')
    if op in ('negu', 'neg'):
        return set_(rd, f'SX32(0u - GW({rt}))')
    if op in ('addiu', 'addi'):
        return set_(rt, f'SX32(GW({rs}) + {simm})')
    if op == 'daddu':
        return set_(rd, f'G({rs}) + G({rt})')
    if op == 'daddiu':
        return set_(rt, f'G({rs}) + (uint64_t)(int64_t){simm}')
    if op == 'dsubu':
        return set_(rd, f'G({rs}) - G({rt})')
    if op in ('and', 'or', 'xor'):
        c = {'and': '&', 'or': '|', 'xor': '^'}[op]
        return set_(rd, f'G({rs}) {c} G({rt})')
    if op in ('nor', 'not'):
        return set_(rd, f'~(G({rs}) | G({rt}))')
    if op in ('andi', 'ori', 'xori'):
        c = {'andi': '&', 'ori': '|', 'xori': '^'}[op]
        return set_(rt, f'G({rs}) {c} 0x{imm:X}u')
    if op == 'lui':
        return set_(rt, f'SX32(0x{imm << 16:X}u)')
    if op == 'sll':
        return set_(rd, f'SX32(GW({rt}) << {sa})')
    if op == 'srl':
        return set_(rd, f'SX32(GW({rt}) >> {sa})')
    if op == 'sra':
        return set_(rd, f'SX32(GSW({rt}) >> {sa})')
    if op in ('sllv', 'srlv', 'srav'):
        e = {'sllv': f'GW({rt}) << (GW({rs}) & 31)', 'srlv': f'GW({rt}) >> (GW({rs}) & 31)',
             'srav': f'GSW({rt}) >> (GW({rs}) & 31)'}[op]
        return set_(rd, f'SX32({e})')
    if op in ('dsll', 'dsll32', 'dsrl', 'dsrl32', 'dsra', 'dsra32'):
        n = sa + (32 if op.endswith('32') else 0)
        e = {'dsll': f'G({rt}) << {n}', 'dsrl': f'G({rt}) >> {n}',
             'dsra': f'(uint64_t)(GS({rt}) >> {n})'}[op.rstrip('32')]
        return set_(rd, e)
    if op in ('dsllv', 'dsrlv', 'dsrav'):
        e = {'dsllv': f'G({rt}) << (GW({rs}) & 63)', 'dsrlv': f'G({rt}) >> (GW({rs}) & 63)',
             'dsrav': f'(uint64_t)(GS({rt}) >> (GW({rs}) & 63))'}[op]
        return set_(rd, e)
    if op == 'slt':
        return set_(rd, f'GS({rs}) < GS({rt})')
    if op == 'sltu':
        return set_(rd, f'G({rs}) < G({rt})')
    if op == 'slti':
        return set_(rt, f'GS({rs}) < (int64_t){simm}')
    if op == 'sltiu':
        return set_(rt, f'G({rs}) < (uint64_t)(int64_t){simm}')
    if op == 'movz':
        return f'if (G({rt}) == 0) {set_(rd, f"G({rs})")}' if rd else ''
    if op == 'movn':
        return f'if (G({rt}) != 0) {set_(rd, f"G({rs})")}' if rd else ''
    if op in ('mult', 'multu', 'mult1', 'multu1'):
        return f'rr_mult({1 if op.endswith("1") else 0}, {rd}, {rs}, {rt}, {1 if "u" in op else 0});'
    if op in ('div', 'divu', 'div1', 'divu1'):
        return f'rr_div({1 if op.endswith("1") else 0}, {rs}, {rt}, {1 if "u" in op else 0});'
    if op in ('mflo', 'mfhi', 'mflo1', 'mfhi1'):
        src = ('rr.lo' if 'lo' in op else 'rr.hi') + ('.d[1]' if op.endswith('1') else '.d[0]')
        return set_(rd, src)
    if op in ('mtlo', 'mthi'):
        return f'{"rr.lo" if op == "mtlo" else "rr.hi"}.d[0] = G({rs});'
    if op in LOADS:
        fn, kind = LOADS[op]
        if not rt:
            return f'(void){fn}(EA({rs}, {simm}));'
        e = f'{fn}(EA({rs}, {simm}))'
        return {'SX': f'G({rt}) = (uint64_t)(int64_t){e};', 'ZX': f'G({rt}) = (uint64_t){e};',
                'W': f'G({rt}) = SX32({e});', 'D': f'G({rt}) = {e};'}[kind]
    if op in STORES:
        fn, src = STORES[op]
        return f'{fn}(EA({rs}, {simm}), {src}({rt}));'
    if op == 'lq':
        return f'rr_lq(EA({rs}, {simm}), &rr.gpr[{rt}]); rr.gpr[0].d[0] = rr.gpr[0].d[1] = 0;' if rt \
            else f'(void)0;'
    if op == 'sq':
        return f'rr_sq(EA({rs}, {simm}), &rr.gpr[{rt}]);'
    if op in ('lwl', 'lwr', 'ldl', 'ldr', 'swl', 'swr', 'sdl', 'sdr'):
        return f'rr_{op}({rt}, EA({rs}, {simm}));'
    if op == 'lwc1':
        return f'FU({ft}) = rr_lw(EA({rs}, {simm}));'
    if op == 'swc1':
        return f'rr_sw(EA({rs}, {simm}), FU({ft}));'
    if op == 'mtc1':
        return f'FU({fs}) = GW({rt});'
    if op == 'mfc1':
        return set_(rt, f'SX32(FU({fs}))')
    if op == 'mfc0':
        return set_(rt, f'SX32(rr_mfc0({rd}))')
    if op in ('ei', 'di'):
        return f'rr_{op}();'
    if op == 'syscall':
        return 'rr_syscall();'
    if op == 'break':
        return f'rr_break(0x{pc:08X}u, 0x{(w >> 6) & 0xfffff:X}u);'
    # FPU
    if op in ('add.s', 'sub.s', 'mul.s', 'div.s'):
        fn = {'add.s': 'ps2_ee_add', 'sub.s': 'ps2_ee_sub', 'mul.s': 'ps2_float_mul',
              'div.s': 'ps2_ee_div'}[op]
        return f'F({fd}) = {fn}(F({fs}), F({ft}));'
    if op == 'mov.s':
        return f'FU({fd}) = FU({fs});'
    if op == 'neg.s':
        return f'FU({fd}) = FU({fs}) ^ 0x80000000u;'
    if op == 'abs.s':
        return f'FU({fd}) = FU({fs}) & 0x7fffffffu;'
    if op == 'sqrt.s':
        return f'F({fd}) = ps2_ee_sqrt(F({ft}));'
    if op == 'rsqrt.s':
        return f'F({fd}) = ps2_ee_div(F({fs}), ps2_ee_sqrt(F({ft})));'
    if op in ('adda.s', 'suba.s', 'mula.s'):
        fn = {'adda.s': 'ps2_ee_add', 'suba.s': 'ps2_ee_sub', 'mula.s': 'ps2_float_mul'}[op]
        return f'rr.acc = {fn}(F({fs}), F({ft}));'
    if op in ('madd.s', 'msub.s'):
        fn = 'ps2_ee_add' if op == 'madd.s' else 'ps2_ee_sub'
        return f'F({fd}) = {fn}(rr.acc, ps2_float_mul(F({fs}), F({ft})));'
    if op in ('madda.s', 'msuba.s'):
        fn = 'ps2_ee_add' if op == 'madda.s' else 'ps2_ee_sub'
        return f'rr.acc = {fn}(rr.acc, ps2_float_mul(F({fs}), F({ft})));'
    if op in ('max.s', 'min.s'):
        return f'F({fd}) = ps2_float_minmax(F({fs}), F({ft}), {1 if op == "max.s" else 0});'
    if op in ('c.eq.s', 'c.lt.s', 'c.le.s'):
        k = {'c.eq.s': 0, 'c.lt.s': 1, 'c.le.s': 2}[op]
        return f'rr.fcc = rr_fcmp(F({fs}), F({ft}), {k});'
    if op == 'c.f.s':
        return 'rr.fcc = 0;'
    if op == 'cvt.s.w':
        return f'F({fd}) = (float)rr.fpr[{fs}].s;'
    if op == 'cvt.w.s':
        return f'rr.fpr[{fd}].s = ps2_float_to_int(F({fs}));'
    # MMI
    if op == 'paddub':
        if rt == 0:  # CodeWarrior's 128-bit register move
            return f'rr.gpr[{rd}] = rr.gpr[{rs}];' if rd else ''
        return f'rr_paddub({rd}, {rs}, {rt});'
    ext = dict(pextlw=0, pextlh=1, pextlb=2, pextub=3, pcpyld=4, pcpyud=5, pcpyh=6, ppacb=7)
    if op in ext:
        return f'rr_pext({rd}, {rs}, {rt}, {ext[op]});'
    logic = dict(pand=0, por=1, pxor=2, pnor=3)
    if op in logic:
        return f'rr_plogic({rd}, {rs}, {rt}, {logic[op]});'
    arith = dict(paddh=0, psubb=1, psubw=2, pcgth=3, pminh=4, pmaxh=5)
    if op in arith:
        return f'rr_parith({rd}, {rs}, {rt}, {arith[op]});'
    shifth = dict(psrlh=0, psrah=1, psllh=2)
    if op in shifth:
        return f'rr_pshifth({rd}, {rt}, {sa}, {shifth[op]});'
    if op == 'plzcw':
        return f'rr_plzcw({rd}, {rs});'
    if op == 'qfsrv':
        return f'rr_qfsrv({rd}, {rs}, {rt});'
    if op == 'mtsab':
        return f'rr.sa = ((GW({rs}) ^ 0x{imm:X}u) & 15) * 8;'
    # COP2 / VU0 macro mode
    if op in ('qmtc2', 'qmtc2.ni', 'qmtc2.i'):
        return f'rr_qmtc2({fs}, {rt});'
    if op in ('qmfc2', 'qmfc2.ni', 'qmfc2.i'):
        return f'rr_qmfc2({rt}, {fs});'
    if op in ('cfc2', 'cfc2.ni', 'cfc2.i'):
        return set_(rt, f'SX32(rr_cfc2_value({fs}))')
    if op in ('ctc2', 'ctc2.ni', 'ctc2.i'):
        return f'rr_ctc2({fs}, GW({rt}));'
    if op == 'lqc2':
        return f'rr_lqc2({ft}, EA({rs}, {simm}));'
    if op == 'sqc2':
        return f'rr_sqc2({ft}, EA({rs}, {simm}));'
    dest = dest_mask(w)
    m = VU_RE.match(op)
    if m:
        base, acc, bc = m.groups()
        bcv = {'': -1, 'x': 0, 'y': 1, 'z': 2, 'w': 3, 'q': 4, 'i': 5}[bc]
        return f'rr_vu({VU_OP[base]}, {1 if acc else 0}, {fd}, {fs}, {ft}, {bcv}, {dest});'
    if op in ('vopmula', 'vopmsub'):
        return f'rr_vop({1 if op == "vopmsub" else 0}, {fd}, {fs}, {ft});'
    if op in ('vmove', 'vmr32'):
        return f'rr_vmove({ft}, {fs}, {dest}, {1 if op == "vmr32" else 0});'
    if op == 'vftoi0':
        return f'rr_vftoi0({ft}, {fs}, {dest});'
    if op == 'vrsqrt':
        return f'rr_vrsqrt({fs}, {(w >> 21) & 3}, {ft}, {(w >> 23) & 3});'
    if op == 'vclipw':
        return f'rr_vclipw({fs}, {ft});'
    if op == 'vcallms':
        return f'rr_vcallms(0x{((w >> 6) & 0x7fff) * 8:X}u);'
    unhandled[op] += 1
    return f'rr_unimplemented(0x{pc:08X}u, 0x{w:08X}u); /* {op} */'


BRANCH = {
    'beq': '{s} == {t}', 'bne': '{s} != {t}', 'beqz': '{s} == 0', 'bnez': '{s} != 0',
    'blez': '(int64_t){s} <= 0', 'bgtz': '(int64_t){s} > 0', 'bltz': '(int64_t){s} < 0',
    'bgez': '(int64_t){s} >= 0', 'b': '1', 'bc1t': 'rr.fcc', 'bc1f': '!rr.fcc',
}


def is_control(op):
    base = op[:-1] if op.endswith('l') and op[:-1] in BRANCH else op
    return base in BRANCH or op in ('j', 'jal', 'jr', 'jalr')


def target_code(t, fstart, fend, labels, tail):
    """Go to address t: a label of this function, else a call (plus return when tail)."""
    if fstart <= t < fend and t in labels:
        return f'goto L_{t:08X};'
    call = f'{cname(START[t])}();' if t in START else f'rr_call(0x{t:08X}u);'
    return call + (' return;' if tail else '')


def translate(start, size, name, next_start):
    end = start + size
    insns = [(pc, *decode(pc)) for pc in range(start, end, 4)]
    labels = set()
    for pc, w, op, ins in insns:
        if is_control(op) and op not in ('jr', 'jalr', 'jal'):
            if op == 'j':
                t = (pc & 0xF0000000) | ((w & 0x3ffffff) << 2)
            else:
                t = pc + 4 + (s16(w & 0xffff) << 2)
            if start <= t < end:
                labels.add(t)
    table = sorted(a for a in data_ptrs if start <= a < end)
    labels.update(table)
    out = [f'void {cname(name)}(void)', '{', f'    RR_ENTER(0x{start:08X}u);']
    i = 0
    last_falls = True
    while i < len(insns):
        pc, w, op, ins = insns[i]
        if pc in labels:
            out.append(f'L_{pc:08X}:;')
        if not is_control(op):
            s = stmt(pc)
            if s:
                out.append('    ' + s)
            i += 1
            last_falls = True
            continue
        delay = stmt(pc + 4) if pc + 4 < end else ''
        if pc + 4 < end and is_control(insns[i + 1][2]):
            raise Fail(f'{name}: branch in a delay slot at {pc + 4:08X}')
        f = fields(w)
        likely = op.endswith('l') and op[:-1] in BRANCH
        base = op[:-1] if likely else op
        if base in BRANCH:
            t = pc + 4 + (f['simm'] << 2)
            cond = BRANCH[base].format(s=f'G({f["rs"]})', t=f'G({f["rt"]})')
            go = target_code(t, start, end, labels, tail=True)
            if base == 'b':
                out.append(f'    {delay} {go}')
                last_falls = False
            elif likely:
                out.append(f'    if ({cond}) {{ {delay} {go} }}')
                last_falls = True
            else:
                out.append(f'    {{ int t_ = {cond}; {delay} if (t_) {{ {go} }} }}')
                last_falls = True
        elif op == 'j':
            t = (pc & 0xF0000000) | ((w & 0x3ffffff) << 2)
            out.append(f'    {delay} {target_code(t, start, end, labels, tail=True)}')
            last_falls = False
        elif op == 'jal':
            t = (pc & 0xF0000000) | ((w & 0x3ffffff) << 2)
            call = f'{cname(START[t])}();' if t in START else f'rr_call(0x{t:08X}u);'
            out.append(f'    G(31) = 0x{pc + 8:08X}u; {delay} {call}')
            last_falls = True
        elif op == 'jalr':
            rd = f['rd']
            out.append(f'    {{ uint32_t t_ = GW({f["rs"]}); G({rd}) = 0x{pc + 8:08X}u; {delay} rr_call(t_); }}')
            last_falls = True
        elif op == 'jr':
            if f['rs'] == 31:
                out.append(f'    {delay} return;')
            else:
                cases = ' '.join(f'case 0x{a:08X}u: goto L_{a:08X};' for a in sorted(labels))
                out.append(f'    {{ uint32_t t_ = GW({f["rs"]}); {delay} switch (t_) {{ {cases} '
                           f'default: rr_call(t_); return; }} }}')
                stats['jumptable'] += 1
            last_falls = False
        if pc + 4 < end and pc + 4 in labels:
            out.append(f'    if (0) {{ L_{pc + 4:08X}:; {delay} }}')
        i += 2
    if last_falls:  # runs into the next function
        if next_start in START:
            out.append(f'    {cname(START[next_start])}();')
        else:
            out.append(f'    rr_call(0x{next_start:08X}u);')
    out.append('}')
    return '\n'.join(out) + '\n'


def secondary_entries():
    """Addresses inside a function that another function jumps or branches to (CodeWarrior
    shares tails): each gets its own entry, the owner's code from there to its end."""
    starts = sorted(START)
    owner = {}
    import bisect
    extra = {}
    for a, s, n in funcs:
        for pc in range(a, a + s, 4):
            w, op, ins = decode(pc)
            if not is_control(op) or op in ('jr', 'jalr'):
                continue
            if op in ('j', 'jal'):
                t = (pc & 0xF0000000) | ((w & 0x3ffffff) << 2)
            else:
                t = pc + 4 + (s16(w & 0xffff) << 2)
            if a <= t < a + s or t in START or not (BASE <= t < TEXT_END):
                continue
            k = bisect.bisect_right(starts, t) - 1
            o = starts[k]
            extra[t] = (o, f'{START[o]}_at_{t:08X}')
    return extra


def hle_names():
    """config/hle.txt: functions whose body is a call to a native hle_ function."""
    names = set()
    for line in open(os.path.join(ROOT, 'config', 'hle.txt')):
        line = line.split('#')[0].strip()
        if line:
            names.add(line)
    missing = names - {n for a, s, n in funcs}
    if missing:
        raise SystemExit(f'config/hle.txt names no function: {sorted(missing)}')
    return names


def main():
    os.makedirs(OUT, exist_ok=True)
    hle = hle_names()
    extra = secondary_entries()
    sizes = {a: s for a, s, n in funcs}
    for t, (o, name) in sorted(extra.items()):
        START[t] = name
    print(f'{len(extra)} secondary entry points:', ', '.join(n for o, n in extra.values()))
    for f in os.listdir(OUT):
        if f.endswith('.c') or f.endswith('.h'):
            os.remove(os.path.join(OUT, f))
    with open(os.path.join(OUT, 'rr_funcs.h'), 'w') as h:
        h.write('/* Generated by tools/recomp.py. */\n#include "rr.h"\n')
        for a, n in sorted(START.items()):
            h.write(f'void {cname(n)}(void); /* {a:08X} */\n')
    failed = []
    part = None
    for k, (a, s, n) in enumerate(funcs):
        if k % PER_FILE == 0:
            if part:
                part.close()
            part = open(os.path.join(OUT, f'part_{k // PER_FILE:03d}.c'), 'w')
            part.write('/* Generated by tools/recomp.py from SLUS_201.74: never commit. */\n'
                       '#include "rr_funcs.h"\n\n')
        nxt = funcs[k + 1][0] if k + 1 < len(funcs) else TEXT_END
        if n in hle:
            part.write(f'void hle_{n}(void);\nvoid {cname(n)}(void) {{ hle_{n}(); }}\n\n')
            continue
        try:
            part.write(translate(a, s, n, nxt) + '\n')
        except Fail as e:
            failed.append(str(e))
            part.write(f'void {cname(n)}(void) {{ rr_unimplemented(0x{a:08X}u, 0); }}\n\n')
    for t_, (o, name) in sorted(extra.items()):
        part.write(translate(t_, o + sizes[o] - t_, name, o + sizes[o]) + '\n')
    part.close()
    allf = sorted([(a, n) for a, s, n in funcs] + [(t_, n) for t_, (o, n) in extra.items()])
    with open(os.path.join(OUT, 'rr_table.c'), 'w') as t:
        t.write('/* Generated by tools/recomp.py. */\n#include "rr_funcs.h"\n\n'
                'const struct rr_func { uint32_t addr; void (*fn)(void); } rr_funcs[] = {\n')
        for a, n in allf:
            t.write(f'    {{0x{a:08X}u, {cname(n)}}},\n')
        t.write(f'}};\nconst unsigned rr_func_count = {len(allf)};\n')
    n_ins = sum(v for k, v in stats.items() if k != 'jumptable')
    print(f'{len(funcs)} functions, {n_ins} instructions translated, {stats["jumptable"]} jump tables, '
          f'{len(failed)} functions failed, {sum(unhandled.values())} untranslated instructions')
    for e in failed[:20]:
        print('  FAIL', e)
    if unhandled:
        print('  untranslated:', dict(unhandled))


if __name__ == '__main__':
    main()
