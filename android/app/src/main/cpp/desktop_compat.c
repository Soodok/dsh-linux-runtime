#include <errno.h>
#include <sys/epoll.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#if defined(__GLIBC__) && defined(__x86_64__)
/* Xvfb uses glibc's legacy epoll_wait on x86_64. Android supports epoll_pwait. */
int epoll_wait(int epfd, struct epoll_event *events, int maxevents, int timeout) {
    return epoll_pwait(epfd, events, maxevents, timeout, NULL);
}

/* xterm expects alarm(0) to preserve the errno from opening its controlling tty. */
unsigned int alarm(unsigned int seconds) {
    const struct itimerval timer = {.it_value.tv_sec = seconds};
    struct itimerval previous;
    if (setitimer(ITIMER_REAL, &timer, &previous) < 0) return (unsigned int)-1;
    const struct timeval remaining = previous.it_value;
    return (unsigned int)remaining.tv_sec +
           (remaining.tv_usec >= 500000 || (remaining.tv_sec == 0 && remaining.tv_usec != 0));
}
#endif

/* X11 subprocesses request an identity already held by the Android app. */
static int keep_id(int unchanged) {
    if (unchanged) return 0;
    errno = EPERM;
    return -1;
}

int setuid(uid_t uid) { return keep_id(uid == getuid() && uid == geteuid()); }
int seteuid(uid_t uid) { return keep_id(uid == geteuid()); }
int setgid(gid_t gid) { return keep_id(gid == getgid() && gid == getegid()); }
int setegid(gid_t gid) { return keep_id(gid == getegid()); }
int setreuid(uid_t real, uid_t effective) {
    return keep_id((real == (uid_t)-1 || real == getuid()) &&
                   (effective == (uid_t)-1 || effective == geteuid()));
}
int setregid(gid_t real, gid_t effective) {
    return keep_id((real == (gid_t)-1 || real == getgid()) &&
                   (effective == (gid_t)-1 || effective == getegid()));
}
