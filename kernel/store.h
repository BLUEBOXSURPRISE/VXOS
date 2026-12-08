#ifndef OPENOS_STORE_H
#define OPENOS_STORE_H

#include <stdint.h>

// DR1 store: every ramfs file squished to the main drive in BLUEBOXSURPRISE's
// .WMBG format (QuantumSquish container, method 0 = store) so it survives
// power-off. store_flush() writes them; store_load() copies them back
// into ramfs at boot. Superblock + file table + data sectors.

#define STORE_LBA_BOOT    4224        // the store on the boot disk (after the
                                      // two 1 MiB kernel slots, since 2.2)
#define STORE_LBA_DRIVE   2048        // the store drive: no kernels, unchanged
#define STORE_MAX_SECTORS 16384       // 8 MiB of files (2.2; was 4)
#define STORE_MAGIC       "OPENOSST"

int store_load(void);                 // boot: returns files restored (-1 err)
int store_flush(void);                // save ramfs -> DR1; returns file count
int store_wipe_free(void);            // zero the unused data area (secure delete)
int store_files(void);                // files in the on-disk store
int store_migrated(void);             // 1 = filesystem moved to the store drive

int store_last_full(void);            // 1 = the last save ran out of room
uint32_t store_capacity(void);        // bytes the drive can hold
uint32_t store_used(void);            // bytes the last save wrote

#endif
