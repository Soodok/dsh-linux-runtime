// sockexec <name> <sockpath> <program> [args...]
// 模拟 init 的 socket 语义：创建并监听 Unix socket，把 fd 通过 ANDROID_SOCKET_<name> 传给子进程。
// 真实 init 就是这么给 tombstoned / vold / netd 传 socket 的（android_get_control_socket）。
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <errno.h>

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: %s <name> <sockpath> <program> [args...]\n", argv[0]); return 2; }
    const char *name = argv[1], *path = argv[2];

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof(sa.sun_path) - 1);
    unlink(path);
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("bind"); return 1; }
    if (listen(fd, 8) < 0) { perror("listen"); return 1; }

    // 让 fd 在 exec 后保留（Android 要求 socket fd 是继承的）
    int flags = fcntl(fd, F_GETFD);
    if (flags >= 0) fcntl(fd, F_SETFD, flags & ~FD_CLOEXEC);
    char envname[128], envval[32];
    snprintf(envname, sizeof(envname), "ANDROID_SOCKET_%s", name);
    snprintf(envval, sizeof(envval), "%d", fd);
    setenv(envname, envval, 1);

    execv(argv[3], &argv[3]);
    perror("execv");
    return 1;
}
