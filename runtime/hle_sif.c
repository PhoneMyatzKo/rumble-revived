/* Rumble Revived: libkernl's SIF layer, native (finding 007).

   The EE's SDK talks to IOP modules by RPC (bind a client to a server id, then call function
   numbers with a send and a receive buffer) and by SIF commands. Here the RPC calls go straight
   to native servers (hle_rpc_register) and SIF commands to native IOP modules (hle_cmd_listen);
   nothing crosses an emulated SIF. The design follows Downhill Revived's port/hle/sif.c
   (GPL-3.0-or-later). This first version answers calls at once (Downhill Revived delivers them
   at a later kernel interrupt; that waits for the kernel HLE). */
#include <stdarg.h>
#include <string.h>
#include "hle.h"
#include "kernel.h"

int hle_verbose = 1;

void hle_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

void hle_string(uint32_t guest, char *out, size_t size)
{
    size_t i = 0;
    for (; i + 1 < size; i++) {
        uint8_t c = rr_lbu(guest + (uint32_t)i);
        if (!c) break;
        out[i] = (char)c;
    }
    out[i] = 0;
}

void hle_guest_call(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    G(4) = SX32(a0); G(5) = SX32(a1); G(6) = SX32(a2); G(7) = SX32(a3);
    rr_call(fn);
}

/* ---- RPC ---- */
/* Known server ids (Sony's IOP modules; the same table as Downhill Revived's sif.c). */
static const struct { uint32_t id; const char *name; } known[] = {
    {0x80000001, "fileio"}, {0x80000003, "IOP heap"}, {0x80000006, "loadfile"},
    {0x80000100, "pad"}, {0x80000101, "pad (ext)"}, {0x80000400, "memory card"},
    {0x80000592, "cdvd init"}, {0x80000593, "cdvd S-command"}, {0x80000595, "cdvd N-command"},
    {0x80000596, "cdvd stream"}, {0x80000597, "cdvd search file"}, {0x8000059A, "cdvd power off"},
    {0x8000059C, "cdvd disk ready"}, {0x80000901, "multitap"},
};

#define MAX_SERVERS 64
static struct { uint32_t id; const char *name; hle_rpc_fn fn; } servers[MAX_SERVERS];
static int nservers;
static char unnamed[MAX_SERVERS][16];

static int server_index(uint32_t id)
{
    for (int i = 0; i < nservers; i++)
        if (servers[i].id == id) return i;
    if (nservers == MAX_SERVERS) return -1;
    servers[nservers].id = id;
    servers[nservers].name = 0;
    for (unsigned k = 0; k < sizeof known / sizeof *known; k++)
        if (known[k].id == id) servers[nservers].name = known[k].name;
    if (!servers[nservers].name) {
        snprintf(unnamed[nservers], sizeof unnamed[0], "0x%08X", id);
        servers[nservers].name = unnamed[nservers];
    }
    return nservers++;
}

void hle_rpc_register(uint32_t id, const char *name, hle_rpc_fn fn)
{
    int i = server_index(id);
    if (i < 0) return;
    servers[i].name = name;
    servers[i].fn = fn;
}

/* sceSifClientData: rpcd (16 bytes), command, buff, cbuff, end_function, end_param, serve (+0x24) */
#define CLIENT_SERVE 0x24

void hle_sceSifInitRpc(void) { }

void hle_sceSifBindRpc(void)  /* (client, id, mode) */
{
    uint32_t cd = ARG(0), id = ARG(1);
    int i = server_index(id);
    rr_sw(cd + CLIENT_SERVE, i < 0 ? 0 : (uint32_t)i + 1);  /* nonzero: bound */
    hle_log("  rpc bind %s\n", i < 0 ? "?" : servers[i].name);
    RET(0);
}

void hle_sceSifCallRpc(void)  /* (client, fno, mode, send, ssize, recv, rsize, end, end_param) */
{
    uint32_t cd = ARG(0), mode = ARG(2), send = ARG(3), recv = ARG(5), end = ARG(7);
    int fno = (int)ARG(1), ssize = (int)ARG(4), rsize = (int)ARG(6);
    uint32_t end_param = rr_lw(GW(29));  /* the ninth argument is on the stack */
    uint32_t s = rr_lw(cd + CLIENT_SERVE);
    if (s == 0 || s > (uint32_t)nservers) {
        hle_log("  rpc call on an unbound client %08X\n", cd);
        RET(-1);
        return;
    }
    int handled = servers[s - 1].fn && servers[s - 1].fn(fno, send, ssize, recv, rsize);
    if (!handled) {
        static struct { int s, fno; } seen[256];
        static int nseen;
        int known_call = 0;
        for (int k = 0; k < nseen; k++)
            if (seen[k].s == (int)s && seen[k].fno == fno) known_call = 1;
        if (!known_call && nseen < 256) {
            seen[nseen].s = (int)s; seen[nseen++].fno = fno;
            hle_log("  rpc %s: function %d not written (send %d:", servers[s - 1].name, fno, ssize);
            for (int k = 0; k < ssize && k < 32; k += 4) hle_log(" %08X", rr_lw(send + (uint32_t)k));
            hle_log(", receive %d, mode %u)\n", rsize, mode);
        }
        for (int k = 0; k < rsize; k++) rr_sb(recv + (uint32_t)k, 0);
    }
    if (end) kernel_guest_interrupt(end, end_param, 0, 0, 0);  /* an end function runs as an interrupt */
    RET(0);
}

void hle_sceSifCheckStatRpc(void) { RET(0); }  /* never busy: calls end at once */

/* ---- IOP modules ---- */
void hle_sceSifRebootIop(void)
{
    char path[128];
    hle_string(ARG(0), path, sizeof path);
    hle_log("  IOP reboot with %s\n", path);
    RET(1);
}

void hle_sceSifSyncIop(void) { RET(1); }

void hle_sceSifLoadModule(void)  /* (path, argc, argv) */
{
    static int next_id = 1;
    char path[128];
    hle_string(ARG(0), path, sizeof path);
    hle_log("  IOP load module %s\n", path);
    RET(next_id++);
}

/* ---- SIF commands ---- */
static struct { uint32_t fn, data; } handlers[2][32];  /* [0] system (0x80000000 | n), [1] user */
#define MAX_LISTENERS 8
static hle_cmd_fn listeners[MAX_LISTENERS];
static int nlisteners;

void hle_cmd_listen(hle_cmd_fn fn)
{
    if (nlisteners < MAX_LISTENERS) listeners[nlisteners++] = fn;
}

void hle_sceSifAddCmdHandler(void)  /* (cid, handler, data) */
{
    uint32_t cid = ARG(0);
    handlers[!(cid >> 31)][cid & 31].fn = ARG(1);
    handlers[!(cid >> 31)][cid & 31].data = ARG(2);
    hle_log("  SIF command handler %08X -> %08X\n", cid, ARG(1));
}

void hle_sif_deliver(uint32_t cid, uint32_t packet)
{
    uint32_t fn = handlers[!(cid >> 31)][cid & 31].fn;
    if (fn) hle_guest_call(fn, packet, handlers[!(cid >> 31)][cid & 31].data, 0, 0);
}

void hle_sceSifSendCmd(void)  /* (cid, packet, psize, src, dest, size) */
{
    static uint32_t id = 1;
    uint32_t cid = ARG(0), packet = ARG(1), src = ARG(3), dest = ARG(4);
    int psize = (int)ARG(2), size = (int)ARG(5);
    if (nlisteners == 0) {
        static int logged;
        if (logged++ < 20)
            hle_log("  SIF command %08X to the IOP (packet %d bytes, data %d bytes): no IOP module listens\n",
                    cid, psize, size);
    }
    for (int i = 0; i < nlisteners; i++) listeners[i](cid, packet, psize, src, dest, size);
    RET(id++);
}
