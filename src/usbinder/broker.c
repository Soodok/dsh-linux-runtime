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

// 内置伪服务：activity。M7 实验用——真实 AMS 会把我们的进程当野进程打死，
// 所以让 getService("activity") 返回一个只回成功的桩，先把 ActivityThread 稳住。
#define UB_FAKE_ACTIVITY_HANDLE 900u

// bionic 的私有符号，NDK 头里不声明；设备上可用
extern int __system_property_get(const char *name, char *value);
#include <linux/android/binder.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>

#define MAXCONN 64   // 每个线程一条连接（见 shim.c 的 conn_for_thread），连接数随线程数增长
#define MAXSVC  32
#define MAXQ    8

struct conn {
    int fd;
    int id;                        // 稳定的连接编号（g_c 会被 drop_conn 挪动，节点用 id 找 owner）
    int pid;                       // SO_PEERCRED 得到的对端进程号：同一进程的线程连接共享它
    int is_service;
    uint32_t handle;
    char name[64];
    int waiting_read;              // 这个连接在阻塞读（等回复，或纯读）
    int pure_read;                 // 其中是「纯读」（空闲的 looper 线程），才是反向回调的合适投递目标
    uint32_t read_cap;
    uint8_t *out[MAXQ];            // 待投递的帧（BR_TRANSACTION）
    size_t out_len[MAXQ];
    int out_fds[MAXQ][UB_MAXFD];   // 每个待投递帧携带的 fd（投递后关闭 broker 侧副本）
    int out_nfd[MAXQ];
    int out_n;
    int reply_wait;                // 有客户端在等这个服务的回复时，记录客户端连接下标
    int client_of;                 // 该事务是哪个客户端发来的（-1 = 不是转发来的）
};

static struct conn g_c[MAXCONN];
static int g_n;
static uint32_t g_next_handle = 1;

// 当前正在处理的请求帧随帧头到达的 fd。被转发的事务会把它们“拿走”（take_req_fds），
// 其余的由 serve_conn 结束时统一关闭。
static int g_req_fds[UB_MAXFD];
static int g_req_nfd;

static void take_req_fds(int *fds, int *nfd) {
    memcpy(fds, g_req_fds, sizeof(int) * (size_t)g_req_nfd);
    *nfd = g_req_nfd;
    g_req_nfd = 0;
}

static void send_frame(int fd, uint32_t type, const void *payload, uint32_t len) {
    struct ub_hdr h = { UB_MAGIC, type, len, 0 };
    ub_write_all(fd, &h, sizeof(h));
    if (len && payload) ub_write_all(fd, payload, len);
}

// 把「读缓冲区」回给请求方（type=2）
// 带 fd 的读回复：fds 随帧头 SCM_RIGHTS 发给对端（对端内核会复制出新 fd）。
// 发送完成后 broker 侧的 fd 副本由调用方关闭（这里只负责发送）。
static void reply_read_fds(int fd, const void *buf, uint32_t len, const int *fds, int nfd) {
    if (getenv("UB_TRACE_B")) fprintf(stderr, "  REPLY %u bytes fds=%d\n", len, nfd);
    struct ub_hdr h = { UB_MAGIC, 2, 0, len };
    ub_send_hdr(fd, &h, fds, nfd);
    if (len) ub_write_all(fd, buf, len);
}

static void reply_read(int fd, const void *buf, uint32_t len) {
    if (getenv("UB_FRAME_LOG")) fprintf(stderr, "REPLY fd=%d len=%u\n", fd, len);
    reply_read_fds(fd, buf, len, NULL, 0);
}

// 投递队首帧（带它自己的 fd），并把队列前移
static void deliver_queued(int ci) {
    struct conn *c = &g_c[ci];
    reply_read_fds(c->fd, c->out[0], (uint32_t)c->out_len[0], c->out_fds[0], c->out_nfd[0]);
    free(c->out[0]);
    ub_close_fds(c->out_fds[0], c->out_nfd[0]);
    for (int j = 1; j < c->out_n; j++) {
        c->out[j - 1] = c->out[j];
        c->out_len[j - 1] = c->out_len[j];
        memcpy(c->out_fds[j - 1], c->out_fds[j], sizeof(c->out_fds[0]));
        c->out_nfd[j - 1] = c->out_nfd[j];
    }
    c->out_n--;
}

// 反向回调如果找不到「此刻正在纯读」的目标线程，不能回落到发送方自己的连接
// （那会把 BR_TRANSACTION 当成它 transact 的回复，回调丢失 → cmd 挂死）。
// 这里按 pid 挂起，等该进程下一个纯读线程出现时再投递。
#define MAXPEND 16
struct pend_t {
    int used;
    int pid;
    int sender_ci;                 // 服务侧连接（回复要回到它）
    uint8_t *frame;
    size_t len;
    int fds[UB_MAXFD];
    int nfd;
};
static struct pend_t g_pend[MAXPEND];

static int pend_push(int pid, int sender_ci, uint8_t *frame, size_t len, int *fds, int nfd) {
    for (int i = 0; i < MAXPEND; i++) {
        if (g_pend[i].used) continue;
        g_pend[i].used = 1;
        g_pend[i].pid = pid;
        g_pend[i].sender_ci = sender_ci;
        g_pend[i].frame = frame;
        g_pend[i].len = len;
        g_pend[i].nfd = nfd;
        if (nfd) memcpy(g_pend[i].fds, fds, sizeof(int) * (size_t)nfd);
        return 0;
    }
    return -1;
}

static int g_pend_has_pid(int pid) {
    for (int i = 0; i < MAXPEND; i++) if (g_pend[i].used && g_pend[i].pid == pid) return 1;
    return 0;
}

static int pend_deliver_for(int ci) {
    for (int i = 0; i < MAXPEND; i++) {
        if (!g_pend[i].used || g_pend[i].pid != g_c[ci].pid) continue;
        reply_read_fds(g_c[ci].fd, g_pend[i].frame, (uint32_t)g_pend[i].len,
                       g_pend[i].fds, g_pend[i].nfd);
        ub_close_fds(g_pend[i].fds, g_pend[i].nfd);
        free(g_pend[i].frame);
        g_c[ci].client_of = g_pend[i].sender_ci;
        g_pend[i].used = 0;
        return 1;
    }
    return 0;
}

static int find_by_handle(uint32_t h) {
    for (int i = 0; i < g_n; i++) if (g_c[i].is_service && g_c[i].handle == h) return i;
    return -1;
}

// ---- 客户端自有的 binder 节点（反向调用，如 cmd 的 ResultReceiver 回调）----
// 客户端把本地 BBinder（ptr/cookie）放进请求时，broker 给它分一个句柄，
// 转发给服务的 parcel 里把对象改成 BINDER_TYPE_HANDLE；服务再对这个句柄做事务时，
// broker 把它投递给**同进程**的一个读线程，目标改写为节点的 ptr/cookie。
#define MAXNODE 64
struct node { uint32_t handle; int owner_id; int owner_pid; uint64_t ptr, cookie; int used; };
static struct node g_node[MAXNODE];
static int g_node_n;
static int g_next_id = 1;

static int find_node(uint32_t h) {
    for (int i = 0; i < g_node_n; i++) if (g_node[i].used && g_node[i].handle == h) return i;
    return -1;
}

// 同一连接的同一 ptr 复用句柄；返回 0 表示节点表满
static uint32_t node_for(int owner_id, int pid, uint64_t ptr, uint64_t cookie) {
    for (int i = 0; i < g_node_n; i++)
        if (g_node[i].used && g_node[i].owner_id == owner_id && g_node[i].ptr == ptr) return g_node[i].handle;
    if (g_node_n >= MAXNODE) return 0;
    struct node *n = &g_node[g_node_n++];
    n->used = 1;
    n->handle = g_next_handle++;
    n->owner_id = owner_id;
    n->owner_pid = pid;
    n->ptr = ptr;
    n->cookie = cookie;
    return n->handle;
}

// 把转发帧里 BINDER/WEAK_BINDER 对象（客户端本地对象）改成节点句柄（HANDLE 对象）
static void rewrite_binder_objs(uint8_t *frame, size_t flen, int owner_id, int pid) {
    struct binder_transaction_data t;
    memcpy(&t, frame + 4, sizeof(t));
    size_t osz = (size_t)t.offsets_size, ooff = (size_t)t.data.ptr.offsets;
    size_t dsz = (size_t)t.data_size, dbuf = (size_t)t.data.ptr.buffer;
    if (!osz || ooff + osz > flen) return;
    for (size_t j = 0; j + 8 <= osz; j += 8) {
        uint64_t o;
        memcpy(&o, frame + ooff + j, 8);
        if (o > dsz || dsz - o < 24) continue;
        uint8_t *obj = frame + dbuf + o;
        uint32_t type;
        memcpy(&type, obj, 4);
        if (type != BINDER_TYPE_BINDER && type != BINDER_TYPE_WEAK_BINDER) continue;
        uint64_t ptr, cookie;
        memcpy(&ptr, obj + 8, 8);
        memcpy(&cookie, obj + 16, 8);
        if (!ptr) continue;                       // 空 binder 原样保留
        uint32_t h = node_for(owner_id, pid, ptr, cookie);
        if (!h) continue;
        uint32_t nt = BINDER_TYPE_HANDLE, z = 0;
        memcpy(obj, &nt, 4);
        memcpy(obj + 8, &h, 4);
        memcpy(obj + 12, &z, 4);
        memset(obj + 16, 0, 8);
        if (getenv("UB_TRACE_B")) fprintf(stderr, "  node %u <- conn %d ptr=%llx\n", h, owner_id, (unsigned long long)ptr);
    }
}

// 投递给同进程的读线程（优先正在阻塞读的连接）；找不到则回落到 owner 自己（-1 = 没有）
// 优先：同进程、正在纯读的线程（空闲 looper）；其次：同进程任何阻塞读的连接；最后回落到 owner 自己。
// pure_only=1 时只接受「正在纯读的空闲 looper 线程」：
// 反向回调投给一个正在等 reply 的线程会被它当成 BR_REPLY 处理掉（实测 cmd 挂死）。
static int pick_reader(int owner_id, int pid, int allow_own, int pure_only) {
    int own = -1, any = -1;
    for (int i = 0; i < g_n; i++) {
        if (g_c[i].id == owner_id) own = i;
        if (g_c[i].pid != pid || !g_c[i].waiting_read) continue;
        if (g_c[i].pure_read) return i;
        if (any < 0) any = i;
    }
    if (any >= 0 && !pure_only) return any;
    if (pure_only) return -1;
    return allow_own ? own : -1;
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

// 组装一个 BR_TRANSACTION / BR_REPLY 帧：cmd + transaction_data + parcel + offsets（u64 x N）
// 偏移都是相对帧起点的帧内偏移（与 shim 的约定一致）。
static uint8_t *build_txn(uint32_t cmd, const struct binder_transaction_data *in,
                          const uint8_t *parcel, size_t plen,
                          const uint8_t *offs, size_t osz, size_t *outlen) {
    size_t total = 4 + sizeof(struct binder_transaction_data) + plen + osz;
    uint8_t *b = (uint8_t *)calloc(1, total);
    if (!b) return NULL;
    memcpy(b, &cmd, 4);
    struct binder_transaction_data tr = *in;
    // 真机 servicemanager 的 BR_REPLY 里 sender_euid=1000（system），照抄避免客户端做权限判断时误判
    tr.sender_euid = 1000;
    tr.data_size = (binder_size_t)plen;
    tr.data.ptr.buffer = (binder_uintptr_t)(4 + sizeof(struct binder_transaction_data));
    tr.offsets_size = (binder_size_t)osz;
    tr.data.ptr.offsets = osz ? (binder_uintptr_t)(4 + sizeof(struct binder_transaction_data) + plen) : 0;
    memcpy(b + 4, &tr, sizeof(tr));
    if (plen) memcpy(b + 4 + sizeof(tr), parcel, plen);
    if (osz) memcpy(b + 4 + sizeof(tr) + plen, offs, osz);
    *outlen = total;
    return b;
}


// 真正的 binder 回复：读缓冲里必须是 BR_REPLY 命令 + transaction_data + parcel。
// 只回 0 字节会让 libbinder 认为"还没回"，原地重试（实测死循环）。
#define B_PING      0x5f504e47u   // B_PACK_CHARS('_','P','N','G')
#define B_INTERFACE 0x5f4e5446u   // B_PACK_CHARS('_','N','T','F')

static void dump_hex(const char *tag, const uint8_t *p, size_t n);   // 定义在后部
static void drop_conn(int ci);                                       // 定义在后部

// AIDL 的 String16：int32 字符数 + UTF-16 字符 + 结尾 0，再按 4 字节对齐
static size_t put_string16(uint8_t *p, const char *s) {
    size_t len = strlen(s);
    uint32_t n = (uint32_t)len;
    memcpy(p, &n, 4);
    size_t off = 4;
    for (size_t i = 0; i < len; i++) { p[off++] = (uint8_t)s[i]; p[off++] = 0; }
    p[off++] = 0; p[off++] = 0;
    while (off % 4) p[off++] = 0;
    return off;
}

// 带对象偏移表的回复（AIDL 返回 IBinder 时必须给 offsets，否则对端无法修正对象指针）
static void send_br_reply_ex(int fd, const uint8_t *parcel, size_t plen,
                             const uint32_t *offs, size_t ocount) {
    uint8_t buf[4 + sizeof(struct binder_transaction_data) + 1024 + 64];
    size_t off = 0;
    uint32_t cmd = BR_REPLY;
    memcpy(buf + off, &cmd, 4); off += 4;
    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof(tr));
    tr.data_size = (binder_size_t)plen;
    tr.data.ptr.buffer = (binder_uintptr_t)(off + sizeof(tr));
    tr.offsets_size = (binder_size_t)(ocount * 4);
    if (ocount) tr.data.ptr.offsets = (binder_uintptr_t)(off + sizeof(tr) + plen);
    memcpy(buf + off, &tr, sizeof(tr)); off += sizeof(tr);
    if (plen) { memcpy(buf + off, parcel, plen); off += plen; }
    if (ocount) { memcpy(buf + off, offs, ocount * 4); off += ocount * 4; }
    reply_read(fd, buf, (uint32_t)off);
}

static void send_br_reply(int fd, const uint8_t *parcel, size_t plen) {
    uint8_t buf[4 + sizeof(struct binder_transaction_data) + 512];
    if (plen > 512) plen = 512;
    uint32_t cmd = BR_REPLY;
    memcpy(buf, &cmd, 4);
    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof(tr));
    tr.data_size = (binder_size_t)plen;
    tr.data.ptr.buffer = (binder_uintptr_t)(4 + sizeof(tr));
    memcpy(buf + 4, &tr, sizeof(tr));
    if (plen) memcpy(buf + 4 + sizeof(tr), parcel, plen);
    reply_read(fd, buf, (uint32_t)(4 + sizeof(tr) + plen));
}

// 列服务：AIDL 回复 = [int32 status][int32 count][String16...]
static size_t put_string16(uint8_t *p, const char *s);   // 定义在后部

// 完全照内核的回复形态：BR_TRANSACTION_COMPLETE + BR_REPLY(data_size=0)。
// 只回 BR_REPLY 时真实 libbinder 会认为 servicemanager 没应答，原地重试。
static void send_br_pong(int fd) {
    // 真机内核实测的回复序列：0x720c(SPAWN_LOOPER 的本机编号) + 0x7206(COMPLETE) + 0x80407203(REPLY)
    // 注意：NDK 头里 BR_SPAWN_LOOPER = _IO('r',13)=0x720d，与本机内核的 0x720c 不一致，这里按实测值写死。
    int mode = getenv("UB_PONG") ? atoi(getenv("UB_PONG")) : 2;
    uint8_t buf[4 + 4 + 4 + 4 + sizeof(struct binder_transaction_data)];
    size_t off = 0;
    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof(tr));

    if (mode == 4) { uint32_t c = BR_DEAD_REPLY; reply_read(fd, &c, 4); return; }
    if (mode == 2) { uint32_t c = 0x720c; memcpy(buf + off, &c, 4); off += 4; }
    if (mode != 0) { uint32_t c = BR_TRANSACTION_COMPLETE; memcpy(buf + off, &c, 4); off += 4; }
    uint32_t r = BR_REPLY;
    memcpy(buf + off, &r, 4); off += 4;
    if (mode == 3) { tr.data_size = 4; tr.data.ptr.buffer = off + sizeof(tr); }
    memcpy(buf + off, &tr, sizeof(tr)); off += sizeof(tr);
    if (mode == 3) { memset(buf + off, 0, 4); off += 4; }
    reply_read(fd, buf, (uint32_t)off);
}

static void reply_list_services(int ci) {
    uint8_t buf[4096];
    size_t off = 0;
    int32_t st = 0, cnt = 0;
    for (int i = 0; i < g_n; i++) if (g_c[i].is_service) cnt++;
    memcpy(buf + off, &st, 4); off += 4;
    memcpy(buf + off, &cnt, 4); off += 4;
    for (int i = 0; i < g_n; i++) {
        if (!g_c[i].is_service) continue;
        off += put_string16(buf + off, g_c[i].name);
    }
    send_br_reply(g_c[ci].fd, buf, off);
}

// 在 parcel 里找最后一个可打印的 String16，返回其偏移（-1 = 没找到）
// 数一下 parcel 里有几个合法的可打印 String16（用来区分「只有接口描述符」与「描述符 + 参数」）
static int count_string16(const uint8_t *p, size_t n) {
    int cnt = 0;
    for (size_t i = 0; i + 4 <= n; i += 4) {
        uint32_t len;
        memcpy(&len, p + i, 4);
        if (len < 1 || len > 64) continue;
        size_t need = 4 + ((size_t)len + 1) * 2;
        if (i + need > n) continue;
        int ok = 1;
        for (uint32_t k = 0; k < len; k++) {
            unsigned ch = (unsigned)(p[i + 4 + k * 2] | (p[i + 5 + k * 2] << 8));
            if (ch < 32 || ch > 126) { ok = 0; break; }
        }
        if (ok) cnt++;
    }
    return cnt;
}

static int find_last_string16(const uint8_t *p, size_t n, char *out, size_t cap) {
    int last = -1;
    for (size_t i = 0; i + 4 <= n; i += 4) {
        uint32_t len;
        memcpy(&len, p + i, 4);
        if (len < 1 || len > 64) continue;
        size_t need = 4 + ((size_t)len + 1) * 2;
        if (i + need > n) continue;
        int ok = 1;
        for (uint32_t k = 0; k < len; k++) {
            unsigned ch = (unsigned)(p[i + 4 + k * 2] | (p[i + 5 + k * 2] << 8));
            if (ch < 32 || ch > 126) { ok = 0; break; }
        }
        if (!ok || len + 1 > cap) continue;
        for (uint32_t k = 0; k < len; k++) out[k] = (char)p[i + 4 + k * 2];
        out[len] = 0;
        last = (int)i;
    }
    return last;
}

static int find_object(const uint8_t *p, size_t n, uint32_t type) {
    for (size_t i = 0; i + 16 <= n; i += 4) {
        uint32_t t;
        memcpy(&t, p + i, 4);
        if (t == type) return (int)i;
    }
    return -1;
}

// AIDL addService：parcel 里有 [descriptor][name][flat_binder_object(BINDER)]
static void handle_aidl_add_service(int ci, const uint8_t *p, size_t n) {
    char name[64];
    if (find_last_string16(p, n, name, sizeof(name)) < 0) { send_br_reply(g_c[ci].fd, NULL, 0); return; }
    if (g_c[ci].is_service) { send_br_reply(g_c[ci].fd, NULL, 0); return; }

    int off = find_object(p, n, 0x73622a85u);   // BINDER_TYPE_BINDER
    if (off >= 0) {
        uint64_t ptrv, cookie;
        memcpy(&ptrv, p + off + 8, 8);
        memcpy(&cookie, p + off + 16, 8);
        if (getenv("UB_TRACE_B")) fprintf(stderr, "  aidl addService %s binder=%llx cookie=%llx\n",
                                          name, (unsigned long long)ptrv, (unsigned long long)cookie);
    }
    g_c[ci].is_service = 1;
    g_c[ci].handle = g_next_handle++;
    strncpy(g_c[ci].name, name, sizeof(g_c[ci].name) - 1);
    fprintf(stderr, "addService %s -> handle %u\n", name, g_c[ci].handle);

    int32_t st = 0;
    send_br_reply(g_c[ci].fd, (const uint8_t *)&st, 4);   // void 返回：只有 status
}

// AIDL checkService（code 2）：返回 [status][int32 bool]。
// 早先把它和 getService 混在一起回 binder 布局，能"碰巧"打出 found（binder 类型常量被当 true），
// 语义是错的：missing 服务只是靠 null 布局的首字 0 才碰巧为 false。这里改成真 bool。
static void handle_check_service(int ci, const uint8_t *p, size_t n) {
    char name[64];
    int found = 0;
    if (find_last_string16(p, n, name, sizeof(name)) >= 0) {
        for (int i = 0; i < g_n; i++) {
            if (g_c[i].is_service && strcmp(g_c[i].name, name) == 0) { found = 1; break; }
        }
        if (getenv("UB_TRACE_B")) fprintf(stderr, "  aidl checkService %s -> %d\n", name, found);
    }
    uint8_t m[8];
    int32_t st = 0, val = found;
    memcpy(m + 0, &st, 4);
    memcpy(m + 4, &val, 4);
    send_br_reply(g_c[ci].fd, m, sizeof(m));
}

// AIDL getService：返回 [status][flat_binder_object(HANDLE)]
// servicemanager 自己的句柄：binder 语义里 0 就是 context manager，直接用 0 与真实系统对齐。
// （历史：早先误以为 0 会被当成 null 才用了 1000；listServices 分派修好后实测 0 完全可用。）
#define UB_SVCMGR_HANDLE 0u

// 设备 SDK：决定 getService 回复用哪套布局（14 = 32 字节，15+ = 52 字节）。
// 不用环境变量：直接读 ro.build.version.sdk，跑在哪台设备就自适应。
static int g_dev_sdk = 0;
static void detect_sdk(void) {
    const char *ev = getenv("UB_GETSVC_LAYOUT");
    if (ev && strcmp(ev, "14") == 0) { g_dev_sdk = 34; return; }
    if (ev && strcmp(ev, "16") == 0) { g_dev_sdk = 36; return; }
    char v[32] = {0};
    if (__system_property_get("ro.build.version.sdk", v) > 0) g_dev_sdk = atoi(v);
}

static void handle_aidl_get_service(int ci, const uint8_t *p, size_t n) {
    char name[64];
    uint32_t h = 0xffffffffu;
    if (find_last_string16(p, n, name, sizeof(name)) >= 0) {
        // servicemanager 自己就是 "android.os.IServiceManager"（handle 0）：
        // Android 14 的 service 客户端会先取它再走 list/getService，不认这条就会认为 0 个服务。
        if (strcmp(name, "android.os.IServiceManager") == 0) {
            const char *ev = getenv("UB_SVCMGR_HANDLE");
            h = ev ? (uint32_t)atoi(ev) : UB_SVCMGR_HANDLE;
        }
        else for (int i = 0; i < g_n; i++)
            if (g_c[i].is_service && strcmp(g_c[i].name, name) == 0) { h = g_c[i].handle; break; }
        if (h == 0xffffffffu && strcmp(name, "activity") == 0) h = UB_FAKE_ACTIVITY_HANDLE;
        if (getenv("UB_TRACE_B")) fprintf(stderr, "  aidl getService %s -> %u\n", name, h);
    }
    if (h != 0xffffffffu && g_dev_sdk > 0 && g_dev_sdk <= 34) {
        // Android 14 实测布局：status(0) + flat_binder_object(type,flags,handle,pad,cookie)，offsets=[4]
        // 逐字节照抄 Android 14 实测回复：status + object + 末尾 0x0c，offsets(u64)=4
        uint8_t m2[32]; memset(m2, 0, sizeof(m2));
        int32_t st2 = 0; memcpy(m2 + 0, &st2, 4);
        uint32_t ty2 = 0x73682a85u; memcpy(m2 + 4, &ty2, 4);
        uint32_t fl2 = 0x13; memcpy(m2 + 8, &fl2, 4);
        memcpy(m2 + 12, &h, 4);
        int32_t tail2 = 0x0c; memcpy(m2 + 28, &tail2, 4);
        uint32_t mo2[2] = { 4, 0 };
        send_br_reply_ex(g_c[ci].fd, m2, sizeof(m2), mo2, 2);
        return;
    }
    if (h != 0xffffffffu) {   // 默认走真机同款 52 字节布局（env 开关已不需要）
        // 逐字照抄真机 servicemanager 的 52 字节回复（只把 handle 换掉），用于验证布局假设
        uint8_t m[52]; memset(m, 0, sizeof(m));
        ((int32_t *)m)[0] = 0;
        ((int32_t *)m)[1] = 1;
        ((int32_t *)m)[2] = 0;
        ((int32_t *)m)[3] = 1;
        ((int32_t *)m)[4] = 0x24;
        ((uint32_t *)m)[5] = 0x73682a85u;
        ((uint32_t *)m)[6] = 0;
        ((uint32_t *)m)[7] = h;
        ((int32_t *)m)[10] = 0;
        ((int32_t *)m)[11] = 0x0c;
        ((int32_t *)m)[12] = 0;
        uint32_t mo[2] = { 20, 0 };   // 真机实测 [20, 0]（单偏移会被读成 null，必须两个）
        send_br_reply_ex(g_c[ci].fd, m, sizeof(m), mo, 2);
        return;
    }
    uint8_t parcel[64];
    size_t off = 0;
    int32_t st = 0;
    memcpy(parcel + off, &st, 4); off += 4;
    uint32_t ocount = 0;
    uint32_t offs[4];
    if (h != 0xffffffffu) {
        uint32_t obj_off = (uint32_t)off;
        uint32_t type = 0x73682a85u;   // BINDER_TYPE_HANDLE
        uint32_t flags = 0;
        uint32_t hv = h;
        uint32_t pad = 0;
        uint64_t cookie = 0;
        memcpy(parcel + off, &type, 4); off += 4;
        memcpy(parcel + off, &flags, 4); off += 4;
        memcpy(parcel + off, &hv, 4); off += 4;
        memcpy(parcel + off, &pad, 4); off += 4;
        memcpy(parcel + off, &cookie, 8); off += 8;
        offs[ocount++] = obj_off;
    } else {
        memset(parcel + off, 0, 4); off += 4;   // AIDL null binder = int32 0（不是空对象）
    }
    send_br_reply_ex(g_c[ci].fd, parcel, off, offs, ocount);
}

// 同名服务已存在 → 拒绝重复注册（对应真实 servicemanager 的 EEXIST 语义）
static int ub_name_taken(int ci, const char *name) {
    for (int i = 0; i < g_n; i++) {
        if (i == ci) continue;
        if (g_c[i].is_service && strcmp(g_c[i].name, name) == 0) return 1;
    }
    return 0;
}

static void reply_status(int fd, int32_t st) {
    uint8_t buf[4 + sizeof(struct binder_transaction_data) + 4];
    uint32_t cmd = BR_REPLY;
    memcpy(buf, &cmd, 4);
    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof(tr));
    tr.data_size = 4;
    tr.data.ptr.buffer = 4 + sizeof(tr);
    memcpy(buf + 4, &tr, sizeof(tr));
    memcpy(buf + 4 + sizeof(tr), &st, 4);
    reply_read(fd, buf, (uint32_t)(4 + sizeof(tr) + 4));
}

static void handle_add_service(int ci, const uint8_t *parcel, size_t plen, uint32_t read_cap) {
    char name[64];
    if (!get_name_from_parcel(parcel, plen, name, sizeof(name))) {
        // 新版 libbinder 的 ADD_SERVICE 不是「开头就是 String16 name」，而是先写接口描述符；
        // 名称是 parcel 里最后一个可打印 String16（实测 drmserver 220 字节事务走这条）。
        if (find_last_string16(parcel, plen, name, sizeof(name)) < 0) {
            if (getenv("UB_DUMP")) dump_hex("ADDSVC-PARCEL", parcel, plen < 96 ? plen : 96);
            fprintf(stderr, "addService: name parse failed (plen=%zu)\n", plen);
            reply_read(g_c[ci].fd, NULL, 0); return;
        }
        if (getenv("UB_TRACE_B")) fprintf(stderr, "  addService: fallback last-string16 -> %s\n", name);
    }
    if (g_c[ci].is_service) { reply_status(g_c[ci].fd, -17 /* EEXIST */); return; }
    if (ub_name_taken(ci, name)) {
        fprintf(stderr, "addService %s -> EEXIST (already registered)\n", name);
        reply_status(g_c[ci].fd, -17 /* EEXIST */);
        return;
    }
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
    // 这里必须回 **status=0**（AIDL 的 addService 是 void 返回，客户端把 parcel 首字当 status）。
    // 早先误写成 handle：incidentd 因此报 "Failed to add service"（status=1）后退出。
    int32_t add_st = 0;
    memcpy(rbuf + 4 + sizeof(tr), &add_st, 4);
    reply_read(g_c[ci].fd, rbuf, tr.data_size + tr.data.ptr.buffer);
    (void)read_cap;
}

static void handle_get_service(int ci, const uint8_t *parcel, size_t plen) {
    char name[64];
    uint32_t h = 0xffffffffu;
    if (get_name_from_parcel(parcel, plen, name, sizeof(name))) {
        for (int i = 0; i < g_n; i++)
            if (g_c[i].is_service && strcmp(g_c[i].name, name) == 0) { h = g_c[i].handle; break; }
        if (h == 0xffffffffu && strcmp(name, "activity") == 0) h = UB_FAKE_ACTIVITY_HANDLE;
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
    if (getenv("UB_TRACE_B")) {
        fprintf(stderr, "conn %d cmds wsize=%zu first=", ci, wsize);
        for (size_t i = 0; i < wsize && i < 12; i++) fprintf(stderr, "%02x", wbuf[i]);
        fprintf(stderr, "\n");
    }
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
            size_t osz = (size_t)tr.offsets_size;
            size_t ooff = (size_t)tr.data.ptr.offsets;
            const uint8_t *offp = NULL;
            if (osz) {
                if (ooff + osz > wsize) return 0;
                offp = wbuf + ooff;
            }
            off += plen + osz;   // 命令流里 parcel 后面紧跟 offsets 表

            if (getenv("UB_TRACE_B"))
                fprintf(stderr, "  txn target=%u code=%u size=%zu osz=%zu flags=0x%x\n",
                        tr.target.handle, tr.code, plen, osz, tr.flags);
            if (tr.target.handle == 0 || tr.target.handle == UB_SVCMGR_HANDLE) {
                // 0x5f504e47 / 6 都按 listServices 处理：实测真机 service 二进制的
                // listServices 代码不是 4（4 是 getService，逐个查名字用）。
                if (tr.code == B_PING) {
                    if (getenv("UB_FAIL_PING")) { uint32_t fr = BR_FAILED_REPLY; reply_read(g_c[ci].fd, &fr, 4); return 1; }
                    send_br_pong(g_c[ci].fd); return 1;
                }
                if (tr.code == 6) { reply_list_services(ci); return 1; }
                if (tr.code == B_INTERFACE) {
                    uint8_t buf[128];
                    size_t n = put_string16(buf, "android.os.IServiceManager");
                    send_br_reply(g_c[ci].fd, buf, n);
                    return 1;
                }
                // shape-based dispatch：不同 Android 版本给 listServices 的代码不同（14=4，16=6），
                // 但「空参数」这一形态是稳定的：空参数 = listServices，带名字 = get/check/add。
                {
                    // listServices 的 parcel 只有接口描述符（1 个 String16）；getService 是描述符 + 服务名（2 个）。
                    // 早先按「有没有 String16」判断是错的：描述符本身也是可打印 String16。
                    if ((tr.code == 4 || tr.code == 6) && count_string16(parcel, plen) <= 1) {
                        reply_list_services(ci);
                        return 1;
                    }
                }
                if (tr.code == 5) { handle_aidl_add_service(ci, parcel, plen); return 1; }
                // 实测（Android 14 PASS 抓包 + 我们自己的 trace）：service check 的 code=2 与
                // service list 的 code=4 拿到的都是 **nullable binder 回复**，说明这一代平台上
                // 真实客户端并不使用 checkService(bool) 语义；保持 code 2/4 都走 getService。
                // checkService 的真 bool 回复已实现但未派发（留待出现真客户端时启用）。
                if (tr.code == 2 || tr.code == 4) {
                    if (getenv("UB_TRACE_B")) fprintf(stderr, "  [code=4 -> getService path]\n");
                    handle_aidl_get_service(ci, parcel, plen); return 1;
                }
                if (tr.code == 3) { handle_add_service(ci, parcel, plen, read_cap); return 1; }
                if (tr.code == 1 || tr.code == 2)
                { handle_get_service(ci, parcel, plen); return 1; }
                if (getenv("UB_DUMP_STRUCT")) {
                    dump_hex("UNKNOWN-CMD-PARCEL", parcel, plen < 128 ? plen : 128);
                }
                if (getenv("UB_TRACE_B")) fprintf(stderr, "  UNKNOWN code=%u dsize=%llu\n",
                                                  tr.code, (unsigned long long)tr.data_size);
                // unknown-code status reply：AIDL 的回复以 [int32 status] 开头，
                // 回 0 字节会让 libbinder_ndk 读 status 失败（实测 INT_MIN → abort）
                {
                    int32_t st0 = 0;
                    send_br_reply(g_c[ci].fd, (const uint8_t *)&st0, 4);
                }
                return 1;
            }

            int si = find_by_handle((uint32_t)tr.target.handle);
            int ni = si < 0 ? find_node((uint32_t)tr.target.handle) : -1;

            // 伪 activity 服务（handle 900）必须在这里处理：它既不是注册服务也不是回调节点，
            // 落到下面的 "si<0 && ni<0" 就会被当成未知句柄回空包（实测 attach code=25 就是这么被吞的）。
            if (tr.target.handle == UB_FAKE_ACTIVITY_HANDLE) {
                int nobj = 0;
                for (size_t i = 0; i + 4 <= osz; i += 4) {
                    uint32_t o;
                    memcpy(&o, offp + i, 4);
                    if (o + 4 <= plen) {
                        uint32_t ty;
                        memcpy(&ty, parcel + o, 4);
                        if (ty == 0x73682a85u || ty == 0x73622a85u) nobj++;
                    }
                }
                fprintf(stderr, "  FAKE activity code=%u size=%zu osz=%zu nobj=%d oneway=%d\n",
                        tr.code, plen, osz, nobj, (tr.flags & 1) ? 1 : 0);
                // attachApplication 里带的是 IApplicationThread（binder 对象）：登记成节点，
                // 然后给它发一个 PING（oneway），验证「AMS 回调应用」这条通道是否通。
                if (tr.code == 25 && nobj > 0) {
                    for (size_t i = 0; i + 8 <= osz; i += 8) {
                        uint64_t o;
                        memcpy(&o, offp + i, 8);
                        if (o + 24 > plen) continue;
                        uint32_t ty;
                        memcpy(&ty, parcel + o, 4);
                        if (ty != BINDER_TYPE_BINDER && ty != BINDER_TYPE_WEAK_BINDER) continue;
                        uint64_t appptr, appcookie;
                        memcpy(&appptr, parcel + o + 8, 8);
                        memcpy(&appcookie, parcel + o + 16, 8);
                        uint32_t nh = node_for(g_c[ci].id, g_c[ci].pid, appptr, appcookie);
                        fprintf(stderr, "  app thread node=%u ptr=%llx\n", nh, (unsigned long long)appptr);
                        int nidx = nh ? find_node(nh) : -1;
                        if (nidx >= 0) {
                            struct binder_transaction_data t2;
                            memset(&t2, 0, sizeof(t2));
                            t2.target.ptr = g_node[nidx].ptr;
                            t2.cookie = g_node[nidx].cookie;
                            t2.code = B_INTERFACE;
                            t2.flags = 0;   // INTERFACE 需要回复，才能读到接口描述符
                            size_t fl2 = 0;
                            uint8_t *f2 = build_txn(BR_TRANSACTION, &t2, NULL, 0, NULL, 0, &fl2);
                            int d2 = f2 ? pick_reader(g_node[nidx].owner_id, g_node[nidx].owner_pid, 0, 1) : -1;
                            if (f2 && d2 >= 0 && g_c[d2].out_n < MAXQ) {
                                g_c[d2].out[g_c[d2].out_n] = f2;
                                g_c[d2].out_len[g_c[d2].out_n] = fl2;
                                g_c[d2].out_nfd[g_c[d2].out_n] = 0;
                                g_c[d2].out_n++;
                                fprintf(stderr, "  PING -> app thread queued (dest=%d)\n", d2);
                            } else {
                                fprintf(stderr, "  PING -> app thread failed (f2=%p dest=%d)\n", (void *)f2, d2);
                                free(f2);
                            }
                        }
                        break;
                    }
                }
                uint8_t rep[16];
                memset(rep, 0, sizeof(rep));
                send_br_reply(g_c[ci].fd, rep, 8);
                return 1;
            }

            if (si < 0 && ni < 0) { reply_read(g_c[ci].fd, NULL, 0); return 1; }

            // INTERFACE_TRANSACTION 由 broker 直接答（服务端没实现 AIDL descriptor 查询时
            // libbinder 的 prepareTransaction 会拿不到描述符，返回 -ENOSYS）
            if (si >= 0 && tr.code == B_INTERFACE) {
                uint8_t ibuf[128];
                size_t n = put_string16(ibuf, g_c[si].name);
                send_br_reply(g_c[ci].fd, ibuf, n);
                return 1;
            }

            if (tr.target.handle == UB_FAKE_ACTIVITY_HANDLE) {
                // 最小成功回复：status=0，再补一个 0 作常见返回值（void/bool/int 都能读）
                uint8_t rep[16];
                memset(rep, 0, sizeof(rep));
                {
                    int nobj = 0;
                    for (size_t i = 0; i + 4 <= osz; i += 4) {
                        uint32_t o;
                        memcpy(&o, offp + i, 4);
                        if (o + 4 <= plen) {
                            uint32_t ty;
                            memcpy(&ty, parcel + o, 4);
                            if (ty == 0x73682a85u || ty == 0x73622a85u) nobj++;
                        }
                    }
                    fprintf(stderr, "  fake activity code=%u size=%zu osz=%zu nobj=%d\n",
                            tr.code, plen, osz, nobj);
                }
                send_br_reply(g_c[ci].fd, rep, 8);
                return 1;
            }

            int oneway = (tr.flags & TF_ONE_WAY) != 0;
            // 本事务携带的 fd 随帧一起排队，投递时再 SCM_RIGHTS 发出去
            int tfds[UB_MAXFD];
            int tnfd = 0;
            take_req_fds(tfds, &tnfd);
            size_t flen = 0;
            uint8_t *frame;
            int dest;
            if (si >= 0) {
                // 发给服务：客户端的本地 binder 对象改成节点句柄（服务之后可以回调）
                frame = build_txn(BR_TRANSACTION, &tr, parcel, plen, offp, osz, &flen);
                if (frame) rewrite_binder_objs(frame, flen, g_c[ci].id, g_c[ci].pid);
                dest = si;
            } else {
                // 发给客户端自己的 binder（反向回调）：目标改成节点的 ptr/cookie，投给同进程的读线程
                struct binder_transaction_data tr2 = tr;
                tr2.target.ptr = g_node[ni].ptr;
                tr2.cookie = g_node[ni].cookie;
                frame = build_txn(BR_TRANSACTION, &tr2, parcel, plen, offp, osz, &flen);
                dest = pick_reader(g_node[ni].owner_id, g_node[ni].owner_pid, 0, 1);
                if (dest < 0) {
                    // 目标进程还没有纯读线程：按 pid 挂起，等它下一次纯读再投
                    if (pend_push(g_node[ni].owner_pid, ci, frame, flen, tfds, tnfd) < 0) {
                        free(frame);
                        ub_close_fds(tfds, tnfd);
                    }
                    frame = NULL;
                    if (oneway) { uint32_t c = BR_TRANSACTION_COMPLETE; reply_read(g_c[ci].fd, &c, 4); return 1; }
                    g_c[ci].waiting_read = 1;
                    g_c[ci].read_cap = read_cap;
                    if (getenv("UB_TRACE_B")) fprintf(stderr, "  pend txn ci=%d pid=%d (no reader yet)\n", ci, g_node[ni].owner_pid);
                    return 0;
                }
            }
            if (!frame || dest < 0 || g_c[dest].out_n >= MAXQ) {
                if (getenv("UB_TRACE_B")) {
                    if (!frame) fprintf(stderr, "  drop reverse txn: build_txn failed\n");
                    else if (dest < 0) fprintf(stderr, "  drop reverse txn: no dest\n");
                    else fprintf(stderr, "  drop reverse txn: queue full dest=%d out_n=%d\n", dest, g_c[dest].out_n);
                }
                free(frame);
                ub_close_fds(tfds, tnfd);
                if (oneway) { uint32_t c = BR_TRANSACTION_COMPLETE; reply_read(g_c[ci].fd, &c, 4); return 1; }
                reply_read(g_c[ci].fd, NULL, 0);
                return 1;
            }
            int n = g_c[dest].out_n;
            g_c[dest].out[n] = frame;
            g_c[dest].out_len[n] = flen;
            memcpy(g_c[dest].out_fds[n], tfds, sizeof(int) * (size_t)tnfd);
            g_c[dest].out_nfd[n] = tnfd;
            g_c[dest].out_n++;
            if (!oneway) g_c[dest].client_of = ci;
            // 目标正阻塞在纯读上：立即投递，不等下一次 poll 超时
            if (g_c[dest].waiting_read && g_c[dest].pure_read) {
                deliver_queued(dest);
                g_c[dest].waiting_read = 0;
                g_c[dest].pure_read = 0;
            }
            if (getenv("UB_TRACE_B")) fprintf(stderr, "  fwd txn conn %d -> %s (handle %u) oneway=%d\n",
                                              ci, si >= 0 ? "svc" : "node", tr.target.handle, oneway);
            if (oneway) {
                // one-way：不等回复，直接给发送方 BR_TRANSACTION_COMPLETE
                uint32_t c = BR_TRANSACTION_COMPLETE;
                reply_read(g_c[ci].fd, &c, 4);
                return 1;
            }
            // 先挂起客户端，等对方的 BC_REPLY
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
            size_t osz = (size_t)tr.offsets_size;
            size_t ooff = (size_t)tr.data.ptr.offsets;
            const uint8_t *offp = NULL;
            if (osz) {
                if (ooff + osz > wsize) return 0;
                offp = wbuf + ooff;
            }
            off += plen + osz;

            if (getenv("UB_TRACE_B")) {
                fprintf(stderr, "  reply from conn %d to client %d len=%zu\n", ci, g_c[ci].client_of, plen);
                // 把回复里的可打印串抽出来（INTERFACE_TRANSACTION 的回复就是接口描述符）
                char txt[256]; size_t tn = 0;
                for (size_t i = 0; i < plen && tn + 1 < sizeof(txt); i++) {
                    unsigned char ch = parcel[i];
                    txt[tn++] = (ch >= 32 && ch < 127) ? (char)ch : (ch == 0 ? '|' : '.');
                }
                txt[tn] = 0;
                fprintf(stderr, "  reply text: %s\n", txt);
            }
            int ci_client = g_c[ci].client_of;
            // 回复携带的 fd 随这一帧转给客户端；不转发时由 serve_conn 统一关闭
            if (ci_client >= 0 && ci_client < g_n && g_c[ci_client].waiting_read) {
                int rfds[UB_MAXFD];
                int rnfd = 0;
                take_req_fds(rfds, &rnfd);
                size_t flen = 0;
                uint8_t *frame = build_txn(BR_REPLY, &tr, parcel, plen, offp, osz, &flen);
                if (frame) {
                    reply_read_fds(g_c[ci_client].fd, frame, (uint32_t)flen, rfds, rnfd);
                    free(frame);
                }
                ub_close_fds(rfds, rnfd);
                g_c[ci_client].waiting_read = 0;
                g_c[ci_client].pure_read = 0;
            }
            g_c[ci].client_of = -1;
            reply_read(g_c[ci].fd, NULL, 0);
            return 1;
        }
        if (cmd == BC_FREE_BUFFER) { if (off + sizeof(binder_uintptr_t) > wsize) return 0; off += sizeof(binder_uintptr_t); continue; }
        if (cmd == BC_ACQUIRE || cmd == BC_RELEASE || cmd == BC_INCREFS || cmd == BC_DECREFS) {
            if (off + 4 > wsize) return 0; off += 4; continue;
        }
        if (cmd == BC_ENTER_LOOPER || cmd == BC_EXIT_LOOPER ||
            cmd == BC_REQUEST_DEATH_NOTIFICATION || cmd == BC_CLEAR_DEATH_NOTIFICATION ||
            cmd == BC_REGISTER_LOOPER) continue;
        return 2;   // 未知命令：消费掉并回空读，避免客户端永久阻塞
    }
    return 2;       // 命令都处理完了，没有待回复的事务
}

// UB_DUMP=1 时把客户端写来的字节原样打出来（用于对照真实 libbinder 的 parcel 布局）
static void dump_hex(const char *tag, const uint8_t *p, size_t n) {
    if (!getenv("UB_DUMP")) return;
    fprintf(stderr, "%s len=%zu\n", tag, n);
    for (size_t i = 0; i < n; i += 16) {
        fprintf(stderr, "  %04zu:", i);
        for (size_t j = i; j < i + 16 && j < n; j++) fprintf(stderr, " %02x", p[j]);
        fprintf(stderr, "\n");
    }
}

// 无条件记录每帧（排障用；量小，正常跑也就几十行）
static void ub_frame_log(int ci, const char *tag, const struct ub_hdr *h) {
    if (getenv("UB_FRAME_LOG")) fprintf(stderr, "FRAME %s ci=%d type=%u w=%u r=%u\n",
                                         tag, ci, h->type, h->write_size, h->read_size);
}

static void serve_conn_inner(int ci) {
    struct ub_hdr h;
    // 帧头用 recvmsg 读：随帧到达的 fd 进 g_req_fds，由 take_req_fds 转走或 serve_conn 统一关闭
    errno = 0;
    if (ub_recv_hdr(g_c[ci].fd, &h, g_req_fds, &g_req_nfd) < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return;   // 只是这次没凑齐，连接保留
        fprintf(stderr, "conn %d closed\n", ci);
        drop_conn(ci);
        return;
    }
    if (h.magic != UB_MAGIC) {
        fprintf(stderr, "FRAME ci=%d BAD MAGIC %u\n", ci, h.magic);
        return;
    }
    ub_frame_log(ci, "in", &h);
    if (h.type == 3) {
        // 非阻塞读（ptrace 追踪器用）：有数据就给，没有立刻回空，绝不挂住
        if (pend_deliver_for(ci)) return;
        if (g_c[ci].out_n > 0) { deliver_queued(ci); return; }
        reply_read(g_c[ci].fd, NULL, 0);
        return;
    }
    if (h.type != 1) return;

    uint8_t *wbuf = NULL;
    if (h.write_size) {
        wbuf = (uint8_t *)calloc(1, h.write_size);
        if (!wbuf) return;
        if (ub_read_all(g_c[ci].fd, wbuf, h.write_size) < 0) {
            // 头已经读了、体没读全 → 流已错位，只能断
            fprintf(stderr, "conn %d payload short, dropping\n", ci);
            free(wbuf);
            drop_conn(ci);
            return;
        }
    }

    if (!wbuf || h.write_size == 0) {
        // 纯读：先投递按 pid 挂起的反向回调，再看本连接的排队
        if (pend_deliver_for(ci)) {
            /* 已投递 */
        } else if (g_c[ci].out_n > 0) {
            deliver_queued(ci);
        } else if (getenv("UB_NONBLOCK")) {
            reply_read(g_c[ci].fd, NULL, 0);
        } else {
            g_c[ci].waiting_read = 1;
            g_c[ci].pure_read = 1;
            g_c[ci].read_cap = h.read_size;
        }
    } else {
        if (getenv("UB_DUMP")) dump_hex("W", wbuf, h.write_size);
        if (getenv("UB_DUMP_STRUCT") && h.write_size >= 4 + sizeof(struct binder_transaction_data)) {
            uint32_t c0; memcpy(&c0, wbuf, 4);
            struct binder_transaction_data t;
            memcpy(&t, wbuf + 4, sizeof(t));
            fprintf(stderr, "CMD=0x%08x handle=%u code=%u flags=0x%x pid=%d uid=%u dsize=%llu osize=%llu ptr=%llu\n",
                    c0, t.target.handle, t.code, t.flags, t.sender_pid, t.sender_euid,
                    (unsigned long long)t.data_size, (unsigned long long)t.offsets_size,
                    (unsigned long long)t.data.ptr.buffer);
            if (t.data.ptr.buffer + t.data_size <= h.write_size) {
                dump_hex("  PARCEL", wbuf + t.data.ptr.buffer, (size_t)t.data_size);
            }
        }
        int replied = handle_cmds(ci, wbuf, h.write_size, h.read_size);
        if (replied == 2) reply_read(g_c[ci].fd, NULL, 0);   // 内核在这种情况下也是立即返回
        else if (replied == 1) { /* 已回 */ }
    }
    free(wbuf);
}

// 客户端退出后再回包会触发 SIGPIPE，默认动作是直接杀进程 —— 实测第二个客户端会因此挂死
static void drop_conn(int ci) {
    close(g_c[ci].fd);
    for (int i = 0; i < g_c[ci].out_n; i++) {
        free(g_c[ci].out[i]);
        ub_close_fds(g_c[ci].out_fds[i], g_c[ci].out_nfd[i]);
    }
    g_c[ci] = g_c[g_n - 1];
    g_n--;
}

// 每个请求帧处理完后，没有被转走的 fd 统一关闭（否则每帧泄漏一个 fd）
static void serve_conn(int ci) {
    serve_conn_inner(ci);
    ub_close_fds(g_req_fds, g_req_nfd);
    g_req_nfd = 0;
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    detect_sdk();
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
                if (!g_c[i].waiting_read) continue;
                // 注意：只有挂起队列时不能走 deliver_queued（out_n==0，out[0] 为空 → 会给客户端发空读）
                if (g_c[i].out_n > 0) {
                    deliver_queued(i);
                    g_c[i].waiting_read = 0;
                    g_c[i].pure_read = 0;
                } else if (g_pend_has_pid(g_c[i].pid)) {
                    if (pend_deliver_for(i)) {
                        g_c[i].waiting_read = 0;
                        g_c[i].pure_read = 0;
                    }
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
                // 对端进程号：同一进程的线程连接共享 pid，用来把节点路由到同进程的读线程
                struct ucred uc;
                socklen_t ul = sizeof(uc);
                g_c[g_n].pid = getsockopt(c, SOL_SOCKET, SO_PEERCRED, &uc, &ul) == 0 ? (int)uc.pid : -1;
                // 读超时：防止某个连接只发了半个帧就把整个单线程 broker 挂住
                // （实测现象：冷启 cmd 偶发挂死，wchan=unix_stream_read_generic，broker 日志无任何帧）
                struct timeval tv_rcv = { 0, 100 * 1000 };
                setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv_rcv, sizeof(tv_rcv));
                g_c[g_n].id = g_next_id++;
                g_n++;
            } else if (c >= 0) {
                close(c);
            }
        }

        for (int i = 0; i < MAXCONN; i++) {
            // serve_conn 可能 drop 连接导致 g_n 变小，必须重新检查
            if (i >= g_n) break;
            if (pfd[i + 1].revents & POLLIN) serve_conn(i);
        }
    }
}
