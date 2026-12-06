// server.c —— 注册一个服务，收到事务后回包（演示 Android 服务模型的最小形态）
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/android/binder.h>
#include "usbinder.h"

static int binder_fd;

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

    if (ioctl(binder_fd, BINDER_WRITE_READ, &bwr) < 0) { perror("WRITE_READ"); return -1; }
    if (bwr.read_consumed < 4 + sizeof(struct binder_transaction_data)) return -1;

    struct binder_transaction_data rtr;
    memcpy(&rtr, rbuf + 4, sizeof(rtr));
    // shim 会把回复里的偏移改写成真实指针，两种形态都要能读

    size_t roff = ((uintptr_t)rtr.data.ptr.buffer < bwr.read_consumed)

        ? (size_t)rtr.data.ptr.buffer

        : (size_t)((const uint8_t *)(uintptr_t)rtr.data.ptr.buffer - rbuf);
    // parcel 在命令流之外（read_consumed 只覆盖 [cmd][tr]），只能按读缓冲容量判界
    if (roff + rtr.data_size > sizeof(rbuf)) return -1;
    size_t n = rtr.data_size < outcap ? (size_t)rtr.data_size : outcap;
    if (out && n) memcpy(out, rbuf + roff, n);
    if (outlen) *outlen = n;
    return 0;
}

int main(int argc, char **argv) {
    const char *name = argc > 1 ? argv[1] : "demo.echo";
    binder_fd = open("/dev/binder", O_RDWR);
    if (binder_fd < 0) { perror("open /dev/binder"); return 1; }

    uint8_t reg[128];
    uint32_t nlen = (uint32_t)strlen(name);
    memcpy(reg, &nlen, 4);
    memcpy(reg + 4, name, nlen);

    uint8_t r[64]; size_t rn = 0;
    if (transact(0, 3 /*ADD_SERVICE*/, reg, 4 + nlen, r, sizeof(r), &rn) < 0) { fprintf(stderr, "addService failed\n"); return 2; }
    uint32_t handle = 0;
    if (rn >= 4) memcpy(&handle, r, 4);
    printf("registered %s as handle %u\n", name, handle);
    fflush(stdout);

    for (;;) {
        static uint8_t rbuf[1024];
        struct binder_write_read bwr;
        memset(&bwr, 0, sizeof(bwr));
        bwr.write_size = 0;
        bwr.read_size = sizeof(rbuf);
        bwr.read_buffer = (binder_uintptr_t)rbuf;
        if (ioctl(binder_fd, BINDER_WRITE_READ, &bwr) < 0) { perror("wait"); return 3; }
        if (bwr.read_consumed < 4 + sizeof(struct binder_transaction_data)) continue;

        uint32_t cmd; memcpy(&cmd, rbuf, 4);
        if (cmd != BR_TRANSACTION) continue;

        struct binder_transaction_data tr;
        memcpy(&tr, rbuf + 4, sizeof(tr));
        // shim 会把偏移改写成真实指针，两种形态都要能读
        size_t poff = ((uintptr_t)tr.data.ptr.buffer < bwr.read_consumed)
            ? (size_t)tr.data.ptr.buffer
            : (size_t)((const uint8_t *)(uintptr_t)tr.data.ptr.buffer - rbuf);
        const char *msg = (const char *)(rbuf + poff);
        size_t mlen = tr.data_size;
        printf("got transaction code=%u len=%zu\n", tr.code, mlen);
        fflush(stdout);

        // 如果请求是 AIDL 形态（首个 String16 是接口描述符），用 AIDL 回复
        char tok[128], arg[256];
        size_t after = ub_get_string16(rbuf + poff, mlen, 0, tok, sizeof(tok));
        size_t after2 = after ? ub_get_string16(rbuf + poff, mlen, after, arg, sizeof(arg)) : 0;
        if (after && after2) {
            printf("aidl request token=%s arg=%s\n", tok, arg);
            fflush(stdout);
            uint8_t aparcel[512];
            size_t ao = 0;
            int32_t st0 = 0;
            memcpy(aparcel + ao, &st0, 4); ao += 4;
            char abuf[300];
            int an = snprintf(abuf, sizeof(abuf), "aidl-echo:%s", arg);
            ao += ub_put_string16(aparcel + ao, abuf);

            static uint8_t aw[1024];
            memset(aw, 0, sizeof(aw));
            uint32_t acmd = BC_REPLY;
            size_t aoff = 0;
            memcpy(aw, &acmd, 4); aoff += 4;
            memcpy(aw + aoff, &aparcel[0], 0);  // 占位，下面统一写
            uint8_t *ap = aw + 4 + sizeof(struct binder_transaction_data);
            memcpy(ap, aparcel, ao);
            struct binder_transaction_data atr;
            memset(&atr, 0, sizeof(atr));
            atr.data_size = (binder_size_t)ao;
            atr.data.ptr.buffer = (binder_uintptr_t)(ap - aw);
            memcpy(aw + 4, &atr, sizeof(atr));
            aoff = 4 + sizeof(atr) + ao;

            struct binder_write_read abw;
            memset(&abw, 0, sizeof(abw));
            abw.write_size = aoff;
            abw.write_buffer = (binder_uintptr_t)aw;
            if (ioctl(binder_fd, BINDER_WRITE_READ, &abw) < 0) { perror("aidl reply"); return 4; }
            continue;
        }

        char reply[512];
        int rl = snprintf(reply, sizeof(reply), "echo:%s", msg);
        if (rl < 0) rl = 0;
        // 在 write buffer 里构造 BC_REPLY
        static uint8_t wbuf[1024];
        memset(wbuf, 0, sizeof(wbuf));
        uint32_t rcmd = BC_REPLY;
        size_t off = 0;
        memcpy(wbuf, &rcmd, 4); off += 4;
        uint8_t *parcel = wbuf + 4 + sizeof(struct binder_transaction_data);
        memcpy(parcel, reply, (size_t)rl);
        struct binder_transaction_data rtr;
        memset(&rtr, 0, sizeof(rtr));
        rtr.data_size = (binder_size_t)rl;
        rtr.data.ptr.buffer = (binder_uintptr_t)(parcel - wbuf);
        memcpy(wbuf + off, &rtr, sizeof(rtr)); off += sizeof(rtr);
        off += (size_t)rl;

        struct binder_write_read bw;
        memset(&bw, 0, sizeof(bw));
        bw.write_size = off;
        bw.write_buffer = (binder_uintptr_t)wbuf;
        bw.read_size = 0;
        if (getenv("UB_DEBUG_SRV")) { printf("sending reply len=%zu off=%zu\n", (size_t)rl, off); fflush(stdout); }
        if (ioctl(binder_fd, BINDER_WRITE_READ, &bw) < 0) { perror("reply"); return 4; }
        if (getenv("UB_DEBUG_SRV")) { printf("reply sent\n"); fflush(stdout); }
    }
}
