/* Rumble Revived: AUDIO.IRX (EA's "UAudIOP" sound driver), native: the silent stage (finding 007).

   The mailbox of finding 003, answered the way the retail driver does, but without sound yet:
   - the handshake: the game sets the IOP's software registers 0x1E (its buffer) and 0x1F (its
     size) by system command 0x80000001; the IOP answers with its own buffer in the EE's 0x1E and
     the usable size in 0x1F (IOP 0xE2F0), read by the game through sceSifGetSreg;
   - every request slot (state 2) gets its ACK: the slot back with state 3 and its header words
     reset (64, 0, 0);
   - every command batch (kind 5, 0xCC0 bytes to the IOP buffer) also gets a status update: 0x2C0
     bytes (event count, 16 status bytes, events) into the game's buffer, announced by a kind 5
     slot of the IOP's own on its next status slot; the game's ACK of it frees that slot.
   The protocol details come from RumbleRacingPC's ps2xIOP/src/modules/rumble_audio.cpp
   (GPL-3.0, github.com/Ehren1337/RumbleRacingPC), checked against the IOP code (finding 003).
   Sound banks, streams and the batch's opcodes are acknowledged, not played: the next stage. */
#include "hle.h"

#define IOP_BUFFER 0x000C0000u   /* in the IOP's 2 MB; no IOP code runs, any 64-byte-aligned place */
#define IOP_BUFFER_SIZE 0x00100000u
#define REPLY_AREA 0x00080000u   /* guest RAM below the program (the kernel's area on a PS2) */
#define REPLY_SLOTS 16

static uint32_t ee_sreg[32];
static uint32_t ee_buffer;       /* the game's buffer (its 0x1E) */
static int ready;
static unsigned status_slot;
static int status_pending;
static unsigned long batches, acks, requests;
/* retail defaults (RumbleRacingPC: retail 0x9264's setters) */
static const uint8_t initial_status[16] = {0, 1, 0, 75, 59, 0, 0, 64, 75, 75, 64, 64, 0, 0, 0, 0};

void hle_sceSifGetSreg(void) { RET(ee_sreg[ARG(0) & 31]); }

/* ---- replies to the game: queued, delivered one at a time to its SIF command 0 handler ---- */
static uint8_t queue[REPLY_SLOTS][64];
static unsigned q_head, q_tail, ring;
static int delivering;

static void reply(const uint8_t packet[64])
{
    if (q_tail - q_head == REPLY_SLOTS) { hle_log("  audio: reply queue full\n"); return; }
    memcpy(queue[q_tail++ % REPLY_SLOTS], packet, 64);
}

static void deliver_all(void)
{
    if (delivering) return;  /* the outer call drains what a handler queues */
    delivering = 1;
    while (q_head != q_tail) {
        uint32_t at = REPLY_AREA + 64 * (ring++ % REPLY_SLOTS);
        for (int i = 0; i < 64; i++) rr_sb(at + (uint32_t)i, queue[q_head % REPLY_SLOTS][i]);
        q_head++;
        hle_sif_deliver(0, at);
    }
    delivering = 0;
}

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static void ack(const uint8_t packet[64])
{
    uint8_t a[64];
    memcpy(a, packet, 64);
    put32(a, 64); put32(a + 4, 0); put32(a + 8, 0);
    a[0x1c] = 3;
    reply(a);
}

static void status_update(void)
{
    for (uint32_t i = 0; i < 0x2c0; i++) rr_sb(ee_buffer + i, 0);
    rr_sw(ee_buffer, 0);  /* no events */
    for (uint32_t i = 0; i < 16; i++) rr_sb(ee_buffer + 4 + i, initial_status[i]);
    uint8_t u[64] = {0};
    put32(u, 64u | (0x2c0u << 8));
    put32(u + 4, ee_buffer);
    put32(u + 0x14, 0x2c0);
    put32(u + 0x20, ee_buffer);
    u[0x1c] = 2; u[0x1d] = 5; u[0x1e] = (uint8_t)status_slot;
    status_pending = 1;
    reply(u);
}

static void audio_cmd(uint32_t cid, uint32_t packet, int psize, uint32_t src, uint32_t dest, int size)
{
    (void)src; (void)dest;
    if (cid == 0x80000001u) {  /* set an IOP software register: {reg, value} after the 16-byte header */
        uint32_t reg = rr_lw(packet + 16), value = rr_lw(packet + 20);
        if (reg == 0x1E) ee_buffer = value;
        if (reg == 0x1F && value > 1) {  /* the game is ready: the IOP answers */
            ee_sreg[0x1E] = IOP_BUFFER;
            ee_sreg[0x1F] = IOP_BUFFER_SIZE;
            ready = 1;
            hle_log("  audio: handshake done (game buffer %08X, %u bytes)\n", ee_buffer, value);
        }
        return;
    }
    if (cid != 0 || !ready || psize != 64) return;
    uint8_t p[64];
    for (int i = 0; i < 64; i++) p[i] = rr_lbu(packet + (uint32_t)i);
    uint8_t state = p[0x1c], kind = p[0x1d], slot = p[0x1e];
    if (state == 3) {  /* the game's ACK of our status slot */
        if (status_pending && slot == status_slot) {
            status_pending = 0;
            status_slot = (status_slot + 1) & 7;
            acks++;
        }
    } else if (state == 2) {
        requests++;
        ack(p);
        if (kind == 5 && size == 0xcc0 && !status_pending) {
            batches++;
            status_update();
        }
        if (requests <= 8 || (batches && (batches & (batches - 1)) == 0 && kind == 5))
            hle_log("  audio: request kind %u slot %u (%d data bytes); batches %lu, status acks %lu\n",
                    kind, slot, size, batches, acks);
    }
    deliver_all();
}

void hle_audio_init(void) { hle_cmd_listen(audio_cmd); }
