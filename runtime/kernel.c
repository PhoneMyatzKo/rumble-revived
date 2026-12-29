/* Rumble Revived: the EE kernel: threads, semaphores, alarms, interrupt handlers (finding 007).

   Adapted from Downhill Revived's port/hle/kernel.c (Copyright the Downhill Revived authors,
   GPL-3.0-or-later): the thread and semaphore model, the scheduler (pick, reschedule, block),
   the alarm and handler tables and the idle loop are theirs. Changed here: guest functions are
   called through rr_call on the recompiled register file `rr`; the clock is virtual (time jumps
   to the next event whenever the game only waits), so a run is the same every time.

   PS2 threads are Windows fibers, so exactly one runs at a time and switches happen only where
   the PS2 kernel would make them: a thread blocks (WaitSema, SleepThread), one of higher priority
   becomes ready, or an interrupt readies one. Interrupts (VBLANK, alarms, DMA ends) are delivered
   at kernel entries, at INTC_STAT reads and while every thread waits. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setjmp.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "rr.h"
#include "kernel.h"

uint64_t kernel_clock;
unsigned long kernel_fields, kernel_interrupts;
static uint64_t next_vsync = KERNEL_VSYNC_CYCLES;

/* Sony's kernel error codes */
#define KE_ERROR (-1)
#define KE_SEMA_ZERO (-419)
#define KE_RELEASE_WAIT (-418)
#define KE_UNKNOWN_THID (-407)
#define KE_UNKNOWN_SEMID (-408)
#define KE_DORMANT (-413)
#define KE_NOT_WAIT (-415)

/* ---- registers: what a thread switch keeps (VU0 is shared, as on the PS2) ---- */
#define CPU_REGS offsetof(rr_ctx, vf)
typedef struct { unsigned char b[CPU_REGS]; } Registers;
static void save_registers(Registers *r) { memcpy(r->b, &rr, CPU_REGS); }
static void load_registers(const Registers *r) { memcpy(&rr, r->b, CPU_REGS); }

/* ---- threads ---- */
enum { TS_RUN = 1, TS_READY = 2, TS_WAIT = 4, TS_SUSPEND = 8, TS_DORMANT = 0x10 };
enum { WAIT_NONE, WAIT_SLEEP, WAIT_SEMA };

/* the game's thread parameter block (CreateThread, ReferThreadStatus), 48 bytes */
enum { TP_STATUS = 0, TP_ENTRY = 4, TP_STACK = 8, TP_STACK_SIZE = 12, TP_GP = 16, TP_INIT_PRIORITY = 20,
       TP_CURRENT_PRIORITY = 24, TP_ATTR = 28, TP_OPTION = 32, TP_WAIT_TYPE = 36, TP_WAIT_ID = 40,
       TP_WAKEUP_COUNT = 44 };

typedef struct {
    int used, status, priority, init_priority;
    uint32_t entry, stack, stack_size, gp, attr, option, arg;
    int wait, wait_id, wait_result, wakeup_count;
    int64_t order;  /* place in its priority's ready queue */
    void *fiber, *dead_fiber;
    Registers regs;
} Thread;

#define MAX_THREADS 256
static Thread threads[MAX_THREADS];
static Thread *current;  /* NULL while the idle loop runs */
static void *idle_fiber;
static int64_t order_back = 1, order_front = 0;
static int in_interrupt;
static void (*root_function)(void);
static int stopped;
static jmp_buf idle_stop;
static int klog;  /* RR_KLOG=1: thread switches and creations */

#define NATIVE_STACK (16u << 20)  /* recompiled code recurses on the host stack */

static int thread_id(Thread *t) { return (int)(t - threads); }

static Thread *thread_of(int id)
{
    if (id == 0) return current;  /* TH_SELF */
    if (id <= 0 || id >= MAX_THREADS || !threads[id].used) return NULL;
    return &threads[id];
}

static void make_ready(Thread *t, int front)
{
    t->status = TS_READY;
    t->wait = WAIT_NONE;
    t->order = front ? order_front-- : order_back++;
}

/* The ready thread that should run: lowest priority number, then queue order. */
static Thread *pick(void)
{
    Thread *best = NULL;
    for (int i = 1; i < MAX_THREADS; i++) {
        Thread *t = &threads[i];
        if (t->used && t->status == TS_READY
            && (!best || t->priority < best->priority || (t->priority == best->priority && t->order < best->order)))
            best = t;
    }
    return best;
}

static void run_thread(Thread *t)
{
    if (klog && t != current) printf("  kernel: run thread %d (field %lu)\n", thread_id(t), kernel_fields);
    current = t;
    t->status = TS_RUN;
}

static void reap(void)
{
    for (int i = 1; i < MAX_THREADS; i++)  /* fibers of threads that exited, now not running */
        if (threads[i].dead_fiber && &threads[i] != current) {
            DeleteFiber(threads[i].dead_fiber);
            threads[i].dead_fiber = NULL;
        }
}

/* Switches to the thread that should run now, if that isn't the current one. The current
   thread, if still running, goes back to the front of its queue (preempted). */
static void reschedule(void)
{
    if (in_interrupt || !current) return;
    Thread *self = current, *next = pick();
    if (self->status == TS_RUN) {
        if (!next || next->priority >= self->priority) return;
        make_ready(self, 1);
    }
    save_registers(&self->regs);
    if (next) {
        run_thread(next);
        SwitchToFiber(next->fiber);
    } else {
        current = NULL;
        SwitchToFiber(idle_fiber);
    }
    /* back on this thread (someone made it current) */
    load_registers(&self->regs);
    reap();
}

/* Blocks the current thread until something readies it; returns its wait result. */
static int block(int kind, int id)
{
    Thread *self = current;
    self->status = TS_WAIT;
    self->wait = kind;
    self->wait_id = id;
    self->wait_result = 0;
    reschedule();
    return self->wait_result;
}

static void exit_current(void);

static void WINAPI thread_main(void *param)
{
    Thread *t = param;
    memset(&rr, 0, CPU_REGS);
    G(28) = SX32(t->gp);
    G(29) = SX32((t->stack + t->stack_size - 0x40) & ~15u);
    if (thread_id(t) == 1) root_function();
    else { G(4) = SX32(t->arg); rr_call(t->entry); }
    exit_current();
}

static void start(Thread *t, uint32_t arg)
{
    t->arg = arg;
    t->priority = t->init_priority;
    t->wakeup_count = 0;
    if (t->fiber && t->fiber != GetCurrentFiber()) DeleteFiber(t->fiber);
    else if (t->fiber) t->dead_fiber = t->fiber;
    t->fiber = CreateFiberEx(64 * 1024, NATIVE_STACK, 0, thread_main, t);
    if (!t->fiber) { printf("STOP: no fiber for thread %d\n", thread_id(t)); kernel_stop(); }
    make_ready(t, 0);
}

static void exit_current(void)
{
    Thread *self = current;
    if (thread_id(self) == 1) {  /* the main thread returned: the game is over */
        printf("kernel: the main thread ended\n");
        kernel_stop();
    }
    if (klog) printf("  kernel: thread %d exits\n", thread_id(self));
    self->status = TS_DORMANT;
    self->dead_fiber = self->fiber;
    self->fiber = NULL;
    reschedule();
}

static int create_thread(uint32_t p)
{
    for (int i = 2; i < MAX_THREADS; i++)
        if (!threads[i].used) {
            Thread *t = &threads[i];
            memset(t, 0, sizeof *t);
            t->used = 1;
            t->status = TS_DORMANT;
            t->entry = rr_lw(p + TP_ENTRY), t->stack = rr_lw(p + TP_STACK);
            t->stack_size = rr_lw(p + TP_STACK_SIZE), t->gp = rr_lw(p + TP_GP);
            t->init_priority = t->priority = (int32_t)rr_lw(p + TP_INIT_PRIORITY);
            t->attr = rr_lw(p + TP_ATTR), t->option = rr_lw(p + TP_OPTION);
            printf("  kernel: CreateThread %d: entry %08X stack %08X+%X priority %d\n", i, t->entry, t->stack,
                   t->stack_size, t->init_priority);
            return i;
        }
    return KE_ERROR;
}

static int delete_thread(int id)
{
    Thread *t = thread_of(id);
    if (!t || t == current) return KE_UNKNOWN_THID;
    if (t->status != TS_DORMANT) return KE_ERROR;
    if (t->fiber) DeleteFiber(t->fiber);
    t->fiber = NULL;
    t->used = 0;
    return 0;
}

static int start_thread(int id, uint32_t arg)
{
    Thread *t = thread_of(id);
    if (!t || t == current) return KE_UNKNOWN_THID;
    if (t->status != TS_DORMANT) return KE_ERROR;
    start(t, arg);
    reschedule();
    return 0;
}

static int terminate(int id)
{
    Thread *t = thread_of(id);
    if (!t || t == current) return KE_UNKNOWN_THID;
    if (t->status == TS_DORMANT) return KE_DORMANT;
    t->status = TS_DORMANT;
    t->wait = WAIT_NONE;
    if (t->fiber) DeleteFiber(t->fiber);
    t->fiber = NULL;
    return 0;
}

static int change_priority(int id, int priority)
{
    Thread *t = thread_of(id);
    if (!t) return KE_UNKNOWN_THID;
    int old = t->priority;
    t->priority = priority;
    if (t->status == TS_READY) t->order = order_back++;
    reschedule();
    return old;
}

static int rotate(int priority)
{
    Thread *self = current;
    if (self && self->priority == priority && !in_interrupt) {
        make_ready(self, 0);
        reschedule();
        return 0;
    }
    Thread *first = NULL;
    for (int i = 1; i < MAX_THREADS; i++) {
        Thread *t = &threads[i];
        if (t->used && t->status == TS_READY && t->priority == priority && (!first || t->order < first->order))
            first = t;
    }
    if (first) first->order = order_back++;
    return 0;
}

static int release_wait(int id)
{
    Thread *t = thread_of(id);
    if (!t) return KE_UNKNOWN_THID;
    if (t->status != TS_WAIT) return KE_NOT_WAIT;
    t->wait_result = KE_RELEASE_WAIT;
    make_ready(t, 0);
    reschedule();
    return 0;
}

static int refer_thread(int id, uint32_t info)
{
    Thread *t = thread_of(id);
    if (!t) return KE_UNKNOWN_THID;
    if (info) {
        rr_sw(info + TP_STATUS, (uint32_t)t->status);
        rr_sw(info + TP_ENTRY, t->entry);
        rr_sw(info + TP_STACK, t->stack);
        rr_sw(info + TP_STACK_SIZE, t->stack_size);
        rr_sw(info + TP_GP, t->gp);
        rr_sw(info + TP_INIT_PRIORITY, (uint32_t)t->init_priority);
        rr_sw(info + TP_CURRENT_PRIORITY, (uint32_t)t->priority);
        rr_sw(info + TP_ATTR, t->attr);
        rr_sw(info + TP_OPTION, t->option);
        rr_sw(info + TP_WAIT_TYPE, t->status == TS_WAIT ? (t->wait == WAIT_SLEEP ? 1u : 2u) : 0u);
        rr_sw(info + TP_WAIT_ID, t->wait == WAIT_SEMA ? (uint32_t)t->wait_id : 0u);
        rr_sw(info + TP_WAKEUP_COUNT, (uint32_t)t->wakeup_count);
    }
    return t->status;
}

static int sleep_thread(void)
{
    if (in_interrupt || !current) return KE_ERROR;
    if (current->wakeup_count > 0) {
        current->wakeup_count--;
        return 0;
    }
    return block(WAIT_SLEEP, 0);
}

static int wakeup(int id)
{
    Thread *t = thread_of(id);
    if (!t || t == current) return KE_UNKNOWN_THID;
    if (t->status == TS_DORMANT) return KE_DORMANT;
    if (t->status == TS_WAIT && t->wait == WAIT_SLEEP) {
        make_ready(t, 0);
        reschedule();
    } else {
        t->wakeup_count++;
    }
    return 0;
}

static int cancel_wakeup(int id)
{
    Thread *t = thread_of(id);
    if (!t) return KE_UNKNOWN_THID;
    int n = t->wakeup_count;
    t->wakeup_count = 0;
    return n;
}

/* Suspension only of a thread that is ready (the game's use so far); a waiting thread stays put. */
static int suspend(int id)
{
    Thread *t = thread_of(id);
    if (!t || t == current) return KE_UNKNOWN_THID;
    if (t->status == TS_DORMANT) return KE_DORMANT;
    if (t->status == TS_READY) t->status = TS_SUSPEND;
    return 0;
}

static int resume(int id)
{
    Thread *t = thread_of(id);
    if (!t || t == current) return KE_UNKNOWN_THID;
    if (t->status == TS_SUSPEND) { make_ready(t, 0); reschedule(); }
    return 0;
}

/* ---- semaphores ---- */
/* the game's semaphore parameter block: count, max_count, init_count, wait_threads, attr, option */
typedef struct { int used, count, max_count, init_count; uint32_t attr, option; } Sema;

#define MAX_SEMAS 512
static Sema semas[MAX_SEMAS];

static Sema *sema_of(int id) { return id > 0 && id < MAX_SEMAS && semas[id].used ? &semas[id] : NULL; }

static int waiting_on(int id)
{
    int n = 0;
    for (int i = 1; i < MAX_THREADS; i++)
        n += threads[i].used && threads[i].status == TS_WAIT && threads[i].wait == WAIT_SEMA && threads[i].wait_id == id;
    return n;
}

static int create_sema(uint32_t p)
{
    for (int i = 1; i < MAX_SEMAS; i++)
        if (!semas[i].used) {
            Sema *s = &semas[i];
            s->used = 1;
            s->count = s->init_count = (int32_t)rr_lw(p + 8);
            s->max_count = (int32_t)rr_lw(p + 4);
            s->attr = rr_lw(p + 16), s->option = rr_lw(p + 20);
            return i;
        }
    return KE_ERROR;
}

static int delete_sema(int id)
{
    Sema *s = sema_of(id);
    if (!s) return KE_UNKNOWN_SEMID;
    for (int i = 1; i < MAX_THREADS; i++)
        if (threads[i].used && threads[i].status == TS_WAIT && threads[i].wait == WAIT_SEMA && threads[i].wait_id == id) {
            threads[i].wait_result = KE_ERROR;
            make_ready(&threads[i], 0);
        }
    s->used = 0;
    reschedule();
    return id;
}

static int signal_sema(int id)
{
    Sema *s = sema_of(id);
    if (!s) return KE_UNKNOWN_SEMID;
    Thread *first = NULL;  /* waiters wake in the order they started waiting */
    for (int i = 1; i < MAX_THREADS; i++) {
        Thread *t = &threads[i];
        if (t->used && t->status == TS_WAIT && t->wait == WAIT_SEMA && t->wait_id == id
            && (!first || t->order < first->order))
            first = t;
    }
    if (first) {
        make_ready(first, 0);
        reschedule();
    } else {
        s->count++;
    }
    return id;
}

static int wait_sema(int id)
{
    Sema *s = sema_of(id);
    if (!s) return KE_UNKNOWN_SEMID;
    if (s->count > 0) {
        s->count--;
        return id;
    }
    if (in_interrupt || !current) return KE_ERROR;
    current->order = order_back++;  /* the waiters' order */
    int r = block(WAIT_SEMA, id);
    return r < 0 ? r : id;
}

static int poll_sema(int id)
{
    Sema *s = sema_of(id);
    if (!s) return KE_UNKNOWN_SEMID;
    if (s->count <= 0) return KE_SEMA_ZERO;
    s->count--;
    return id;
}

static int refer_sema(int id, uint32_t info)
{
    Sema *s = sema_of(id);
    if (!s) return KE_UNKNOWN_SEMID;
    if (info) {
        rr_sw(info + 0, (uint32_t)s->count);
        rr_sw(info + 4, (uint32_t)s->max_count);
        rr_sw(info + 8, (uint32_t)s->init_count);
        rr_sw(info + 12, (uint32_t)waiting_on(id));
        rr_sw(info + 16, s->attr);
        rr_sw(info + 20, s->option);
    }
    return id;
}

/* ---- interrupt handlers ---- */
typedef struct { int used, cause, id, enabled_unused; uint32_t fn, arg; } HandlerEntry;

#define MAX_HANDLERS 64
static HandlerEntry intc_handlers[MAX_HANDLERS], dmac_handlers[MAX_HANDLERS];
static uint32_t intc_enabled, dmac_enabled, dmac_pending;
static int next_handler_id = 1;

static int add_handler(HandlerEntry *table, int cause, uint32_t fn, uint32_t arg)
{
    for (int i = 0; i < MAX_HANDLERS; i++)
        if (!table[i].used) {
            table[i] = (HandlerEntry){1, cause, next_handler_id++, 0, fn, arg};
            printf("  kernel: Add%sHandler(%d, %08X, arg %08X) = %d\n", table == intc_handlers ? "Intc" : "Dmac",
                   cause, fn, arg, table[i].id);
            return table[i].id;
        }
    return KE_ERROR;
}

static int remove_handler(HandlerEntry *table, int cause, int id)
{
    for (int i = 0; i < MAX_HANDLERS; i++)
        if (table[i].used && table[i].cause == cause && table[i].id == id) {
            table[i].used = 0;
            return 0;
        }
    return KE_ERROR;
}

static int switch_bit(uint32_t *mask, int bit, int on)
{
    int was = (*mask >> bit) & 1;
    *mask = on ? *mask | (1u << bit) : *mask & ~(1u << bit);
    return was;
}

static void interrupt_call(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    Registers saved;  /* an interrupt leaves the interrupted code's registers alone */
    save_registers(&saved);
    in_interrupt++;
    G(29) = SX32((GW(29) - 0x400u) & ~15u);  /* below the interrupted code's stack */
    G(4) = SX32(a0); G(5) = SX32(a1); G(6) = SX32(a2); G(7) = SX32(a3);
    rr_call(fn);
    in_interrupt--;
    load_registers(&saved);
    kernel_interrupts++;
}

/* As the PS2's kernel does on the way out of an interrupt: a thread the interrupt readied that
   outranks the interrupted one runs now (the CD callback thread, priority 0, over the main
   thread's spin on the read it completes). */
void kernel_guest_interrupt(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    interrupt_call(fn, a0, a1, a2, a3);
    reschedule();
}

static void run_handlers(HandlerEntry *table, uint32_t enabled, int cause)
{
    if (!(enabled & (1u << cause))) return;
    for (int i = 0; i < MAX_HANDLERS; i++)
        if (table[i].used && table[i].cause == cause)
            interrupt_call(table[i].fn, (uint32_t)cause, table[i].arg, 0, 0);
}

void kernel_dmac_raise(int channel) { dmac_pending |= 1u << channel; }

/* ---- INTC_STAT ---- */
#define INTC_VBLANK_START 2
#define INTC_VBLANK_END 3
static uint32_t intc_stat;

void kernel_intc_write(uint32_t value) { intc_stat &= ~value; }

/* ---- alarms (in HSYNC units) ---- */
typedef struct { int used; uint64_t due; uint16_t ticks; uint32_t fn, arg; } Alarm;

#define MAX_ALARMS 64
static Alarm alarms[MAX_ALARMS];

static int set_alarm(uint16_t ticks, uint32_t fn, uint32_t arg)
{
    for (int i = 0; i < MAX_ALARMS; i++)
        if (!alarms[i].used) {
            alarms[i] = (Alarm){1, kernel_clock + (uint64_t)ticks * KERNEL_HSYNC_CYCLES, ticks, fn, arg};
            return i + 1;
        }
    return KE_ERROR;
}

static int release_alarm(int id)
{
    if (id <= 0 || id > MAX_ALARMS || !alarms[id - 1].used) return KE_ERROR;
    alarms[id - 1].used = 0;
    return 0;
}

/* ---- time and delivery ---- */
static uint64_t next_event(void)
{
    uint64_t t = next_vsync;
    for (int i = 0; i < MAX_ALARMS; i++)
        if (alarms[i].used && alarms[i].due < t) t = alarms[i].due;
    return t;
}

static void vsync(void)
{
    kernel_fields++;
    host_vblank();
    intc_stat |= 1u << INTC_VBLANK_START;
    run_handlers(intc_handlers, intc_enabled, INTC_VBLANK_START);
    intc_stat |= 1u << INTC_VBLANK_END;
    run_handlers(intc_handlers, intc_enabled, INTC_VBLANK_END);
}

/* Runs every interrupt that is due; returns nonzero if any ran. */
static int deliver(void)
{
    int any = 0;
    while (dmac_pending) {
        int c = __builtin_ctz(dmac_pending);
        dmac_pending &= dmac_pending - 1;
        run_handlers(dmac_handlers, dmac_enabled, c);
        any = 1;
    }
    if (kernel_clock >= next_vsync) {
        next_vsync += KERNEL_VSYNC_CYCLES;
        if (next_vsync <= kernel_clock) next_vsync = kernel_clock + KERNEL_VSYNC_CYCLES;
        vsync();
        any = 1;
    }
    for (int i = 0; i < MAX_ALARMS; i++)
        if (alarms[i].used && kernel_clock >= alarms[i].due) {
            alarms[i].used = 0;
            interrupt_call(alarms[i].fn, (uint32_t)(i + 1), alarms[i].ticks, alarms[i].arg, 0);
            any = 1;
        }
    return any;
}

#define ENTRY_CYCLES 300  /* a kernel call's cost, so loops of kernel calls see time pass */

void kernel_poll(void)
{
    if (in_interrupt) return;
    kernel_clock += ENTRY_CYCLES;
    if (deliver()) reschedule();
}

uint32_t kernel_intc_read(void)
{
    if (!in_interrupt) {
        if (!(intc_stat & 1u << INTC_VBLANK_START)) {
            uint64_t t = next_event();
            if (t > kernel_clock) kernel_clock = t;
        } else {
            kernel_clock += ENTRY_CYCLES;
        }
        if (deliver()) reschedule();
    }
    return intc_stat;
}

void kernel_main_stack(uint32_t stack, uint32_t size)
{
    threads[1].stack = stack, threads[1].stack_size = size;
}

/* ---- syscalls ---- */
int kernel_syscall(int n)
{
    int32_t r;
    uint32_t a0 = GW(4), a1 = GW(5), a2 = GW(6), a3 = GW(7);
    switch (n) {
    case 0x10: r = add_handler(intc_handlers, (int)a0, a1, a3); break;      /* AddIntcHandler(cause, fn, next, arg) */
    case 0x11: r = remove_handler(intc_handlers, (int)a0, (int)a1); break; /* RemoveIntcHandler(cause, id) */
    case 0x12: r = add_handler(dmac_handlers, (int)a0, a1, a3); break;      /* AddDmacHandler(channel, fn, next, arg) */
    case 0x13: r = remove_handler(dmac_handlers, (int)a0, (int)a1); break; /* RemoveDmacHandler(channel, id) */
    case 0x14: case 0x1A: r = switch_bit(&intc_enabled, (int)a0, 1); break;  /* (i)EnableIntc */
    case 0x15: case 0x1B: r = switch_bit(&intc_enabled, (int)a0, 0); break;  /* (i)DisableIntc */
    case 0x16: case 0x1C: r = switch_bit(&dmac_enabled, (int)a0, 1); break;  /* (i)EnableDmac */
    case 0x17: case 0x1D: r = switch_bit(&dmac_enabled, (int)a0, 0); break;  /* (i)DisableDmac */
    case 0x18: case 0x1E: r = set_alarm((uint16_t)a0, a1, a2); break;        /* (i)SetAlarm(ticks, fn, arg) */
    case 0x19: case 0x1F: r = release_alarm((int)a0); break;                 /* (i)ReleaseAlarm(id) */
    case 0x20: r = create_thread(a0); break;
    case 0x21: r = delete_thread((int)a0); break;
    case 0x22: r = start_thread((int)a0, a1); break;
    case 0x23: exit_current(); r = 0; break;                                  /* ExitThread */
    case 0x24: exit_current(); r = 0; break;                                  /* ExitDeleteThread */
    case 0x25: case 0x26: r = terminate((int)a0); break;
    case 0x29: case 0x2A: r = change_priority((int)a0, (int)a1); break;
    case 0x2B: case 0x2C: r = rotate((int)a0); break;
    case 0x2D: case 0x2E: r = release_wait((int)a0); break;
    case 0x2F: r = current ? thread_id(current) : 0; break;                   /* GetThreadId */
    case 0x30: case 0x31: r = refer_thread((int)a0, a1); break;
    case 0x32: r = sleep_thread(); break;
    case 0x33: case 0x34: r = wakeup((int)a0); break;
    case 0x35: case 0x36: r = cancel_wakeup((int)a0); break;
    case 0x37: case 0x38: r = suspend((int)a0); break;
    case 0x39: case 0x3A: r = resume((int)a0); break;
    case 0x40: r = create_sema(a0); break;
    case 0x41: r = delete_sema((int)a0); break;
    case 0x42: case 0x43: r = signal_sema((int)a0); break;                    /* (i)SignalSema */
    case 0x44: r = wait_sema((int)a0); break;
    case 0x45: case 0x46: r = poll_sema((int)a0); break;                      /* (i)PollSema */
    case 0x47: case 0x48: r = refer_sema((int)a0, a1); break;                 /* (i)ReferSemaStatus */
    default: return 0;
    }
    G(2) = SX32((uint32_t)r);
    return 1;
}

/* ---- startup, the idle loop, the end ---- */
void kernel_stop(void)
{
    stopped = 1;
    if (GetCurrentFiber() == idle_fiber) longjmp(idle_stop, 1);  /* an interrupt while idle */
    SwitchToFiber(idle_fiber);
    for (;;) Sleep(INFINITE);  /* never resumed */
}

void kernel_run(void (*root)(void))
{
    klog = getenv("RR_KLOG") != NULL;
    idle_fiber = ConvertThreadToFiber(NULL);
    root_function = root;
    Thread *main = &threads[1];
    main->used = 1;
    main->status = TS_DORMANT;
    main->init_priority = 0;
    start(main, 0);
    if (setjmp(idle_stop)) return;
    while (!stopped) {
        Thread *next = pick();
        if (next) {
            run_thread(next);
            SwitchToFiber(next->fiber);
            reap();
            continue;
        }
        /* every thread waits: time runs to the next interrupt */
        uint64_t t = next_event();
        if (t > kernel_clock) kernel_clock = t;
        deliver();
        int any = 0;
        for (int i = 1; i < MAX_THREADS; i++) any |= threads[i].used && threads[i].status != TS_DORMANT;
        if (!any) { printf("kernel: no threads left\n"); return; }
    }
}

void kernel_dump(void)
{
    for (int i = 1; i < MAX_THREADS; i++)
        if (threads[i].used) {
            Thread *t = &threads[i];
            printf("  thread %d entry=%08X state=%X priority=%d wait=%d/%d wake=%d%s\n", i, t->entry, t->status,
                   t->priority, t->wait, t->wait_id, t->wakeup_count, t == current ? " (current)" : "");
        }
    for (int i = 1; i < MAX_SEMAS; i++)
        if (semas[i].used && (semas[i].count || waiting_on(i)))
            printf("  semaphore %d count=%d max=%d waiting=%d\n", i, semas[i].count, semas[i].max_count, waiting_on(i));
    for (int i = 0; i < MAX_ALARMS; i++)
        if (alarms[i].used)
            printf("  alarm %d due in %llu cycles -> %08X\n", i + 1,
                   (unsigned long long)(alarms[i].due - kernel_clock), alarms[i].fn);
}
