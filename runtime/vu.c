/* Rumble Revived: the vector units' micro mode (finding 008): runs a microprogram from VU micro
   memory, for vcallms / MSCAL on VU0 (and, later, VU1).

   Written for Rumble Revived from the VU instruction set as the VU User's Manual documents it,
   with PCSX2's interpreter (VUops.cpp, GPL-3.0) and Downhill Revived's port/runtime/vu0_interp.c
   (GPL-3.0-or-later) as references for the encodings and for what the manual leaves open (the
   random-number generator, flag timing). Float arithmetic follows the PS2's rules through
   ps2float.h (no infinities, NaNs or denormals; results clamp).

   Each instruction pair is an upper (FMAC) and a lower (integer, load/store, branch, Q) half.
   Both read the registers as they were before the pair; the upper result is written last, so it
   wins over a lower one to the same register. Timing, where results depend on it:
   - an FMAC or load result is ready 4 cycles after issue; a pair reading a register that isn't
     ready stalls until it is;
   - MAC, status and clip flags of an instruction are seen by flag reads 4 cycles after it issues;
   - Q is written when the division ends (DIV/SQRT 7 cycles, RSQRT 13); WAITQ waits for it, and
     q operands read the Q of the moment.
   VU0 and VU1 differ in their memories and their own registers (VU0's are the EE's COP2
   registers, rr.vf / rr.vi); VU1's lower ops XGKICK, XTOP and the EFU are not written yet. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "rr.h"
#include "vu.h"

enum { FMAC_LATENCY = 4, FLAG_LATENCY = 4, DIV_LATENCY = 7, RSQRT_LATENCY = 13 };
enum { MAX_STEPS = 1 << 22 };  /* a program that never ends (a bad upload) gives up */
enum { REG_STATUS = 16, REG_MAC = 17, REG_CLIP = 18, REG_R = 20, REG_I = 21, REG_Q = 22, REG_TPC = 26 };

typedef struct {  /* VU1's own registers (VU0's are in rr) */
    rr_v vf[32], acc;
    uint32_t vi[32];
    float q, i;
} VuRegs;
static VuRegs vu1_regs = {.vf = {[0] = {.f = {0, 0, 0, 1}}}};

typedef struct {
    int unit;
    rr_v *vf, *acc;
    uint32_t *vi;
    float *q, *i;
    uint8_t *code, *data;
    uint32_t code_mask, data_mask;
    /* timing */
    uint32_t cycle;
    uint32_t vf_ready[32], acc_ready;
    struct { uint32_t at; int kind; uint32_t mac, status4, clip; } pending[32];
    int npending;
    uint32_t mac, status, clip;  /* what flag reads see now */
    uint32_t clip_latest;        /* the clip flag after every judgement so far */
    uint32_t q_ready, q_busy;
    float q_next;
    uint32_t q_flags;            /* D (bit 5) and I (bit 4) of the division in flight */
} Vu;

/* the pair being decoded */
#define BIT(w, n) ((w) >> (n) & 1)
#define FT(w) ((w) >> 16 & 31)
#define FS(w) ((w) >> 11 & 31)
#define FD(w) ((w) >> 6 & 31)
#define DEST(w) ((w) >> 21 & 15)   /* bit 3 x, 2 y, 1 z, 0 w */
#define HAS(d, c) ((d) >> (3 - (c)) & 1)

static int32_t sext(uint32_t v, int bits) { return (int32_t)(v << (32 - bits)) >> (32 - bits); }
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bitsf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static float vf(Vu *u, int r, int c) { return r ? u->vf[r].f[c] : c == 3 ? 1.0f : 0.0f; }

/* ---- timing ---- */
static void stall_on(Vu *u, int reg)
{
    if (reg && u->vf_ready[reg] > u->cycle) u->cycle = u->vf_ready[reg];
}
static void stall_on_acc(Vu *u)
{
    if (u->acc_ready > u->cycle) u->cycle = u->acc_ready;
}

static void apply_q(Vu *u)
{
    if (u->q_busy && u->cycle >= u->q_ready) {
        *u->q = u->q_next;
        u->status = (u->status & ~0x30u) | u->q_flags;
        u->status |= u->q_flags << 6;   /* sticky DS / IS */
        u->q_busy = 0;
    }
}

/* the flags of instructions issued 4 or more cycles ago become visible */
static void apply_flags(Vu *u)
{
    int k = 0;
    for (int j = 0; j < u->npending; j++) {
        if (u->pending[j].at <= u->cycle) {
            if (u->pending[j].kind == 1) {
                u->mac = u->pending[j].mac;
                u->status = (u->status & ~0xFu) | u->pending[j].status4;
                u->status |= u->pending[j].status4 << 6;
            } else {
                u->clip = u->pending[j].clip;
            }
        } else {
            u->pending[k++] = u->pending[j];
        }
    }
    u->npending = k;
}

static void push_flags(Vu *u, uint32_t at, int kind, uint32_t mac, uint32_t status4, uint32_t clip)
{
    if (u->npending == 32) {  /* never with real code: make room */
        uint32_t c = u->cycle;
        u->cycle = u->pending[0].at;
        apply_flags(u);
        u->cycle = c;
    }
    u->pending[u->npending].at = at;
    u->pending[u->npending].kind = kind;
    u->pending[u->npending].mac = mac;
    u->pending[u->npending].status4 = status4;
    u->pending[u->npending].clip = clip;
    u->npending++;
}

/* ---- the upper half ---- */
typedef struct {
    int reg, to_acc, dest, flags;  /* reg 0 and !to_acc: nothing written */
    rr_v v;
} Upper;

enum { OP_ADD, OP_SUB, OP_MUL, OP_MADD, OP_MSUB, OP_MAX, OP_MINI };

static float arith(int op, float acc, float s, float t)
{
    switch (op) {
    case OP_ADD: return ps2_float_add(s, t);
    case OP_SUB: return ps2_float_sub(s, t);
    case OP_MUL: return ps2_float_mul(s, t);
    case OP_MADD: return ps2_vu_madd(acc, s, t, 0);
    case OP_MSUB: return ps2_vu_madd(acc, s, t, 1);
    case OP_MAX: return ps2_float_minmax(s, t, 1);
    default: return ps2_float_minmax(s, t, 0);
    }
}

/* t operand: bc 0-3 a lane of ft, 4 Q, 5 I, -1 the whole of ft */
static void fmac(Vu *u, Upper *out, int op, int to_acc, int fd, int fs, int ft, int bc, int dest)
{
    out->reg = to_acc ? 0 : fd;
    out->to_acc = to_acc;
    out->dest = dest;
    out->flags = op != OP_MAX && op != OP_MINI;
    for (int c = 0; c < 4; c++) {
        if (!HAS(dest, c)) continue;
        float t = bc < 0 ? vf(u, ft, c) : bc < 4 ? vf(u, ft, bc) : bc == 4 ? *u->q : *u->i;
        out->v.f[c] = arith(op, u->acc->f[c], vf(u, fs, c), t);
    }
}

static void upper_reads(Vu *u, uint32_t w, int uses_acc)
{
    stall_on(u, FS(w));
    stall_on(u, FT(w));
    if (uses_acc) stall_on_acc(u);
}

static void exec_upper(Vu *u, uint32_t w, Upper *out)
{
    int op = w & 63, dest = DEST(w), ft = FT(w), fs = FS(w), fd = FD(w), bc = w & 3;
    out->reg = 0; out->to_acc = 0; out->flags = 0; out->dest = dest;
    if (op < 0x3C) {
        int base = op >> 2;
        switch (op) {
        case 0x1C: upper_reads(u, w, 0); fmac(u, out, OP_MUL, 0, fd, fs, 0, 4, dest); return;   /* MULq */
        case 0x1D: upper_reads(u, w, 0); fmac(u, out, OP_MAX, 0, fd, fs, 0, 5, dest); return;   /* MAXi */
        case 0x1E: upper_reads(u, w, 0); fmac(u, out, OP_MUL, 0, fd, fs, 0, 5, dest); return;   /* MULi */
        case 0x1F: upper_reads(u, w, 0); fmac(u, out, OP_MINI, 0, fd, fs, 0, 5, dest); return;  /* MINIi */
        case 0x20: upper_reads(u, w, 0); fmac(u, out, OP_ADD, 0, fd, fs, 0, 4, dest); return;   /* ADDq */
        case 0x21: upper_reads(u, w, 1); fmac(u, out, OP_MADD, 0, fd, fs, 0, 4, dest); return;  /* MADDq */
        case 0x22: upper_reads(u, w, 0); fmac(u, out, OP_ADD, 0, fd, fs, 0, 5, dest); return;   /* ADDi */
        case 0x23: upper_reads(u, w, 1); fmac(u, out, OP_MADD, 0, fd, fs, 0, 5, dest); return;  /* MADDi */
        case 0x24: upper_reads(u, w, 0); fmac(u, out, OP_SUB, 0, fd, fs, 0, 4, dest); return;   /* SUBq */
        case 0x25: upper_reads(u, w, 1); fmac(u, out, OP_MSUB, 0, fd, fs, 0, 4, dest); return;  /* MSUBq */
        case 0x26: upper_reads(u, w, 0); fmac(u, out, OP_SUB, 0, fd, fs, 0, 5, dest); return;   /* SUBi */
        case 0x27: upper_reads(u, w, 1); fmac(u, out, OP_MSUB, 0, fd, fs, 0, 5, dest); return;  /* MSUBi */
        case 0x28: upper_reads(u, w, 0); fmac(u, out, OP_ADD, 0, fd, fs, ft, -1, dest); return;  /* ADD */
        case 0x29: upper_reads(u, w, 1); fmac(u, out, OP_MADD, 0, fd, fs, ft, -1, dest); return; /* MADD */
        case 0x2A: upper_reads(u, w, 0); fmac(u, out, OP_MUL, 0, fd, fs, ft, -1, dest); return;  /* MUL */
        case 0x2B: upper_reads(u, w, 0); fmac(u, out, OP_MAX, 0, fd, fs, ft, -1, dest); return;  /* MAX */
        case 0x2C: upper_reads(u, w, 0); fmac(u, out, OP_SUB, 0, fd, fs, ft, -1, dest); return;  /* SUB */
        case 0x2D: upper_reads(u, w, 1); fmac(u, out, OP_MSUB, 0, fd, fs, ft, -1, dest); return; /* MSUB */
        case 0x2E: { /* OPMSUB: fd.xyz = ACC.xyz - fs.yzx * ft.zxy */
            upper_reads(u, w, 1);
            static const int a[3] = {1, 2, 0}, b[3] = {2, 0, 1};
            out->reg = fd; out->dest = 0xE; out->flags = 1;
            for (int c = 0; c < 3; c++) out->v.f[c] = ps2_vu_madd(u->acc->f[c], vf(u, fs, a[c]), vf(u, ft, b[c]), 1);
            return;
        }
        case 0x2F: upper_reads(u, w, 0); fmac(u, out, OP_MINI, 0, fd, fs, ft, -1, dest); return; /* MINI */
        }
        if (base <= 6) {  /* ADDbc SUBbc MADDbc MSUBbc MAXbc MINIbc MULbc (0x00-0x1B) */
            static const int ops[7] = {OP_ADD, OP_SUB, OP_MADD, OP_MSUB, OP_MAX, OP_MINI, OP_MUL};
            upper_reads(u, w, ops[base] == OP_MADD || ops[base] == OP_MSUB);
            fmac(u, out, ops[base], 0, fd, fs, ft, bc, dest);
            return;
        }
        printf("  vu%d: upper opcode %02X not known at %04X\n", u->unit, op, 0);
        return;
    }
    /* 0x3C-0x3F: the second table, by bits 0-1 and 6-10 */
    int code = (w & 3) | (fd << 2);
    if (code < 0x10) {  /* ADDAbc SUBAbc MADDAbc MSUBAbc */
        static const int ops[4] = {OP_ADD, OP_SUB, OP_MADD, OP_MSUB};
        upper_reads(u, w, code >= 8);
        fmac(u, out, ops[code >> 2], 1, 0, fs, ft, bc, dest);
        return;
    }
    if (code >= 0x18 && code < 0x1C) { upper_reads(u, w, 0); fmac(u, out, OP_MUL, 1, 0, fs, ft, bc, dest); return; } /* MULAbc */
    switch (code) {
    case 0x10: case 0x11: case 0x12: case 0x13: { /* ITOF0/4/12/15 */
        static const float scale[4] = {1.0f, 16.0f, 4096.0f, 32768.0f};
        stall_on(u, fs);
        out->reg = ft;
        for (int c = 0; c < 4; c++)
            if (HAS(dest, c)) out->v.f[c] = (float)(int32_t)fbits(vf(u, fs, c)) / scale[code & 3];
        return;
    }
    case 0x14: case 0x15: case 0x16: case 0x17: { /* FTOI0/4/12/15 */
        static const double scale[4] = {1.0, 16.0, 4096.0, 32768.0};
        stall_on(u, fs);
        out->reg = ft;
        for (int c = 0; c < 4; c++) {
            if (!HAS(dest, c)) continue;
            double d = (double)ps2_float_input(vf(u, fs, c)) * scale[code & 3];
            int32_t i = d >= 2147483647.0 ? INT32_MAX : d <= -2147483648.0 ? INT32_MIN : (int32_t)d;
            out->v.u[c] = (uint32_t)i;
        }
        return;
    }
    case 0x1C: upper_reads(u, w, 0); fmac(u, out, OP_MUL, 1, 0, fs, 0, 4, dest); return;   /* MULAq */
    case 0x1D: /* ABS */
        stall_on(u, fs);
        out->reg = ft;
        for (int c = 0; c < 4; c++) if (HAS(dest, c)) out->v.u[c] = fbits(vf(u, fs, c)) & 0x7FFFFFFFu;
        return;
    case 0x1E: upper_reads(u, w, 0); fmac(u, out, OP_MUL, 1, 0, fs, 0, 5, dest); return;   /* MULAi */
    case 0x1F: { /* CLIP: fs.xyz against |ft.w|, +x -x +y -y +z -z */
        upper_reads(u, w, 0);
        float lim = fabsf(ps2_float_input(vf(u, ft, 3)));
        uint32_t f = 0;
        for (int c = 0; c < 3; c++) {
            float x = ps2_float_input(vf(u, fs, c));
            if (x > lim) f |= 1u << (2 * c);
            if (x < -lim) f |= 2u << (2 * c);
        }
        u->clip_latest = ((u->clip_latest << 6) | f) & 0xFFFFFF;
        push_flags(u, u->cycle + FLAG_LATENCY, 2, 0, 0, u->clip_latest);
        return;
    }
    case 0x20: upper_reads(u, w, 0); fmac(u, out, OP_ADD, 1, 0, fs, 0, 4, dest); return;   /* ADDAq */
    case 0x21: upper_reads(u, w, 1); fmac(u, out, OP_MADD, 1, 0, fs, 0, 4, dest); return;  /* MADDAq */
    case 0x22: upper_reads(u, w, 0); fmac(u, out, OP_ADD, 1, 0, fs, 0, 5, dest); return;   /* ADDAi */
    case 0x23: upper_reads(u, w, 1); fmac(u, out, OP_MADD, 1, 0, fs, 0, 5, dest); return;  /* MADDAi */
    case 0x24: upper_reads(u, w, 0); fmac(u, out, OP_SUB, 1, 0, fs, 0, 4, dest); return;   /* SUBAq */
    case 0x25: upper_reads(u, w, 1); fmac(u, out, OP_MSUB, 1, 0, fs, 0, 4, dest); return;  /* MSUBAq */
    case 0x26: upper_reads(u, w, 0); fmac(u, out, OP_SUB, 1, 0, fs, 0, 5, dest); return;   /* SUBAi */
    case 0x27: upper_reads(u, w, 1); fmac(u, out, OP_MSUB, 1, 0, fs, 0, 5, dest); return;  /* MSUBAi */
    case 0x28: upper_reads(u, w, 0); fmac(u, out, OP_ADD, 1, 0, fs, ft, -1, dest); return;  /* ADDA */
    case 0x29: upper_reads(u, w, 1); fmac(u, out, OP_MADD, 1, 0, fs, ft, -1, dest); return; /* MADDA */
    case 0x2A: upper_reads(u, w, 0); fmac(u, out, OP_MUL, 1, 0, fs, ft, -1, dest); return;  /* MULA */
    case 0x2C: upper_reads(u, w, 0); fmac(u, out, OP_SUB, 1, 0, fs, ft, -1, dest); return;  /* SUBA */
    case 0x2D: upper_reads(u, w, 1); fmac(u, out, OP_MSUB, 1, 0, fs, ft, -1, dest); return; /* MSUBA */
    case 0x2E: { /* OPMULA: ACC.xyz = fs.yzx * ft.zxy */
        upper_reads(u, w, 0);
        static const int a[3] = {1, 2, 0}, b[3] = {2, 0, 1};
        out->to_acc = 1; out->dest = 0xE; out->flags = 1;
        for (int c = 0; c < 3; c++) out->v.f[c] = ps2_float_mul(vf(u, fs, a[c]), vf(u, ft, b[c]));
        return;
    }
    case 0x2F: return;  /* NOP */
    }
    printf("  vu%d: upper code %02X not known\n", u->unit, code);
}

/* writes the upper result and queues its flags */
static void commit_upper(Vu *u, const Upper *o, uint32_t issue)
{
    rr_v *dst = o->to_acc ? u->acc : o->reg ? &u->vf[o->reg] : 0;
    if (dst) {
        for (int c = 0; c < 4; c++)
            if (HAS(o->dest, c)) dst->u[c] = o->v.u[c];
        if (o->to_acc) u->acc_ready = issue + FMAC_LATENCY;
        else u->vf_ready[o->reg] = issue + FMAC_LATENCY;
    }
    if (o->flags) {
        uint32_t mac = 0, st = 0;
        for (int c = 0; c < 4; c++) {
            if (!HAS(o->dest, c)) continue;
            uint32_t b = o->v.u[c];
            if (!(b & 0x7FFFFFFFu)) mac |= 1u << (3 - c);                 /* Z */
            if (b & 0x80000000u) mac |= 1u << (7 - c);                    /* S */
            if ((b & 0x7FFFFFFFu) == 0x7F7FFFFFu) mac |= 1u << (15 - c);  /* O (clamped) */
        }
        if (mac & 0x000F) st |= 1;
        if (mac & 0x00F0) st |= 2;
        if (mac & 0x0F00) st |= 4;
        if (mac & 0xF000) st |= 8;
        push_flags(u, issue + FLAG_LATENCY, 1, mac, st, 0);
    }
}

/* ---- the lower half ---- */
static uint8_t *dmem(Vu *u, uint32_t qword) { return u->data + ((qword * 16) & u->data_mask); }

static void load_vf(Vu *u, int ft, int dest, uint32_t qword, uint32_t issue)
{
    if (!ft) return;
    uint8_t *p = dmem(u, qword);
    for (int c = 0; c < 4; c++)
        if (HAS(dest, c)) memcpy(&u->vf[ft].u[c], p + 4 * c, 4);
    u->vf_ready[ft] = issue + FMAC_LATENCY;
}

static void store_vf(Vu *u, int fs, int dest, uint32_t qword)
{
    uint8_t *p = dmem(u, qword);
    for (int c = 0; c < 4; c++)
        if (HAS(dest, c)) { uint32_t b = fbits(vf(u, fs, c)); memcpy(p + 4 * c, &b, 4); }
}

static void set_vi(Vu *u, int r, uint32_t v) { if (r) u->vi[r] = v & 0xFFFF; }

static void start_div(Vu *u, float value, uint32_t flags, int latency)
{
    if (u->q_busy) { if (u->q_ready > u->cycle) u->cycle = u->q_ready; apply_q(u); }
    u->q_next = value;
    u->q_flags = flags;
    u->q_ready = u->cycle + latency;
    u->q_busy = 1;
}

static void r_next(Vu *u)
{
    uint32_t r = u->vi[REG_R];
    int x = (r >> 4) & 1, y = (r >> 22) & 1;
    r = (r << 1) ^ (uint32_t)(x ^ y);
    u->vi[REG_R] = (r & 0x7FFFFF) | 0x3F800000;
}

/* returns: 0 go on, 1 a branch to *target (after the delay slot) */
static int exec_lower(Vu *u, uint32_t w, uint32_t pc, uint32_t *target)
{
    uint32_t op = w >> 25;
    int dest = DEST(w), it = FT(w), is = FS(w);
    int32_t imm11 = sext(w & 0x7FF, 11);
    uint32_t issue = u->cycle;
    switch (op) {
    case 0x00: load_vf(u, it, dest, u->vi[is] + (uint32_t)imm11, issue); return 0;             /* LQ */
    case 0x01: stall_on(u, is); store_vf(u, is, dest, u->vi[it] + (uint32_t)imm11); return 0;  /* SQ (fs = bits 11-15) */
    case 0x04: case 0x05: { /* ILW / ISW */
        uint8_t *p = dmem(u, u->vi[is] + (uint32_t)imm11);
        for (int c = 0; c < 4; c++) {
            if (!HAS(dest, c)) continue;
            if (op == 0x04) { uint32_t v; memcpy(&v, p + 4 * c, 4); set_vi(u, it, v); break; }
            uint32_t v = u->vi[it] & 0xFFFF; memcpy(p + 4 * c, &v, 4);
        }
        return 0;
    }
    case 0x08: case 0x09: { /* IADDIU / ISUBIU */
        uint32_t imm15 = ((w >> 10) & 0x7800) | (w & 0x7FF);
        set_vi(u, it, op == 0x08 ? u->vi[is] + imm15 : u->vi[is] - imm15);
        return 0;
    }
    case 0x10: set_vi(u, 1, (u->clip & 0xFFFFFF) == (w & 0xFFFFFF)); return 0;                /* FCEQ */
    case 0x11: u->clip = u->clip_latest = w & 0xFFFFFF; return 0;                              /* FCSET */
    case 0x12: set_vi(u, 1, (u->clip & w & 0xFFFFFF) != 0); return 0;                          /* FCAND */
    case 0x13: set_vi(u, 1, ((u->clip | w) & 0xFFFFFF) == 0xFFFFFF); return 0;                 /* FCOR */
    case 0x14: case 0x15: case 0x16: case 0x17: { /* FSEQ FSSET FSAND FSOR */
        uint32_t imm12 = ((w >> 10) & 0x800) | (w & 0x7FF);
        if (op == 0x14) set_vi(u, it, (u->status & 0xFFF) == imm12);
        else if (op == 0x15) u->status = (u->status & 0x3F) | (imm12 & 0xFC0);
        else if (op == 0x16) set_vi(u, it, u->status & imm12);
        else set_vi(u, it, (u->status | imm12) & 0xFFF);
        return 0;
    }
    case 0x18: set_vi(u, it, (u->mac & 0xFFFF) == (u->vi[is] & 0xFFFF)); return 0;           /* FMEQ */
    case 0x1A: set_vi(u, it, u->mac & u->vi[is]); return 0;                                    /* FMAND */
    case 0x1B: set_vi(u, it, (u->mac | u->vi[is]) & 0xFFFF); return 0;                         /* FMOR */
    case 0x1C: set_vi(u, it, u->clip & 0xFFF); return 0;                                       /* FCGET */
    case 0x20: *target = pc + 8 + (uint32_t)(imm11 * 8); return 1;                             /* B */
    case 0x21: set_vi(u, it, (pc + 16) / 8); *target = pc + 8 + (uint32_t)(imm11 * 8); return 1; /* BAL */
    case 0x24: *target = (u->vi[is] & 0xFFFF) * 8; return 1;                                   /* JR */
    case 0x25: { uint32_t t = (u->vi[is] & 0xFFFF) * 8; set_vi(u, it, (pc + 16) / 8); *target = t; return 1; } /* JALR */
    case 0x28: case 0x29: case 0x2C: case 0x2D: case 0x2E: case 0x2F: {
        int16_t a = (int16_t)u->vi[is], b = (int16_t)u->vi[it];
        int taken = op == 0x28 ? a == b : op == 0x29 ? a != b : op == 0x2C ? a < 0 : op == 0x2D ? a > 0
                  : op == 0x2E ? a <= 0 : a >= 0;
        if (taken) { *target = pc + 8 + (uint32_t)(imm11 * 8); return 1; }
        return 0;
    }
    case 0x40: break;
    default:
        printf("  vu%d: lower opcode %02X not known at %04X\n", u->unit, op, pc);
        return 0;
    }
    int fn = w & 63, id = FD(w);
    switch (fn) {
    case 0x30: set_vi(u, id, u->vi[is] + u->vi[it]); return 0;                    /* IADD */
    case 0x31: set_vi(u, id, u->vi[is] - u->vi[it]); return 0;                    /* ISUB */
    case 0x32: set_vi(u, it, u->vi[is] + (uint32_t)sext(id, 5)); return 0;       /* IADDI */
    case 0x34: set_vi(u, id, u->vi[is] & u->vi[it]); return 0;                    /* IAND */
    case 0x35: set_vi(u, id, u->vi[is] | u->vi[it]); return 0;                    /* IOR */
    }
    if (fn < 0x3C) {
        printf("  vu%d: lower function %02X not known at %04X\n", u->unit, fn, pc);
        return 0;
    }
    int code = (w & 3) | (id << 2), fsf = (w >> 21) & 3, ftf = (w >> 23) & 3;
    switch (code) {
    case 0x30: case 0x31: /* MOVE, MR32 */
        stall_on(u, is);
        if (it) {
            rr_v s = u->vf[is], r = u->vf[it];
            if (!is) s.f[0] = s.f[1] = s.f[2] = 0, s.f[3] = 1;
            for (int c = 0; c < 4; c++) if (HAS(dest, c)) r.u[c] = code == 0x30 ? s.u[c] : s.u[(c + 1) & 3];
            u->vf[it] = r;
            u->vf_ready[it] = issue + FMAC_LATENCY;
        }
        return 0;
    case 0x34: load_vf(u, it, dest, u->vi[is], issue); if (is) set_vi(u, is, u->vi[is] + 1); return 0;   /* LQI */
    case 0x35: stall_on(u, is); store_vf(u, is, dest, u->vi[it]); if (it) set_vi(u, it, u->vi[it] + 1); return 0; /* SQI */
    case 0x36: if (is) set_vi(u, is, u->vi[is] - 1); load_vf(u, it, dest, u->vi[is], issue); return 0;   /* LQD */
    case 0x37: stall_on(u, is); if (it) set_vi(u, it, u->vi[it] - 1); store_vf(u, is, dest, u->vi[it]); return 0; /* SQD */
    case 0x38: { /* DIV Q = fs.fsf / ft.ftf */
        stall_on(u, is); stall_on(u, it);
        float a = ps2_float_input(vf(u, is, fsf)), b = ps2_float_input(vf(u, it, ftf));
        uint32_t flags = 0;
        if (!(fbits(b) & 0x7FFFFFFFu)) flags = (fbits(a) & 0x7FFFFFFFu) ? 0x20 : 0x10;
        start_div(u, ps2_float_div(a, b), flags, DIV_LATENCY);
        return 0;
    }
    case 0x39: { /* SQRT Q = sqrt(ft.ftf) */
        stall_on(u, it);
        float b = ps2_float_input(vf(u, it, ftf));
        start_div(u, ps2_float_sqrt(b), (fbits(b) & 0x80000000u) && (fbits(b) & 0x7FFFFFFFu) ? 0x10 : 0, DIV_LATENCY);
        return 0;
    }
    case 0x3A: { /* RSQRT Q = fs.fsf / sqrt(ft.ftf) */
        stall_on(u, is); stall_on(u, it);
        float a = ps2_float_input(vf(u, is, fsf)), b = ps2_float_input(vf(u, it, ftf));
        uint32_t flags = 0;
        if (!(fbits(b) & 0x7FFFFFFFu)) flags = (fbits(a) & 0x7FFFFFFFu) ? 0x20 : 0x10;
        else if (fbits(b) & 0x80000000u) flags = 0x10;
        start_div(u, ps2_vu_rsqrt(a, b), flags, RSQRT_LATENCY);
        return 0;
    }
    case 0x3B: if (u->q_busy && u->q_ready > u->cycle) u->cycle = u->q_ready; apply_q(u); return 0; /* WAITQ */
    case 0x3C: stall_on(u, is); set_vi(u, it, fbits(vf(u, is, fsf))); return 0;    /* MTIR */
    case 0x3D: /* MFIR */
        if (it) {
            for (int c = 0; c < 4; c++) if (HAS(dest, c)) u->vf[it].u[c] = (uint32_t)(int32_t)(int16_t)u->vi[is];
            u->vf_ready[it] = issue + FMAC_LATENCY;
        }
        return 0;
    case 0x3E: case 0x3F: { /* ILWR, ISWR */
        uint8_t *p = dmem(u, u->vi[is]);
        for (int c = 0; c < 4; c++) {
            if (!HAS(dest, c)) continue;
            if (code == 0x3E) { uint32_t v; memcpy(&v, p + 4 * c, 4); set_vi(u, it, v); break; }
            uint32_t v = u->vi[it] & 0xFFFF; memcpy(p + 4 * c, &v, 4);
        }
        return 0;
    }
    case 0x40: case 0x41: /* RNEXT, RGET */
        if (code == 0x40) r_next(u);
        if (it) {
            for (int c = 0; c < 4; c++) if (HAS(dest, c)) u->vf[it].u[c] = u->vi[REG_R];
            u->vf_ready[it] = issue + FMAC_LATENCY;
        }
        return 0;
    case 0x42: stall_on(u, is); u->vi[REG_R] = 0x3F800000 | (fbits(vf(u, is, fsf)) & 0x7FFFFF); return 0;  /* RINIT */
    case 0x43: stall_on(u, is); u->vi[REG_R] = 0x3F800000 | ((u->vi[REG_R] ^ fbits(vf(u, is, fsf))) & 0x7FFFFF); return 0; /* RXOR */
    case 0x69: set_vi(u, it, 0); return 0;  /* XITOP: VIF's ITOP (0 until VIF1 runs VU1) */
    }
    static int unknown_logged;
    if (unknown_logged++ < 20)
        printf("  vu%d: lower code %02X not written (at %04X)\n", u->unit, code, pc);
    return 0;
}

/* ---- the run ---- */
static unsigned long vu_runs[2], vu_steps[2];

void vu_run(int unit, uint32_t addr)
{
    Vu u;
    memset(&u, 0, sizeof u);
    u.unit = unit;
    if (unit == 0) {
        u.vf = rr.vf; u.acc = &rr.vacc; u.vi = rr.vi; u.q = &rr.q; u.i = &rr.i;
        u.code = rr_vu_mem + 0x0000; u.code_mask = 0xFFF;
        u.data = rr_vu_mem + 0x4000; u.data_mask = 0xFF0;
    } else {
        u.vf = vu1_regs.vf; u.acc = &vu1_regs.acc; u.vi = vu1_regs.vi; u.q = &vu1_regs.q; u.i = &vu1_regs.i;
        u.code = rr_vu_mem + 0x8000; u.code_mask = 0x3FFF;
        u.data = rr_vu_mem + 0xC000; u.data_mask = 0x3FF0;
    }
    u.mac = u.vi[REG_MAC] & 0xFFFF;
    u.status = u.vi[REG_STATUS] & 0xFFF;
    u.clip = u.clip_latest = u.vi[REG_CLIP] & 0xFFFFFF;
    vu_runs[unit]++;

    uint32_t pc = addr & u.code_mask, branch_to = 0;
    int branch_pending = 0, end_pending = 0;
    for (unsigned long step = 0; step < MAX_STEPS; step++) {
        apply_q(&u);
        apply_flags(&u);
        uint32_t lower, upper;
        memcpy(&lower, u.code + pc, 4);
        memcpy(&upper, u.code + pc + 4, 4);
        uint32_t issue_before = u.cycle;
        Upper up;
        exec_upper(&u, upper, &up);          /* stalls on its operands, then reads them */
        if (u.cycle != issue_before) { apply_q(&u); apply_flags(&u); }
        uint32_t issue = u.cycle, target = 0;
        int branch = 0;
        if (BIT(upper, 31)) {                /* I bit: the lower word is the I register's value */
            *u.i = bitsf(lower);
        } else {
            branch = exec_lower(&u, lower, pc, &target);
        }
        commit_upper(&u, &up, issue);
        u.cycle++;
        vu_steps[unit]++;

        uint32_t next = (pc + 8) & u.code_mask;
        if (branch_pending) { next = branch_to & u.code_mask; branch_pending = 0; }
        if (branch) { branch_pending = 1; branch_to = target; }
        if (end_pending) { pc = next; break; }
        if (BIT(upper, 30)) end_pending = 1;  /* E bit: one more pair (the delay slot), then stop */
        pc = next;
        if (step + 1 == MAX_STEPS) printf("  vu%d: program at %04X did not end\n", unit, addr);
    }
    /* drain: every result and flag the program issued becomes visible */
    u.cycle += 64;
    apply_q(&u);
    apply_flags(&u);
    u.vi[REG_MAC] = u.mac;
    u.vi[REG_STATUS] = u.status;
    u.vi[REG_CLIP] = u.clip;
    u.vi[REG_TPC] = pc;
}

void vu_stats(void)
{
    printf("vu: VU0 %lu programs, %lu pairs; VU1 %lu programs, %lu pairs\n", vu_runs[0], vu_steps[0], vu_runs[1],
           vu_steps[1]);
}
