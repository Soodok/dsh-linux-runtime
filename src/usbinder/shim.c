// shim.c —— 把 /dev/binder 的 open/ioctl/mmap 接到 user-space broker
//
// 用法：LD_PRELOAD=libbinder_shim.so <guest program>
// 要点：真实现一律走 syscall()，不用 dlsym(RTLD_NEXT)。
//       dlsym 本身可能触发 ioctl/mmap，在 preload 里递归会死锁（实测卡死无输出）。
#include "usbinder.h"
#include <linux/android/binder.h>
#include <stdarg.h>
#include <sys/syscall.h>
#include <sys/mman.h>
#include <fcntl.h>

#define MAXBFD 32
static int g_binder_fds[MAXBFD];
static int g_binder_n;
static const char *BINDER_PATHS[] = { "/dev/binder", "/dev/hwbinder", "/dev/vndbinder" };

static int is_binder_path(const char *p) {
    if (!p) return 0;
    for (unsigned i = 0; i < sizeof(BINDER_PATHS) / sizeof(BINDER_PATHS[0]); i++)
        if (strcmp(p, BINDER_PATHS[i]) == 0) return 1;
    return 0;
}

static int is_binder_fd(int fd) {
    if (fd < 0) return 0;
    for (int i = 0; i < g_binder_n; i++) if (g_binder_fds[i] == fd) return 1;
    return 0;
}

static int connect_broker(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, ub_sock_path(), sizeof(sa.sun_path) - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { close(fd); return -1; }
    return fd;
}

// 诊断：把每次碰到 binder 的 open 记一行（UB_TRACE=1 时）
static void shim_trace(const char *msg, const char *detail) {
    if (!getenv("UB_TRACE")) return;
    long fd = syscall(SYS_openat, -100, "/data/local/tmp/ubin_trace.log",
                      O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    syscall(SYS_write, fd, msg, strlen(msg));
    if (detail) syscall(SYS_write, fd, detail, strlen(detail));
    syscall(SYS_write, fd, "\n", 1);
    syscall(SYS_close, fd);
}

static int hook_open(const char *path, int flags, mode_t mode) {
    if (path && strstr(path, "binder")) shim_trace("open:", path);
    // UB_PASS=1：透传给**真实** binder，只记录写缓冲，用来取得"工作状态下"的真实事务样本
    if (is_binder_path(path) && getenv("UB_PASS"))
        return (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode);
    if (is_binder_path(path)) {
        int fd = connect_broker();
        if (fd >= 0 && g_binder_n < MAXBFD) g_binder_fds[g_binder_n++] = fd;
        return fd;
    }
    return (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode);
}

int open(const char *path, int flags, ...) {
    va_list ap; va_start(ap, flags); mode_t mode = (mode_t)va_arg(ap, int); va_end(ap);
    return hook_open(path, flags, mode);
}

// fortify 形态：libbinder 的未定义符号里就是 __open_2（不是 open），
// 只拦 open/open64/openat 会全部漏掉 —— 这是实测 558 个真服务的原因。
int __open_2(const char *path, int flags) {
    return hook_open(path, flags, 0);
}

int __openat_2(int dirfd, const char *path, int flags) {
    if (is_binder_path(path)) return hook_open(path, flags, 0);
    return (int)syscall(SYS_openat, dirfd, path, flags, 0);
}

int open64(const char *path, int flags, ...) {
    va_list ap; va_start(ap, flags); mode_t mode = (mode_t)va_arg(ap, int); va_end(ap);
    return hook_open(path, flags, mode);
}

// 64 位文件偏移下 bionic 实际走的是 openat64（libbinder 用的就是这个），
// 只拦 openat 会漏掉 —— 实测真实 service 二进制就是这样绕过去的。
int openat64(int dirfd, const char *path, int flags, ...) {
    va_list ap; va_start(ap, flags); mode_t mode = (mode_t)va_arg(ap, int); va_end(ap);
    if (is_binder_path(path)) return hook_open(path, flags, mode);
    return (int)syscall(SYS_openat, dirfd, path, flags, mode);
}

int __openat(int dirfd, const char *path, int flags, ...) {
    va_list ap; va_start(ap, flags); mode_t mode = (mode_t)va_arg(ap, int); va_end(ap);
    if (is_binder_path(path)) return hook_open(path, flags, mode);
    return (int)syscall(SYS_openat, dirfd, path, flags, mode);
}

int openat(int dirfd, const char *path, int flags, ...) {
    va_list ap; va_start(ap, flags); mode_t mode = (mode_t)va_arg(ap, int); va_end(ap);
    if (is_binder_path(path)) return hook_open(path, flags, mode);
    return (int)syscall(SYS_openat, dirfd, path, flags, mode);
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    if (is_binder_fd(fd))
        return (void *)syscall(SYS_mmap, addr, len, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (void *)syscall(SYS_mmap, addr, len, prot, flags, fd, off);
}

// 真实 libbinder 的 data.ptr.buffer 是**本进程的用户态指针**，broker 在另一个进程里
// 解引用会读到垃圾。所以转发前要把 parcel 拷进本帧、把指针改写成帧内偏移。
// 判断依据：ptr + size 落在写缓冲内 => 已经是偏移（我们自己的客户端就是这种）。
#define RW_MAX 16384
static uint8_t g_rw_buf[RW_MAX];

static int rewrite_write_buf(const void *in, size_t inlen, uint8_t *out, size_t outcap, size_t *outlen) {
    const uint8_t *p = (const uint8_t *)in;
    size_t ip = 0, op = 0;
    while (ip + 4 <= inlen) {
        uint32_t cmd;
        memcpy(&cmd, p + ip, 4);

        if (cmd == BC_TRANSACTION || cmd == BC_REPLY) {
            if (ip + 4 + sizeof(struct binder_transaction_data) > inlen) return -1;
            struct binder_transaction_data tr;
            memcpy(&tr, p + ip + 4, sizeof(tr));
            size_t need = 4 + sizeof(tr) + (size_t)tr.data_size;
            if (op + need > outcap) return -1;

            uint8_t *dst = out + op;
            memcpy(dst, &cmd, 4);
            memcpy(dst + 4, &tr, sizeof(tr));
            uint8_t *payload = dst + 4 + sizeof(tr);

            if (tr.data_size) {
                if (tr.data.ptr.buffer + tr.data_size <= inlen) {
                    memcpy(payload, p + tr.data.ptr.buffer, (size_t)tr.data_size);
                } else {
                    memcpy(payload, (const void *)(uintptr_t)tr.data.ptr.buffer, (size_t)tr.data_size);
                }
                struct binder_transaction_data nt = tr;
                nt.data.ptr.buffer = (binder_uintptr_t)(payload - out);
                memcpy(dst + 4, &nt, sizeof(nt));
            }
            op += need;
            ip += 4 + sizeof(tr);
            continue;
        }
        if (cmd == BC_FREE_BUFFER) {
            if (ip + 12 > inlen) return -1;
            memcpy(out + op, p + ip, 12); op += 12; ip += 12; continue;
        }
        if (cmd == BC_ACQUIRE || cmd == BC_RELEASE || cmd == BC_INCREFS || cmd == BC_DECREFS ||
            cmd == BC_ATTEMPT_ACQUIRE) {
            if (ip + 8 > inlen) return -1;
            memcpy(out + op, p + ip, 8); op += 8; ip += 8; continue;
        }
        if (cmd == BC_REQUEST_DEATH_NOTIFICATION || cmd == BC_CLEAR_DEATH_NOTIFICATION) {
            if (ip + 16 > inlen) return -1;
            memcpy(out + op, p + ip, 16); op += 16; ip += 16; continue;
        }
        if (cmd == BC_DEAD_BINDER_DONE) {
            if (ip + 12 > inlen) return -1;
            memcpy(out + op, p + ip, 12); op += 12; ip += 12; continue;
        }
        // 其余按 4 字节命令处理（BC_ENTER_LOOPER / BC_EXIT_LOOPER 等）
        memcpy(out + op, p + ip, 4); op += 4; ip += 4;
    }
    *outlen = op;
    return 0;
}

// 回复方向要反过来：broker 给的 data.ptr.buffer 是帧内偏移，
// 而 libbinder 需要的是**本进程里的真实指针**（它直接 ipcSetDataReference 解引用）。
static void fixup_read_buf(uint8_t *buf, size_t len) {
    if (len < 4 + sizeof(struct binder_transaction_data)) return;
    uint32_t cmd;
    memcpy(&cmd, buf, 4);
    if (cmd != BR_REPLY && cmd != BR_TRANSACTION) return;
    struct binder_transaction_data tr;
    memcpy(&tr, buf + 4, sizeof(tr));
    uintptr_t p = (uintptr_t)tr.data.ptr.buffer;
    int changed = 0;
    if (tr.data_size && p + tr.data_size <= len) {
        tr.data.ptr.buffer = (binder_uintptr_t)(buf + p);
        changed = 1;
    }
    // 对象偏移表（offsets）同理：AIDL 返回 IBinder 时必须有它
    uintptr_t q = (uintptr_t)tr.data.ptr.offsets;
    if (tr.offsets_size && q + tr.offsets_size <= len) {
        tr.data.ptr.offsets = (binder_uintptr_t)(buf + q);
        changed = 1;
    }
    if (changed) memcpy(buf + 4, &tr, sizeof(tr));
}

static int binder_roundtrip(int fd, struct binder_write_read *bwr) {
    if (getenv("UB_TRACE")) {
        char b[80]; int n = 0;
        b[n++] = 'C'; b[n++] = 'A'; b[n++] = 'P'; b[n++] = 'A'; b[n++] = ' ';
        unsigned long cap = (unsigned long)bwr->read_size, wl = (unsigned long)bwr->write_size;
        char tmp[24]; int t = 0;
        if (cap == 0) tmp[t++] = '0'; while (cap) { tmp[t++] = (char)('0' + cap % 10); cap /= 10; }
        while (t) b[n++] = tmp[--t];
        b[n++] = ' '; t = 0; b[n++] = 'w';
        if (wl == 0) tmp[t++] = '0'; while (wl) { tmp[t++] = (char)('0' + wl % 10); wl /= 10; }
        while (t) b[n++] = tmp[--t];
        b[n] = 0;
        shim_trace("", b);
    }

    const void *wb = (const void *)bwr->write_buffer;
    size_t wlen = bwr->write_size;
    size_t wlen_orig = bwr->write_size;
    if (wlen && rewrite_write_buf(wb, wlen, g_rw_buf, sizeof(g_rw_buf), &wlen) == 0) wb = g_rw_buf;

    struct ub_hdr h = { UB_MAGIC, 1, (uint32_t)wlen, (uint32_t)bwr->read_size };
    if (ub_write_all(fd, &h, sizeof(h)) < 0) return -1;
    if (wlen && ub_write_all(fd, wb, wlen) < 0) return -1;
    struct ub_hdr oh;
    if (ub_read_all(fd, &oh, sizeof(oh)) < 0 || oh.magic != UB_MAGIC) return -1;
    if (oh.type != 2) return -1;
    bwr->write_consumed = wlen_orig;
    if (oh.read_size) {
        // 单程（read_size=0）请求根本没有读缓冲区；多出来的回复必须丢弃，
        // 否则会写穿客户端的 NULL/短缓冲（实测把 AIBinder 打崩成 -129）。
        if (bwr->read_size >= oh.read_size && bwr->read_buffer) {
            if (ub_read_all(fd, (void *)bwr->read_buffer, oh.read_size) < 0) return -1;
            fixup_read_buf((uint8_t *)bwr->read_buffer, oh.read_size);
            bwr->read_consumed = oh.read_size;
            if (getenv("UB_TRACE")) {
                char hex[120]; size_t hn = 0;
                const uint8_t *rb = (const uint8_t *)bwr->read_buffer;
                size_t m = oh.read_size < 32 ? oh.read_size : 32;
                for (size_t i = 0; i < m && hn < 100; i++) {
                    static const char *hx = "0123456789abcdef";
                    hex[hn++] = hx[rb[i] >> 4]; hex[hn++] = hx[rb[i] & 15]; hex[hn++] = ' ';
                }
                hex[hn] = 0;
                shim_trace("RX ", hex);
            }
        } else {
            uint8_t discard[1024];
            size_t left = oh.read_size;
            while (left) {
                size_t chunk = left < sizeof(discard) ? left : sizeof(discard);
                if (ub_read_all(fd, discard, chunk) < 0) return -1;
                left -= chunk;
            }
            bwr->read_consumed = 0;
        }
    } else {
        bwr->read_consumed = 0;
    }
    if (getenv("UB_TRACE")) {
        char b[64]; int n = 0;
        b[n++] = 'R'; b[n++] = 'T'; b[n++] = ' ';
        b[n++] = (char)('0' + (int)(bwr->write_size / 10 % 10));
        b[n++] = (char)('0' + (int)(bwr->write_size % 10));
        b[n++] = '/';
        b[n++] = (char)('0' + (int)(oh.read_size / 10 % 10));
        b[n++] = (char)('0' + (int)(oh.read_size % 10));
        b[n] = 0;
        shim_trace("", b);
    }
    return 0;
}

// bionic 的签名是 int ioctl(int, int, ...)
int ioctl(int fd, int req, ...) {
    va_list ap; va_start(ap, req);
    void *arg = va_arg(ap, void *); va_end(ap);

    if (getenv("UB_PASS") && fd >= 0 && (unsigned)req == (unsigned)BINDER_WRITE_READ) {
        struct binder_write_read *b = (struct binder_write_read *)arg;
        if (b->write_size) {
            uint8_t buf[128]; size_t n = b->write_size < sizeof(buf) ? b->write_size : sizeof(buf);
            memcpy(buf, (const void *)b->write_buffer, n);
            char hex[400]; size_t hn = 0;
            for (size_t i = 0; i < n && hn < sizeof(hex) - 4; i++) {
                static const char *hx = "0123456789abcdef";
                hex[hn++] = hx[buf[i] >> 4]; hex[hn++] = hx[buf[i] & 15]; hex[hn++] = ' ';
            }
            hex[hn] = 0;
            shim_trace("WR ", hex);
        }
        // 请求方向的 parcel 也 dump 出来（真机请求模板）
        if (b->write_size >= 4 + sizeof(struct binder_transaction_data)) {
            const uint8_t *wb = (const uint8_t *)b->write_buffer;
            uint32_t c0; memcpy(&c0, wb, 4);
            if (c0 == BC_TRANSACTION) {
                struct binder_transaction_data t3;
                memcpy(&t3, wb + 4, sizeof(t3));
                if (t3.data_size && t3.data.ptr.buffer) {
                    const uint8_t *pp = (const uint8_t *)(uintptr_t)t3.data.ptr.buffer;
                    char h4[400]; size_t k4 = 0;
                    size_t m4 = t3.data_size < 96 ? (size_t)t3.data_size : 96;
                    for (size_t k = 0; k < m4 && k4 < 380; k++) {
                        static const char *hx = "0123456789abcdef";
                        h4[k4++] = hx[pp[k] >> 4]; h4[k4++] = hx[pp[k] & 15]; h4[k4++] = ' ';
                    }
                    h4[k4] = 0;
                    shim_trace("REQPARCEL ", h4);
                }
            }
        }
        int rc = (int)syscall(SYS_ioctl, fd, req, arg);
        if (b->read_consumed) {
            uint8_t *rb = (uint8_t *)b->read_buffer;
            size_t n = b->read_consumed < 120 ? b->read_consumed : 120;
            char hex2[400]; size_t hn2 = 0;
            for (size_t i = 0; i < n && hn2 < sizeof(hex2) - 4; i++) {
                static const char *hx = "0123456789abcdef";
                hex2[hn2++] = hx[rb[i] >> 4]; hex2[hn2++] = hx[rb[i] & 15]; hex2[hn2++] = ' ';
            }
            hex2[hn2] = 0;
            shim_trace("RD ", hex2);
            // 真实内核的 parcel 在 mmap 区，指针在本进程有效 → 直接 dump 出来对照
            for (size_t i = 0; i + 4 + sizeof(struct binder_transaction_data) <= n; i += 4) {
                uint32_t c;
                memcpy(&c, rb + i, 4);
                if (c != BR_REPLY && c != BR_TRANSACTION) continue;
                struct binder_transaction_data t2;
                memcpy(&t2, rb + i + 4, sizeof(t2));
                if (t2.data_size && t2.data.ptr.buffer) {
                    const uint8_t *pp = (const uint8_t *)(uintptr_t)t2.data.ptr.buffer;
                    char h3[400]; size_t k3 = 0;
                    size_t m3 = t2.data_size < 96 ? (size_t)t2.data_size : 96;
                    for (size_t k = 0; k < m3 && k3 < 380; k++) {
                        static const char *hx = "0123456789abcdef";
                        h3[k3++] = hx[pp[k] >> 4]; h3[k3++] = hx[pp[k] & 15]; h3[k3++] = ' ';
                    }
                    h3[k3] = 0;
                    shim_trace("PARCEL_REAL ", h3);
                    if (t2.offsets_size) {
                        const uint32_t *oo = (const uint32_t *)(uintptr_t)t2.data.ptr.offsets;
                        char h5[200]; size_t k5 = 0;
                        size_t cnt = t2.offsets_size / 4;
                        if (cnt > 8) cnt = 8;
                        for (size_t k = 0; k < cnt; k++) {
                            char tmp[16]; int t5 = 0; uint32_t v = oo[k];
                            if (!v) tmp[t5++] = '0';
                            while (v) { tmp[t5++] = (char)('0' + v % 10); v /= 10; }
                            while (t5) h5[k5++] = tmp[--t5];
                            h5[k5++] = ' ';
                        }
                        h5[k5] = 0;
                        shim_trace("OFFSETS_REAL ", h5);
                    }
                }
                break;
            }
        }
        return rc;
    }
    if (!is_binder_fd(fd)) {
        if ((unsigned)req == (unsigned)BINDER_VERSION) {
            char b[32]; int n = 0; b[n++]='v'; b[n++]='e'; b[n++]='r'; b[n++]=':';
            b[n++] = (char)('0' + (fd % 10)); b[n] = 0;
            shim_trace("ioctl-unmatched-fd ", b);
        }
        return (int)syscall(SYS_ioctl, fd, req, arg);
    }

    switch ((unsigned)req) {
    case BINDER_VERSION: {
        struct binder_version *v = (struct binder_version *)arg;
        if (v) v->protocol_version = 8;
        return 0;
    }
    case BINDER_SET_CONTEXT_MGR:
    case BINDER_SET_CONTEXT_MGR_EXT:
    case BINDER_SET_MAX_THREADS:
        return 0;
    case BINDER_WRITE_READ: {
        int rc = binder_roundtrip(fd, (struct binder_write_read *)arg);
        if (getenv("UB_TRACE")) {
            char b[40]; int n = 0;
            b[n++] = 'r'; b[n++] = 'c'; b[n++] = '=';
            if (rc < 0) b[n++] = '-';
            char tmp[12]; int t = 0; int val = rc < 0 ? -rc : rc;
            if (!val) tmp[t++] = '0';
            while (val) { tmp[t++] = (char)('0' + val % 10); val /= 10; }
            while (t) b[n++] = tmp[--t];
            b[n] = 0;
            shim_trace("", b);
        }
        return rc;
    }
    default:
        return -1;
    }
}

// 诊断用：证明 shim 真的被加载了（LD_PRELOAD 被忽略时这里是空的）。
// 只写文件、只用 syscall，避免触发任何高层 API。
__attribute__((constructor))
static void ub_shim_loaded(void) {
    const char *p = "/data/local/tmp/ubin_shim.log";
    long fd = syscall(SYS_openat, -100 /*AT_FDCWD*/, p,
                      O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        char buf[64];
        long pid = syscall(SYS_getpid);
        int n = 0;
        buf[n++] = 'p'; buf[n++] = 'i'; buf[n++] = 'd'; buf[n++] = '=';
        char tmp[16]; int t = 0;
        if (pid == 0) tmp[t++] = '0';
        while (pid > 0) { tmp[t++] = (char)('0' + pid % 10); pid /= 10; }
        while (t > 0) buf[n++] = tmp[--t];
        buf[n++] = '\n';
        syscall(SYS_write, fd, buf, n);
        syscall(SYS_close, fd);
    }
}
