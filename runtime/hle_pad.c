/* Rumble Revived: the IOP's padman, native (finding 007).

   Adapted from Downhill Revived's port/hle/pad.c (Copyright the Downhill Revived authors,
   GPL-3.0-or-later): the request numbers, the EE frame layout and the answers are theirs. The
   host side (controllers, vibration, multitap) is not here yet: one DualShock 2 in port 0 slot 0,
   no button pressed.

   The game's libpad binds the "new" padman servers (0x80000100 commands, 0x80000101). PORT_OPEN
   gives the IOP an EE area of two 128-byte frames; padman refreshes the older frame every vsync
   and the EE reads the frame with the higher counter. hle_pad_vsync does that. */
#include <string.h>
#include "hle.h"

enum { PAD_OPEN = 0x01, PAD_SET_MMODE = 0x06, PAD_SET_ACTDIR = 0x07, PAD_SET_ACTALIGN = 0x08,
       PAD_GET_BTNMASK = 0x09, PAD_SET_BTNINFO = 0x0A, PAD_SET_VREF = 0x0B, PAD_GET_PORTMAX = 0x0C,
       PAD_GET_SLOTMAX = 0x0D, PAD_CLOSE = 0x0E, PAD_END = 0x0F, PAD_INIT = 0x10, PAD_GET_MODVER = 0x12 };
enum { STATE_DISCONN = 0, STATE_STABLE = 6, RSTAT_COMPLETE = 0 };
enum { ID_DIGITAL = 0x41, ID_ANALOG = 0x73, ID_PRESSURE = 0x79 };

typedef struct {                 /* one frame of the EE's pad area (128 bytes) */
    uint8_t data[32];            /* the controller's reply: 0, id, buttons (active low), sticks */
    uint32_t act_dir[2], act_align[2];
    uint8_t act_data[8][4];
    uint16_t mode_table[4];
    uint32_t frame, find_pad_retries, length;
    uint8_t mode_config, mode_cur_id, model, button_data_ready, nr_of_modes, mode_cur_offs;
    uint8_t nr_of_actuators, num_act_comb, val_c6, mode, lock, act_dir_size;
    uint8_t state, req_state, current_task, run_task, stat70bit, padding[11];
} PadFrame;
_Static_assert(sizeof(PadFrame) == 128, "padman frame");

typedef struct {
    int open;
    uint32_t area;               /* two frames, guest address */
    int analog, pressure, locked;
    uint8_t align[6];
} Pad;

static Pad pads[2][4];           /* [port][slot] */
static uint32_t frame_counter;
static uint32_t open_slots;      /* PAD_INIT's status area: frame, open slots of port 0 and 1 */

static PadFrame *frame_at(uint32_t area, int i) { return (PadFrame *)rr_ptr(area + 128u * (uint32_t)i); }

/* Port 0's buttons (Sony's bits, 1 = pressed): the host's controller, or a test script. */
static uint16_t host_buttons;
void hle_pad_set_buttons(uint16_t buttons) { host_buttons = buttons; }

static void fill(Pad *p, PadFrame *f)
{
    uint16_t buttons = p == &pads[0][0] ? host_buttons : 0;
    int n = 4;
    memset(f->data, 0xFF, sizeof f->data);
    f->data[0] = 0;
    f->data[1] = p->pressure ? ID_PRESSURE : p->analog ? ID_ANALOG : ID_DIGITAL;
    f->data[2] = (uint8_t)~buttons;
    f->data[3] = (uint8_t)(~buttons >> 8);
    if (p->analog) {
        f->data[4] = f->data[5] = f->data[6] = f->data[7] = 0x80;  /* sticks centred */
        n = 8;
    }
    if (p->pressure) {
        memset(f->data + 8, 0, 12);
        n = 20;
    }
    f->length = (uint32_t)n;
    f->frame = ++frame_counter;
    f->find_pad_retries = 0;
    f->mode_config = 2;          /* the controller has mode and actuator information */
    f->model = 3;                /* DualShock 2 */
    f->button_data_ready = 1;
    f->nr_of_modes = 2;
    f->mode_table[0] = 4, f->mode_table[1] = 7;  /* digital, analog */
    f->mode_cur_offs = (uint8_t)p->analog;
    f->mode_cur_id = f->data[1];
    f->nr_of_actuators = 2;
    f->num_act_comb = 1;
    f->mode = (uint8_t)p->analog;
    f->lock = (uint8_t)p->locked;
    f->state = p == &pads[0][0] ? STATE_STABLE : STATE_DISCONN;
    f->req_state = RSTAT_COMPLETE;
    f->current_task = 1;         /* stable: the info reads are allowed */
    f->run_task = 0;
    memcpy(f->act_data[0], "\x00\x01\x00\x01", 4);  /* actuator 0: small, on/off */
    memcpy(f->act_data[1], "\x00\x02\x00\x01", 4);  /* actuator 1: large, speed */
}

void hle_pad_vsync(void)
{
    for (int port = 0; port < 2; port++)
        for (int slot = 0; slot < 4; slot++) {
            Pad *p = &pads[port][slot];
            if (p->open && p->area) {
                PadFrame *a = frame_at(p->area, 0), *b = frame_at(p->area, 1);
                fill(p, a->frame <= b->frame ? a : b);
            }
        }
    if (open_slots) {
        rr_sw(open_slots, rr_lw(open_slots) + 1);
        rr_sw(open_slots + 4, pads[0][0].open ? 1 : 0);
        rr_sw(open_slots + 8, 0);
    }
}

static int rpc_pad(int fno, uint32_t send, int ssize, uint32_t recv, int rsize)
{
    int32_t cmd = ssize >= 4 ? (int32_t)rr_lw(send) : -1, result = 1;
    int port = ssize >= 8 ? rr_lw(send + 4) & 1 : 0, slot = ssize >= 12 ? rr_lw(send + 8) & 3 : 0;
    Pad *p = &pads[port][slot];
    (void)fno;
    if (rsize < 0x18)
        return 0;
    switch (cmd) {
    case PAD_INIT:
        open_slots = rr_lw(send + 16);
        break;
    case PAD_GET_MODVER:
        result = 0x400;          /* padman 4.0 */
        break;
    case PAD_GET_PORTMAX:
        result = 2;
        break;
    case PAD_GET_SLOTMAX:
        result = 1;
        break;
    case PAD_OPEN:               /* an empty port opens too; its frames say disconnected (this
                                    game ends libpad if any port fails to open) */
        p->open = 1;
        p->area = rr_lw(send + 16);
        fill(p, frame_at(p->area, 0));
        fill(p, frame_at(p->area, 1));
        rr_sw(recv + 20, 0);     /* padman's own buffer: none here */
        break;
    case PAD_CLOSE:
        p->open = 0;
        break;
    case PAD_SET_MMODE:          /* mode (0 digital, 1 analog), lock (3 locks it) */
        p->analog = rr_lw(send + 12) & 1;
        p->locked = rr_lw(send + 16) == 3;
        if (!p->analog)
            p->pressure = 0;
        rr_sw(recv + 20, 1);
        break;
    case PAD_SET_ACTALIGN:
        for (int i = 0; i < 6; i++) p->align[i] = rr_lbu(send + 12 + (uint32_t)i);
        rr_sw(recv + 20, 1);
        break;
    case PAD_SET_ACTDIR:         /* vibration bytes: no host motors yet */
        rr_sw(recv + 20, 1);
        break;
    case PAD_GET_BTNMASK:        /* every button reports pressure */
        result = 0x3FFFF;
        break;
    case PAD_SET_BTNINFO:        /* pressure on (nonzero) or off */
        p->pressure = p->analog && rr_lw(send + 12) != 0;
        rr_sw(recv + 16, 1);
        break;
    case PAD_SET_VREF: case PAD_END:
        break;
    default:
        return 0;                /* hle_sif logs it */
    }
    rr_sw(recv + 12, (uint32_t)result);
    {
        static int logged;
        if (logged++ < 20) hle_log("  pad: command 0x%02X port %d slot %d -> %d\n", cmd, port, slot, result);
    }
    return 1;
}

void hle_pad_init(void)
{
    hle_rpc_register(0x80000100, "pad", rpc_pad);
}
