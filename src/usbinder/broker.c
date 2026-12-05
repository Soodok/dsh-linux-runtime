// broker.c —— 用户态 binder 代理：服务注册表 + 事务路由
//
// 语义对齐 Android 的 servicemanager：
//   handle 0 就是 context manager（本项目里由 broker 自己扮演）
//   code 1 = GET_SERVICE，2 = CHECK_SERVICE，3 = ADD_SERVICE
//   parcel 约定：[u32 nameLen][name]
//   回复 parcel：[u32 handle]（0xffffffff = 不存在）
// 其它 handle 的事务原样投递给注册者，注册者用 BC_REPLY 回包。
//
// 注意：跨进程不能用裸指针，parcel 一律内联在本帧里（见 README）。
#include "usbinder.h"
#include <linux/android/binder.h>
#include <poll.h>
#include <sys/socket.h>

#define MAXCONN 16
#define MAXSVC  32
#define MAXQ    8

struct conn {
    int fd;
    int is_service;
    uint32_t handle;
    char name[64];
    int waiting_read;              // 这个连接在等读（纯读请求）
    uint32_t read_cap;
    uint8_t *out[MAXQ];            // 待投递的帧（BR_TRANSACTION）
    size_t out_len[MAXQ];
    int out_n;
    int reply_wait;                // 有客户端在等这个服务的回复时，记录客户端连接下标
    int client_of;                 // 该事务是哪个客户端发来的（-1 = 不是转发来的）
};

static struct conn g_c[MAXCONN];
static int g_n;
static uint32_t g_next_handle = 1;

static void send_frame(int fd, uint32_t type, const void *payload, uint32_t len) {
    struct ub_hdr h = { UB_MAGIC, type, len, 0 };
    ub_write_all(fd, &h, sizeof(h));
    if (len && payload) ub_write_all(fd, payload, len);
}

// 把「读缓冲区」回给请求方（type=2）
static void reply_read(int fd, const void *buf, uint32_t len) {
    struct ub_hdr h = { UB_MAGIC, 2, 0, len };
    ub_write_all(fd, &h, sizeof(h));
    if (len) ub_write_all(fd, buf, len);
}

static int find_by_handle(uint32_t h) {
    for (int i = 0; i < g_n; i++) if (g_c[i].is_service && g_c[i].handle == h) return i;
    return -1;
}

static uint32_t get_name_from_parcel(const uint8_t *p, size_t n, char *out, size_t cap) {
    if (n < 4) return 0;
    uint32_t len;
    memcpy(&len, p, 4);
    if (len > n - 4 || len >= cap) return 0;
    memcpy(out, p + 4, len);
    out[len] = 0;
    return len;
}

// 组装一个 BR_TRANSACTION 帧：cmd + transaction_data + parcel
static uint8_t *build_transaction(const struct binder_transaction_data *in,
                                  const uint8_t *parcel, size_t plen, size_t *outlen) {
    size_t total = 4 + sizeof(struct binder_transaction_data) + plen;
    uint8_t *b = (uint8_t *)calloc(1, total);
    if (!b) return NULL;
    uint32_t cmd = BR_TRANSACTION;
    memcpy(b, &cmd, 4);
    struct binder_transaction_data tr = *in;
    tr.data_size = (binder_size_t)plen;
    tr.data.ptr.buffer = (binder_uintptr_t)(4 + sizeof(struct binder_transaction_data));
    memcpy(b + 4, &tr, sizeof(tr));
    if (plen) memcpy(b + 4 + sizeof(tr), parcel, plen);
    *outlen = total;
    return b;
}

static void handle_add_service(int ci, const uint8_t *parcel, size_t plen, uint32_t read_cap) {
    char name[64];
    if (!get_name_from_parcel(parcel, plen, name, sizeof(name))) { reply_read(g_c[ci].fd, NULL, 0); return; }
    if (g_c[ci].is_service) { reply_read(g_c[ci].fd, NULL, 0); return; }
    g_c[ci].is_service = 1;
    g_c[ci].handle = g_next_handle++;
    strncpy(g_c[ci].name, name, sizeof(g_c[ci].name) - 1);
    fprintf(stderr, "addService %s -> handle %u\n", name, g_c[ci].handle);

    uint8_t rbuf[4 + sizeof(struct binder_transaction_data) + 4];
    uint32_t cmd = BR_REPLY;
    memcpy(rbuf, &cmd, 4);
    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof(tr));
    tr.data_size = 4;
    tr.data.ptr.buffer = 4 + sizeof(tr);
    memcpy(rbuf + 4, &tr, sizeof(tr));
    uint32_t h = g_c[ci].handle;
    memcpy(rbuf + 4 + sizeof(tr), &h, 4);
    reply_read(g_c[ci].fd, rbuf, tr.data_size + tr.data.ptr.buffer);
    (void)read_cap;
}

static void handle_get_service(int ci, const uint8_t *parcel, size_t plen) {
    char name[64];
    uint32_t h = 0xffffffffu;
    if (get_name_from_parcel(parcel, plen, name, sizeof(name))) {
        for (int i = 0; i < g_n; i++)
            if (g_c[i].is_service && strcmp(g_c[i].name, name) == 0) { h = g_c[i].handle; break; }
        fprintf(stderr, "getService %s -> %u\n", name, h);
    }
    uint8_t rbuf[4 + sizeof(struct binder_transaction_data) + 4];
    uint32_t cmd = BR_REPLY;
    memcpy(rbuf, &cmd, 4);
    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof(tr));
    tr.data_size = 4;
    tr.data.ptr.buffer = 4 + sizeof(tr);
    memcpy(rbuf + 4, &tr, sizeof(tr));
    memcpy(rbuf + 4 + sizeof(tr), &h, 4);
    reply_read(g_c[ci].fd, rbuf, tr.data_size + tr.data.ptr.buffer);
}

// 处理一条 write buffer；返回 1 表示已回复读请求，0 表示要挂起等对端
static int handle_cmds(int ci, const uint8_t *wbuf, size_t wsize, uint32_t read_cap) {
    size_t off = 0;
    while (off + 4 <= wsize) {
        uint32_t cmd;
        memcpy(&cmd, wbuf + off, 4); off += 4;
        if (cmd == BC_TRANSACTION) {
            if (off + sizeof(struct binder_transaction_data) > wsize) return 0;
            struct binder_transaction_data tr;
            memcpy(&tr, wbuf + off, sizeof(tr)); off += sizeof(tr);

            size_t poff = (size_t)tr.data.ptr.buffer;
            if (poff > wsize) return 0;
            const uint8_t *parcel = wbuf + poff;
            size_t plen = tr.data_size;
            if (poff + plen > wsize) return 0;
            off += plen;

            if (tr.target.handle == 0) {
                if (tr.code == 3) { handle_add_service(ci, parcel, plen, read_cap); return 1; }
                if (tr.code == 1 || tr.code == 2) { handle_get_service(ci, parcel, plen); return 1; }
                reply_read(g_c[ci].fd, NULL, 0);
                return 1;
            }

            int si = find_by_handle((uint32_t)tr.target.handle);
            if (si < 0) { reply_read(g_c[ci].fd, NULL, 0); return 1; }

            size_t flen = 0;
            uint8_t *frame = build_transaction(&tr, parcel, plen, &flen);
            if (!frame) { reply_read(g_c[ci].fd, NULL, 0); return 1; }
            if (g_c[si].out_n < MAXQ) {
                g_c[si].out[g_c[si].out_n] = frame;
                g_c[si].out_len[g_c[si].out_n] = flen;
                g_c[si].out_n++;
                g_c[si].client_of = ci;
            } else {
                free(frame);
            }
            // 先挂起客户端，等服务的 BC_REPLY
            g_c[ci].waiting_read = 1;
            g_c[ci].read_cap = read_cap;
            return 0;
        }
        if (cmd == BC_REPLY) {
            if (off + sizeof(struct binder_transaction_data) > wsize) return 0;
            struct binder_transaction_data tr;
            memcpy(&tr, wbuf + off, sizeof(tr)); off += sizeof(tr);
            size_t poff = (size_t)tr.data.ptr.buffer;
            if (poff > wsize) return 0;
            const uint8_t *parcel = wbuf + poff;
            size_t plen = tr.data_size;
            if (poff + plen > wsize) return 0;
            off += plen;

            int ci_client = g_c[ci].client_of;
            if (ci_client >= 0 && ci_client < g_n && g_c[ci_client].waiting_read) {
                uint8_t *frame = NULL;
                size_t flen = 0;
                frame = build_transaction(&tr, parcel, plen, &flen);
                if (frame) {
                    uint32_t rcmd = BR_REPLY;
                    // build_transaction 用的是 BR_TRANSACTION，这里改回 BR_REPLY
                    memcpy(frame, &rcmd, 4);
                    reply_read(g_c[ci_client].fd, frame, (uint32_t)flen);
                    free(frame);
                }
                g_c[ci_client].waiting_read = 0;
            }
            g_c[ci].client_of = -1;
            reply_read(g_c[ci].fd, NULL, 0);
            return 1;
        }
        if (cmd == BC_FREE_BUFFER) { if (off + sizeof(binder_uintptr_t) > wsize) return 0; off += sizeof(binder_uintptr_t); continue; }
        if (cmd == BC_ENTER_LOOPER || cmd == BC_EXIT_LOOPER || cmd == BC_INCREFS || cmd == BC_ACQUIRE ||
            cmd == BC_RELEASE || cmd == BC_DECREFS || cmd == BC_REQUEST_DEATH_NOTIFICATION ||
            cmd == BC_CLEAR_DEATH_NOTIFICATION || cmd == BC_REGISTER_LOOPER) continue;
        return 0;
    }
    return 0;
}

static void serve_conn(int ci) {
    struct ub_hdr h;
    if (ub_read_all(g_c[ci].fd, &h, sizeof(h)) < 0) { return; }
    if (h.magic != UB_MAGIC || h.type != 1) return;

    uint8_t *wbuf = NULL;
    if (h.write_size) {
        wbuf = (uint8_t *)calloc(1, h.write_size);
        if (!wbuf) return;
        if (ub_read_all(g_c[ci].fd, wbuf, h.write_size) < 0) { free(wbuf); return; }
    }

    if (!wbuf || h.write_size == 0) {
        // 纯读：有排队就回，没有就挂着
        if (g_c[ci].out_n > 0) {
            reply_read(g_c[ci].fd, g_c[ci].out[0], (uint32_t)g_c[ci].out_len[0]);
            free(g_c[ci].out[0]);
            for (int i = 1; i < g_c[ci].out_n; i++) { g_c[ci].out[i - 1] = g_c[ci].out[i]; g_c[ci].out_len[i - 1] = g_c[ci].out_len[i]; }
            g_c[ci].out_n--;
        } else {
            g_c[ci].waiting_read = 1;
            g_c[ci].read_cap = h.read_size;
        }
    } else {
        int replied = handle_cmds(ci, wbuf, h.write_size, h.read_size);
        if (replied) { /* handle_cmds 里已回 */ }
    }
    free(wbuf);
}

int main(void) {
    unlink(ub_sock_path());
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) { perror("socket"); return 1; }
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, ub_sock_path(), sizeof(sa.sun_path) - 1);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("bind"); return 1; }
    if (listen(srv, 8) < 0) { perror("listen"); return 1; }
    fprintf(stderr, "broker ready at %s\n", ub_sock_path());

    for (;;) {
        struct pollfd pfd[MAXCONN + 1];
        pfd[0].fd = srv; pfd[0].events = POLLIN;
        for (int i = 0; i < g_n; i++) { pfd[i + 1].fd = g_c[i].fd; pfd[i + 1].events = POLLIN; }

        int r = poll(pfd, (nfds_t)(g_n + 1), 200);
        if (r <= 0) {
            // 超时：把排队帧发给正在等的连接
            for (int i = 0; i < g_n; i++) {
                if (g_c[i].waiting_read && g_c[i].out_n > 0) {
                    reply_read(g_c[i].fd, g_c[i].out[0], (uint32_t)g_c[i].out_len[0]);
                    free(g_c[i].out[0]);
                    for (int j = 1; j < g_c[i].out_n; j++) { g_c[i].out[j-1] = g_c[i].out[j]; g_c[i].out_len[j-1] = g_c[i].out_len[j]; }
                    g_c[i].out_n--;
                    g_c[i].waiting_read = 0;
                }
            }
            continue;
        }

        if (pfd[0].revents & POLLIN) {
            int c = accept(srv, NULL, NULL);
            if (c >= 0 && g_n < MAXCONN) {
                memset(&g_c[g_n], 0, sizeof(g_c[0]));
                g_c[g_n].fd = c;
                g_c[g_n].handle = 0;
                g_c[g_n].client_of = -1;
                g_n++;
            } else if (c >= 0) {
                close(c);
            }
        }

        for (int i = 0; i < g_n; i++) {
            if (pfd[i + 1].revents & POLLIN) serve_conn(i);
        }
    }
}
