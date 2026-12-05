// broker.c —— 用户态 binder 代理的服务端（普通 uid 可跑）
#include "usbinder.h"
#include <linux/android/binder.h>

static int handle_write_read(const uint8_t *wbuf, size_t wsize,
                             uint8_t *rbuf, size_t rcap, size_t *rused) {
    size_t off = 0;
    *rused = 0;
    while (off + sizeof(uint32_t) <= wsize) {
        uint32_t cmd;
        memcpy(&cmd, wbuf + off, sizeof(cmd));
        off += sizeof(cmd);

        if (cmd == BC_TRANSACTION) {
            if (off + sizeof(struct binder_transaction_data) > wsize) return -1;
            struct binder_transaction_data tr;
            memcpy(&tr, wbuf + off, sizeof(tr));
            off += sizeof(tr);

            // 取出 parcel（POC 约定：前 4 字节长度，随后 UTF-8 文本）
            // 传输约定：data.ptr.buffer 存的是「相对本帧 write buffer 的偏移」，
            // 因为跨进程的裸指针没有意义（这正是把 binder 搬到用户态要改的第一件事）。
            size_t poff = (size_t)tr.data.ptr.buffer;
            if (poff > wsize || tr.data_size > wsize - poff) return -1;
            const uint8_t *parcel = wbuf + poff;
            size_t plen = tr.data_size;
            if (!parcel || plen < 4) return -1;
            uint32_t slen = 0;
            memcpy(&slen, parcel, 4);
            if (slen > plen - 4) slen = (uint32_t)(plen - 4);

            // 回包：BR_REPLY + echo 后的文本
            char reply[256];
            int rn = snprintf(reply, sizeof(reply), "pong:%.*s", (int)slen, (const char *)(parcel + 4));
            if (rn < 0) return -1;

            uint8_t *p = rbuf + *rused;
            if (*rused + sizeof(uint32_t) + sizeof(struct binder_transaction_data) + 4 + (size_t)rn > rcap) return -1;

            uint32_t bcmd = BR_REPLY;
            memcpy(p, &bcmd, 4); p += 4;

            struct binder_transaction_data out;
            memset(&out, 0, sizeof(out));
            out.data_size = (binder_size_t)(4 + rn);
            // 注意：偏移要指向 tr 之后的 parcel 起点，不是 tr 起点
            out.data.ptr.buffer = (binder_uintptr_t)((uint8_t *)p + sizeof(out) - rbuf);
            memcpy(p, &out, sizeof(out)); p += sizeof(out);

            memcpy(p, &rn, 4); p += 4;
            memcpy(p, reply, (size_t)rn); p += rn;
            *rused = (size_t)(p - rbuf);
            return 0;
        }

        if (cmd == BC_FREE_BUFFER) {
            if (off + sizeof(binder_uintptr_t) > wsize) return -1;
            off += sizeof(binder_uintptr_t);
            continue;
        }

        // 其它命令（ENTER_LOOPER 等）忽略
        if (cmd == BC_ENTER_LOOPER || cmd == BC_EXIT_LOOPER || cmd == BC_INCREFS ||
            cmd == BC_ACQUIRE || cmd == BC_RELEASE || cmd == BC_DECREFS) {
            continue;
        }
        return -2;   // 未知命令
    }
    return 0;
}

int main(void) {
    unlink(UB_PATH);
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) { perror("socket"); return 1; }
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, UB_PATH, sizeof(sa.sun_path) - 1);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("bind"); return 1; }
    if (listen(srv, 4) < 0) { perror("listen"); return 1; }
    fprintf(stderr, "broker ready at %s\n", UB_PATH);

    for (;;) {
        int c = accept(srv, NULL, NULL);
        if (c < 0) { if (errno == EINTR) continue; perror("accept"); return 1; }

        struct ub_hdr h;
        if (ub_read_all(c, &h, sizeof(h)) < 0 || h.magic != UB_MAGIC || h.type != 1) { close(c); continue; }
        uint8_t *wbuf = (uint8_t *)calloc(1, h.write_size ? h.write_size : 1);
        uint8_t *rbuf = (uint8_t *)calloc(1, h.read_size ? h.read_size : 1);
        if (!wbuf || !rbuf) { close(c); continue; }
        if (ub_read_all(c, wbuf, h.write_size) < 0) { close(c); continue; }

        size_t rused = 0;
        int rc = handle_write_read(wbuf, h.write_size, rbuf, h.read_size, &rused);
        uint32_t rsize = (uint32_t)rused;
        struct ub_hdr oh = { UB_MAGIC, (uint32_t)(rc == 0 ? 2 : 3), 0, rsize };
        ub_write_all(c, &oh, sizeof(oh));
        if (rsize) ub_write_all(c, rbuf, rsize);

        free(wbuf); free(rbuf);
        close(c);
    }
}
