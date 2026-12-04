#include <errno.h>
#include <stdio.h>
#include <sys/epoll.h>
#include <unistd.h>

int main(void) {
    int fds[2];
    int epfd = epoll_create1(EPOLL_CLOEXEC);
    struct epoll_event event = {.events = EPOLLIN, .data.u32 = 42};
    if (epfd < 0 || pipe(fds) != 0 || epoll_ctl(epfd, EPOLL_CTL_ADD, fds[0], &event) != 0) {
        perror("epoll setup");
        return 1;
    }
    if (epoll_pwait(epfd, &event, 1, 0, NULL) != 0) {
        perror("epoll_pwait control");
        return 1;
    }
    if (epoll_wait(epfd, &event, 1, 0) != 0) {
        perror("epoll_wait timeout");
        return 1;
    }
    if (write(fds[1], "x", 1) != 1 || epoll_wait(epfd, &event, 1, 1000) != 1 ||
        event.data.u32 != 42 || !(event.events & EPOLLIN)) {
        fprintf(stderr, "epoll_wait did not deliver the ready pipe\n");
        return 1;
    }
    if (epoll_wait(-1, &event, 1, 0) != -1 || errno != EBADF) {
        fprintf(stderr, "epoll_wait did not report EBADF\n");
        return 1;
    }
    puts("epoll timeout, ready event and EBADF verified");
    return 0;
}
