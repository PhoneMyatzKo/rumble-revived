/* Boot probe (finding 006): runs the recompiled game from its entry on the kernel HLE
   (kernel.c) and the IOP HLE (hle_*.c), and logs every other syscall, COP0 read and hardware
   access until the first thing the port must still provide. A measuring tool, not the port.

   usage: boot_probe disc/SLUS_201.74
   RR_DISC=image   the disc (.bin/.cue's .bin or .iso)
   RR_FIELDS=N     stop after N fields (default 3600, a minute)
   RR_AUTOPAD=1    press START and CROSS now and then
   RR_KLOG=1       thread switches
   RR_PEEK=a,b     guest words to show at the end */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "rr.h"
#include "kernel.h"
#include "vu.h"

void rr_init(void);
extern void (*rr_fatal_hook)(const char *msg);
void F__start(void);
void hle_audio_init(void);
void hle_pad_init(void);
void hle_pad_vsync(void);
void hle_pad_set_buttons(uint16_t buttons);
void hle_mc_init(void);
void hle_cdvd_init(void);

static unsigned long io_reads, io_writes, syscalls, intc_polls;
static uint32_t count;
static uint32_t heap_end;
static unsigned long max_fields = 3600;
static volatile unsigned long watch_hits[0x100000 / 4];  /* entries by function since the last field, RR_TRACE only */

#define MAX_IO 4000000ul
#define MAX_LOG 60
#define MAX_SYSCALL_LOG 3000

static void probe_stop(void) { kernel_stop(); }

static void on_fatal(const char *msg)
{
    printf("STOP: %s\n", msg);
    probe_stop();
}

static const char *region(uint32_t a)
{
    if (a >= 0x10000000u && a < 0x10001000u) return "timers";
    if (a >= 0x10002000u && a < 0x10003000u) return "IPU";
    if (a >= 0x10003000u && a < 0x10004000u) return "GIF";
    if (a >= 0x10003800u && a < 0x10004000u) return "VIF0";
    if (a >= 0x10004000u && a < 0x10006000u) return "VIF FIFO";
    if (a >= 0x10007000u && a < 0x10008000u) return "IPU FIFO";
    if (a >= 0x10008000u && a < 0x1000F000u) return "DMAC channels";
    if (a >= 0x1000E000u && a < 0x1000F000u) return "DMAC";
    if (a >= 0x1000F000u && a < 0x10010000u) return "INTC/SIF/DMAC enable";
    if (a >= 0x11000000u && a < 0x11010000u) return "VU0/VU1 memory";
    if (a >= 0x12000000u && a < 0x12002000u) return "GS privileged";
    if (a >= 0x1FC00000u && a < 0x20000000u) return "BIOS";
    return "?";
}

#define INTC_STAT 0x1000F000u

/* Where a stuck loop spends its time: kernel calls and INTC_STAT polls by return address. */
#define HOT 256
static struct { uint32_t ra, what; unsigned long n; } hot[HOT];
static int late(void) { return kernel_fields > max_fields / 2; }
static void hot_count(uint32_t what, uint32_t ra)
{
    for (int i = 0; i < HOT; i++) {
        if (hot[i].n && hot[i].ra == ra && hot[i].what == what) { hot[i].n++; return; }
        if (!hot[i].n) { hot[i].ra = ra; hot[i].what = what; hot[i].n = 1; return; }
    }
}
/* A rough backtrace: words on the guest stack that point into the code, after an instruction
   that could be a jal (so a saved $ra, or a stale one). */
static void stack_print(void)
{
    uint32_t sp = GW(29);
    int shown = 0;
    printf("stack from %08X (ra %08X):", sp, (uint32_t)G(31));
    for (uint32_t a = sp; a < sp + 0x800 && a < 0x02000000u && shown < 24; a += 4) {
        uint32_t w = rr_lw(a);
        if (w >= 0x100008u && w < 0x1D7BB4u && !(w & 3) && (rr_lw(w - 8) >> 26) == 3) {
            printf(" %08X", w);
            shown++;
        }
    }
    printf("\n");
}

static void hot_print(void)
{
    stack_print();
    printf("hot spots (syscall number, or a hardware address read; syscalls and INTC_STAT polls\n"
           "only in the last half of the run):\n");
    for (int i = 0; i < HOT && hot[i].n; i++)
        if (hot[i].n >= 100)
        printf("  %8lu x %08X from ra %08X\n", hot[i].n, hot[i].what, hot[i].ra);
}

#ifdef RR_TRACE
/* RR_TRACE_FIELD=N: the functions called during field N, in first-call order, with counts. */
static unsigned long trace_field = ~0ul;
#define TRACE_MAX 4096
static struct { uint32_t addr; unsigned long n; } traced[TRACE_MAX];
static int ntraced;
/* RR_TRACE_FIELD=new: instead, the field each function first ran in (functions new after boot). */
static int trace_new;
static unsigned long *first_field;  /* by (addr - 0x100000) / 4 */
void rr_trace_enter(uint32_t addr)
{
    watch_hits[((addr - 0x100000u) / 4) & 0x3FFFF]++;
    if (trace_new) {
        if (!first_field) first_field = calloc(0x100000 / 4 * 2, sizeof *first_field);
        unsigned long *f = &first_field[((addr - 0x100000u) / 4) & 0x7FFFF];
        if (!*f) *f = kernel_fields + 1;
        return;
    }
    if (kernel_fields != trace_field) return;
    for (int i = 0; i < ntraced; i++)
        if (traced[i].addr == addr) { traced[i].n++; return; }
    if (ntraced < TRACE_MAX) { traced[ntraced].addr = addr; traced[ntraced++].n = 1; }
}
static void trace_print(void)
{
    if (trace_new) {
        /* in order of first run */
        printf("functions by the field they first ran in (after field 1):\n");
        for (uint32_t i = 0; first_field && i < 0x100000 / 4 * 2; i++)
            if (first_field[i] > 2) printf("  field %6lu: %08X\n", first_field[i] - 1, 0x100000u + i * 4);
        return;
    }
    printf("calls in field %lu (%d functions):\n", trace_field, ntraced);
    for (int i = 0; i < ntraced; i++) printf("  %08X x%lu\n", traced[i].addr, traced[i].n);
}
#endif

/* RR_AUTOPAD=1: every 240 fields press START, then CROSS later, for 8 fields each. */
static int autopad;

/* GS CSR: FIELD (bit 13) flips every field, VSINT (bit 3) rises at each VBLANK */
#define GS_CSR 0x12001000u
static uint32_t gs_csr_live;

/* the kernel's VBLANK, the hardware side */
void host_vblank(void)
{
    gs_csr_live = ((gs_csr_live ^ 0x2000) & 0x2000) | 8;
    if (autopad) {
        unsigned long t = kernel_fields % 240;
        uint16_t b = t >= 100 && t < 108 ? 0x0008 : t >= 220 && t < 228 ? 0x4000 : 0;
        static uint16_t last;
        if (b && !last) printf("  pad: press %s (field %lu)\n", b == 8 ? "START" : "CROSS", kernel_fields);
        last = b;
        hle_pad_set_buttons(b);
    }
    hle_pad_vsync();
#ifdef RR_TRACE
    memset((void *)watch_hits, 0, sizeof watch_hits);
#endif
    if (kernel_fields >= max_fields) {
        printf("STOP: %lu fields (RR_FIELDS)\n", kernel_fields);
        probe_stop();
    }
}

/* The EE's registers (0x10000000-0x1000FFFF) and the GS privileged registers keep what the game
   writes, so a read gives back the last write. DMA: a channel started (CHCR.STR, bit 8) finishes
   at once: STR drops and the channel's D_STAT bit rises. Nothing is transferred yet; the probe
   counts the starts per channel. D_STAT: writing 1 clears a status bit (0-15), toggles a mask
   bit (16-31). */
#define D_STAT 0x1000E010u
static uint32_t ee_regs[0x10000 / 4];
static uint64_t gs_priv[0x2000 / 8];
static const uint32_t chcr[10] = {0x10008000, 0x10009000, 0x1000A000, 0x1000B000, 0x1000B400,
                                  0x1000C000, 0x1000C400, 0x1000C800, 0x1000D000, 0x1000D400};
static const char *const chname[10] = {"VIF0", "VIF1", "GIF", "fromIPU", "toIPU",
                                       "SIF0", "SIF1", "SIF2", "fromSPR", "toSPR"};
static unsigned long dma_starts[10];

static int store_read(uint32_t a, uint64_t *v)
{
    if (a >= 0x10005000u && a < 0x10006000u) { *v = 0; return 1; }  /* VIF1 FIFO: no GS to read back */
    if (a >= 0x10000000u && a < 0x10010000u) {
        uint32_t i = (a - 0x10000000u) / 4;
        *v = ee_regs[i] | (i + 1 < 0x4000 ? (uint64_t)ee_regs[i + 1] << 32 : 0);
        /* VIF1_STAT while the GS bus runs backwards (BUSDIR = 1, a local-to-host image transfer):
           FDR and a full FIFO, so sceGsExecStoreImage reads its quadwords (zeros, no GS yet) */
        if (a == 0x10003C00u && (gs_priv[0x1040 / 8] & 1)) *v |= 0x10800000u;
        return 1;
    }
    if (a == GS_CSR) { *v = (gs_priv[0x1000 / 8] & ~0x2008ull) | gs_csr_live; return 1; }
    if (a >= 0x12000000u && a < 0x12002000u) { *v = gs_priv[(a - 0x12000000u) / 8]; return 1; }
    return 0;
}

static void store_write(uint32_t a, uint64_t v, int size)
{
    if (a >= 0x10000000u && a < 0x10010000u) {
        uint32_t i = (a - 0x10000000u) / 4;
        if (a == D_STAT) {
            ee_regs[i] = (ee_regs[i] & ~((uint32_t)v & 0xFFFFu)) ^ ((uint32_t)v & 0xFFFF0000u);
            return;
        }
        ee_regs[i] = (uint32_t)v;
        if (size >= 8 && i + 1 < 0x4000) ee_regs[i + 1] = (uint32_t)(v >> 32);
        for (int c = 0; c < 10; c++)
            if (a == chcr[c] && (v & 0x100)) {
                if (c <= 1) vif_dma(c, &ee_regs[i]);  /* VIF0/VIF1: the transfer runs now (vif.c) */
                ee_regs[i] &= ~0x100u;
                ee_regs[(D_STAT - 0x10000000u) / 4] |= 1u << c;
                kernel_dmac_raise(c);
                if (dma_starts[c]++ < 3)
                    printf("  dma %s: %s, %08X, qwc %u (finishes at once)\n", chname[c],
                           (v & 0xC) == 4 ? "chain" : (v & 0xC) == 8 ? "interleave" : "normal",
                           ee_regs[i + 4], ee_regs[i + 8] & 0xFFFF);
            }
        return;
    }
    if (a == GS_CSR) gs_csr_live &= ~(uint32_t)(v & 8);  /* writing 1 clears VSINT */
    if (a >= 0x12000000u && a < 0x12002000u) gs_priv[(a - 0x12000000u) / 8] = v;
}

uint64_t rr_io_read(uint32_t a, int size)
{
    if (a == INTC_STAT) {
        intc_polls++;
        if (late()) hot_count(INTC_STAT, (uint32_t)G(31));
        return kernel_intc_read();
    }
    if (++io_reads <= MAX_LOG)
        printf("  io read%-3d %08X (%s) from ra %08X\n", size * 8, a, region(a), (uint32_t)G(31));
    hot_count(a, (uint32_t)G(31));
    if (io_reads > MAX_IO) {
        printf("STOP: %lu hardware reads; last %08X (%s): the game is waiting on hardware\n",
               io_reads, a, region(a));
        probe_stop();
    }
    if ((io_reads & 63) == 0) kernel_poll();  /* a hardware wait lets time pass */
    uint64_t v = 0;
    store_read(a, &v);
    return size >= 8 ? v : v & 0xFFFFFFFFu;
}

void rr_io_write(uint32_t a, uint64_t v, int size)
{
    if (a == INTC_STAT) { kernel_intc_write((uint32_t)v); return; }
    if (++io_writes <= MAX_LOG)
        printf("  io write%-2d %08X (%s) = %llX from ra %08X\n", size * 8, a, region(a),
               (unsigned long long)v, (uint32_t)G(31));
    store_write(a, v, size);
}

uint32_t rr_mfc0(int reg)
{
    if (reg == 9) return (uint32_t)kernel_clock + (count += 100); /* Count */
    return 0;
}

void rr_ei(void) {}
void rr_di(void) {}

void rr_vcallms(uint32_t addr)
{
    vu_run(0, addr);  /* the EE waits for VU0 at its next COP2 use; here VU0 finishes at once */
}

static const char *syscall_name(int n)
{
    switch (n) {
    case 0x01: return "ResetEE";
    case 0x02: return "SetGsCrt";
    case 0x10: return "AddIntcHandler";
    case 0x11: return "RemoveIntcHandler";
    case 0x12: return "AddDmacHandler";
    case 0x13: return "RemoveDmacHandler";
    case 0x14: case 0x1A: return "EnableIntc";
    case 0x15: case 0x1B: return "DisableIntc";
    case 0x16: case 0x1C: return "EnableDmac";
    case 0x17: case 0x1D: return "DisableDmac";
    case 0x18: case 0x1E: return "SetAlarm";
    case 0x19: case 0x1F: return "ReleaseAlarm";
    case 0x20: return "CreateThread";
    case 0x21: return "DeleteThread";
    case 0x22: return "StartThread";
    case 0x23: return "ExitThread";
    case 0x24: return "ExitDeleteThread";
    case 0x25: case 0x26: return "TerminateThread";
    case 0x29: case 0x2A: return "ChangeThreadPriority";
    case 0x2B: case 0x2C: return "RotateThreadReadyQueue";
    case 0x2D: case 0x2E: return "ReleaseWaitThread";
    case 0x2F: return "GetThreadId";
    case 0x30: case 0x31: return "ReferThreadStatus";
    case 0x32: return "SleepThread";
    case 0x33: case 0x34: return "WakeupThread";
    case 0x35: case 0x36: return "CancelWakeupThread";
    case 0x37: case 0x38: return "SuspendThread";
    case 0x39: case 0x3A: return "ResumeThread";
    case 0x3C: return "SetupThread";
    case 0x3D: return "SetupHeap";
    case 0x3E: return "EndOfHeap";
    case 0x40: return "CreateSema";
    case 0x41: return "DeleteSema";
    case 0x42: return "SignalSema";
    case 0x43: return "iSignalSema";
    case 0x44: return "WaitSema";
    case 0x45: case 0x46: return "PollSema";
    case 0x47: case 0x48: return "ReferSemaStatus";
    case 0x64: case 0x68: return "FlushCache";
    case 0x70: return "GsGetIMR";
    case 0x71: return "GsPutIMR";
    case 0x73: return "SetVSyncFlag";
    case 0x76: return "SifDmaStat";
    case 0x77: return "SifSetDma";
    case 0x78: return "SifSetDChain";
    case 0x79: return "SifSetReg";
    case 0x7A: return "SifGetReg";
    case 0x7C: return "Deci2Call";
    case 0x7F: return "GetMemorySize";
    }
    return 0;
}

/* The syscalls that are not the kernel's (kernel.c): the machine, the heap, SIF. */
static int other_syscall(int n, int32_t *ret)
{
    static int next_id = 1;
    switch (n) {
    case 0x01: case 0x02: case 0x64: case 0x68: case 0x73: case 0x78: case 0x79: *ret = 0; return 1;
    case 0x3C: /* SetupThread(gp, stack, size, args, root): returns the stack pointer */
        *ret = (int32_t)(GW(5) == 0xFFFFFFFFu ? 0x02000000u - 0x10u : GW(5) + GW(6) - 0x10u);
        kernel_main_stack(GW(5) == 0xFFFFFFFFu ? 0x02000000u - GW(6) : GW(5), GW(6));
        return 1;
    case 0x3D: /* SetupHeap(start, size): returns the end of the heap */
        heap_end = GW(5) == 0xFFFFFFFFu ? 0x02000000u - 0x10000u : GW(4) + GW(5);
        *ret = (int32_t)heap_end;
        return 1;
    case 0x3E: *ret = (int32_t)heap_end; return 1;
    case 0x70: case 0x71: *ret = 0; return 1;  /* GsGetIMR, GsPutIMR */
    case 0x76: *ret = -1; return 1;            /* SifDmaStat: every transfer already done */
    case 0x77: *ret = next_id++; return 1;     /* SifSetDma */
    case 0x7A: /* SifGetReg: reg 4 = SMFLAG: SIFINIT | CMDINIT | BOOTEND, the IOP has booted;
                  SUBADDR: its command buffer */
        *ret = GW(4) == 4 ? 0x70000 : GW(4) == 0x80000000u ? 0x1000 : 0;
        return 1;
    case 0x7C: *ret = -1; return 1;  /* Deci2Call: no debugger, so libc's TTY is off */
    case 0x7F: *ret = 0x02000000; return 1;
    }
    return 0;
}

void rr_syscall(void)
{
    int32_t n = (int32_t)GW(3);
    n = n < 0 ? -n : n;
    syscalls++;
    if (late()) hot_count((uint32_t)n, (uint32_t)G(31));
    kernel_poll();
    uint32_t a0 = GW(4), a1 = GW(5), ra = (uint32_t)G(31);
    if (n == 0x77) { /* SifSetDma(list, count): show each SIF command packet */
        for (uint32_t k = 0; k < GW(5); k++) {
            uint32_t d = GW(4) + 16 * k, src = rr_lw(d), dst = rr_lw(d + 4), size = rr_lw(d + 8);
            uint32_t cid = rr_lw(src + 8);
            printf("  SIF dma %u bytes %08X -> IOP %08X: command %08X, words %08X %08X %08X %08X\n", size, src, dst,
                   cid, rr_lw(src + 16), rr_lw(src + 20), rr_lw(src + 24), rr_lw(src + 28));
        }
    }
    int32_t ret;
    if (other_syscall(n, &ret)) G(2) = SX32((uint32_t)ret);
    else if (!kernel_syscall(n)) {
        printf("STOP: syscall 0x%X (a0 %08X a1 %08X) from ra %08X: first kernel call the HLE needs\n", n, a0, a1, ra);
        probe_stop();
    }
    /* the log: the first calls, repeats of one call site shown three times */
    static uint32_t last_ra;
    static int last_n, repeats;
    static unsigned long logged;
    if (n == last_n && ra == last_ra) { if (++repeats == 3) printf("  ... (repeats)\n"); if (repeats >= 3) return; }
    else { last_n = n; last_ra = ra; repeats = 0; }
    if (logged++ < MAX_SYSCALL_LOG) {
        const char *name = syscall_name(n);
        printf("  syscall %-22s 0x%02X (a0 %08X a1 %08X) -> %d   ra %08X\n", name ? name : "?", n, a0, a1,
               (int32_t)GW(2), ra);
    }
}

/* A watchdog on a host thread: progress every 5 s of wall time; when no field has come for
   15 s the game spins somewhere without kernel calls, so the hot spots are printed and the run
   ends. Reads the probe's counters from another thread: rough, for diagnosis only. */
static DWORD WINAPI watchdog(void *unused)
{
    (void)unused;
    unsigned long last_fields = ~0ul;
    int still = 0;
    for (;;) {
        Sleep(5000);
        printf("  watch: field %lu, syscalls %lu, hardware reads %lu, INTC_STAT reads %lu\n", kernel_fields, syscalls,
               io_reads, intc_polls);
        still = kernel_fields == last_fields ? still + 1 : 0;
        last_fields = kernel_fields;
        if (still == 3) {
            printf("STOP: no field for 15 s: a spin without kernel calls\n");
            printf("  registers now: ra %08X sp %08X a0 %08X s0-s4 %08X %08X %08X %08X %08X\n", GW(31), GW(29), GW(4),
                   GW(16), GW(17), GW(18), GW(19), GW(20));
            for (int i = 0; i < 32; i += 4)
                printf("  f%-2d %-14g %-14g %-14g %-14g\n", i, rr.fpr[i].f, rr.fpr[i + 1].f, rr.fpr[i + 2].f, rr.fpr[i + 3].f);
            /* RR_WATCH_DUMP=1: the object at $s4 (and its pointers at +8, +160) as floats */
            if (getenv("RR_WATCH_DUMP")) {
                uint32_t bases[3] = {GW(20), rr_lw(GW(20) + 8), rr_lw(GW(20) + 160)};
                for (int b = 0; b < 3; b++) {
                    if (bases[b] < 0x100000u || bases[b] >= 0x02000000u) continue;
                    printf("  object %08X:\n", bases[b]);
                    for (uint32_t o = 0; o < 192; o += 16) {
                        printf("   +%3u", o);
                        for (int k = 0; k < 4; k++) {
                            uint32_t w = rr_lw(bases[b] + o + 4 * k);
                            float fv; memcpy(&fv, &w, 4);
                            printf(" %08X(%g)", w, fv);
                        }
                        printf("\n");
                    }
                }
            }
            for (int i = 0; i < HOT && hot[i].n; i++)
                if (hot[i].n >= 100) printf("  %8lu x %08X from ra %08X\n", hot[i].n, hot[i].what, hot[i].ra);
#ifdef RR_TRACE
            printf("functions entered most since the last field:\n");
            for (int k = 0; k < 20; k++) {
                unsigned long best = 0; int bi = -1;
                for (int i = 0; i < 0x100000 / 4; i++) if (watch_hits[i] > best) best = watch_hits[i], bi = i;
                if (bi < 0) break;
                printf("  %08X x%lu\n", 0x100000u + bi * 4, best);
                watch_hits[bi] = 0;
            }
#endif
            fflush(stdout);
            ExitProcess(3);
        }
    }
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: boot_probe SLUS_201.74\n"); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    rr_init();
    rr_fatal_hook = on_fatal;
    autopad = getenv("RR_AUTOPAD") != 0;
    if (getenv("RR_FIELDS")) max_fields = strtoul(getenv("RR_FIELDS"), 0, 0);
#ifdef RR_TRACE
    if (getenv("RR_TRACE_FIELD") && !strcmp(getenv("RR_TRACE_FIELD"), "new")) trace_new = 1;
    else if (getenv("RR_TRACE_FIELD")) trace_field = strtoul(getenv("RR_TRACE_FIELD"), 0, 0);
#endif
    hle_audio_init();
    hle_pad_init();
    hle_mc_init();
    hle_cdvd_init();
    fseek(f, 0x100, SEEK_SET);
    if (fread(rr_ram + 0x100000, 1, 0xEEF80, f) != 0xEEF80) { fprintf(stderr, "short read\n"); return 1; }
    fclose(f);
    setvbuf(stdout, 0, _IONBF, 0);
    printf("boot: entry 00100008\n");
    CreateThread(NULL, 0, watchdog, NULL, 0, NULL);
    kernel_run(F__start);
    hot_print();
    kernel_dump();
    vu_stats();
    vif_stats();
#ifdef RR_TRACE
    trace_print();
#endif
    for (const char *p = getenv("RR_PEEK"); p && *p;) {
        char *end;
        uint32_t a = (uint32_t)strtoul(p, &end, 16);
        if (end == p) break;
        printf("peek %08X: %08X\n", a, rr_lw(a & ~3u));
        p = *end == ',' ? end + 1 : end;
    }
    printf("syscalls %lu, hardware reads %lu, writes %lu, INTC_STAT reads %lu, fields %lu, interrupts %lu\n",
           syscalls, io_reads, io_writes, intc_polls, kernel_fields, kernel_interrupts);
    return 0;
}
