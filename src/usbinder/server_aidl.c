// server_aidl.c —— 用 AIDL 形态（code 5）注册服务，并回 AIDL 事务
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/android/binder.h>
#include "usbinder.h"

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

    // 循环读事务并用 AIDL 形态回复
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
        char tok[128] = {0}, arg[256] = {0};
        size_t a = ub_get_string16(rbuf + poff, tr.data_size, 0, tok, sizeof(tok));
        if (a) ub_get_string16(rbuf + poff, tr.data_size, a, arg, sizeof(arg));
        printf("txn code=%u tok=%s arg=%s\n", tr.code, tok, arg);
        fflush(stdout);

        if (tr.code != 0x5f504e47u) {   // 非 ping 的业务事务：回 [status][String16]
            uint8_t out[512]; size_t o = 0;
            int32_t st = 0;
            memcpy(out + o, &st, 4); o += 4;
            char msg[300];
            snprintf(msg, sizeof(msg), "aidl-server:%s", arg);
            o += ub_put_string16(out + o, msg);
            uint8_t w[1024];
            memset(w, 0, sizeof(w));
            uint32_t cmd = BC_REPLY;
            memcpy(w, &cmd, 4);
            uint8_t *p = w + 4 + sizeof(struct binder_transaction_data);
            memcpy(p, out, o);
            struct binder_transaction_data rtr;
            memset(&rtr, 0, sizeof(rtr));
            rtr.data_size = (binder_size_t)o;
            rtr.data.ptr.buffer = (binder_uintptr_t)(p - w);
            memcpy(w + 4, &rtr, sizeof(rtr));
            struct binder_write_read bw;
            memset(&bw, 0, sizeof(bw));
            bw.write_size = 4 + sizeof(rtr) + o;
            bw.write_buffer = (binder_uintptr_t)w;
            ioctl(fd, BINDER_WRITE_READ, &bw);
        }
    }
}
