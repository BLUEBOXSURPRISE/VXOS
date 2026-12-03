#ifndef VXOS_SPLASH_H
#define VXOS_SPLASH_H

// The TaskBoard boot screen: the board logo, the kernel name and a
// progress bar that kmain advances as each piece of the kernel comes up.
// No artificial waiting -- it moves exactly as fast as the boot does.
void splash_show(void);
void splash_step(int percent, const char *what);

#endif
