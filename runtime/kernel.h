/* Rumble Revived: the EE kernel (runtime/kernel.c, finding 007). */
#ifndef RR_KERNEL_H
#define RR_KERNEL_H
#include <stdint.h>

/* EE bus cycles: the kernel's virtual clock */
#define KERNEL_BUS_HZ 147456000ull
#define KERNEL_VSYNC_CYCLES (KERNEL_BUS_HZ * 1001 / 60000)   /* NTSC 59.94 Hz */
#define KERNEL_HSYNC_CYCLES (KERNEL_VSYNC_CYCLES / 262)      /* SetAlarm's unit */

extern uint64_t kernel_clock;       /* now, in bus cycles */
extern unsigned long kernel_fields; /* VBLANKs delivered */
extern unsigned long kernel_interrupts;

/* Runs root (the game's entry) as thread 1 until the game exits or kernel_stop. */
void kernel_run(void (*root)(void));
/* Ends the run from anywhere (a fatal error, a probe limit); never returns. */
void kernel_stop(void);

/* A syscall the kernel owns (threads, semaphores, alarms, interrupt handlers): sets $v0 and
   returns 1; 0 if it is not one of them. */
int kernel_syscall(int n);
/* Every kernel entry: time passes, due interrupts run, a readied thread of higher priority
   takes over. */
void kernel_poll(void);
/* crt0's SetupThread: thread 1's stack, for ReferThreadStatus */
void kernel_main_stack(uint32_t stack, uint32_t size);

/* INTC_STAT (0x1000F000). A read while VBLANK start is clear lets time run to the next event:
   the game spins there waiting for the next field. */
uint32_t kernel_intc_read(void);
void kernel_intc_write(uint32_t value);
/* A DMA channel finished: its handler (AddDmacHandler) runs at the next kernel entry. */
void kernel_dmac_raise(int channel);
/* Calls a guest function as an interrupt (an RPC's end function): no thread switch inside,
   every register comes back afterwards. */
void kernel_guest_interrupt(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);

/* Provided by the host (boot_probe.c): the hardware side of a VBLANK (GS CSR, pads). */
void host_vblank(void);

void kernel_dump(void);

#endif
