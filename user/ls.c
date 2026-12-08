#include "vx.h"

// Lists a folder with open + getdents64, the way Linux's ls does.
int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
    int fd = open(dir, O_RDONLY | O_DIRECTORY, 0);
    if (fd < 0) {
        printf("ls: can't open %s\n", dir);
        return 1;
    }
    static char buf[4096];
    long n;
    while ((n = getdents64(fd, buf, sizeof buf)) > 0) {
        for (long off = 0; off < n;) {
            unsigned short reclen = *(unsigned short *)(buf + off + 16);
            unsigned char type = (unsigned char)buf[off + 18];
            const char *name = buf + off + 19;
            if (name[0] != '.')
                printf("%s%s\n", name, type == 4 ? "/" : "");
            off += reclen;
        }
    }
    close(fd);
    return 0;
}
