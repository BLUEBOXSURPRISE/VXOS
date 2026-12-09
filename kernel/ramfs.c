#include "ramfs.h"
#include "heap.h"
#include "rtc.h"

struct ramfile {
    char name[RAMFS_NAME_MAX];
    char *data;
    uint32_t size;
    uint32_t mtime;
    uint32_t lba, sect;                 // where store.c last saved it (0 = nowhere)
    uint8_t used;
    uint8_t is_dir;
    uint8_t dirty;                      // changed since that save
};

#define FREED_MAX 256
static struct { uint32_t lba, sect; } freed[FREED_MAX];
static int nfreed, freed_overflow;

static void note_freed(struct ramfile *f)
{
    if (!f->lba)
        return;
    if (nfreed < FREED_MAX) {
        freed[nfreed].lba = f->lba;
        freed[nfreed].sect = f->sect;
        nfreed++;
    } else
        freed_overflow = 1;
    f->lba = f->sect = 0;
}

static struct ramfile files[RAMFS_MAX_FILES];
static uint32_t generation;             // bumps on every change

uint32_t ramfs_generation(void)
{
    return generation;
}

void ramfs_init(void)
{
    for (int i = 0; i < RAMFS_MAX_FILES; i++)
        files[i].used = 0;
}

static int slen(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static int same(const char *a, const char *b)
{
    for (int j = 0; ; j++) {
        if (a[j] != b[j])
            return 0;
        if (!a[j])
            return 1;
    }
}

// is name strictly inside folder dir ("/a/b" is inside "/a")?
static int inside(const char *name, const char *dir)
{
    int n = slen(dir);
    for (int i = 0; i < n; i++)
        if (name[i] != dir[i])
            return 0;
    return name[n] == '/';
}

static void set_name(struct ramfile *f, const char *name)
{
    generation++;
    int i = 0;
    for (; name[i] && i < RAMFS_NAME_MAX - 1; i++)
        f->name[i] = name[i];
    f->name[i] = 0;
}

static struct ramfile *find(const char *name)
{
    for (int i = 0; i < RAMFS_MAX_FILES; i++)
        if (files[i].used && same(files[i].name, name))
            return &files[i];
    return 0;
}

static struct ramfile *free_slot(void)
{
    for (int i = 0; i < RAMFS_MAX_FILES; i++)
        if (!files[i].used)
            return &files[i];
    return 0;
}

static int good_name(const char *name)
{
    if (!name || name[0] != '/' || !name[1])
        return 0;                       // need a real path like "/docs"
    int len = slen(name);
    if (len >= RAMFS_NAME_MAX || name[len - 1] == '/')
        return 0;
    for (int i = 0; name[i]; i++)
        if (name[i] == '/' && name[i + 1] == '/')
            return 0;                   // empty path part
    return 1;
}

int ramfs_mkdir(const char *name)
{
    if (!good_name(name))
        return -1;
    struct ramfile *f = find(name);
    if (f)
        return f->is_dir ? 0 : -2;      // already there (dir ok)
    f = free_slot();
    if (!f)
        return -3;
    set_name(f, name);
    f->data = 0;
    f->size = 0;
    f->is_dir = 1;
    f->mtime = rtc_stamp();
    f->lba = f->sect = 0;
    f->dirty = 1;
    f->used = 1;
    return 0;
}

int ramfs_write(const char *name, const char *data, uint32_t size)
{
    if (!good_name(name))
        return -1;
    struct ramfile *f = find(name);
    if (f && f->is_dir)
        return -2;                      // a folder owns this name
    if (!f)
        f = free_slot();
    if (!f)
        return -1;                      // table full
    char *buf = kmalloc(size ? size : 1);
    if (!buf)
        return -2;                      // out of heap
    for (uint32_t i = 0; i < size; i++)
        buf[i] = data[i];
    if (f->used && f->data)
        kfree(f->data);
    if (f->used)
        note_freed(f);                  // its old copy on disk is garbage now
    else
        f->lba = f->sect = 0;
    f->dirty = 1;
    set_name(f, name);
    f->data = buf;
    f->size = size;
    f->is_dir = 0;
    f->mtime = rtc_stamp();
    f->used = 1;
    return 0;
}

// store.c: hand over a kmalloc'd buffer instead of copying it (a 100 MB
// program must not need 200 MB while it loads)
int ramfs_adopt(const char *name, char *buf, uint32_t size)
{
    if (!good_name(name))
        return -1;
    struct ramfile *f = find(name);
    if (f && f->is_dir)
        return -2;
    if (!f)
        f = free_slot();
    if (!f)
        return -1;
    if (f->used && f->data)
        kfree(f->data);
    if (f->used)
        note_freed(f);
    else
        f->lba = f->sect = 0;
    f->dirty = 1;
    set_name(f, name);
    f->data = buf;
    f->size = size;
    f->is_dir = 0;
    f->mtime = rtc_stamp();
    f->used = 1;
    return 0;
}

const char *ramfs_read(const char *name, uint32_t *size)
{
    struct ramfile *f = find(name);
    if (!f || f->is_dir)
        return 0;
    if (size)
        *size = f->size;
    return f->data;
}

int ramfs_enum_t(int idx, const char **name, uint32_t *size, int *is_dir,
                 uint32_t *mtime)
{
    int n = 0;
    for (int i = 0; i < RAMFS_MAX_FILES; i++)
        if (files[i].used) {
            if (n == idx) {
                *name = files[i].name;
                *size = files[i].size;
                if (is_dir)
                    *is_dir = files[i].is_dir;
                if (mtime)
                    *mtime = files[i].mtime;
                return 1;
            }
            n++;
        }
    return 0;
}

int ramfs_enum(int idx, const char **name, uint32_t *size, int *is_dir)
{
    return ramfs_enum_t(idx, name, size, is_dir, 0);
}

int ramfs_stat(const char *name, uint32_t *size, int *is_dir, uint32_t *mtime)
{
    struct ramfile *f = find(name);
    if (f) {
        if (size) *size = f->size;
        if (is_dir) *is_dir = f->is_dir;
        if (mtime) *mtime = f->mtime;
        return 1;
    }
    // an implicit folder: no entry of its own, but things live inside.
    // It takes the date of the newest thing in it.
    uint32_t newest = 0;
    int found = 0;
    for (int i = 0; i < RAMFS_MAX_FILES; i++)
        if (files[i].used && inside(files[i].name, name)) {
            found = 1;
            if (files[i].mtime > newest)
                newest = files[i].mtime;
        }
    if (!found)
        return 0;
    if (size) *size = 0;
    if (is_dir) *is_dir = 1;
    if (mtime) *mtime = newest;
    return 1;
}

int ramfs_exists(const char *name)
{
    return ramfs_stat(name, 0, 0, 0);
}

void ramfs_set_mtime(const char *name, uint32_t mtime)
{
    struct ramfile *f = find(name);
    if (f)
        f->mtime = mtime;
}

int ramfs_count(void)
{
    int n = 0;
    for (int i = 0; i < RAMFS_MAX_FILES; i++)
        n += files[i].used;
    return n;
}

uint32_t ramfs_bytes(void)
{
    uint32_t n = 0;
    for (int i = 0; i < RAMFS_MAX_FILES; i++)
        if (files[i].used)
            n += files[i].size;
    return n;
}

static void wipe(struct ramfile *f)
{
    generation++;
    note_freed(f);
    if (f->data) {
        volatile char *d = f->data;
        for (uint32_t k = 0; k < f->size; k++)
            d[k] = 0;
        kfree(f->data);
    }
    f->data = 0;
    f->size = 0;
    f->used = 0;
}

// remove a file for good: its bytes are zeroed before the heap gets them
// back, so FileSafe's plaintext never lingers in RAM. 0 = ok, -1 = missing
int ramfs_delete(const char *name)
{
    struct ramfile *f = find(name);
    if (!f)
        return -1;
    wipe(f);
    return 0;
}

int ramfs_delete_tree(const char *name)
{
    int n = 0;
    for (int i = 0; i < RAMFS_MAX_FILES; i++)
        if (files[i].used &&
            (same(files[i].name, name) || inside(files[i].name, name))) {
            wipe(&files[i]);
            n++;
        }
    return n ? RAMFS_OK : RAMFS_EMISSING;
}

// "/a/x" with from="/a", to="/b" -> "/b/x"; 0 if it would be too long
static int rebase(const char *name, const char *from, const char *to,
                  char *out)
{
    int fl = slen(from), tl = slen(to), nl = slen(name);
    if (tl + (nl - fl) >= RAMFS_NAME_MAX)
        return 0;
    int k = 0;
    for (int i = 0; i < tl; i++)
        out[k++] = to[i];
    for (int i = fl; i < nl; i++)
        out[k++] = name[i];
    out[k] = 0;
    return 1;
}

static int check_pair(const char *from, const char *to)
{
    if (!good_name(to))
        return RAMFS_EBADNAME;
    if (!ramfs_exists(from))
        return RAMFS_EMISSING;
    if (same(from, to))
        return RAMFS_EEXISTS;
    if (inside(to, from))
        return RAMFS_EINSIDE;
    if (ramfs_exists(to))
        return RAMFS_EEXISTS;
    // every name that moves must still fit
    char tmp[RAMFS_NAME_MAX];
    for (int i = 0; i < RAMFS_MAX_FILES; i++)
        if (files[i].used && inside(files[i].name, from) &&
            !rebase(files[i].name, from, to, tmp))
            return RAMFS_ETOOLONG;
    return RAMFS_OK;
}

int ramfs_rename(const char *from, const char *to)
{
    int rc = check_pair(from, to);
    if (rc)
        return rc;
    char tmp[RAMFS_NAME_MAX];
    for (int i = 0; i < RAMFS_MAX_FILES; i++) {
        if (!files[i].used)
            continue;
        if (same(files[i].name, from))
            set_name(&files[i], to);
        else if (inside(files[i].name, from) &&
                 rebase(files[i].name, from, to, tmp))
            set_name(&files[i], tmp);
    }
    return RAMFS_OK;
}

int ramfs_copy(const char *from, const char *to)
{
    int rc = check_pair(from, to);
    if (rc)
        return rc;
    // pick what to copy first: the copies land in the same table
    static uint8_t pick[RAMFS_MAX_FILES];
    int need = 0;
    for (int i = 0; i < RAMFS_MAX_FILES; i++) {
        pick[i] = files[i].used &&
                  (same(files[i].name, from) || inside(files[i].name, from));
        need += pick[i];
    }
    if (ramfs_count() + need > RAMFS_MAX_FILES)
        return RAMFS_EFULL;
    char tmp[RAMFS_NAME_MAX];
    int is_dir = 0;
    ramfs_stat(from, 0, &is_dir, 0);
    if (is_dir && ramfs_mkdir(to) != 0)   // the copy is a real folder,
        return RAMFS_EFULL;               // even an implicit one's copy
    for (int i = 0; i < RAMFS_MAX_FILES; i++) {
        if (!pick[i])
            continue;
        if (same(files[i].name, from) && files[i].is_dir)
            continue;                     // made just above
        if (!rebase(files[i].name, from, to, tmp))
            continue;
        int r = files[i].is_dir ? ramfs_mkdir(tmp)
                                : ramfs_write(tmp, files[i].data, files[i].size);
        if (r != 0)
            return RAMFS_EFULL;
    }
    return RAMFS_OK;
}

// --- store.c's view: where each entry lives on disk ---------------------------

static struct ramfile *nth(int idx)
{
    int n = 0;
    for (int i = 0; i < RAMFS_MAX_FILES; i++)
        if (files[i].used && n++ == idx)
            return &files[i];
    return 0;
}

int ramfs_extent(int idx, uint32_t *lba, uint32_t *sect, int *dirty)
{
    struct ramfile *f = nth(idx);
    if (!f)
        return 0;
    *lba = f->lba;
    *sect = f->sect;
    *dirty = f->dirty || !f->lba;
    return 1;
}

void ramfs_set_extent(int idx, uint32_t lba, uint32_t sect)
{
    struct ramfile *f = nth(idx);
    if (f) {
        f->lba = lba;
        f->sect = sect;
        f->dirty = 0;
    }
}

void ramfs_all_dirty(void)
{
    for (int i = 0; i < RAMFS_MAX_FILES; i++)
        if (files[i].used) {
            files[i].dirty = 1;
            files[i].lba = files[i].sect = 0;
        }
    nfreed = 0;
}

int ramfs_take_freed(uint32_t *lba, uint32_t *sect, int *overflow)
{
    *overflow = freed_overflow;
    if (!nfreed) {
        freed_overflow = 0;
        return 0;
    }
    nfreed--;
    *lba = freed[nfreed].lba;
    *sect = freed[nfreed].sect;
    return 1;
}
