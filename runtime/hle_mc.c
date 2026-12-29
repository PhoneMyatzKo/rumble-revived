/* Rumble Revived: the IOP's mcserv, native (finding 007). An empty, formatted 8 MB card in slot
   1 for now: get info, get dir (no entries) and open (no such entry). Saves in a host folder
   follow Downhill Revived's port/hle/mc.c (GPL-3.0-or-later), whose function numbers, send
   layouts and replies this uses (the game's libmc speaks the same protocol):
     0xFE init         reply [0] result, [1] mcserv version, [2] mcman version
     0x01 get info     +4 port, +8 slot, +0x1C result block: [0] type, [1] free, [0x24] format
     0x02 open         +0 port, +4 slot, +8 flags, +0x14 name
     0x0D get dir      +0 port, +4 slot, +8 continue, +0xC most entries, +0x10 table, +0x14 name
   The reply's word 0 is the result that sceMcSync hands to the game: -1 a new (formatted) card,
   -4 no such entry, -10 no card. */
#include "hle.h"

enum { MC_NOENTRY = -4, MC_NOCARD = -10, MC_TOTAL_KB = 8000 };

static int rpc_mc(int fno, uint32_t send, int ssize, uint32_t recv, int rsize)
{
    static int known[2];         /* get info says -1 (new card) the first time, then 0 */
    int32_t result = 0;
    if (rsize < 4) return 0;
    switch (fno) {
    case 0xFE:
        if (rsize < 12) return 0;
        rr_sw(recv + 4, 0x20A);
        rr_sw(recv + 8, 0x20E);
        hle_log("  memory card: slot 1 has an empty card (nothing is saved yet)\n");
        break;
    case 0x01: {
        int port = ssize >= 8 ? (int)rr_lw(send + 4) : 0, slot = ssize >= 12 ? (int)rr_lw(send + 8) : 0;
        uint32_t info = ssize >= 0x20 ? rr_lw(send + 0x1C) : 0;
        int present = port == 0 && slot == 0;
        if (info) {
            rr_sw(info, present ? 2 : 0);              /* sceMcTypePS2 */
            rr_sw(info + 4, present ? MC_TOTAL_KB : 0); /* free, in KB */
            rr_sw(info + 0x24 * 4, (uint32_t)present);  /* formatted */
        }
        if (!present) result = MC_NOCARD;
        else if (!known[port]) result = -1, known[port] = 1;
        break;
    }
    case 0x02:
        result = MC_NOENTRY;
        break;
    case 0x0D:
        result = 0;              /* no entries */
        break;
    default:
        return 0;                /* hle_sif logs it */
    }
    rr_sw(recv, (uint32_t)result);
    {
        static int logged;
        if (logged++ < 40) hle_log("  memory card: function 0x%02X -> %d (recv %08X)\n", fno, result, recv);
    }
    return 1;
}

void hle_mc_init(void)
{
    hle_rpc_register(0x80000400, "memory card", rpc_mc);
}
