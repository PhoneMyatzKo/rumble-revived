/* Rumble Revived: the vector units' micro mode (runtime/vu.c, finding 008). */
#ifndef RR_VU_H
#define RR_VU_H
#include <stdint.h>

/* Runs the microprogram at byte address addr of unit 0 (VU0) or 1 (VU1) to its end (E bit). */
void vu_run(int unit, uint32_t addr);
void vu_stats(void);

/* The VIFs (runtime/vif.c): a DMA transfer to VIF0/VIF1 (channels 0 and 1) as the DMAC would
   do it, from the channel's registers in regs (CHCR at regs[0], MADR [4], QWC [8], TADR [12],
   in 32-bit words, 16 bytes apart). */
void vif_dma(int channel, uint32_t *regs);
void vif_stats(void);

#endif
