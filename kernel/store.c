#include "store.h"
#include "ata.h"
#include "part.h"
#include "ramfs.h"
#include "heap.h"

// The store is BLUEBOXSURPRISE's own .WMBG format (from QuantumSquish!) on DR1:
// sector STORE_LBA holds a superblock (magic + file count), the next
// sectors hold one row per file (name, where, size, date), then every file
// lives on disk as its own WMBG archive.
//
// 2.2: a save only writes the files that changed since the last one, into
// free gaps between the files that didn't; the table and superblock are
// rewritten every time (the superblock last). The store fills its whole
// partition, so big programs fit.
//
// WMBG container law (same as qsquish):
//   "WMBG" | version u8 | method u8 | size u64 LE | payload
// We write version 1, method 0 (store).

#define WMBG_VERSION     1
#define WMBG_METHOD_STORE 0
#define WMBG_HDR         14

// v1 (OpenOS 1.1 .. VXOS 2.1): 8 table sectors, 76-byte rows, 64-byte names
#define V1_TABLE_SECTORS  8
#define V1_NAME           64
// v2 (VXOS 2.2): room for every ramfs file, 96-byte paths and a date
#define V2_TABLE_SECTORS  ((RAMFS_MAX_FILES * 112 + 511) / 512)
// the store starts at a different sector on each disk (store.h)
#define STORE_LBA         (ata_slave_selected() ? STORE_LBA_DRIVE : STORE_LBA_BOOT)
#define STORE_DATA_LBA    (STORE_LBA + 1 + V2_TABLE_SECTORS)
#define STAGE_SECT        128           // files stream through 64 KiB bites
#define MAX_STORE_SECT    (4u * 1024 * 1024)   // 2 GiB is plenty

struct store_sb {
    char magic[8];
    uint32_t version;
    uint32_t nfiles;
};

struct store_entry_v1 {
    char name[V1_NAME];
    uint32_t lba, size, sect;
};

struct store_entry {                  // v2 on-disk file table row
    char name[RAMFS_NAME_MAX];
    uint32_t lba;                     // first sector of the WMBG archive
    uint32_t size;                    // payload bytes (unsquished)
    uint32_t sect;                    // sectors the archive occupies
    uint32_t mtime;                   // rtc.h date stamp
};

static int sb_ok(struct store_sb *sb)
{
    for (int i = 0; i < 8; i++)
        if (sb->magic[i] != STORE_MAGIC[i])
            return 0;
    if (sb->version == 1)
        return sb->nfiles <= V1_TABLE_SECTORS * 512 / sizeof(struct store_entry_v1);
    return sb->version == 2 && sb->nfiles <= RAMFS_MAX_FILES;
}

// Store-drive law: if a second disk is attached, the filesystem LIVES there
// (the boot disk's copy is just the seed).
static int migrated;
static int clean_disk = -1;             // which disk the saved locations are on

static void store_disk_on(void)  { ata_use_slave(ata_slave_present()); }
static void store_disk_off(void) { ata_use_slave(0); }

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr64(uint8_t *p, uint64_t v)
{
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

// multi-sector ATA transfers are capped at 256 sectors per command
static int ata_rw(int write, uint32_t lba, uint32_t nsect, void *buf)
{
    uint8_t *p = buf;
    while (nsect) {
        uint32_t chunk = nsect > 256 ? 256 : nsect;
        int r = write ? ata_write(lba, chunk, p) : ata_read(lba, chunk, p);
        if (r != 0)
            return -1;
        p += (size_t)chunk * 512;
        lba += chunk;
        nsect -= chunk;
    }
    return 0;
}

// the last sector the store may use on the disk that's selected
static uint32_t store_end(void)
{
    uint32_t psize = part_size();
    uint32_t end = psize ? psize : STORE_LBA + 1 + V2_TABLE_SECTORS + 16384;
    if (end > STORE_LBA + MAX_STORE_SECT)
        end = STORE_LBA + MAX_STORE_SECT;
    return end;
}

static uint32_t used_sect;              // data sectors holding files right now
static uint32_t cap_sect;               // data sectors there are

// --- loading ----------------------------------------------------------------

static int restore(const char *name, uint32_t lba, uint32_t size,
                   uint32_t sect, uint32_t mtime, int keep_extent)
{
    if (!name[0] || sect == 0)
        return 0;
    int nl = 0;
    while (name[nl] && nl < RAMFS_NAME_MAX)
        nl++;
    if (nl && name[nl - 1] == '/') {    // folder: restore as a dir
        char dname[RAMFS_NAME_MAX];
        for (int j = 0; j < nl - 1; j++)
            dname[j] = name[j];
        dname[nl - 1] = 0;
        if (!dname[0] || ramfs_mkdir(dname) != 0)
            return 0;
        if (mtime)
            ramfs_set_mtime(dname, mtime);
        return 1;
    }
    uint8_t *buf = kmalloc(sect * 512);
    if (!buf)
        return 0;
    int ok = ata_rw(0, disk_lba(lba), sect, buf) == 0 &&
        buf[0] == 'W' && buf[1] == 'M' && buf[2] == 'B' && buf[3] == 'G' &&
        buf[4] == WMBG_VERSION && buf[5] == WMBG_METHOD_STORE &&
        rd64(buf + 6) == size;
    if (ok) {                           // slide the data to the front, keep it
        for (uint32_t i = 0; i < size; i++)
            buf[i] = buf[WMBG_HDR + i];
        ok = ramfs_adopt(name, (char *)buf, size) == 0;
    }
    if (!ok)
        kfree(buf);
    if (ok && mtime)
        ramfs_set_mtime(name, mtime);
    if (ok && keep_extent) {            // it's already safe on disk, right there
        const char *nm;
        uint32_t sz;
        int d;
        for (int i = 0; ramfs_enum(i, &nm, &sz, &d); i++) {
            int same = 1;
            for (int k = 0; same; k++) {
                if (nm[k] != name[k]) same = 0;
                if (!nm[k]) break;
            }
            if (same) {
                ramfs_set_extent(i, lba, sect);
                break;
            }
        }
    }
    return ok;
}

static int load_from(int slave_disk)
{
    static uint8_t sbsec[512];
    ata_use_slave(slave_disk);
    if (ata_read(disk_lba(STORE_LBA), 1, sbsec) != 0)
        return -1;
    struct store_sb *sb = (struct store_sb *)sbsec;
    if (!sb_ok(sb))
        return -1;                      // blank disk: nothing to restore

    static uint8_t table[V2_TABLE_SECTORS * 512];
    uint32_t tsect = sb->version == 1 ? V1_TABLE_SECTORS : V2_TABLE_SECTORS;
    if (ata_rw(0, disk_lba(STORE_LBA + 1), tsect, table) != 0)
        return -1;

    int count = 0;
    used_sect = 0;
    for (uint32_t f = 0; f < sb->nfiles; f++) {
        if (sb->version == 1) {         // an older store: rewrite it all later
            struct store_entry_v1 *e = (struct store_entry_v1 *)
                (table + (size_t)f * sizeof *e);
            char nm[RAMFS_NAME_MAX];
            int k = 0;
            for (; k < V1_NAME && e->name[k]; k++)
                nm[k] = e->name[k];
            nm[k] = 0;
            count += restore(nm, e->lba, e->size, e->sect, 0, 0);
        } else {
            struct store_entry *e = (struct store_entry *)
                (table + (size_t)f * sizeof *e);
            e->name[RAMFS_NAME_MAX - 1] = 0;
            count += restore(e->name, e->lba, e->size, e->sect, e->mtime, 1);
            used_sect += e->sect;
        }
    }
    clean_disk = sb->version == 2 ? slave_disk : -1;
    cap_sect = store_end() - STORE_DATA_LBA;
    return count;
}

int store_load(void)
{
    if (!ata_present() && !ata_slave_present())
        return 0;
    int n = load_from(1);               // the store drive, if attached
    if (n >= 0)
        return n;
    n = load_from(0);                   // else the boot-disk seed
    if (n < 0)
        return 0;                       // blank everywhere: fresh machine
    if (ata_slave_present() && store_flush() >= 0)
        migrated = 1;                   // first boot: the files move onto
    return n;                           // the store drive
}

int store_migrated(void) { return migrated; }

int store_files(void)
{
    if (!ata_present() && !ata_slave_present())
        return 0;
    static uint8_t sbsec[512];
    store_disk_on();
    int n = 0;
    if (ata_read(disk_lba(STORE_LBA), 1, sbsec) == 0) {
        struct store_sb *sb = (struct store_sb *)sbsec;
        if (sb_ok(sb))
            n = (int)sb->nfiles;
    }
    store_disk_off();
    return n;
}

// --- saving ---------------------------------------------------------------------

static int last_full;

static int write_archive(uint32_t lba, const char *data, uint32_t size)
{
    static uint8_t stage[STAGE_SECT * 512];
    uint8_t hdr[WMBG_HDR];
    hdr[0] = 'W'; hdr[1] = 'M'; hdr[2] = 'B'; hdr[3] = 'G';
    hdr[4] = WMBG_VERSION;
    hdr[5] = WMBG_METHOD_STORE;
    wr64(hdr + 6, size);
    uint32_t total = WMBG_HDR + size, pos = 0;
    while (pos < total) {
        uint32_t chunk = total - pos;
        if (chunk > sizeof stage)
            chunk = sizeof stage;
        uint32_t nsect = (chunk + 511) / 512;
        for (uint32_t i = 0; i < nsect * 512; i++) {
            uint32_t p = pos + i;
            stage[i] = i >= chunk ? 0 :
                       p < WMBG_HDR ? hdr[p] : (uint8_t)data[p - WMBG_HDR];
        }
        if (ata_rw(1, disk_lba(lba), nsect, stage) != 0)
            return -1;
        lba += nsect;
        pos += chunk;
    }
    return 0;
}

// the files already on disk, sorted by where they are (gaps = free space)
static uint32_t ext_lba[RAMFS_MAX_FILES], ext_sect[RAMFS_MAX_FILES];
static int next;

static void ext_add(uint32_t lba, uint32_t sect)
{
    int i = next++;
    while (i > 0 && ext_lba[i - 1] > lba) {
        ext_lba[i] = ext_lba[i - 1];
        ext_sect[i] = ext_sect[i - 1];
        i--;
    }
    ext_lba[i] = lba;
    ext_sect[i] = sect;
}

// first gap of at least need sectors; 0 = the disk is full
static uint32_t ext_find(uint32_t need, uint32_t lo, uint32_t hi)
{
    uint32_t at = lo;
    for (int i = 0; i < next; i++) {
        if (ext_lba[i] >= at + need)
            break;
        if (ext_lba[i] + ext_sect[i] > at)
            at = ext_lba[i] + ext_sect[i];
    }
    return at + need <= hi ? at : 0;
}

static int flush_locked(void)
{
    int disk = ata_slave_selected();
    if (disk != clean_disk) {           // saving onto another disk: everything
        ramfs_all_dirty();
        clean_disk = disk;
    }
    uint32_t lo = STORE_DATA_LBA, hi = store_end();
    cap_sect = hi > lo ? hi - lo : 0;
    next = 0;
    // pass 1: what's already safe on disk stays put
    const char *nm;
    uint32_t sz, mt, lba, sect;
    int rd, dirty;
    for (int i = 0; ramfs_extent(i, &lba, &sect, &dirty); i++)
        if (!dirty && lba >= lo && lba + sect <= hi && next < RAMFS_MAX_FILES)
            ext_add(lba, sect);
    // pass 2: changed files go into the gaps
    last_full = 0;
    for (int i = 0; ramfs_enum_t(i, &nm, &sz, &rd, &mt); i++) {
        if (!ramfs_extent(i, &lba, &sect, &dirty) || !dirty)
            continue;
        uint32_t dsz = 0;
        const char *data = rd ? "" : ramfs_read(nm, &dsz);
        if (!data)
            continue;
        uint32_t need = (WMBG_HDR + dsz + 511) / 512;
        uint32_t at = ext_find(need, lo, hi);
        if (!at) {
            last_full = 1;              // no room: it stays in RAM only
            continue;
        }
        if (write_archive(at, data, dsz) != 0)
            return -6;
        ramfs_set_extent(i, at, need);
        ext_add(at, need);
    }
    // pass 3: the table names every file that is on disk
    static uint8_t table[V2_TABLE_SECTORS * 512];
    for (uint32_t i = 0; i < sizeof table; i++)
        table[i] = 0;
    int count = 0;
    used_sect = 0;
    for (int i = 0; ramfs_enum_t(i, &nm, &sz, &rd, &mt) && count < RAMFS_MAX_FILES; i++) {
        if (!ramfs_extent(i, &lba, &sect, &dirty) || dirty)
            continue;
        struct store_entry *e = (struct store_entry *)(table + (size_t)count * sizeof *e);
        int k = 0;
        for (; nm[k] && k < RAMFS_NAME_MAX - 2; k++)
            e->name[k] = nm[k];
        if (rd)
            e->name[k++] = '/';         // trailing slash marks a folder
        e->name[k] = 0;
        e->lba = lba;
        e->size = rd ? 0 : sz;
        e->sect = sect;
        e->mtime = mt;
        used_sect += sect;
        count++;
    }
    if (ata_rw(1, disk_lba(STORE_LBA + 1), V2_TABLE_SECTORS, table) != 0)
        return -5;
    static uint8_t sbsec[512];
    for (int i = 0; i < 512; i++)
        sbsec[i] = 0;
    struct store_sb *sb = (struct store_sb *)sbsec;
    for (int i = 0; i < 8; i++)
        sb->magic[i] = STORE_MAGIC[i];
    sb->version = 2;
    sb->nfiles = (uint32_t)count;
    if (ata_write(disk_lba(STORE_LBA), 1, sbsec) != 0)
        return -4;
    return count;
}

int store_last_full(void) { return last_full; }
uint32_t store_capacity(void) { return cap_sect ? cap_sect * 512 : 8u * 1024 * 1024; }
uint32_t store_used(void) { return used_sect * 512; }

int store_flush(void)
{
    if (!ata_present() && !ata_slave_present())
        return -1;
    store_disk_on();
    int n = flush_locked();
    store_disk_off();
    return n;
}

// FileSafe's secure delete: after a save, zero the disk space that deleted
// or rewritten files used to occupy, so old plaintext can't be read back
int store_wipe_free(void)
{
    if (!ata_present() && !ata_slave_present())
        return -1;
    static uint8_t zeros[64 * 512];
    for (uint32_t i = 0; i < sizeof zeros; i++)
        zeros[i] = 0;
    int rc = 0, overflow = 0;
    uint32_t lba, sect;
    store_disk_on();
    while (ramfs_take_freed(&lba, &sect, &overflow)) {
        // never zero something a newer file now lives in
        int clash = 0;
        for (int i = 0; i < next; i++)
            if (ext_lba[i] < lba + sect && ext_lba[i] + ext_sect[i] > lba)
                clash = 1;
        for (uint32_t s = 0; !clash && s < sect; s += 64) {
            uint32_t n = sect - s < 64 ? sect - s : 64;
            if (ata_rw(1, disk_lba(lba + s), n, zeros) != 0) {
                rc = -2;
                break;
            }
        }
    }
    if (overflow) {                     // too many to remember: every gap
        uint32_t at = STORE_DATA_LBA, hi = store_end();
        for (int i = 0; i <= next && rc == 0; i++) {
            uint32_t end = i < next ? ext_lba[i] : hi;
            for (uint32_t s = at; s < end; s += 64) {
                uint32_t n = end - s < 64 ? end - s : 64;
                if (ata_rw(1, disk_lba(s), n, zeros) != 0) { rc = -2; break; }
            }
            if (i < next) at = ext_lba[i] + ext_sect[i];
        }
    }
    store_disk_off();
    return rc;
}
