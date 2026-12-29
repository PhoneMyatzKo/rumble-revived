/* Rumble Revived: native replacements of SDK functions (config/hle.txt, finding 007).
   An hle_ function is entered from a guest call: arguments in $a0-$a3 then $t0-$t3 (the EE's
   eight integer argument registers), the result in $v0. Guest pointers go through rr_ptr. */
#ifndef RR_HLE_H
#define RR_HLE_H
#include <stdio.h>
#include "rr.h"

#define ARG(n) GW((n) < 4 ? 4 + (n) : 8 + (n) - 4)   /* integer argument n, 0-based */
#define RET(v) (G(2) = SX32((uint32_t)(v)))

extern int hle_verbose;
void hle_log(const char *fmt, ...);
void rr_fatal(const char *fmt, uint32_t a, uint32_t b);

/* a guest string, copied (at most size - 1 bytes) */
void hle_string(uint32_t guest, char *out, size_t size);
/* call a guest function with up to four arguments (an end function, a command handler) */
void hle_guest_call(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);

/* An IOP RPC server written natively: answers function fno with the send buffer's bytes and
   fills the receive buffer (both guest addresses). Returns nonzero if it handled fno. */
typedef int (*hle_rpc_fn)(int fno, uint32_t send, int ssize, uint32_t recv, int rsize);
void hle_rpc_register(uint32_t id, const char *name, hle_rpc_fn fn);

/* A SIF command the game sends to the IOP (sceSifSendCmd), for native IOP modules
   (AUDIO.IRX's mailbox, finding 003). */
typedef void (*hle_cmd_fn)(uint32_t cid, uint32_t packet, int psize, uint32_t src, uint32_t dest, int size);
void hle_cmd_listen(hle_cmd_fn fn);
/* deliver a SIF command from the IOP to the game's handler for cid */
void hle_sif_deliver(uint32_t cid, uint32_t packet);

#endif
