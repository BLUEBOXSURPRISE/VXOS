#include "vx.h"

// Burns CPU on purpose for a few seconds. The desktop stays smooth anyway:
// the timer takes the CPU back from it every 10 ms (preemption).
int main(void)
{
    long start = now_ms(), last = start;
    unsigned long loops = 0;
    printf("Spinning for 5 seconds -- try dragging a window meanwhile.\n");
    while (now_ms() - start < 5000) {
        loops++;
        if (now_ms() - last >= 1000) {
            last = now_ms();
            printf("  %ld s: %lu loops so far\n", (last - start) / 1000, loops);
        }
    }
    printf("Done: %lu loops.\n", loops);
    return 0;
}
