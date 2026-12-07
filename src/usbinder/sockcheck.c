// sockcheck —— 复刻 android_get_control_socket 的校验逻辑，验证 init 传下来的 fd 是否合格
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/socket.h>

int main(int argc, char **argv) {
    if (argc < 2) { printf("usage: sockcheck <name>\n"); return 2; }
    char env[128];
    snprintf(env, sizeof(env), "ANDROID_SOCKET_%s", argv[1]);
    const char *v = getenv(env);
    printf("%s = %s\n", env, v ? v : "(null)");
    if (!v) return 1;
    int fd = atoi(v);
    struct stat sb;
    if (fstat(fd, &sb) < 0) { perror("fstat"); return 1; }
    printf("is_socket=%d mode=0%o\n", S_ISSOCK(sb.st_mode) ? 1 : 0, sb.st_mode & 07777);
    int acc = 0; socklen_t l = sizeof(acc);
    if (getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &acc, &l) == 0)
        printf("acceptconn=%d (%s)\n", acc, acc ? "listening" : "not listening");
    else perror("getsockopt");
    printf("fd_flags_cloexec=%d\n", fcntl(fd, F_GETFD) & FD_CLOEXEC ? 1 : 0);
    return 0;
}
