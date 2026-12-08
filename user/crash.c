#include "vx.h"

// Tries to read the kernel's memory. User mode means it can't: the CPU
// stops it, TaskBoard ends just this program, and VXOS keeps running.
int main(void)
{
    printf("Trying to peek at the kernel at 0x100000...\n");
    volatile unsigned char *kernel = (volatile unsigned char *)0x100000;
    printf("Got %d -- that should never print!\n", kernel[0]);
    return 0;
}
