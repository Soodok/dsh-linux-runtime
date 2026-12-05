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

// AIDL String16 编码：int32 字符数 + UTF-16 + 结尾 0 + 4 字节对齐
static inline size_t ub_put_string16(uint8_t *p, const char *s) {
    size_t len = strlen(s);
    uint32_t n = (uint32_t)len;
    memcpy(p, &n, 4);
    size_t off = 4;
    for (size_t i = 0; i < len; i++) { p[off++] = (uint8_t)s[i]; p[off++] = 0; }
    p[off++] = 0; p[off++] = 0;
    while (off % 4) p[off++] = 0;
    return off;
}

// 读一个 String16；返回下一个位置，找不到返回 0
static inline size_t ub_get_string16(const uint8_t *p, size_t n, size_t at, char *out, size_t cap) {
    if (at + 4 > n) return 0;
    uint32_t len; memcpy(&len, p + at, 4);
    if (len == 0 || len > 256) return 0;
    size_t need = 4 + ((size_t)len + 1) * 2;
    if (at + need > n || len + 1 > cap) return 0;
    for (uint32_t k = 0; k < len; k++) {
        unsigned ch = (unsigned)(p[at + 4 + k * 2] | (p[at + 5 + k * 2] << 8));
        if (ch < 32 || ch > 126) return 0;
        out[k] = (char)ch;
    }
    out[len] = 0;
    return at + ((need + 3) & ~(size_t)3);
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
