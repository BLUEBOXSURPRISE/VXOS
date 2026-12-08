#ifndef VXOS_FSOPS_H
#define VXOS_FSOPS_H

#include <stdint.h>
#include "path.h"

// VXOS 2.2's file system, the part people touch: starter folders, safe
// names, the Recycle Bin and the file clipboard (copy / cut / paste).
// Everything here works on ramfs and saves the drive (store_flush) when
// it changes something, so a crash never loses a rename or a delete.

#define FS_DOCUMENTS "/Documents"
#define FS_PICTURES  "/Pictures"
#define FS_DOWNLOADS "/Downloads"
#define FS_TRASH     "/.trash"          // the Recycle Bin (hidden folder)
#define FS_CLIP_MAX  32

void fs_layout_init(void);              // boot: starter folders exist

// dir + name -> path ("/" + "a" = "/a"); 0 = too long
int  fs_join(const char *dir, const char *name, char *out);
// a free path in dir for name: "a.txt", then "a (2).txt", "a (3).txt"...
int  fs_unique(const char *dir, const char *name, char *out);
int  fs_valid_name(const char *name);   // no '/', not empty, not "." / ".."
int  fs_new_folder(const char *dir, char *made);   // "New folder (2)"...
int  fs_new_file(const char *dir, char *made);     // "New text file.txt"
int  fs_rename(const char *path, const char *new_name, char *out);
int  fs_hidden(const char *name);       // dot-files stay out of sight

// the Recycle Bin
int  fs_trash(const char *path);        // move in, remember where from
int  fs_restore(const char *trash_name);
int  fs_purge(const char *trash_name);  // delete one item for good
int  fs_empty_trash(void);
int  fs_trash_origin(const char *trash_name, char *out);  // 1 = known
int  fs_in_trash(const char *path);

// the file clipboard
void fs_clip_set(const char *const *paths, int n, int cut);
int  fs_clip_count(void);
int  fs_paste(const char *dir);         // files pasted (copies or moves)

const char *fs_err(int rc);             // RAMFS_E* -> words

#endif
