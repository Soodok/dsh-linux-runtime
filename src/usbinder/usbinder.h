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
#include <sys/uio.h>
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

// ---- fd 透传（SCM_RIGHTS）----
// fd 随帧头一起发：只挂在帧头的第一次 sendmsg 上（帧头 16 字节，内核把 fd 绑在这段数据上）。
// 接收端必须用 recvmsg 读帧头，才能拿到随帧到达的 fd。
// 注意：接收到的 fd 是本进程的新 fd 号（内核已复制），调用方负责 close。
#define UB_MAXFD 16

static inline void ub_close_fds(const int *fds, int nfd) {
    for (int i = 0; i < nfd; i++) close(fds[i]);
}

static inline int ub_send_hdr(int sock, const struct ub_hdr *h, const int *fds, int nfd) {
    if (nfd < 0 || nfd > UB_MAXFD) return -1;
    const char *p = (const char *)h;
    size_t left = sizeof(*h);
    int first = 1;
    union { struct cmsghdr c; char buf[CMSG_SPACE(sizeof(int) * UB_MAXFD)]; } u;
    while (left) {
        struct iovec iov = { (void *)p, left };
        struct msghdr m;
        memset(&m, 0, sizeof(m));
        m.msg_iov = &iov;
        m.msg_iovlen = 1;
        if (first && nfd > 0) {
            m.msg_control = u.buf;
            m.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)nfd);
            struct cmsghdr *c = CMSG_FIRSTHDR(&m);
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            c->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)nfd);
            memcpy(CMSG_DATA(c), fds, sizeof(int) * (size_t)nfd);
        }
        ssize_t k = sendmsg(sock, &m, MSG_NOSIGNAL);
        if (k < 0) { if (errno == EINTR) continue; return -1; }
        p += k; left -= (size_t)k; first = 0;
    }
    return 0;
}

// 收帧头并收集随帧到达的 fd 到 fds[]（最多 UB_MAXFD 个，超出的直接 close）
static inline int ub_recv_hdr(int sock, struct ub_hdr *h, int *fds, int *nfd) {
    union { struct cmsghdr c; char buf[CMSG_SPACE(sizeof(int) * UB_MAXFD)]; } u;
    char *p = (char *)h;
    size_t got = 0;
    *nfd = 0;
    while (got < sizeof(*h)) {
        struct iovec iov = { p + got, sizeof(*h) - got };
        struct msghdr m;
        memset(&m, 0, sizeof(m));
        m.msg_iov = &iov;
        m.msg_iovlen = 1;
        m.msg_control = u.buf;
        m.msg_controllen = sizeof(u.buf);
        ssize_t k = recvmsg(sock, &m, 0);
        if (k < 0) { if (errno == EINTR) continue; return -1; }
        if (k == 0) return -1;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                size_t n = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                const int *src = (const int *)CMSG_DATA(c);
                for (size_t i = 0; i < n; i++) {
                    if (*nfd < UB_MAXFD) fds[(*nfd)++] = src[i];
                    else close(src[i]);
                }
            }
        }
        got += (size_t)k;
    }
    return 0;
}

#endif
