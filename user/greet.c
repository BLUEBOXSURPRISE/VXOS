#include "vx.h"

// Reads from the keyboard: read() waits (blocked, using no CPU) until you
// press Enter in the Shell window.
int main(void)
{
    char name[64];
    printf("What's your name? ");
    getline_vx(name, sizeof name);
    if (!name[0])
        printf("Mysterious! Hello anyway.\n");
    else
        printf("Hello, %s! Welcome to VXOS user mode.\n", name);
    return 0;
}
