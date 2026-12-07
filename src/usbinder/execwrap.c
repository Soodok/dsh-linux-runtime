// execwrap —— 打印 socket env/fd 后 exec 目标程序（诊断 zygote 拿不到 fd 的问题）
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: execwrap <prog> [args...]\n"); return 2; }
    for (int i = 0; i < 4; i++) {
        const char *names[4] = {"ANDROID_SOCKET_zygote", "ANDROID_SOCKET_usap_pool_primary", "ANDROID_ROOT", "ANDROID_DATA"};
        const char *v = getenv(names[i]);
        fprintf(stderr, "[execwrap] %s=%s\n", names[i], v ? v : "(null)");
        if (v && strncmp(names[i], "ANDROID_SOCKET", 14) == 0) {
            int fd = atoi(v);
            struct stat sb;
            if (fstat(fd, &sb) == 0)
                fprintf(stderr, "[execwrap]   fd=%d is_socket=%d mode=0%o\n", fd, S_ISSOCK(sb.st_mode) ? 1 : 0, sb.st_mode & 07777);
            else perror("[execwrap] fstat");
        }
    }
    fflush(stderr);
    execv(argv[1], argv + 1);
    perror("[execwrap] execv");
    return 127;
}
