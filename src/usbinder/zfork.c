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
    // zygote 会对请求方 fd 取 getsockname；匿名 AF_UNIX 会报 "Unsupported AF_UNIX
    // socket with empty path"，所以客户端自己也绑一个具名路径。
    struct sockaddr_un me; memset(&me, 0, sizeof(me));
    me.sun_family = AF_UNIX;
    snprintf(me.sun_path, sizeof(me.sun_path), "/data/local/tmp/guest/zfork.sock");
    unlink(me.sun_path);
    if (bind(fd, (struct sockaddr *)&me, sizeof(me)) < 0) perror("bind(client)");
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect"); return 1; }

    int n = argc - first;
    char hdr[32];
    int hl = snprintf(hdr, sizeof(hdr), "%d\n", n);
    if (write(fd, hdr, hl) != hl) { perror("write hdr"); return 1; }
    for (int i = first; i < argc; i++) {
        if (write(fd, argv[i], strlen(argv[i])) < 0 || write(fd, "\n", 1) != 1) { perror("write arg"); return 1; }
    }
    printf("sent %d args\n", n);
    // 回复是二进制：4 字节 pid（小端）+ 1 字节 usingWrapper
    unsigned char buf[8];
    ssize_t r = 0;
    while (r < 5) {
        ssize_t n = read(fd, buf + r, sizeof(buf) - (size_t)r);
        if (n <= 0) break;
        r += n;
    }
    if (r <= 0) { printf("read=%zd\n", r); return 1; }
    if (r >= 5) {
        // 回复走 Java DataOutputStream.writeInt → **大端**
        int pid = (int)(((unsigned)buf[0] << 24) | (buf[1] << 16) | (buf[2] << 8) | buf[3]);
        printf("REPLY pid=%d usingWrapper=%u\n", pid, buf[4]);
        return pid > 0 ? 0 : 1;
    }
    printf("reply[%zd]: (short)\n", r);
    return 1;
}
