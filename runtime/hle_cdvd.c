/* Rumble Revived: the CD drive (the IOP's cdvdfsv RPC servers), native (finding 007). It reads the
   user's own disc image, named by the RR_DISC environment variable: a .bin of raw 2352-byte
   sectors (MODE1 or MODE2 form 1, as the .cue says) or a 2048-byte .iso.

   Adapted from Downhill Revived's port/hle/cdvd.c (Copyright the Downhill Revived authors,
   GPL-3.0-or-later): the command numbers, buffer layouts, stream commands and the ISO 9660
   lookup are theirs. The raw-sector reader is ours (Rumble Racing is a CD). */
#include <stdlib.h>
#include <string.h>
#include "hle.h"

#define SECTOR 2048

static FILE *disc;
static long raw_size, raw_data;  /* bytes per stored sector, offset of the 2048 user bytes */

static void open_disc(void)
{
    const char *path = getenv("RR_DISC");
    uint8_t head[16];
    if (!path || !(disc = fopen(path, "rb"))) {
        hle_log("cdvd: set RR_DISC to the path of your Rumble Racing (USA) disc image (.bin or .iso)\n");
        exit(2);
    }
    raw_size = SECTOR, raw_data = 0;
    if (fread(head, 1, 16, disc) == 16 && head[0] == 0 && head[11] == 0 &&
        !memcmp(head + 1, "\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF", 10)) {
        raw_size = 2352;
        raw_data = head[15] == 2 ? 24 : 16;  /* MODE2 form 1: after the subheader */
    }
    hle_log("  cdvd: disc image %s (%ld-byte sectors)\n", path, raw_size);
}

static int read_sectors(uint32_t lsn, uint32_t count, uint8_t *dst)
{
    if (!disc) open_disc();
    for (uint32_t i = 0; i < count; i++) {
        if (fseek(disc, (long)(lsn + i) * raw_size + raw_data, SEEK_SET) != 0 ||
            fread(dst + (size_t)i * SECTOR, 1, SECTOR, disc) != SECTOR)
            return 0;
    }
    return 1;
}

static int read_guest(uint32_t lsn, uint32_t count, uint32_t dst)
{
    uint8_t *p = rr_ptr(dst);
    return p && read_sectors(lsn, count, p);
}

/* ---- ISO 9660: sceCdSearchFile's lookup ---- */
typedef struct {                 /* sceCdlFILE of this libcdvd: 32 bytes (Downhill's has a flag word more) */
    uint32_t lsn, size;
    char name[16];
    uint8_t date[8];
} CdFile;
_Static_assert(sizeof(CdFile) == 32, "sceCdlFILE");

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static int name_equal(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y) return 0;
    }
    return 1;
}

/* Finds `name` (no version) in the directory at lsn/size; fills lsn/size, nonzero if found. */
static int find_entry(uint32_t *lsn, uint32_t *size, const char *name, size_t len, int *is_dir, uint8_t *date)
{
    uint8_t sec[SECTOR];
    for (uint32_t off = 0; off < *size; off += SECTOR) {
        if (!read_sectors(*lsn + off / SECTOR, 1, sec))
            return 0;
        for (uint32_t i = 0; i < SECTOR && sec[i];) {
            const uint8_t *r = sec + i;
            size_t n = r[32], idlen = n;
            const char *id = (const char *)r + 33;
            for (size_t k = 0; k < n; k++)
                if (id[k] == ';') { idlen = k; break; }
            if (idlen && id[idlen - 1] == '.')  /* "NAME." for a name without extension */
                idlen--;
            if (idlen == len && name_equal(id, name, len)) {
                *lsn = le32(r + 2);
                *size = le32(r + 10);
                *is_dir = (r[25] & 2) != 0;
                if (date) memcpy(date, r + 18, 7);
                return 1;
            }
            i += r[0];
        }
    }
    return 0;
}

/* "\\DIR\\FILE.EXT;1" -> its first sector and size. */
static int search_file(const char *path, CdFile *out)
{
    uint8_t pvd[SECTOR], date[8] = {0};
    if (!read_sectors(16, 1, pvd))
        return 0;
    uint32_t lsn = le32(pvd + 156 + 2), size = le32(pvd + 156 + 10);
    int is_dir = 1;
    const char *p = path;
    while (*p == '\\' || *p == '/') p++;
    while (*p) {
        size_t len = strcspn(p, "\\/;");
        if (getenv("RR_CD_DUMP")) hle_log("  cd lookup '%.*s' in dir lsn %u size %u\n", (int)len, p, lsn, size);
        if (!is_dir || !find_entry(&lsn, &size, p, len, &is_dir, date))
            return 0;
        p += len;
        if (*p == ';') break;
        while (*p == '\\' || *p == '/') p++;
    }
    memset(out, 0, sizeof *out);
    out->lsn = lsn;
    out->size = size;
    const char *base = strrchr(path, '\\');
    snprintf(out->name, sizeof out->name, "%s", base ? base + 1 : path);
    memcpy(out->date, date, sizeof out->date);
    return 1;
}

static void zero(uint32_t recv, int rsize)
{
    for (int k = 0; k < rsize; k++) rr_sb(recv + (uint32_t)k, 0);
}

/* ---- servers ---- */
enum { SCECdComplete = 2 };

static int rpc_cd_init(int fno, uint32_t send, int ssize, uint32_t recv, int rsize)
{
    (void)fno, (void)send, (void)ssize;
    zero(recv, rsize);
    return 1;
}

static int rpc_cd_diskready(int fno, uint32_t send, int ssize, uint32_t recv, int rsize)
{
    (void)fno, (void)send, (void)ssize;
    zero(recv, rsize);
    if (rsize >= 4) rr_sw(recv, SCECdComplete);
    return 1;
}

/* S-commands: status queries; all succeed. */
enum { SCMD_GETDISKTYPE = 3, SCMD_GETERROR = 4, SCMD_STATUS = 12 };

static int rpc_cd_scmd(int fno, uint32_t send, int ssize, uint32_t recv, int rsize)
{
    (void)send, (void)ssize;
    zero(recv, rsize);
    if (rsize < 4) return 1;
    switch (fno) {
    case SCMD_GETDISKTYPE: rr_sw(recv, 0x12); break;  /* PS2 CD */
    case SCMD_GETERROR: break;
    case SCMD_STATUS: rr_sw(recv, 0x0A); break;       /* spinning, paused */
    default:
        hle_log("  cdvd S-command %d (send %d)\n", fno, ssize);
        rr_sw(recv, 1);
    }
    return 1;
}

/* N-commands: reads and the stream. */
enum { NCMD_READ = 1, NCMD_DVDREAD = 3, NCMD_SEEK = 5, NCMD_STANDBY, NCMD_STOP, NCMD_PAUSE, NCMD_STREAM,
       NCMD_DISKREADY = 14 };
enum { ST_START = 1, ST_READ, ST_STOP, ST_SEEK, ST_INIT, ST_STAT, ST_PAUSE, ST_RESUME, ST_SEEKF };

static uint32_t stream_lsn;
static int streaming;

static uint32_t stream(uint32_t a)
{
    switch (rr_lw(a + 12)) {
    case ST_START: case ST_SEEK: case ST_SEEKF:
        stream_lsn = rr_lw(a);
        streaming = 1;
        return 1;
    case ST_READ: {
        uint32_t n = rr_lw(a + 4);
        if (!streaming || !read_guest(stream_lsn, n, rr_lw(a + 8)))
            return 0;
        stream_lsn += n;
        return n;
    }
    case ST_STOP: case ST_PAUSE:
        streaming = 0;
        return 1;
    case ST_RESUME:
        streaming = 1;
        return 1;
    case ST_INIT:
        return 1;
    case ST_STAT:
        return streaming ? 0x7FFF : 0;  /* sectors buffered */
    }
    return 0;
}

static int rpc_cd_ncmd(int fno, uint32_t send, int ssize, uint32_t recv, int rsize)
{
    zero(recv, rsize);
    switch (fno) {
    case NCMD_READ: case NCMD_DVDREAD: {
        uint32_t lsn = rr_lw(send), n = rr_lw(send + 4), dst = rr_lw(send + 8);
        uint32_t pattern = rr_lw(send + 12) >> 16 & 0xFF;
        if (pattern != 0)
            hle_log("  cdvd read: sector size pattern %u not supported\n", pattern);
        hle_log("  cdvd read %u sectors at %u to %08X\n", n, lsn, dst);
        read_guest(lsn, n, dst);
        if (ssize >= 24 && rr_lw(send + 20))
            rr_sw(rr_lw(send + 20), n * SECTOR);  /* the read position */
        break;
    }
    case NCMD_STREAM:
        if (rsize >= 4) rr_sw(recv, stream(send));
        break;
    case NCMD_DISKREADY:
        if (rsize >= 4) rr_sw(recv, SCECdComplete);
        break;
    case NCMD_SEEK: case NCMD_STANDBY: case NCMD_STOP: case NCMD_PAUSE:
        break;
    default:
        return 0;
    }
    return 1;
}

/* sceCdSearchFile: the send buffer has the path at +0x20, after the result area (sceCdlFILE, 32
   bytes, at its start), where the IOP writes the result; the reply word is 1 if found
   (sceCdSearchFile at 0x10FFC8 builds this packet). */
static int rpc_cd_search(int fno, uint32_t send, int ssize, uint32_t recv, int rsize)
{
    char name[128];
    CdFile f;
    (void)fno, (void)ssize;
    hle_string(send + (uint32_t)sizeof(CdFile), name, sizeof name);
    if (getenv("RR_CD_DUMP")) {
        hle_log("  search packet:");
        for (uint32_t k = 0; k < 0x48; k++) {
            uint8_t c = rr_lbu(send + k);
            hle_log(c >= 32 && c < 127 ? "%c" : "<%02X>", c);
        }
        hle_log("\n");
    }
    int found = search_file(name, &f);
    hle_log("  sceCdSearchFile(%s): %s (lsn %u, %u bytes)\n", name, found ? "found" : "not found",
            found ? f.lsn : 0, found ? f.size : 0);
    if (found) memcpy(rr_ptr(send), &f, sizeof f);
    zero(recv, rsize);
    if (rsize >= 4) rr_sw(recv, (uint32_t)found);
    return 1;
}

void hle_cdvd_init(void)
{
    hle_rpc_register(0x80000592, "cdvd init", rpc_cd_init);
    hle_rpc_register(0x80000593, "cdvd S-command", rpc_cd_scmd);
    hle_rpc_register(0x80000595, "cdvd N-command", rpc_cd_ncmd);
    hle_rpc_register(0x80000597, "cdvd search file", rpc_cd_search);
    hle_rpc_register(0x8000059C, "cdvd disk ready", rpc_cd_diskready);
}
