#ifndef VXOS_ICONS_H
#define VXOS_ICONS_H

#include <stdint.h>

// Desktop icons, classic style: app shortcuts first, then the files and
// folders at the top of the disk, flowing down in columns. One click
// selects, a double click opens.

void icons_init(uint32_t work_h);
void icons_refresh(void);              // re-read the disk (new files appear)
void icons_paint(void);
int  icons_click(int mx, int my);      // 1 = an icon was hit
void icons_deselect(void);

#endif
