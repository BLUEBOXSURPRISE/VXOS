#ifndef OPENOS_RAMFS_H
#define OPENOS_RAMFS_H

#include <stdint.h>

// Writable RAM filesystem (kmalloc-backed): the live copy of every file;
// store.c saves it to the drive. Names are absolute paths ("/note.txt");
// directories exist implicitly when a stored path has that prefix, or
// explicitly via ramfs_mkdir (so empty folders survive too). Every entry
// carries a date stamp (rtc.h's packed format) of its last change.

#define RAMFS_MAX_FILES 512
#define RAMFS_NAME_MAX  96

#define RAMFS_OK        0
#define RAMFS_EMISSING  (-1)
#define RAMFS_EEXISTS   (-2)
#define RAMFS_ETOOLONG  (-3)
#define RAMFS_EINSIDE   (-4)          // a folder can't go inside itself
#define RAMFS_EFULL     (-5)          // table full or out of memory
#define RAMFS_EBADNAME  (-6)

void ramfs_init(void);
int  ramfs_write(const char *name, const char *data, uint32_t size); // 0 = ok
int  ramfs_mkdir(const char *name);   // 0 ok, -1 bad name, -2 file exists, -3 full
const char *ramfs_read(const char *name, uint32_t *size);            // 0 = missing
int  ramfs_delete(const char *name);                                // zeroed, then freed
int  ramfs_enum(int idx, const char **name, uint32_t *size, int *is_dir); // 0 = no more

// 2.2: the real file system
int  ramfs_enum_t(int idx, const char **name, uint32_t *size, int *is_dir,
                  uint32_t *mtime);
int  ramfs_stat(const char *name, uint32_t *size, int *is_dir, uint32_t *mtime);
int  ramfs_exists(const char *name);   // file, folder, or a folder by prefix
void ramfs_set_mtime(const char *name, uint32_t mtime);
int  ramfs_rename(const char *from, const char *to);   // moves folders whole
int  ramfs_copy(const char *from, const char *to);     // copies folders whole
int  ramfs_delete_tree(const char *name);              // a folder + all inside
int  ramfs_count(void);
uint32_t ramfs_bytes(void);                            // total file bytes
uint32_t ramfs_generation(void);   // changes whenever any file does

// store.c: each entry's saved copy on disk (by ramfs_enum index), so a
// save only writes what changed; space freed by deletes is remembered
// for FileSafe's secure wipe
int  ramfs_adopt(const char *name, char *kbuf, uint32_t size);  // takes kbuf
int  ramfs_extent(int idx, uint32_t *lba, uint32_t *sect, int *dirty);
void ramfs_set_extent(int idx, uint32_t lba, uint32_t sect);
void ramfs_all_dirty(void);
int  ramfs_take_freed(uint32_t *lba, uint32_t *sect, int *overflow);

#endif
