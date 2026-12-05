// client_aidl.c —— 用 AIDL 形态的 parcel 走我们的 broker（验证路由与编解码）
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
    static uint8_t wbuf[1024], rbuf[1024];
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
    if (ioctl(fd, BINDER_WRITE_READ, &bwr) < 0) { perror("WRITE_READ"); return -1; }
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
    const char *name = argc > 1 ? argv[1] : "demo.echo";
    const char *msg  = argc > 2 ? argv[2] : "hello-aidl";
    fd = open("/dev/binder", O_RDWR);
    if (fd < 0) { perror("open"); return 1; }

    // getService（用 broker 的 raw 路径，code 1）
    uint8_t q[128];
    uint32_t nlen = (uint32_t)strlen(name);
    memcpy(q, &nlen, 4); memcpy(q + 4, name, nlen);
    uint8_t r[64]; size_t rn = 0;
    if (transact(0, 1, q, 4 + nlen, r, sizeof(r), &rn) < 0 || rn < 4) { printf("getService failed\n"); return 2; }
    uint32_t handle = 0xffffffffu;
    memcpy(&handle, r, 4);
    if (handle == 0xffffffffu) { printf("service not found\n"); return 3; }

    // AIDL 形态：[String16 描述符][String16 参数]
    uint8_t req[512];
    size_t off = 0;
    off += ub_put_string16(req + off, name);
    off += ub_put_string16(req + off, msg);

    uint8_t rep[512]; size_t repn = 0;
    if (transact(handle, 2, req, off, rep, sizeof(rep), &repn) < 0) { printf("transact failed\n"); return 4; }

    int32_t status = 0;
    if (repn >= 4) memcpy(&status, rep, 4);
    char out[256] = {0};
    if (repn > 4) ub_get_string16(rep, repn, 4, out, sizeof(out));
    printf("status=%d reply=%s\n", status, out);
    return 0;
}
