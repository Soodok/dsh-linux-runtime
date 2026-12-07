// zfork —— 按 Android 14 的 ZygoteCommandBuffer 协议（换行分帧）发 fork 请求
// 格式：第一行是参数个数（ASCII），其后每行一个参数，均以 '\n' 结尾。
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

int main(int argc, char **argv) {
    const char *path = "/data/local/tmp/guest/dev/socket/zygote";
    int first = 1;
    if (argc > 2 && strcmp(argv[1], "-p") == 0) { path = argv[2]; first = 3; }
    if (argc <= first) { fprintf(stderr, "usage: zfork [-p sock] arg1 arg2 ...\n"); return 2; }

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect"); return 1; }

    int n = argc - first;
    char hdr[32];
    int hl = snprintf(hdr, sizeof(hdr), "%d\n", n);
    if (write(fd, hdr, hl) != hl) { perror("write hdr"); return 1; }
    for (int i = first; i < argc; i++) {
        if (write(fd, argv[i], strlen(argv[i])) < 0 || write(fd, "\n", 1) != 1) { perror("write arg"); return 1; }
    }
    printf("sent %d args\n", n);
    char buf[512];
    ssize_t r = read(fd, buf, sizeof(buf) - 1);
    if (r <= 0) { printf("read=%zd\n", r); return 1; }
    buf[r] = 0;
    printf("reply[%zd]: %s\n", r, buf);
    return 0;
}
