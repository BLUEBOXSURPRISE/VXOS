#ifndef VXOS_SHOT_H
#define VXOS_SHOT_H

// Print Screen: save the whole screen as /shotN.png (scaled to a third,
// so it fits the drive and opens in Paint). Returns the file name, or 0.
const char *shot_take(void);

#endif
