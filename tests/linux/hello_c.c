#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    struct utsname u;
    uname(&u);
    printf("hello from a real Linux C program (%s %s)\n", u.sysname, u.release);
    char *p = malloc(100000);
    strcpy(p, "malloc works");
    puts(p);
    free(p);
    time_t t = time(0);
    printf("time: %ld, pid %d, args %d\n", (long)t, getpid(), argc);
    FILE *f = fopen("/hello.txt", "r");
    if (f) {
        char line[128];
        if (fgets(line, sizeof line, f))
            printf("first line of /hello.txt: %s", line);
        fclose(f);
    }
    return 0;
}
