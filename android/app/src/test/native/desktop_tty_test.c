#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    alarm(2);
    int fd = open("/dev/tty", O_RDWR);
    int open_error = errno;
    alarm(0);
    int reported_error = errno;
    if (fd >= 0) {
        close(fd);
        fprintf(stderr, "unexpected controlling tty\n");
        return 1;
    }
    if (reported_error != ENXIO) {
        fprintf(stderr, "expected ENXIO, got %s (%d); open returned errno %d\n",
                strerror(reported_error), reported_error, open_error);
        return 2;
    }
    puts("no controlling tty reported as ENXIO");
    return 0;
}
