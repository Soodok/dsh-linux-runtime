// client.c —— 用户态 binder 代理的客户端（普通 uid 可跑）
#include "usbinder.h"
#include <linux/android/binder.h>

int main(int argc, char **argv) {
    const char *msg = argc > 1 ? argv[1] : "ping";
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, ub_sock_path(), sizeof(sa.sun_path) - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect"); return 2; }

    // 组装 write buffer：BC_TRANSACTION + transaction_data（parcel 内联在尾部）
    uint8_t wbuf[512];
    memset(wbuf, 0, sizeof(wbuf));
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
    // 偏移语义，见 broker.c 的说明
    tr.data.ptr.buffer = (binder_uintptr_t)(parcel - wbuf);
    memcpy(wbuf + off, &tr, sizeof(tr)); off += sizeof(tr);
    off += plen;   // parcel 也属于本帧，必须计入 write_size

    uint8_t rbuf[512];
    struct ub_hdr h = { UB_MAGIC, 1, (uint32_t)off, (uint32_t)sizeof(rbuf) };
    if (ub_write_all(fd, &h, sizeof(h)) < 0) { perror("send hdr"); return 3; }
    if (ub_write_all(fd, wbuf, off) < 0) { perror("send body"); return 3; }

    struct ub_hdr oh;
    if (ub_read_all(fd, &oh, sizeof(oh)) < 0) { perror("recv hdr"); return 4; }
    if (oh.magic != UB_MAGIC) { fprintf(stderr, "bad magic\n"); return 4; }
    if (oh.type == 3) { fprintf(stderr, "broker rejected transaction\n"); return 5; }

    uint8_t *resp = (uint8_t *)calloc(1, oh.read_size ? oh.read_size : 1);
    if (oh.read_size && ub_read_all(fd, resp, oh.read_size) < 0) { perror("recv body"); return 4; }

    uint32_t rcmd;
    memcpy(&rcmd, resp, 4);
    if (rcmd != BR_REPLY) { fprintf(stderr, "unexpected cmd 0x%x\n", rcmd); return 5; }
    struct binder_transaction_data rtr;
    memcpy(&rtr, resp + 4, sizeof(rtr));
    uint32_t rlen = 0;
    // shim 会把回复里的偏移改写成真实指针，两种形态都要能读

    size_t roff = ((uintptr_t)rtr.data.ptr.buffer < oh.read_size)
        ? (size_t)rtr.data.ptr.buffer
        : (size_t)((const uint8_t *)(uintptr_t)rtr.data.ptr.buffer - resp);
    memcpy(&rlen, resp + roff, 4);
    printf("%.*s\n", (int)rlen, (const char *)(resp + roff + 4));
    close(fd);
    return 0;
}
