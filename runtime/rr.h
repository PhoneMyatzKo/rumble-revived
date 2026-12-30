/* Rumble Revived: the runtime of the recompiled EE code (tools/recomp.py, finding 006).

   Every game function runs as C on one emulated EE register file, `rr`. Guest memory is
   reached through rr_ptr: main RAM (32 MB, and its mirrors), the scratchpad, and MMIO through
   rr_io_read / rr_io_write. EE float rules come from ps2float.h (Downhill Revived's).

   The unaligned load/store rules (lwl/lwr/ldl/ldr/swl/swr/sdl/sdr) and the MMI lane semantics
   follow the instruction behaviour documented by PCSX2 (R5900OpcodeImpl.cpp, MMI.cpp) and the
   EE Core Instruction Set Manual, written independently. */
#ifndef RR_H
#define RR_H

#include <stdint.h>
#include <string.h>
#include "ps2float.h"

typedef union {
    uint64_t d[2]; int64_t sd[2];
    uint32_t w[4]; int32_t sw[4];
    uint16_t h[8]; int16_t sh[8];
    uint8_t b[16]; int8_t sb[16];
} rr_q;

typedef union { float f[4]; uint32_t u[4]; int32_t s[4]; } rr_v;

typedef struct {
    rr_q gpr[32];
    rr_q lo, hi;        /* d[0]: LO/HI; d[1]: LO1/HI1, the second multiply pipeline */
    uint32_t sa;        /* the shift amount register, in bits */
    union { float f; uint32_t u; int32_t s; } fpr[32];
    float acc;          /* FPU accumulator */
    int fcc;            /* FPU condition */
    rr_v vf[32];        /* VU0 float registers; vf0 reads 0,0,0,1 */
    rr_v vacc;          /* VU0 ACC */
    uint32_t vi[32];    /* VU0 integer registers 0-15 and control registers 16-31 */
    float q, i;
} rr_ctx;

extern rr_ctx rr;

#define G(n)    rr.gpr[n].d[0]
#define GS(n)   ((int64_t)rr.gpr[n].d[0])
#define GW(n)   rr.gpr[n].w[0]
#define GSW(n)  rr.gpr[n].sw[0]
#define SX32(x) ((uint64_t)(int64_t)(int32_t)(x))
#define F(n)    rr.fpr[n].f
#define FU(n)   rr.fpr[n].u
#define EA(base, off) ((uint32_t)(GW(base) + (int32_t)(off)))

/* Every recompiled function starts with RR_ENTER(its address): nothing, unless built with
   -DRR_TRACE (tools/build_probe.py --trace), when rr_trace_enter sees each call. */
#ifdef RR_TRACE
void rr_trace_enter(uint32_t addr);
#define RR_ENTER(a) rr_trace_enter(a)
#else
#define RR_ENTER(a) ((void)0)
#endif

/* ---- memory ---- */
extern uint8_t *rr_ram;            /* 32 MB */
extern uint8_t rr_vu_mem[0x10000];   /* VU0/VU1 micro and data memory (rr_runtime.c) */
uint8_t *rr_ptr_slow(uint32_t a);  /* mirrors and the scratchpad; NULL for MMIO */
uint64_t rr_io_read(uint32_t a, int size);
void rr_io_write(uint32_t a, uint64_t v, int size);

static inline uint8_t *rr_ptr(uint32_t a)
{
    if (__builtin_expect(a < 0x02000000u, 1))
        return rr_ram + a;
    return rr_ptr_slow(a);
}

#define RR_LOAD(name, type, size)                                              \
    static inline type name(uint32_t a)                                        \
    {                                                                          \
        uint8_t *p = rr_ptr(a);                                                \
        type v;                                                                \
        if (__builtin_expect(p != 0, 1)) { memcpy(&v, p, size); return v; }    \
        return (type)rr_io_read(a, size);                                      \
    }
#define RR_STORE(name, type, size)                                             \
    static inline void name(uint32_t a, type v)                                \
    {                                                                          \
        uint8_t *p = rr_ptr(a);                                                \
        if (__builtin_expect(p != 0, 1)) memcpy(p, &v, size);                  \
        else rr_io_write(a, (uint64_t)v, size);                                \
    }
RR_LOAD(rr_lb, int8_t, 1)
RR_LOAD(rr_lbu, uint8_t, 1)
RR_LOAD(rr_lh, int16_t, 2)
RR_LOAD(rr_lhu, uint16_t, 2)
RR_LOAD(rr_lw, uint32_t, 4)
RR_LOAD(rr_ld, uint64_t, 8)
RR_STORE(rr_sb, uint8_t, 1)
RR_STORE(rr_sh, uint16_t, 2)
RR_STORE(rr_sw, uint32_t, 4)
RR_STORE(rr_sd, uint64_t, 8)

/* lq/sq ignore the low four address bits */
static inline void rr_lq(uint32_t a, rr_q *out)
{
    a &= ~15u;
    out->d[0] = rr_ld(a);
    out->d[1] = rr_ld(a + 8);
}
static inline void rr_sq(uint32_t a, const rr_q *v)
{
    a &= ~15u;
    rr_sd(a, v->d[0]);
    rr_sd(a + 8, v->d[1]);
}

static inline void rr_lwl(int rt, uint32_t a)
{
    static const uint32_t mask[4] = {0x00ffffff, 0x0000ffff, 0x000000ff, 0x00000000};
    unsigned s = a & 3;
    uint32_t mem = rr_lw(a & ~3u);
    if (rt) G(rt) = SX32((GW(rt) & mask[s]) | (mem << (24 - 8 * s)));
}
static inline void rr_lwr(int rt, uint32_t a)
{
    static const uint32_t mask[4] = {0x00000000, 0xff000000, 0xffff0000, 0xffffff00};
    unsigned s = a & 3;
    uint32_t mem = rr_lw(a & ~3u);
    uint32_t v = (GW(rt) & mask[s]) | (mem >> (8 * s));
    if (!rt) return;
    if (s == 0) G(rt) = SX32(v);
    else rr.gpr[rt].w[0] = v; /* bits 63..32 kept */
}
static inline void rr_swl(int rt, uint32_t a)
{
    static const uint32_t mask[4] = {0xffffff00, 0xffff0000, 0xff000000, 0x00000000};
    unsigned s = a & 3;
    uint32_t mem = rr_lw(a & ~3u);
    rr_sw(a & ~3u, (GW(rt) >> (24 - 8 * s)) | (mem & mask[s]));
}
static inline void rr_swr(int rt, uint32_t a)
{
    static const uint32_t mask[4] = {0x00000000, 0x000000ff, 0x0000ffff, 0x00ffffff};
    unsigned s = a & 3;
    uint32_t mem = rr_lw(a & ~3u);
    rr_sw(a & ~3u, (GW(rt) << (8 * s)) | (mem & mask[s]));
}
static inline void rr_ldl(int rt, uint32_t a)
{
    unsigned s = a & 7;
    uint64_t mem = rr_ld(a & ~7u);
    uint64_t keep = 0x00ffffffffffffffull >> (8 * s);
    if (rt) G(rt) = (G(rt) & keep) | (mem << (56 - 8 * s));
}
static inline void rr_ldr(int rt, uint32_t a)
{
    unsigned s = a & 7;
    uint64_t mem = rr_ld(a & ~7u);
    uint64_t keep = s ? ~0ull << (64 - 8 * s) : 0;
    if (rt) G(rt) = (G(rt) & keep) | (mem >> (8 * s));
}
static inline void rr_sdl(int rt, uint32_t a)
{
    unsigned s = a & 7;
    uint64_t mem = rr_ld(a & ~7u);
    uint64_t keep = s == 7 ? 0 : 0xffffffffffffff00ull << (8 * s);
    rr_sd(a & ~7u, (G(rt) >> (56 - 8 * s)) | (mem & keep));
}
static inline void rr_sdr(int rt, uint32_t a)
{
    unsigned s = a & 7;
    uint64_t mem = rr_ld(a & ~7u);
    uint64_t keep = s ? ~0ull >> (64 - 8 * s) : 0;
    rr_sd(a & ~7u, (G(rt) << (8 * s)) | (mem & keep));
}

/* ---- control flow and system: tools/recomp.py writes rr_call's table; the rest is HLE ---- */
void rr_call(uint32_t addr);               /* jalr, or a jump to an address that is no function start */
void rr_syscall(void);                     /* $v1 = number; the kernel stubs only */
void rr_break(uint32_t pc, uint32_t code);
uint32_t rr_mfc0(int reg);
void rr_ei(void);
void rr_di(void);
void rr_vcallms(uint32_t addr);            /* a VU0 microprogram at byte address addr */
void rr_unimplemented(uint32_t pc, uint32_t word);

/* ---- integer multiply/divide (EE: 32-bit results sign-extended, rd gets LO) ---- */
static inline void rr_mult(int pipe, int rd, int rs, int rt, int is_unsigned)
{
    uint64_t p = is_unsigned ? (uint64_t)GW(rs) * GW(rt)
                             : (uint64_t)((int64_t)GSW(rs) * GSW(rt));
    rr.lo.d[pipe] = SX32((uint32_t)p);
    rr.hi.d[pipe] = SX32((uint32_t)(p >> 32));
    if (rd) G(rd) = rr.lo.d[pipe];
}
static inline void rr_div(int pipe, int rs, int rt, int is_unsigned)
{
    if (is_unsigned) {
        uint32_t n = GW(rs), d = GW(rt);
        rr.lo.d[pipe] = SX32(d ? n / d : 0xffffffffu);
        rr.hi.d[pipe] = SX32(d ? n % d : n);
    } else {
        int32_t n = GSW(rs), d = GSW(rt);
        if (d == 0) { rr.lo.d[pipe] = SX32(n < 0 ? 1 : -1); rr.hi.d[pipe] = SX32(n); }
        else if (n == INT32_MIN && d == -1) { rr.lo.d[pipe] = SX32(n); rr.hi.d[pipe] = 0; }
        else { rr.lo.d[pipe] = SX32(n / d); rr.hi.d[pipe] = SX32(n % d); }
    }
}

/* ---- MMI ---- */
static inline rr_q rr_q_of(int n) { return rr.gpr[n]; }
static inline void rr_paddub(int rd, int rs, int rt)
{
    rr_q a = rr.gpr[rs], b = rr.gpr[rt], r;
    for (int i = 0; i < 16; i++) { unsigned s = a.b[i] + b.b[i]; r.b[i] = s > 255 ? 255 : s; }
    if (rd) rr.gpr[rd] = r;
}
static inline void rr_pext(int rd, int rs, int rt, int kind)
{
    rr_q a = rr.gpr[rs], b = rr.gpr[rt], r;
    switch (kind) {
    case 0: /* pextlw */ r.w[0] = b.w[0]; r.w[1] = a.w[0]; r.w[2] = b.w[1]; r.w[3] = a.w[1]; break;
    case 1: /* pextlh */ for (int i = 0; i < 4; i++) { r.h[2 * i] = b.h[i]; r.h[2 * i + 1] = a.h[i]; } break;
    case 2: /* pextlb */ for (int i = 0; i < 8; i++) { r.b[2 * i] = b.b[i]; r.b[2 * i + 1] = a.b[i]; } break;
    case 3: /* pextub */ for (int i = 0; i < 8; i++) { r.b[2 * i] = b.b[8 + i]; r.b[2 * i + 1] = a.b[8 + i]; } break;
    case 4: /* pcpyld */ r.d[0] = b.d[0]; r.d[1] = a.d[0]; break;
    case 5: /* pcpyud */ r.d[0] = a.d[1]; r.d[1] = b.d[1]; break;
    case 6: /* pcpyh  */ for (int i = 0; i < 4; i++) { r.h[i] = b.h[0]; r.h[4 + i] = b.h[4]; } break;
    case 7: /* ppacb  */ for (int i = 0; i < 8; i++) { r.b[i] = b.b[2 * i]; r.b[8 + i] = a.b[2 * i]; } break;
    default: r = a;
    }
    if (rd) rr.gpr[rd] = r;
}
static inline void rr_plogic(int rd, int rs, int rt, int kind)
{
    rr_q a = rr.gpr[rs], b = rr.gpr[rt], r;
    for (int i = 0; i < 2; i++)
        r.d[i] = kind == 0 ? a.d[i] & b.d[i] : kind == 1 ? a.d[i] | b.d[i]
               : kind == 2 ? a.d[i] ^ b.d[i] : ~(a.d[i] | b.d[i]);
    if (rd) rr.gpr[rd] = r;
}
static inline void rr_parith(int rd, int rs, int rt, int kind)
{
    rr_q a = rr.gpr[rs], b = rr.gpr[rt], r;
    switch (kind) {
    case 0: /* paddh */ for (int i = 0; i < 8; i++) r.h[i] = a.h[i] + b.h[i]; break;
    case 1: /* psubb */ for (int i = 0; i < 16; i++) r.b[i] = a.b[i] - b.b[i]; break;
    case 2: /* psubw */ for (int i = 0; i < 4; i++) r.w[i] = a.w[i] - b.w[i]; break;
    case 3: /* pcgth */ for (int i = 0; i < 8; i++) r.h[i] = a.sh[i] > b.sh[i] ? 0xffff : 0; break;
    case 4: /* pminh */ for (int i = 0; i < 8; i++) r.sh[i] = a.sh[i] < b.sh[i] ? a.sh[i] : b.sh[i]; break;
    case 5: /* pmaxh */ for (int i = 0; i < 8; i++) r.sh[i] = a.sh[i] > b.sh[i] ? a.sh[i] : b.sh[i]; break;
    default: r = a;
    }
    if (rd) rr.gpr[rd] = r;
}
static inline void rr_pshifth(int rd, int rt, int sa, int kind)
{
    rr_q b = rr.gpr[rt], r;
    sa &= 15;
    for (int i = 0; i < 8; i++)
        r.h[i] = kind == 0 ? (uint16_t)(b.h[i] >> sa) : kind == 1 ? (uint16_t)(b.sh[i] >> sa)
                                                     : (uint16_t)(b.h[i] << sa);
    if (rd) rr.gpr[rd] = r;
}
static inline void rr_plzcw(int rd, int rs)
{
    rr_q a = rr.gpr[rs];
    uint32_t r[2];
    for (int i = 0; i < 2; i++) {
        uint32_t x = a.w[i] & 0x80000000u ? ~a.w[i] : a.w[i];
        r[i] = (x ? (uint32_t)__builtin_clz(x) : 32u) - 1;
    }
    if (rd) { rr.gpr[rd].w[0] = r[0]; rr.gpr[rd].w[1] = r[1]; }
}
static inline void rr_qfsrv(int rd, int rs, int rt)
{
    rr_q a = rr.gpr[rs], b = rr.gpr[rt], r;
    unsigned bytes = (rr.sa >> 3) & 15;
    uint8_t cat[32];
    memcpy(cat, b.b, 16);       /* rt is the low half */
    memcpy(cat + 16, a.b, 16);  /* rs the high half */
    memcpy(r.b, cat + bytes, 16);
    if (rd) rr.gpr[rd] = r;
}

/* ---- FPU (EE rules) ---- */
static inline float rr_fin(float x) { return ps2_float_input(x); }
static inline int rr_fcmp(float a, float b, int kind)
{
    a = rr_fin(a); b = rr_fin(b);
    return kind == 0 ? a == b : kind == 1 ? a < b : a <= b;
}

/* ---- VU0 macro mode ---- */
enum { RR_VADD, RR_VSUB, RR_VMUL, RR_VMADD, RR_VMSUB, RR_VMAX, RR_VMINI };
/* dest: bit 0 = x ... bit 3 = w. bc: -1 a vector ft, 0-3 a lane of ft, 4 Q, 5 I.
   to_acc: write ACC instead of vf[fd]. */
static inline void rr_vu(int op, int to_acc, int fd, int fs, int ft, int bc, int dest)
{
    rr_v s = rr.vf[fs], t, r = to_acc ? rr.vacc : rr.vf[fd];
    if (bc < 0) t = rr.vf[ft];
    else {
        float v = bc < 4 ? rr.vf[ft].f[bc] : bc == 4 ? rr.q : rr.i;
        t.f[0] = t.f[1] = t.f[2] = t.f[3] = v;
    }
    for (int c = 0; c < 4; c++) {
        if (!(dest >> c & 1)) continue;
        switch (op) {
        case RR_VADD:  r.f[c] = ps2_float_add(s.f[c], t.f[c]); break;
        case RR_VSUB:  r.f[c] = ps2_float_sub(s.f[c], t.f[c]); break;
        case RR_VMUL:  r.f[c] = ps2_float_mul(s.f[c], t.f[c]); break;
        case RR_VMADD: r.f[c] = ps2_vu_madd(rr.vacc.f[c], s.f[c], t.f[c], 0); break;
        case RR_VMSUB: r.f[c] = ps2_vu_madd(rr.vacc.f[c], s.f[c], t.f[c], 1); break;
        case RR_VMAX:  r.f[c] = ps2_float_minmax(s.f[c], t.f[c], 1); break;
        case RR_VMINI: r.f[c] = ps2_float_minmax(s.f[c], t.f[c], 0); break;
        }
    }
    if (to_acc) rr.vacc = r;
    else if (fd) rr.vf[fd] = r;
}
/* vopmula: ACC.xyz = fs.yzx * ft.zxy; vopmsub: fd.xyz = ACC.xyz - fs.yzx * ft.zxy */
static inline void rr_vop(int msub, int fd, int fs, int ft)
{
    rr_v s = rr.vf[fs], t = rr.vf[ft], r = msub ? rr.vf[fd] : rr.vacc;
    static const int a[3] = {1, 2, 0}, b[3] = {2, 0, 1};
    for (int c = 0; c < 3; c++)
        r.f[c] = msub ? ps2_vu_madd(rr.vacc.f[c], s.f[a[c]], t.f[b[c]], 1)
                      : ps2_float_mul(s.f[a[c]], t.f[b[c]]);
    if (!msub) rr.vacc = r;
    else if (fd) rr.vf[fd] = r;
}
static inline void rr_vmove(int ft, int fs, int dest, int rotate)
{
    rr_v s = rr.vf[fs], r = rr.vf[ft];
    for (int c = 0; c < 4; c++)
        if (dest >> c & 1) r.u[c] = rotate ? s.u[(c + 1) & 3] : s.u[c];
    if (ft) rr.vf[ft] = r;
}
static inline void rr_vftoi0(int ft, int fs, int dest)
{
    rr_v s = rr.vf[fs], r = rr.vf[ft];
    for (int c = 0; c < 4; c++)
        if (dest >> c & 1) r.s[c] = ps2_float_to_int(s.f[c]);
    if (ft) rr.vf[ft] = r;
}
static inline void rr_vrsqrt(int fs, int fsf, int ft, int ftf)
{
    rr.q = ps2_vu_rsqrt(rr.vf[fs].f[fsf], rr.vf[ft].f[ftf]);
}
/* vclipw.xyz fs, ft: the clip flag (vi[18]) shifts by 6 and gets +x -x +y -y +z -z against |ft.w| */
static inline void rr_vclipw(int fs, int ft)
{
    float w = rr_fin(rr.vf[ft].f[3]);
    w = w < 0 ? -w : w;
    uint32_t f = 0;
    for (int c = 0; c < 3; c++) {
        float v = rr_fin(rr.vf[fs].f[c]);
        if (v > w) f |= 1u << (2 * c);
        if (v < -w) f |= 2u << (2 * c);
    }
    rr.vi[18] = ((rr.vi[18] << 6) | f) & 0xffffff;
}
static inline void rr_qmtc2(int vf, int rt) { if (vf) memcpy(&rr.vf[vf], &rr.gpr[rt], 16); }
static inline void rr_qmfc2(int rt, int vf) { if (rt) memcpy(&rr.gpr[rt], &rr.vf[vf], 16); }
static inline uint32_t rr_cfc2_value(int n)
{
    if (n == 21) { uint32_t u; memcpy(&u, &rr.i, 4); return u; }
    if (n == 22) { uint32_t u; memcpy(&u, &rr.q, 4); return u; }
    return n == 0 ? 0 : rr.vi[n];
}
static inline void rr_ctc2(int n, uint32_t v)
{
    if (n == 0) return;
    if (n == 21) memcpy(&rr.i, &v, 4);
    else if (n == 22) memcpy(&rr.q, &v, 4);
    else rr.vi[n] = n < 16 ? (v & 0xffff) : v;
}
static inline void rr_lqc2(int vf, uint32_t a) { rr_q v; rr_lq(a, &v); if (vf) memcpy(&rr.vf[vf], &v, 16); }
static inline void rr_sqc2(int vf, uint32_t a) { rr_q v; memcpy(&v, &rr.vf[vf], 16); rr_sq(a, &v); }

#endif
