#ifndef VXOS_FILEICON_H
#define VXOS_FILEICON_H

#include <stdint.h>

// One look for files everywhere (desktop + File Explorer): folders are
// yellow, pictures show a picture, text shows lines, programs are tiles,
// FileSafe files carry a padlock. s = icon size in pixels (16..64).

enum ficon_kind {
    FI_FOLDER, FI_TEXT, FI_IMAGE, FI_PROGRAM, FI_WEB, FI_LOCKED, FI_CODE,
    FI_OTHER, FI_TRASH, FI_TRASH_FULL,
};

enum ficon_kind ficon_kind(const char *name, int is_dir);
void ficon_draw(uint32_t x, uint32_t y, uint32_t s, enum ficon_kind k);
const char *ficon_type_name(const char *name, int is_dir);  // "Text document"

#endif
