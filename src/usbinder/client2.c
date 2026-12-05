// client2.c —— 找到服务并调用它
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/android/binder.h>

static int fd;

static int transact(uint32_t handle, uint32_t code, const void *data, size_t len,
                    void *out, size_t outcap, size_t *outlen) {
    static uint8_t wbuf[1024], rbuf[1024];
    memset(wbuf, 0, sizeof(wbuf)); memset(rbuf, 0, sizeof(rbuf));
    uint32_t cmd = BC_TRANSACTION;
    size_t off = 0;
    memcpy(wbuf, &cmd, 4); off += 4;
    uint8_t *parcel = wbuf + 4 + sizeof(struct binder_transaction_data);
    memcpy(parcel, data, len);
    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof(tr));
    tr.target.handle = handle;
    tr.code = code;
    tr.data_size = (binder_size_t)len;
    tr.data.ptr.buffer = (binder_uintptr_t)(parcel - wbuf);
    memcpy(wbuf + off, &tr, sizeof(tr)); off += sizeof(tr);
    off += len;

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
    // shim 会把回复里的偏移改写成真实指针，两种形态都要能读

    size_t roff = ((uintptr_t)rtr.data.ptr.buffer < bwr.read_consumed)

        ? (size_t)rtr.data.ptr.buffer

        : (size_t)((const uint8_t *)(uintptr_t)rtr.data.ptr.buffer - rbuf);
    size_t n = rtr.data_size < outcap ? (size_t)rtr.data_size : outcap;
    if (out && n) memcpy(out, rbuf + roff, n);
    if (outlen) *outlen = n;
    return 0;
}

int main(int argc, char **argv) {
    const char *name = argc > 1 ? argv[1] : "demo.echo";
    const char *msg  = argc > 2 ? argv[2] : "ping";
    fd = open("/dev/binder", O_RDWR);
    if (fd < 0) { perror("open /dev/binder"); return 1; }

    uint8_t q[128];
    uint32_t nlen = (uint32_t)strlen(name);
    memcpy(q, &nlen, 4); memcpy(q + 4, name, nlen);
    uint8_t r[64]; size_t rn = 0;
    if (transact(0, 1 /*GET_SERVICE*/, q, 4 + nlen, r, sizeof(r), &rn) < 0) { fprintf(stderr, "getService failed\n"); return 2; }
    uint32_t handle = 0xffffffffu;
    if (rn >= 4) memcpy(&handle, r, 4);
    if (handle == 0xffffffffu) { fprintf(stderr, "service %s not found\n", name); return 3; }

    char out[512]; size_t outn = 0;
    if (transact(handle, 1, msg, strlen(msg), out, sizeof(out) - 1, &outn) < 0) { fprintf(stderr, "transact failed\n"); return 4; }
    out[outn] = 0;
    printf("service=%s handle=%u reply=%s\n", name, handle, out);
    return 0;
}
