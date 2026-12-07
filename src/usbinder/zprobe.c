// zprobe —— 探测 zygote socket 的协议形态（发几种最小 payload，看 zygote 怎么反应）
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

static int connect_to(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return -1; }
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect"); close(fd); return -1; }
    return fd;
}

int main(int argc, char **argv) {
    const char *path = (argc > 1) ? argv[1] : "/data/local/tmp/guest/dev/socket/zygote";
    int mode = (argc > 2) ? atoi(argv[2]) : 1;
    int fd = connect_to(path);
    if (fd < 0) return 1;
    printf("connected fd=%d mode=%d\n", fd, mode);
    if (mode == 1) {
        char z[1] = {0};
        printf("write %zd\n", write(fd, z, 1));
    } else if (mode == 2) {
        char z[8] = {0};
        printf("write %zd\n", write(fd, z, 8));
    } else if (mode == 3) {
        // 经典形态：一连串 NUL 结尾字符串，最后再来一个 NUL
        const char *args = "--runtime-args\0com.dsh.Probe\0";
        printf("write %zd\n", write(fd, args, strlen(args) + 1 + 1));
    }
    char buf[256];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    printf("read=%zd\n", n);
    if (n > 0) {
        buf[n] = 0;
        printf("reply[%zd]: ", n);
        for (ssize_t i = 0; i < n && i < 32; i++) printf("%02x ", (unsigned char)buf[i]);
        printf("\n");
    }
    close(fd);
    return 0;
}
