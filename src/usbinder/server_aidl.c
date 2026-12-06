// server_aidl.c —— 用 AIDL 形态（code 5）注册服务，并回 AIDL 事务
//   业务事务：回 [status][String16 "aidl-server:<arg>"]
//   DUMP_TRANSACTION(0x5F444D50)：与 AOSP 约定一致——dumpsys 把**它自己的输出端**
//     以 BINDER_TYPE_FD 对象放进请求 parcel，服务往这个 fd 写文本、关闭本进程副本，
//     回一个空 reply（dumpsys 读到 EOF 即结束）。方向是 客户端 → 服务，不是服务建 pipe 回传。
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/android/binder.h>
#include "usbinder.h"

#define PING_TXN 0x5f504e47u
#define DUMP_TXN 0x5f444d50u

static int fd;

static long transact(uint32_t handle, uint32_t code, const uint8_t *w, size_t wlen,
                     uint8_t *r, size_t rcap, size_t *rlen) {
    static uint8_t wbuf[2048], rbuf[2048];
    memset(wbuf, 0, sizeof(wbuf)); memset(rbuf, 0, sizeof(rbuf));
    uint32_t cmd = BC_TRANSACTION;
    size_t off = 0;
    memcpy(wbuf, &cmd, 4); off += 4;
    uint8_t *parcel = wbuf + 4 + sizeof(struct binder_transaction_data);
    memcpy(parcel, w, wlen);
    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof(tr));
    tr.target.handle = handle;
    tr.code = code;
    tr.data_size = (binder_size_t)wlen;
    tr.data.ptr.buffer = (binder_uintptr_t)(parcel - wbuf);
    memcpy(wbuf + off, &tr, sizeof(tr)); off += sizeof(tr);
    off += wlen;
    struct binder_write_read bwr;
    memset(&bwr, 0, sizeof(bwr));
    bwr.write_size = off;
    bwr.write_buffer = (binder_uintptr_t)wbuf;
    bwr.read_size = sizeof(rbuf);
    bwr.read_buffer = (binder_uintptr_t)rbuf;
    if (ioctl(fd, BINDER_WRITE_READ, &bwr) < 0) return -1;
    if (bwr.read_consumed < 4 + sizeof(struct binder_transaction_data)) return -1;
    struct binder_transaction_data rtr;
    memcpy(&rtr, rbuf + 4, sizeof(rtr));
    size_t roff = ((uintptr_t)rtr.data.ptr.buffer < bwr.read_consumed)
        ? (size_t)rtr.data.ptr.buffer
        : (size_t)((const uint8_t *)(uintptr_t)rtr.data.ptr.buffer - rbuf);
    size_t n = rtr.data_size < rcap ? (size_t)rtr.data_size : rcap;
    memcpy(r, rbuf + roff, n);
    if (rlen) *rlen = n;
    return 0;
}

// 回一个 BC_REPLY（data 可为 NULL，表示空 reply）
static void send_reply(const uint8_t *data, size_t n) {
    static uint8_t w[2048];
    memset(w, 0, sizeof(w));
    uint32_t cmd = BC_REPLY;
    memcpy(w, &cmd, 4);
    uint8_t *p = w + 4 + sizeof(struct binder_transaction_data);
    if (n) memcpy(p, data, n);
    struct binder_transaction_data rtr;
    memset(&rtr, 0, sizeof(rtr));
    rtr.data_size = (binder_size_t)n;
    rtr.data.ptr.buffer = (binder_uintptr_t)(p - w);
    memcpy(w + 4, &rtr, sizeof(rtr));
    struct binder_write_read bw;
    memset(&bw, 0, sizeof(bw));
    bw.write_size = 4 + sizeof(rtr) + n;
    bw.write_buffer = (binder_uintptr_t)w;
    ioctl(fd, BINDER_WRITE_READ, &bw);
}

// 在事务 parcel 的 offsets 表里找第一个 BINDER_TYPE_FD 对象，返回其 fd（没有返回 -1）。
// 偏移均为 rbuf 内的偏移；flat_binder_object 24 字节，handle 在 +8。
static int find_fd_object(const uint8_t *rbuf, size_t rlen,
                          size_t poff, size_t dsz, size_t ooff, size_t osz) {
    if (poff > rlen || dsz > rlen - poff || ooff > rlen || osz > rlen - ooff) return -1;
    for (size_t j = 0; j + 8 <= osz; j += 8) {
        uint64_t o;
        memcpy(&o, rbuf + ooff + j, 8);
        if (o > dsz || dsz - o < 24) continue;
        uint32_t t;
        memcpy(&t, rbuf + poff + o, 4);
        if (t == BINDER_TYPE_FD) {
            int32_t f;
            memcpy(&f, rbuf + poff + o + 8, 4);
            return f;
        }
    }
    return -1;
}

// 真实 AOSP 客户端（service call 等）的请求 parcel 前有严格模式头：
//   int32 strictMode(0x80000000) | int32 workSource(-1) | int32 'SYST'(0x53595354)
// 有就跳过 12 字节，没有（我们自己的客户端）返回 0。
static size_t skip_strict_header(const uint8_t *p, size_t n) {
    if (n < 12) return 0;
    uint32_t a, c;
    memcpy(&a, p, 4);
    memcpy(&c, p + 8, 4);
    return (a == 0x80000000u && c == 0x53595354u) ? 12 : 0;
}

int main(int argc, char **argv) {
    const char *name = argc > 1 ? argv[1] : "demo.aidl";
    fd = open("/dev/binder", O_RDWR);
    if (fd < 0) { perror("open"); return 1; }

    // AIDL addService: [token][name][flat_binder_object(BINDER)]
    uint8_t req[512];
    size_t off = 0;
    off += ub_put_string16(req + off, "android.os.IServiceManager");
    off += ub_put_string16(req + off, name);
    uint32_t otype = 0x73622a85u, oflags = 0x7fu;
    memcpy(req + off, &otype, 4); off += 4;
    memcpy(req + off, &oflags, 4); off += 4;
    uint64_t ptr = 0, cookie = 0;
    memcpy(req + off, &ptr, 8); off += 8;
    memcpy(req + off, &cookie, 8); off += 16;

    uint8_t rep[64]; size_t repn = 0;
    if (transact(0, 5, req, off, rep, sizeof(rep), &repn) < 0) { printf("addService transact failed\n"); return 2; }
    printf("addService(name=%s) status=%d\n", name, repn >= 4 ? *(int32_t *)rep : -999);
    fflush(stdout);

    // 循环读事务并回复
    for (;;) {
        uint8_t rbuf[2048];
        struct binder_write_read bwr;
        memset(&bwr, 0, sizeof(bwr));
        bwr.read_size = sizeof(rbuf);
        bwr.read_buffer = (binder_uintptr_t)rbuf;
        if (ioctl(fd, BINDER_WRITE_READ, &bwr) < 0) { perror("read"); return 3; }
        if (bwr.read_consumed < 4 + sizeof(struct binder_transaction_data)) continue;

        struct binder_transaction_data tr;
        memcpy(&tr, rbuf + 4, sizeof(tr));
        size_t poff = ((uintptr_t)tr.data.ptr.buffer < bwr.read_consumed)
            ? (size_t)tr.data.ptr.buffer
            : (size_t)((const uint8_t *)(uintptr_t)tr.data.ptr.buffer - rbuf);
        size_t ooff = ((uintptr_t)tr.data.ptr.offsets < bwr.read_consumed)
            ? (size_t)tr.data.ptr.offsets
            : (size_t)((const uint8_t *)(uintptr_t)tr.data.ptr.offsets - rbuf);

        if (tr.code == DUMP_TXN) {
            // parcel 与 offsets 在命令流之外，判界只能用读缓冲容量（read_consumed 只到 [cmd][tr]）
            int dfd = find_fd_object(rbuf, sizeof(rbuf), poff, tr.data_size,
                                     ooff, tr.offsets_size);
            printf("txn code=DUMP fd=%d\n", dfd);
            fflush(stdout);
            if (dfd >= 0) {
                char msg[160];
                int n = snprintf(msg, sizeof(msg), "usbinder-dump-ok svc=%s\n", name);
                if (write(dfd, msg, (size_t)n) < 0) perror("dump write");
                close(dfd);   // 这是 parcel 里 fd 的本进程副本，写完即关，让 dumpsys 读到 EOF
            }
            send_reply(NULL, 0);
            continue;
        }

        char tok[128] = {0}, arg[256] = {0};
        size_t base = skip_strict_header(rbuf + poff, tr.data_size);
        size_t a = ub_get_string16(rbuf + poff, tr.data_size, base, tok, sizeof(tok));
        if (a) ub_get_string16(rbuf + poff, tr.data_size, a, arg, sizeof(arg));
        printf("txn code=%u tok=%s arg=%s\n", tr.code, tok, arg);
        fflush(stdout);

        if (tr.code != PING_TXN) {   // 非 ping 的业务事务：回 [status][String16]
            uint8_t out[512]; size_t o = 0;
            int32_t st = 0;
            memcpy(out + o, &st, 4); o += 4;
            char msg[300];
            snprintf(msg, sizeof(msg), "aidl-server:%s", arg);
            o += ub_put_string16(out + o, msg);
            send_reply(out, o);
        }
    }
}
