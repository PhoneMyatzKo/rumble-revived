/* Rumble Revived: the VIFs, VU0's and VU1's DMA front ends (finding 008).

   Written for Rumble Revived from the EE User's Manual (DMAC source chain mode, VIF codes, the
   UNPACK formats, mask and mode) with PCSX2 (GPL-3.0; Vif_Codes.cpp, Vif_Unpack.cpp) and
   Downhill Revived's port/hle/vif.c and dma.c (GPL-3.0-or-later) as references.

   A transfer to VIF0 or VIF1 runs at once when the game starts it (the probe's CHCR store):
   normal mode sends QWC quadwords from MADR; source chain mode follows the DMA tags from TADR
   (refe, cnt, next, ref, refs, call, ret, end; TTE sends each tag's upper half too). The VIF reads
   the words as VIF codes and their data: MPG loads microcode, UNPACK fills data memory (cycle,
   mask, mode, row and column registers), MSCAL/MSCALF/MSCNT start a VU0 microprogram (vu.c).
   VIF1 loads VU1's memories the same way; its MSCAL, DIRECT and the GS side are not run yet. */
#include <stdio.h>
#include <string.h>
#include "rr.h"
#include "vu.h"

enum { NOP = 0x00, STCYCL = 0x01, OFFSET = 0x02, BASE = 0x03, ITOP = 0x04, STMOD = 0x05, MSKPATH3 = 0x06,
       MARK = 0x07, FLUSHE = 0x10, FLUSH = 0x11, FLUSHA = 0x13, MSCAL = 0x14, MSCALF = 0x15, MSCNT = 0x17,
       STMASK = 0x20, STROW = 0x30, STCOL = 0x31, MPG = 0x4A, DIRECT = 0x50, DIRECTHL = 0x51 };

#define BUF_WORDS 1100  /* the largest UNPACK: 256 vectors of four 32-bit words; MPG: 512 words */

typedef struct {
    int unit;
    uint32_t code;             /* the command whose data is arriving */
    uint32_t need, have;       /* its data words, and how many arrived */
    int skipping;              /* DIRECT on VIF1: data not kept */
    uint32_t buf[BUF_WORDS];
    unsigned cl, wl, mode;
    uint32_t mask, row[4], col[4];
    uint32_t itop, base, offset, tops, top, dbf;
    uint32_t history[16], hpos[16], hneed[16], nhistory;  /* the last codes, for a desync report */
    uint32_t pos;                   /* words fed, mod 4: the place in the quadword */
} Vif;

static uint32_t dbg_chcr, dbg_tadr, dbg_tag[4], dbg_prev_tag[4], dbg_prev_tadr;
static uint32_t ring[128], ringn;  /* VIF1's last words; 0xEEEEEEEE marks a DMA tag */
static Vif vifs[2] = {{.unit = 0, .cl = 1, .wl = 1}, {.unit = 1, .cl = 1, .wl = 1}};
static unsigned long stat_mpg[2], stat_unpack[2], stat_mscal[2], stat_direct, stat_transfers[2];

static uint8_t *vu_data(int unit) { return rr_vu_mem + (unit ? 0xC000 : 0x4000); }
static uint8_t *vu_code(int unit) { return rr_vu_mem + (unit ? 0x8000 : 0x0000); }
static uint32_t data_qwords(int unit) { return unit ? 0x400 : 0x100; }
static uint32_t code_bytes(int unit) { return unit ? 0x4000 : 0x1000; }

/* ---- UNPACK ---- */
static uint32_t unpack_need(const Vif *v, uint32_t cmd, uint32_t num)
{
    unsigned vn = (cmd >> 2) & 3, vl = cmd & 3;
    unsigned bits = vl == 3 ? 16 : (32u >> vl) * (vn + 1);
    unsigned cl = v->cl ? v->cl : 1, wl = v->wl ? v->wl : 1;
    uint32_t in = wl <= cl ? num : (num / wl) * cl + (num % wl < cl ? num % wl : cl);
    return (in * bits + 31) / 32;
}

static void unpack(Vif *v)
{
    uint32_t cmd = (v->code >> 24) & 0x7F, num = (v->code >> 16) & 0xFF, imm = v->code & 0xFFFF;
    if (!num) num = 256;
    unsigned vn = (cmd >> 2) & 3, vl = cmd & 3, masked = cmd & 0x10, usn = (imm >> 14) & 1;
    unsigned cl = v->cl ? v->cl : 1, wl = v->wl ? v->wl : 1;
    uint32_t addr = imm & 0x3FF;
    if (v->unit == 1 && (imm & 0x8000)) addr += v->tops;   /* FLG: the double buffer */
    const uint8_t *src = (const uint8_t *)v->buf;
    uint32_t cursor = 0, limit = v->have * 4;
    uint8_t *mem = vu_data(v->unit);
    stat_unpack[v->unit]++;
    for (uint32_t n = 0; n < num; n++) {
        uint32_t k = n % wl, block = n / wl;
        uint32_t dst = (wl <= cl ? addr + block * cl + k : addr + n) % data_qwords(v->unit);
        int has_data = wl <= cl || k < cl;
        uint32_t d[4] = {0, 0, 0, 0};
        int written = 15;   /* fields the format writes (bit c = field c) */
        if (has_data) {
            if (vl == 3) {  /* V4-5: RGBA 5551 */
                uint16_t h = 0;
                if (cursor + 2 <= limit) memcpy(&h, src + cursor, 2);
                cursor += 2;
                d[0] = (h & 0x1F) << 3; d[1] = ((h >> 5) & 0x1F) << 3; d[2] = ((h >> 10) & 0x1F) << 3; d[3] = ((h >> 15) & 1) << 7;
            } else {
                unsigned size = 4u >> vl;
                uint32_t e[4] = {0, 0, 0, 0};
                for (unsigned c = 0; c <= vn; c++) {
                    uint32_t x = 0;
                    if (cursor + size <= limit) memcpy(&x, src + cursor, size);
                    cursor += size;
                    if (size == 2) x = usn ? (x & 0xFFFF) : (uint32_t)(int32_t)(int16_t)x;
                    else if (size == 1) x = usn ? (x & 0xFF) : (uint32_t)(int32_t)(int8_t)x;
                    e[c] = x;
                }
                switch (vn) {
                case 0: d[0] = d[1] = d[2] = d[3] = e[0]; break;           /* S: all four */
                case 1: d[0] = e[0]; d[1] = e[1]; d[2] = e[0]; d[3] = e[1]; break;  /* V2: x y x y */
                case 2: d[0] = e[0]; d[1] = e[1]; d[2] = e[2]; written = 7; break;  /* V3: w kept */
                default: memcpy(d, e, 16); break;
                }
            }
        }
        uint8_t *q = mem + dst * 16;
        unsigned mrow = k < 3 ? k : 3;
        for (int c = 0; c < 4; c++) {
            unsigned m = masked ? (v->mask >> ((mrow * 4 + c) * 2)) & 3 : 0;
            uint32_t value;
            if (m == 0) {
                if (!has_data || !(written >> c & 1)) continue;
                value = d[c];
                if (v->mode == 1) value += v->row[c];
                else if (v->mode == 2) { v->row[c] += value; value = v->row[c]; }
            } else if (m == 1) value = v->row[c];
            else if (m == 2) value = v->col[mrow];
            else continue;   /* write-protected */
            memcpy(q + 4 * c, &value, 4);
        }
    }
}

/* ---- commands ---- */
static void mscal(Vif *v, uint32_t addr)
{
    stat_mscal[v->unit]++;
    if (v->unit == 0) { vu_run(0, addr); return; }
    /* VIF1: the double buffer turns over; VU1 itself is not run yet (no GS output) */
    v->top = v->tops;
    v->dbf ^= 1;
    v->tops = v->dbf ? v->base + v->offset : v->base;
}

static void command_done(Vif *v)
{
    uint32_t cmd = (v->code >> 24) & 0x7F, imm = v->code & 0xFFFF;
    if (cmd == STMASK) v->mask = v->buf[0];
    else if (cmd == STROW) memcpy(v->row, v->buf, 16);
    else if (cmd == STCOL) memcpy(v->col, v->buf, 16);
    else if (cmd == MPG) {
        uint32_t at = (imm * 8) % code_bytes(v->unit);
        for (uint32_t k = 0; k < v->have; k++) {
            memcpy(vu_code(v->unit) + at, &v->buf[k], 4);
            at = (at + 4) % code_bytes(v->unit);
        }
        stat_mpg[v->unit]++;
    } else if ((cmd & 0x60) == 0x60) unpack(v);
    v->need = v->have = 0;
    v->skipping = 0;
}

static void vif_word(Vif *v, uint32_t w)
{
    if (v->unit == 1) ring[ringn++ & 127] = w;
    v->pos = (v->pos + 1) & 3;   /* now the place after this word */
    if (v->need) {
        if (!v->have) v->hneed[(v->nhistory - 1) & 15] = v->need;
        if (!v->skipping && v->have < BUF_WORDS) v->buf[v->have] = w;
        v->have++;
        if (v->have == v->need) command_done(v);
        return;
    }
    v->hpos[v->nhistory & 15] = (v->pos + 3) & 3;  /* this word's place */
    v->hneed[v->nhistory & 15] = 0;
    v->history[v->nhistory++ & 15] = w;
    v->code = w;
    uint32_t cmd = (w >> 24) & 0x7F, num = (w >> 16) & 0xFF, imm = w & 0xFFFF;
    switch (cmd) {
    case NOP: case MSKPATH3: case MARK: case FLUSHE: case FLUSH: case FLUSHA: return;
    case STCYCL: v->cl = imm & 0xFF; v->wl = (imm >> 8) & 0xFF; return;
    case OFFSET: v->offset = imm & 0x3FF; v->dbf = 0; v->tops = v->base; return;
    case BASE: v->base = imm & 0x3FF; return;
    case ITOP: v->itop = imm & 0x3FF; return;
    case STMOD: v->mode = imm & 3; return;
    case MSCAL: case MSCALF: mscal(v, imm * 8); return;
    case MSCNT: mscal(v, v->unit ? 0 : rr.vi[26] * 8); return;
    case STMASK: v->need = 1; return;
    case STROW: case STCOL: v->need = 4; return;
    case MPG: v->need = (num ? num : 256) * 2; return;
    case DIRECT: case DIRECTHL:
        if (v->unit == 1) {
            v->need = (imm ? imm : 65536) * 4; v->skipping = 1; stat_direct++;
            return;
        }
        break;
    default:
        if ((cmd & 0x60) == 0x60) { v->need = unpack_need(v, cmd, num ? num : 256); if (!v->need) unpack(v); return; }
    }
    static int unknown;
    if (unknown++ < 4) {
        printf("  vif%d: code %08X not known; codes before it:", v->unit, w);
        for (uint32_t k = 16; k > 1; k--) {
            uint32_t j = (v->nhistory - k) & 15;
            printf(" %08X@%u", v->history[j], v->hpos[j]);
            if (v->hneed[j]) printf("+%u", v->hneed[j]);
        }
        printf("\n");
        printf("    last words:");
        for (uint32_t k = 96; k > 0; k--) printf("%s%08X", (k % 8) ? " " : "\n     ", ring[(ringn - k) & 127]);
        printf("\n");
        printf("    dma: CHCR %08X, tag at %08X: %08X %08X %08X %08X; tag before at %08X: %08X %08X %08X %08X\n",
               dbg_chcr, dbg_tadr, dbg_tag[0], dbg_tag[1], dbg_tag[2], dbg_tag[3], dbg_prev_tadr, dbg_prev_tag[0],
               dbg_prev_tag[1], dbg_prev_tag[2], dbg_prev_tag[3]);
    }
}

static void vif_qwords(Vif *v, uint32_t addr, uint32_t qwc)
{
    for (uint32_t q = 0; q < qwc; q++) {
        uint32_t a = addr + q * 16;
        for (int k = 0; k < 4; k++) vif_word(v, rr_lw(a + 4 * k));
    }
}

/* ---- the DMA side ---- */
static uint32_t dma_addr(uint32_t a)
{
    return a & 0x80000000u ? 0x70000000u | (a & 0x3FF0) : a & 0x01FFFFF0u;
}

void vif_dma(int channel, uint32_t *regs)
{
    Vif *v = &vifs[channel];
    uint32_t chcr = regs[0];
    stat_transfers[channel]++;
    if (channel == 1 && !(chcr & 1)) return;   /* VIF1 to memory: nothing to read back yet */
    if ((chcr & 0xC) == 0) {                   /* normal */
        vif_qwords(v, dma_addr(regs[4]), regs[8] & 0xFFFF);
        regs[4] += (regs[8] & 0xFFFF) * 16;
        regs[8] = 0;
        return;
    }
    if ((chcr & 0xC) != 4) { printf("  dma VIF%d: mode %X not written\n", channel, (chcr >> 2) & 3); return; }
    uint32_t tadr = regs[12], stack[2];
    int asp = 0, tte = (chcr >> 6) & 1, tie = (chcr >> 7) & 1;
    for (int guard = 0; guard < 100000; guard++) {
        uint32_t t = dma_addr(tadr);
        uint32_t lo = rr_lw(t), hi = rr_lw(t + 4);
        uint32_t qwc = lo & 0xFFFF, id = (lo >> 28) & 7, irq = lo >> 31, addr = hi;
        memcpy(dbg_prev_tag, dbg_tag, 16); dbg_prev_tadr = dbg_tadr;
        dbg_chcr = chcr; dbg_tadr = tadr;
        for (int k = 0; k < 4; k++) dbg_tag[k] = rr_lw(t + 4 * k);
        if (channel == 1) { ring[ringn++ & 127] = 0xEEEEEEEEu; ring[ringn++ & 127] = tadr; ring[ringn++ & 127] = lo; }
        regs[0] = (regs[0] & 0xFFFF) | (lo & 0xFFFF0000u);
        if (tte) { v->pos = 2; vif_word(v, rr_lw(t + 8)); vif_word(v, rr_lw(t + 12)); }  /* words 2-3 of the tag */
        uint32_t data = t + 16, next = 0;
        int end = 0;
        switch (id) {
        case 0: data = dma_addr(addr); end = 1; break;                       /* refe */
        case 1: next = tadr + 16 + qwc * 16; break;                          /* cnt */
        case 2: next = addr; break;                                          /* next */
        case 3: case 4: data = dma_addr(addr); next = tadr + 16; break;      /* ref, refs */
        case 5:                                                              /* call */
            if (asp < 2) stack[asp++] = tadr + 16 + qwc * 16;
            next = addr;
            break;
        case 6:                                                              /* ret */
            if (asp) next = stack[--asp];
            else end = 1;
            break;
        case 7: end = 1; break;                                              /* end */
        }
        vif_qwords(v, data, qwc);
        if (id == 0 || id == 3 || id == 4) regs[4] = addr + qwc * 16;
        else regs[4] = tadr + 16 + qwc * 16;
        if (end || (tie && irq)) { regs[12] = id == 7 || id == 6 ? tadr + 16 + qwc * 16 : tadr; break; }
        tadr = next;
        regs[12] = tadr;
    }
    regs[8] = 0;
}

void vif_stats(void)
{
    printf("vif: VIF0 %lu transfers, %lu MPG, %lu UNPACK, %lu MSCAL; VIF1 %lu transfers, %lu MPG, %lu UNPACK, "
           "%lu MSCAL, %lu DIRECT\n", stat_transfers[0], stat_mpg[0], stat_unpack[0], stat_mscal[0], stat_transfers[1],
           stat_mpg[1], stat_unpack[1], stat_mscal[1], stat_direct);
}
