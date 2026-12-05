// usbinder.h —— 用户态 binder 代理的最小闭环（POC）
//
// 目标：在没有内核 binder 权限的普通 uid 下，用两个进程 + Unix socket
//      跑通一次 binder 事务的"线格式"：BC_TRANSACTION -> BR_REPLY。
// 说明：这是代理通道的原型，服务端目前只做 echo；后续把 broker 换成
//      真正的服务注册表，就是 VMOS 那类"用户态 binder"的骨架。
#ifndef USBINDER_H
#define USBINDER_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/un.h>

#define UB_MAGIC 0x5542494eU   // 'UBIN'
#define UB_PATH  "/data/local/tmp/usbinder.sock"

// 套接字路径：默认 /data/local/tmp（adb/root 场景），App 里用 USBINDER_SOCK 指到自己的 filesDir
// （App 进程对 /data/local/tmp 没有写权限，硬编码会导致 broker bind 失败）。
static inline const char *ub_sock_path(void) {
    const char *p = getenv("USBINDER_SOCK");
    return (p && p[0]) ? p : UB_PATH;
}

// 帧：magic | type | write_size | read_size | write_bytes...
// type 1 = 一次 write_read 往返
struct ub_hdr {
    uint32_t magic;
    uint32_t type;
    uint32_t write_size;
    uint32_t read_size;
};

static inline int ub_write_all(int fd, const void *buf, size_t n) {
    const char *p = (const char *)buf;
    while (n) {
        ssize_t k = write(fd, p, n);
        if (k <= 0) { if (errno == EINTR) continue; return -1; }
        p += k; n -= (size_t)k;
    }
    return 0;
}

static inline int ub_read_all(int fd, void *buf, size_t n) {
    char *p = (char *)buf;
    while (n) {
        ssize_t k = read(fd, p, n);
        if (k <= 0) { if (errno == EINTR) continue; return -1; }
        p += k; n -= (size_t)k;
    }
    return 0;
}

#endif
