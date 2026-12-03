#ifndef VXOS_SPLASH_H
#define VXOS_SPLASH_H

// The TaskBoard boot screen: the board logo, the kernel name and a
// progress bar that kmain advances as each piece of the kernel comes up.
// It stays up for at least a second so the logo is actually seen.
void splash_show(void);
void splash_step(int percent, const char *what);

#endif
