#include "fsops.h"
#include "ramfs.h"
#include "store.h"

#define TRASH_INDEX FS_TRASH "/.index"  // lines: "<name>\t<original path>"
#define INDEX_MAX   (RAMFS_MAX_FILES * 2 * PATH_MAX / 4)

static int slen(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

static int eq(const char *a, const char *b)
{
    for (int i = 0; ; i++) {
        if (a[i] != b[i])
            return 0;
        if (!a[i])
            return 1;
    }
}

static void cpy(char *d, const char *s, int max)
{
    int i = 0;
    for (; s[i] && i < max - 1; i++)
        d[i] = s[i];
    d[i] = 0;
}

void fs_layout_init(void)
{
    static const char *const dirs[] = {
        FS_DOCUMENTS, FS_PICTURES, FS_DOWNLOADS, FS_TRASH,
    };
    int made = 0;
    for (unsigned i = 0; i < sizeof dirs / sizeof dirs[0]; i++)
        if (!ramfs_exists(dirs[i]) && ramfs_mkdir(dirs[i]) == 0)
            made = 1;
    if (made)
        store_flush();
}

int fs_join(const char *dir, const char *name, char *out)
{
    int dl = slen(dir), nl = slen(name);
    int root = dl == 1 && dir[0] == '/';
    if ((root ? 1 : dl + 1) + nl >= PATH_MAX)
        return 0;
    int k = 0;
    if (!root)
        for (int i = 0; i < dl; i++)
            out[k++] = dir[i];
    out[k++] = '/';
    for (int i = 0; i < nl; i++)
        out[k++] = name[i];
    out[k] = 0;
    return 1;
}

int fs_valid_name(const char *name)
{
    if (!name[0] || eq(name, ".") || eq(name, ".."))
        return 0;
    for (int i = 0; name[i]; i++)
        if (name[i] == '/' || name[i] < 32 || name[i] > 126)
            return 0;
    return 1;
}

int fs_hidden(const char *name)
{
    return name[0] == '.';
}

int fs_unique(const char *dir, const char *name, char *out)
{
    if (!fs_join(dir, name, out))
        return 0;
    if (!ramfs_exists(out))
        return 1;
    // split "photo.png" into "photo" + ".png" (folders: no extension)
    int nl = slen(name), dot = nl;
    for (int i = nl - 1; i > 0; i--)
        if (name[i] == '.') { dot = i; break; }
    for (int n = 2; n < 1000; n++) {
        char cand[PATH_MAX];
        int k = 0;
        for (int i = 0; i < dot && k < PATH_MAX - 12; i++)
            cand[k++] = name[i];
        cand[k++] = ' ';
        cand[k++] = '(';
        if (n >= 100) cand[k++] = (char)('0' + n / 100);
        if (n >= 10) cand[k++] = (char)('0' + n / 10 % 10);
        cand[k++] = (char)('0' + n % 10);
        cand[k++] = ')';
        for (int i = dot; i < nl && k < PATH_MAX - 1; i++)
            cand[k++] = name[i];
        cand[k] = 0;
        if (!fs_join(dir, cand, out))
            return 0;
        if (!ramfs_exists(out))
            return 1;
    }
    return 0;
}

int fs_new_folder(const char *dir, char *made)
{
    if (!fs_unique(dir, "New folder", made))
        return RAMFS_ETOOLONG;
    int rc = ramfs_mkdir(made);
    if (rc == -3)
        return RAMFS_EFULL;
    if (rc)
        return RAMFS_EBADNAME;
    store_flush();
    return RAMFS_OK;
}

int fs_new_file(const char *dir, char *made)
{
    if (!fs_unique(dir, "New text file.txt", made))
        return RAMFS_ETOOLONG;
    if (ramfs_write(made, "", 0) != 0)
        return RAMFS_EFULL;
    store_flush();
    return RAMFS_OK;
}

int fs_rename(const char *path, const char *new_name, char *out)
{
    if (!fs_valid_name(new_name))
        return RAMFS_EBADNAME;
    char dir[PATH_MAX];
    path_parent(path, dir);
    if (!fs_join(dir, new_name, out))
        return RAMFS_ETOOLONG;
    if (eq(out, path))
        return RAMFS_OK;                // same name: nothing to do
    int rc = ramfs_rename(path, out);
    if (rc == RAMFS_OK)
        store_flush();
    return rc;
}

// --- the Recycle Bin ----------------------------------------------------------

int fs_in_trash(const char *path)
{
    int n = slen(FS_TRASH);
    for (int i = 0; i < n; i++)
        if (path[i] != FS_TRASH[i])
            return 0;
    return path[n] == '/' || !path[n];
}

// the index as one heap string; callers write it back with index_put
static char index_buf[INDEX_MAX];

static int index_get(void)
{
    uint32_t n = 0;
    const char *d = ramfs_read(TRASH_INDEX, &n);
    if (!d)
        n = 0;
    if (n > INDEX_MAX - 1)
        n = INDEX_MAX - 1;
    for (uint32_t i = 0; i < n; i++)
        index_buf[i] = d[i];
    index_buf[n] = 0;
    return (int)n;
}

static void index_put(int n)
{
    ramfs_write(TRASH_INDEX, index_buf, (uint32_t)n);
}

// drop the line for name; returns the new length
static int index_drop(int n, const char *name)
{
    int i = 0, k = 0;
    while (i < n) {
        int s = i;
        while (i < n && index_buf[i] != '\n')
            i++;
        int e = i;                      // [s, e) is one line
        if (i < n) i++;
        int tab = s;
        while (tab < e && index_buf[tab] != '\t')
            tab++;
        int nl = slen(name), match = tab - s == nl;
        for (int j = 0; match && j < nl; j++)
            if (index_buf[s + j] != name[j])
                match = 0;
        if (match)
            continue;
        for (int j = s; j < e; j++)
            index_buf[k++] = index_buf[j];
        index_buf[k++] = '\n';
    }
    index_buf[k] = 0;
    return k;
}

int fs_trash_origin(const char *trash_name, char *out)
{
    int n = index_get();
    int nl = slen(trash_name);
    for (int i = 0; i < n;) {
        int s = i;
        while (i < n && index_buf[i] != '\t' && index_buf[i] != '\n')
            i++;
        int match = i - s == nl && index_buf[i] == '\t';
        for (int j = 0; match && j < nl; j++)
            if (index_buf[s + j] != trash_name[j])
                match = 0;
        if (index_buf[i] == '\t')
            i++;
        int o = i;
        while (i < n && index_buf[i] != '\n')
            i++;
        if (match) {
            int k = 0;
            for (int j = o; j < i && k < PATH_MAX - 1; j++)
                out[k++] = index_buf[j];
            out[k] = 0;
            return 1;
        }
        if (i < n) i++;
    }
    return 0;
}

int fs_trash(const char *path)
{
    if (fs_in_trash(path))              // already in the bin: gone for good
        return ramfs_delete_tree(path);
    ramfs_mkdir(FS_TRASH);
    char dst[PATH_MAX];
    if (!fs_unique(FS_TRASH, path_basename(path), dst))
        return RAMFS_ETOOLONG;
    int rc = ramfs_rename(path, dst);
    if (rc)
        return rc;
    int n = index_get();
    const char *tn = path_basename(dst);
    if (n + slen(tn) + slen(path) + 2 < INDEX_MAX) {
        for (int i = 0; tn[i]; i++) index_buf[n++] = tn[i];
        index_buf[n++] = '\t';
        for (int i = 0; path[i]; i++) index_buf[n++] = path[i];
        index_buf[n++] = '\n';
        index_put(n);
    }
    store_flush();
    return RAMFS_OK;
}

// make every folder on the way to path (restoring into a deleted folder)
static void make_parents(const char *path)
{
    char p[PATH_MAX];
    cpy(p, path, PATH_MAX);
    for (int i = 1; p[i]; i++)
        if (p[i] == '/') {
            p[i] = 0;
            if (!ramfs_exists(p))
                ramfs_mkdir(p);
            p[i] = '/';
        }
}

int fs_restore(const char *trash_name)
{
    char src[PATH_MAX], orig[PATH_MAX], dst[PATH_MAX];
    if (!fs_join(FS_TRASH, trash_name, src) || !ramfs_exists(src))
        return RAMFS_EMISSING;
    if (!fs_trash_origin(trash_name, orig))
        fs_join("/", trash_name, orig);   // unknown origin: the desktop
    char dir[PATH_MAX];
    path_parent(orig, dir);
    make_parents(orig);
    if (!fs_unique(dir, path_basename(orig), dst))
        return RAMFS_ETOOLONG;
    int rc = ramfs_rename(src, dst);
    if (rc)
        return rc;
    index_put(index_drop(index_get(), trash_name));
    store_flush();
    return RAMFS_OK;
}

int fs_purge(const char *trash_name)
{
    char src[PATH_MAX];
    if (!fs_join(FS_TRASH, trash_name, src))
        return RAMFS_EMISSING;
    int rc = ramfs_delete_tree(src);
    index_put(index_drop(index_get(), trash_name));
    store_flush();
    store_wipe_free();                  // deleted means deleted: off the disk too
    return rc;
}

int fs_empty_trash(void)
{
    int n = 0;
    for (;;) {                          // delete_tree reshuffles the table:
        const char *nm;                 // rescan from the top each time
        uint32_t sz;
        int dir, hit = 0;
        for (int i = 0; ramfs_enum(i, &nm, &sz, &dir); i++)
            if (fs_in_trash(nm) && !eq(nm, FS_TRASH) && !eq(nm, TRASH_INDEX)) {
                char p[PATH_MAX];
                cpy(p, nm, PATH_MAX);
                ramfs_delete_tree(p);
                n++;
                hit = 1;
                break;
            }
        if (!hit)
            break;
    }
    ramfs_write(TRASH_INDEX, "", 0);
    store_flush();
    store_wipe_free();
    return n;
}

// --- the clipboard --------------------------------------------------------------

static char clip[FS_CLIP_MAX][PATH_MAX];
static int clip_n;
static int clip_cut;

void fs_clip_set(const char *const *paths, int n, int cut)
{
    clip_n = 0;
    for (int i = 0; i < n && clip_n < FS_CLIP_MAX; i++)
        cpy(clip[clip_n++], paths[i], PATH_MAX);
    clip_cut = cut;
}

int fs_clip_count(void)
{
    return clip_n;
}

int fs_paste(const char *dir)
{
    int done = 0;
    for (int i = 0; i < clip_n; i++) {
        if (!ramfs_exists(clip[i]))
            continue;
        char dst[PATH_MAX];
        if (!fs_unique(dir, path_basename(clip[i]), dst))
            continue;
        int rc = clip_cut ? ramfs_rename(clip[i], dst)
                          : ramfs_copy(clip[i], dst);
        if (rc == RAMFS_OK) {
            done++;
            if (clip_cut)
                cpy(clip[i], dst, PATH_MAX);   // a second paste copies on
        }
    }
    if (clip_cut)
        clip_cut = 0;
    if (done)
        store_flush();
    return done;
}

const char *fs_err(int rc)
{
    switch (rc) {
    case RAMFS_OK:       return "done";
    case RAMFS_EMISSING: return "it isn't there any more";
    case RAMFS_EEXISTS:  return "something already has that name";
    case RAMFS_ETOOLONG: return "that name is too long";
    case RAMFS_EINSIDE:  return "a folder can't go inside itself";
    case RAMFS_EFULL:    return "the disk is full";
    case RAMFS_EBADNAME: return "names can't be empty or contain /";
    }
    return "that didn't work";
}
