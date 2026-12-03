#ifndef VXOS_WALLPAPER_H
#define VXOS_WALLPAPER_H

#include <stdint.h>

// Desktop wallpapers: gradient themes. The choice is a setting
// ("wallpaper" in /settings.txt), so it survives reboot.

void wallpaper_load(void);                 // read the saved choice
void wallpaper_next(void);                 // cycle + save
const char *wallpaper_name(void);
void wallpaper_paint(uint32_t w, uint32_t h);   // into the current clip

#endif
