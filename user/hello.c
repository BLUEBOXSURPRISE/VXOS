#include "vx.h"

// The first VXOS program: it runs in ring 3, in its own address space,
// and asks the kernel to print for it with a Linux system call.
int main(int argc, char **argv)
{
    printf("Hello from user mode! I'm %s, process %d.\n", argv[0], getpid());
    printf("I live in ring 3 at %p -- the kernel's memory is off limits to me.\n",
           (void *)main);
    if (argc > 1) {
        printf("You gave me %d argument%s:", argc - 1, argc == 2 ? "" : "s");
        for (int i = 1; i < argc; i++)
            printf(" %s", argv[i]);
        printf("\n");
    }
    return 0;
}
