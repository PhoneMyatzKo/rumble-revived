/* Rumble Revived: the runtime's core (finding 006): the register file, guest memory and the
   dispatch from a guest address to its recompiled function. */
#include <stdio.h>
#include <stdlib.h>
#include "rr.h"

rr_ctx rr;
uint8_t *rr_ram;
static uint8_t rr_scratchpad[16 * 1024];
/* VU memories as the EE sees them (0x11000000-0x1100FFFF): VU0 micro 4 KB at 0x0000 and data
   4 KB at 0x4000 (each mirrored over its 16 KB window), VU1 micro 16 KB at 0x8000 and data
   16 KB at 0xC000. runtime/vu.c and runtime/vif.c use the same bytes (rr_vu_mem). */
uint8_t rr_vu_mem[0x10000];

struct rr_func { uint32_t addr; void (*fn)(void); };
extern const struct rr_func rr_funcs[];
extern const unsigned rr_func_count;

void (*rr_fatal_hook)(const char *msg);

void rr_fatal(const char *fmt, uint32_t a, uint32_t b)
{
    char msg[256];
    snprintf(msg, sizeof msg, fmt, a, b);
    if (rr_fatal_hook) rr_fatal_hook(msg);
    fprintf(stderr, "fatal: %s\n", msg);
    exit(1);
}

uint8_t *rr_ptr_slow(uint32_t a)
{
    if (a >= 0x70000000u && a < 0x70004000u)
        return rr_scratchpad + (a - 0x70000000u);
    if (a >= 0x11000000u && a < 0x11010000u) {
        uint32_t o = a - 0x11000000u;
        return rr_vu_mem + (o < 0x8000u ? (o & 0x4000u) | (o & 0xFFFu) : o);
    }
    /* kseg0/kseg1 and the uncached (0x2xxxxxxx) / accelerated (0x3xxxxxxx) views of RAM */
    uint32_t phys = a >= 0x80000000u ? a & 0x1fffffffu
                  : (a >= 0x20000000u && a < 0x40000000u) ? a & 0x0fffffffu : a;
    if (phys < 0x02000000u)
        return rr_ram + phys;
    return 0; /* MMIO, BIOS and unmapped: rr_io_read / rr_io_write */
}

void rr_call(uint32_t addr)
{
    unsigned lo = 0, hi = rr_func_count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (rr_funcs[mid].addr < addr) lo = mid + 1;
        else hi = mid;
    }
    if (lo < rr_func_count && rr_funcs[lo].addr == addr) {
        rr_funcs[lo].fn();
        return;
    }
    rr_fatal("call to %08X, no function starts there (ra %08X)", addr, (uint32_t)G(31));
}

void rr_unimplemented(uint32_t pc, uint32_t word)
{
    rr_fatal("untranslated instruction %08X at %08X", word, pc);
}

void rr_break(uint32_t pc, uint32_t code)
{
    rr_fatal("break %X at %08X", code, pc);
}

void rr_init(void)
{
    rr_ram = calloc(1, 0x02000000u);
    memset(&rr, 0, sizeof rr);
    rr.vf[0].f[3] = 1.0f;
}
