// client_ioctl.c —— 走「真实 binder API 形状」的客户端：
//   open("/dev/binder") + ioctl(BINDER_VERSION) + ioctl(BINDER_WRITE_READ)
// 需要 LD_PRELOAD=libbinder_shim.so，由 shim 把这两个调用接到 broker。
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/android/binder.h>

int main(int argc, char **argv) {
    const char *msg = argc > 1 ? argv[1] : "ping";

    int fd = open("/dev/binder", O_RDWR);
    if (fd < 0) { perror("open /dev/binder"); return 1; }

    struct binder_version v;
    memset(&v, 0, sizeof(v));
    if (ioctl(fd, BINDER_VERSION, &v) < 0) { perror("BINDER_VERSION"); return 2; }
    printf("binder protocol version = %d\n", v.protocol_version);

    static uint8_t wbuf[512], rbuf[512];
    memset(wbuf, 0, sizeof(wbuf));
    memset(rbuf, 0, sizeof(rbuf));

    uint32_t cmd = BC_TRANSACTION;
    size_t off = 0;
    memcpy(wbuf + off, &cmd, 4); off += 4;

    size_t mlen = strlen(msg);
    uint8_t *parcel = wbuf + 4 + sizeof(struct binder_transaction_data);
    uint32_t slen = (uint32_t)mlen;
    memcpy(parcel, &slen, 4);
    memcpy(parcel + 4, msg, mlen);
    size_t plen = 4 + mlen;

    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof(tr));
    tr.target.handle = 0;
    tr.code = 1;
    tr.data_size = (binder_size_t)plen;
    tr.data.ptr.buffer = (binder_uintptr_t)(parcel - wbuf);
    memcpy(wbuf + off, &tr, sizeof(tr)); off += sizeof(tr);
    off += plen;

    struct binder_write_read bwr;
    memset(&bwr, 0, sizeof(bwr));
    bwr.write_size = off;
    bwr.write_buffer = (binder_uintptr_t)wbuf;
    bwr.read_size = sizeof(rbuf);
    bwr.read_buffer = (binder_uintptr_t)rbuf;

    if (ioctl(fd, BINDER_WRITE_READ, &bwr) < 0) { perror("BINDER_WRITE_READ"); return 3; }

    if (bwr.read_consumed < 4 + sizeof(struct binder_transaction_data)) {
        fprintf(stderr, "short reply (%zu)\n", (size_t)bwr.read_consumed);
        return 4;
    }
    uint32_t rcmd;
    memcpy(&rcmd, rbuf, 4);
    struct binder_transaction_data rtr;
    memcpy(&rtr, rbuf + 4, sizeof(rtr));
    // shim 会把回复里的偏移改写成真实指针，两种形态都要能读

    size_t roff = ((uintptr_t)rtr.data.ptr.buffer < bwr.read_consumed)

        ? (size_t)rtr.data.ptr.buffer

        : (size_t)((const uint8_t *)(uintptr_t)rtr.data.ptr.buffer - rbuf);
    uint32_t rlen = 0;
    memcpy(&rlen, rbuf + roff, 4);
    printf("cmd=0x%x code=%u reply=%.*s\n", rcmd, rtr.code, (int)rlen, (const char *)(rbuf + roff + 4));
    close(fd);
    return 0;
}
