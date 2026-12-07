// shim.c —— 把 /dev/binder 的 open/ioctl/mmap 接到 user-space broker
//
// 用法：LD_PRELOAD=libbinder_shim.so <guest program>
// 要点：真实现一律走 syscall()，不用 dlsym(RTLD_NEXT)。
//       dlsym 本身可能触发 ioctl/mmap，在 preload 里递归会死锁（实测卡死无输出）。
#include "usbinder.h"
#include "pathmap.h"
#include <linux/android/binder.h>
#include <stdarg.h>
#include <sys/syscall.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <pthread.h>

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

// 每个线程一条 broker 连接。
// 真实 binder 的 fd 是进程级的，但每个线程的读写语义是独立的：libbinder 的线程池线程会阻塞在 read 上
// 等事务。如果所有线程共用一条 socket，阻塞读会占住流，主线程的 BC_TRANSACTION 收不到回复（cmd 实测卡死）。
// 所以按 (binder fd, 线程 tid) 惰性地为每个线程建立连接；开 fd 的线程直接复用那条连接。
#define MAXTH 64
static int connect_broker(void);
struct thc { int bfd; long tid; int sock; };
static struct thc g_thc[MAXTH];
static int g_thc_n;
static pthread_mutex_t g_thc_mu = PTHREAD_MUTEX_INITIALIZER;

static long my_tid(void) { return (long)syscall(SYS_gettid); }

static void thc_add(int bfd, int sock) {
    pthread_mutex_lock(&g_thc_mu);
    if (g_thc_n < MAXTH) {
        g_thc[g_thc_n].bfd = bfd;
        g_thc[g_thc_n].tid = my_tid();
        g_thc[g_thc_n].sock = sock;
        g_thc_n++;
    }
    pthread_mutex_unlock(&g_thc_mu);
}

static int conn_for_thread(int bfd) {
    long tid = my_tid();
    pthread_mutex_lock(&g_thc_mu);
    for (int i = 0; i < g_thc_n; i++) {
        if (g_thc[i].bfd == bfd && g_thc[i].tid == tid) {
            int s = g_thc[i].sock;
            pthread_mutex_unlock(&g_thc_mu);
            return s;
        }
    }
    pthread_mutex_unlock(&g_thc_mu);
    int s = connect_broker();
    if (s >= 0) thc_add(bfd, s);
    return s;
}

static int connect_broker(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, ub_sock_path(), sizeof(sa.sun_path) - 1);
    // connect 重试：init 按顺序拉起服务时，被拉起的服务可能比 broker 先跑起来
    // （实测：miniinit 里 broker 与 drmserver 几乎同时 start，drmserver 连不上就直接失败）。
    int rc = -1;
    for (int i = 0; i < 40; i++) {          // 最多约 2s
        rc = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
        if (rc == 0) break;
        usleep(50 * 1000);
    }
    if (rc < 0) { close(fd); return -1; }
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

// M2 文件视图：把 guest 路径重写成我们的树；表里标只读的拒绝写（EROFS）
static const char *pm_maybe_rewrite(const char *path, int flags, int *reject) {
    // guest 视图是**显式开关**：ART/zygote 这类需要真实系统库的进程不能被重写，
    // 否则 /apex/com.android.art/... 会被指到 guest 树里不存在的路径（实测直接 abort）。
    if (!getenv("UB_PATHMAP")) return path;
    static __thread char buf[512];
    *reject = 0;
    if (!path || path[0] != '/') return path;
    int ro = 0;
    if (pm_resolve(path, buf, sizeof(buf), &ro) != PM_REWRITE) return path;
    if (ro && (flags & (O_WRONLY | O_RDWR | O_CREAT | O_TRUNC | O_APPEND))) { *reject = 1; return path; }
    return buf;
}

static int ub_attr_fd(const char *path);      // 定义在后部
static int ub_status_fd(const char *path);    // 定义在后部
static int ub_mounts_fd(const char *path);    // 定义在后部

static int hook_open(const char *path, int flags, mode_t mode) {
    int afd = ub_attr_fd(path);
    if (afd >= 0) return afd;
    int sfd = ub_status_fd(path);
    if (sfd >= 0) return sfd;
    int mfd = ub_mounts_fd(path);
    if (mfd >= 0) return mfd;
    int reject = 0;
    const char *rp = pm_maybe_rewrite(path, flags, &reject);
    if (reject) { errno = EROFS; return -1; }
    path = rp;
    if (path && strstr(path, "binder")) shim_trace("open:", path);
    // UB_PASS=1：透传给**真实** binder，只记录写缓冲，用来取得"工作状态下"的真实事务样本
    if (is_binder_path(path) && getenv("UB_PASS"))
        return (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode);
    if (is_binder_path(path)) {
        int fd = connect_broker();
        if (fd >= 0 && g_binder_n < MAXBFD) g_binder_fds[g_binder_n++] = fd;
        if (fd >= 0) thc_add(fd, fd);   // 开 fd 的线程复用这条连接
        return fd;
    }
    return (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode);
}

int open(const char *path, int flags, ...) {
    va_list ap; va_start(ap, flags); mode_t mode = (mode_t)va_arg(ap, int); va_end(ap);
    return hook_open(path, flags, mode);
}

// ---- M2 合成层：SELinux 标签与 uid/gid 伪装（R42/R43）----
// 只在显式设置环境变量时生效，避免默认改变真实二进制看到的值。
static int ub_env_uid(void) {
    const char *v = getenv("UB_FAKE_UID");
    return (v && v[0]) ? atoi(v) : -1;
}
uid_t getuid(void)  { int u = ub_env_uid(); return u >= 0 ? (uid_t)u : (uid_t)syscall(SYS_getuid); }
uid_t geteuid(void) { int u = ub_env_uid(); return u >= 0 ? (uid_t)u : (uid_t)syscall(SYS_geteuid); }
gid_t getgid(void)  { int u = ub_env_uid(); return u >= 0 ? (gid_t)u : (gid_t)syscall(SYS_getgid); }
gid_t getegid(void) { int u = ub_env_uid(); return u >= 0 ? (gid_t)u : (gid_t)syscall(SYS_getegid); }

// /proc/self/attr/current：用 memfd 提供可配置标签（真实文件在 enforcing 下不可写）
static int ub_attr_fd(const char *path) {
    const char *lab = getenv("UB_FAKE_LABEL");
    if (!lab || !lab[0]) return -1;
    if (strcmp(path, "/proc/self/attr/current") != 0 && strcmp(path, "/proc/thread-self/attr/current") != 0)
        return -1;
    int fd = (int)syscall(SYS_memfd_create, "attr_current", 0);
    if (fd < 0) return -1;
    size_t n = strlen(lab);
    if (syscall(SYS_write, fd, lab, n) != (long)n) { syscall(SYS_close, fd); return -1; }
    syscall(SYS_lseek, fd, 0, SEEK_SET);
    return fd;
}

// /proc/self/status 合成：以真实内容为底，仅改写 Uid:/Gid: 行（其余字段保持真实，
// 避免凭空造 Cap/Seccomp 之类字段把真实二进制搞坏）。
static int ub_status_fd(const char *path) {
    const char *v = getenv("UB_FAKE_UID");
    if (!v || !v[0]) return -1;
    if (strcmp(path, "/proc/self/status") != 0 && strcmp(path, "/proc/thread-self/status") != 0)
        return -1;
    int real = (int)syscall(SYS_openat, AT_FDCWD, path, O_RDONLY, 0);
    if (real < 0) return -1;
    static __thread char buf[8192];
    long n = syscall(SYS_read, real, buf, sizeof(buf) - 1);
    syscall(SYS_close, real);
    if (n <= 0) return -1;
    buf[n] = 0;
    int fake = atoi(v);
    // 重写 Uid/Gid 四列
    char *lines[] = { "Uid:", "Gid:" };
    for (int li = 0; li < 2; li++) {
        char *q = strstr(buf, lines[li]);
        if (!q) continue;
        char *eol = strchr(q, '\n');
        if (!eol) continue;
        char tmp[128];
        int m = snprintf(tmp, sizeof(tmp), "%s\t%d\t%d\t%d\t%d\n", lines[li], fake, fake, fake, fake);
        memmove(q + m, eol + 1, strlen(eol + 1) + 1);
        memcpy(q, tmp, (size_t)m);
    }
    int fd = (int)syscall(SYS_memfd_create, "status", 0);
    if (fd < 0) return -1;
    size_t len = strlen(buf);
    if (syscall(SYS_write, fd, buf, len) != (long)len) { syscall(SYS_close, fd); return -1; }
    syscall(SYS_lseek, fd, 0, SEEK_SET);
    return fd;
}

// /proc/mounts 合成：UB_FAKE_MOUNTS=1 时给一个最小挂载表，避免暴露宿主真实挂载。
// 默认透传（真实二进制可能按挂载表判断文件系统类型）。
static int ub_mounts_fd(const char *path) {
    if (!getenv("UB_FAKE_MOUNTS")) return -1;
    if (strcmp(path, "/proc/mounts") != 0 && strcmp(path, "/proc/self/mounts") != 0)
        return -1;
    static const char table[] =
        "rootfs / rootfs ro 0 0\n"
        "tmpfs /dev tmpfs rw,nosuid 0 0\n"
        "proc /proc proc ro,relatime 0 0\n"
        "sysfs /sys sysfs ro,relatime 0 0\n"
        "tmpfs /data tmpfs rw,nosuid 0 0\n";
    int fd = (int)syscall(SYS_memfd_create, "mounts", 0);
    if (fd < 0) return -1;
    size_t len = sizeof(table) - 1;
    if (syscall(SYS_write, fd, table, len) != (long)len) { syscall(SYS_close, fd); return -1; }
    syscall(SYS_lseek, fd, 0, SEEK_SET);
    return fd;
}

// ---- M2：文件元数据族（toybox 的 UND 符号实测：stat/lstat/fstatat/access/faccessat/readlink/readlinkat）----
// 只做路径重写，语义交给内核；这样 ls -l /system/bin、stat、readlink 都能正常工作。
#include <sys/stat.h>

static const char *pm_ro_check(const char *path, int flags, int *reject) {
    int r = 0;
    const char *p = pm_maybe_rewrite(path, flags, &r);
    if (r) { errno = EROFS; }
    *reject = r;
    return p;
}

int stat(const char *path, struct stat *st) {
    int rej = 0;
    const char *p = pm_ro_check(path, O_RDONLY, &rej);
    if (rej) return -1;
    return (int)syscall(SYS_newfstatat, AT_FDCWD, p, st, 0);
}

int lstat(const char *path, struct stat *st) {
    int rej = 0;
    const char *p = pm_ro_check(path, O_RDONLY, &rej);
    if (rej) return -1;
    return (int)syscall(SYS_newfstatat, AT_FDCWD, p, st, AT_SYMLINK_NOFOLLOW);
}

int fstatat(int dirfd, const char *path, struct stat *st, int flags) {
    int rej = 0;
    const char *p = pm_ro_check(path, O_RDONLY, &rej);
    if (rej) return -1;
    return (int)syscall(SYS_newfstatat, dirfd, p, st, flags);
}

int access(const char *path, int mode) {
    int rej = 0;
    const char *p = pm_ro_check(path, O_RDONLY, &rej);
    if (rej) return -1;
    return (int)syscall(SYS_faccessat, AT_FDCWD, p, mode, 0);
}

int faccessat(int dirfd, const char *path, int mode, int flags) {
    int rej = 0;
    const char *p = pm_ro_check(path, O_RDONLY, &rej);
    if (rej) return -1;
    return (int)syscall(SYS_faccessat, dirfd, p, mode, flags);
}

ssize_t readlink(const char *path, char *buf, size_t len) {
    int rej = 0;
    const char *p = pm_ro_check(path, O_RDONLY, &rej);
    if (rej) return -1;
    return (ssize_t)syscall(SYS_readlinkat, AT_FDCWD, p, buf, len);
}

ssize_t readlinkat(int dirfd, const char *path, char *buf, size_t len) {
    int rej = 0;
    const char *p = pm_ro_check(path, O_RDONLY, &rej);
    if (rej) return -1;
    return (ssize_t)syscall(SYS_readlinkat, dirfd, p, buf, len);
}

// fortify 形态：libbinder 的未定义符号里就是 __open_2（不是 open），
// 只拦 open/open64/openat 会全部漏掉 —— 这是实测 558 个真服务的原因。
int __open_2(const char *path, int flags) {
    return hook_open(path, flags, 0);
}

int __openat_2(int dirfd, const char *path, int flags) {
    if (is_binder_path(path)) return hook_open(path, flags, 0);
    int reject = 0;
    const char *rp = pm_maybe_rewrite(path, flags, &reject);
    if (reject) { errno = EROFS; return -1; }
    return (int)syscall(SYS_openat, dirfd, rp, flags, 0);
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
// 每线程一份：cmd 这类客户端有主线程 + looper 线程，两个线程会同时走 binder 往返。
// 共享静态缓冲会让两个线程互相踩帧（实测表现：ping 的帧被写成空帧 → broker 回 0 字节 → 客户端永久等回复）。
static __thread uint8_t g_rw_buf[RW_MAX];

// 写方向：parcel 与 offsets 表都拷进本帧（指针改成帧内偏移），并收集 BINDER_TYPE_FD 对象的 fd。
// 收集到的 fd 不在这里 dup —— 它们是客户端自己的 fd，由 binder_roundtrip 随帧头 SCM_RIGHTS 发出。
// 帧内布局（每条 BC_TRANSACTION/BC_REPLY）：[cmd][tr][parcel][offsets(u64 x N)]，命令流紧随其后。
static int rewrite_write_buf(const void *in, size_t inlen, uint8_t *out, size_t outcap, size_t *outlen,
                             int *fds, int *nfd) {
    const uint8_t *p = (const uint8_t *)in;
    size_t ip = 0, op = 0;
    *nfd = 0;
    while (ip + 4 <= inlen) {
        uint32_t cmd;
        memcpy(&cmd, p + ip, 4);

        if (cmd == BC_TRANSACTION || cmd == BC_REPLY) {
            if (ip + 4 + sizeof(struct binder_transaction_data) > inlen) return -1;
            struct binder_transaction_data tr;
            memcpy(&tr, p + ip + 4, sizeof(tr));
            size_t dsz = (size_t)tr.data_size;
            size_t osz = (size_t)tr.offsets_size;
            size_t need = 4 + sizeof(tr) + dsz + osz;
            if (op + need > outcap) return -1;

            uint8_t *dst = out + op;
            memcpy(dst, &cmd, 4);
            uint8_t *payload = dst + 4 + sizeof(tr);
            size_t poff = op + 4 + sizeof(tr);          // 帧内偏移（相对 out 起点）

            struct binder_transaction_data nt = tr;
            if (dsz) {
                if (tr.data.ptr.buffer + dsz <= inlen) memcpy(payload, p + tr.data.ptr.buffer, dsz);
                else memcpy(payload, (const void *)(uintptr_t)tr.data.ptr.buffer, dsz);
            }
            nt.data.ptr.buffer = (binder_uintptr_t)poff;

            if (osz) {
                uint8_t *od = payload + dsz;
                if (tr.data.ptr.offsets + osz <= inlen) memcpy(od, p + tr.data.ptr.offsets, osz);
                else memcpy(od, (const void *)(uintptr_t)tr.data.ptr.offsets, osz);
                nt.data.ptr.offsets = (binder_uintptr_t)(poff + dsz);
                for (size_t j = 0; j + 8 <= osz; j += 8) {
                    uint64_t o;
                    memcpy(&o, od + j, 8);
                    if (o > dsz || dsz - o < 24) continue;      // flat_binder_object 是 24 字节
                    uint32_t t;
                    memcpy(&t, payload + o, 4);
                    if (t != BINDER_TYPE_FD) continue;
                    if (*nfd >= UB_MAXFD) return -1;
                    int32_t f;
                    memcpy(&f, payload + o + 8, 4);             // flat_binder_object.handle = 客户端 fd
                    fds[(*nfd)++] = f;
                }
            } else {
                nt.data.ptr.offsets = 0;
            }
            memcpy(dst + 4, &nt, sizeof(nt));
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
// 随当前帧头到达的 fd（recvmsg 收到）。fixup 会把它们按顺序填进 BINDER_TYPE_FD 对象，
// 用完（或不匹配）的全部 close，保证不泄漏。
static int g_in_fds[UB_MAXFD];
static int g_in_nfd;

static void drop_in_fds(void) {
    ub_close_fds(g_in_fds, g_in_nfd);
    g_in_nfd = 0;
}

// 返回 read_consumed 应报告的长度。
// 真实内核里 parcel 与 offsets 不在命令流里（在 mmap 区），libbinder 只解析 read_consumed 之内的命令。
// 所以带数据的 BR_REPLY/BR_TRANSACTION 只能报告 [cmd][tr] 这一段；否则 libbinder 会把 parcel 字节
// 当成下一条命令读，实测读到 0 → "BAD COMMAND 0" → getAndExecuteCommand 中止（ndk_server 的 SIGABRT）。
// 透传模式下把真实内核给的 parcel 落盘：用来照抄 servicemanager 的真实回复布局
static void dump_pass_parcel(const uint8_t *buf, size_t len) {
    if (!getenv("UB_DUMP_PASS")) return;
    if (len < 4 + sizeof(struct binder_transaction_data)) return;
    uint32_t cmd;
    memcpy(&cmd, buf, 4);
    if (cmd != BR_REPLY && cmd != BR_TRANSACTION) return;
    struct binder_transaction_data tr;
    memcpy(&tr, buf + 4, sizeof(tr));
    if (!tr.data_size || !tr.data.ptr.buffer) return;
    // 透传模式是真实内核：ptr.buffer 是 mmap 区里的真实指针
    long fd = syscall(SYS_openat, -100, "/data/local/tmp/ubin_pass_parcel.log",
                      O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    char hdr[96];
    int n = 0;
    const char *pre = "PARCEL size=";
    while (*pre) hdr[n++] = *pre++;
    unsigned long sz = (unsigned long)tr.data_size;
    char t[24]; int k = 0;
    if (!sz) t[k++] = '0';
    while (sz) { t[k++] = (char)('0' + sz % 10); sz /= 10; }
    while (k) hdr[n++] = t[--k];
    hdr[n++] = '\n';
    syscall(SYS_write, fd, hdr, n);
    const uint8_t *p = (const uint8_t *)(uintptr_t)tr.data.ptr.buffer;
    char line[160];
    for (size_t i = 0; i < tr.data_size; i += 16) {
        int m = 0;
        for (size_t j = i; j < i + 16 && j < tr.data_size; j++) {
            const char *hx = "0123456789abcdef";
            line[m++] = hx[p[j] >> 4];
            line[m++] = hx[p[j] & 15];
            line[m++] = ' ';
        }
        line[m++] = '\n';
        syscall(SYS_write, fd, line, m);
    }
    syscall(SYS_close, fd);
}

static size_t fixup_read_buf(uint8_t *buf, size_t len) {
    if (len < 4 + sizeof(struct binder_transaction_data)) return len;
    uint32_t cmd;
    memcpy(&cmd, buf, 4);
    if (cmd != BR_REPLY && cmd != BR_TRANSACTION) return len;
    struct binder_transaction_data tr;
    memcpy(&tr, buf + 4, sizeof(tr));
    uintptr_t p = (uintptr_t)tr.data.ptr.buffer;
    uintptr_t q = (uintptr_t)tr.data.ptr.offsets;
    int data_ok = tr.data_size && p + tr.data_size <= len;
    int off_ok = tr.offsets_size && q + tr.offsets_size <= len;
    int changed = 0;
    if (data_ok) { tr.data.ptr.buffer = (binder_uintptr_t)(buf + p); changed = 1; }
    // 对象偏移表（offsets）同理：AIDL 返回 IBinder 时必须有它
    if (off_ok) { tr.data.ptr.offsets = (binder_uintptr_t)(buf + q); changed = 1; }
    if (changed) memcpy(buf + 4, &tr, sizeof(tr));

    {
        char tb[128];
        int tn = snprintf(tb, sizeof(tb), "code=%u flags=0x%x pid=%d euid=%u dsize=%llu osize=%llu",
                          tr.code, tr.flags, tr.sender_pid, tr.sender_euid,
                          (unsigned long long)tr.data_size, (unsigned long long)tr.offsets_size);
        if (tn > 0) shim_trace("TR_OURS ", tb);
    }
    if (data_ok) {
        char hb[400]; size_t hn = 0;
        size_t m = tr.data_size < 96 ? (size_t)tr.data_size : 96;
        for (size_t k = 0; k < m && hn < 380; k++) {
            static const char *hx = "0123456789abcdef";
            const uint8_t *pp = buf + p;
            hb[hn++] = hx[pp[k] >> 4]; hb[hn++] = hx[pp[k] & 15]; hb[hn++] = ' ';
        }
        hb[hn] = 0;
        shim_trace("PARCEL_OURS ", hb);
    }
    // fd 对象：handle 字段换成本进程收到的真实 fd 号（内核等价于 binder 驱动的 fd 翻译）
    int next = 0;
    if (data_ok && off_ok) {
        for (size_t j = 0; j + 8 <= tr.offsets_size; j += 8) {
            uint64_t o;
            memcpy(&o, buf + q + j, 8);
            if (o > tr.data_size || tr.data_size - o < 24) continue;
            uint8_t *obj = buf + p + o;
            uint32_t t;
            memcpy(&t, obj, 4);
            if (t != BINDER_TYPE_FD) continue;
            int32_t nfd = next < g_in_nfd ? g_in_fds[next++] : -1;
            memcpy(obj + 8, &nfd, 4);
        }
    }
    for (int k = next; k < g_in_nfd; k++) close(g_in_fds[k]);
    g_in_nfd = 0;
    if (tr.data_size || tr.offsets_size) return 4 + sizeof(struct binder_transaction_data);
    return len;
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
    int sfds[UB_MAXFD];
    int snfd = 0;
    if (wlen && rewrite_write_buf(wb, wlen, g_rw_buf, sizeof(g_rw_buf), &wlen, sfds, &snfd) == 0) wb = g_rw_buf;
    else snfd = 0;

    // fd 随帧头 SCM_RIGHTS 发出（内核会在 broker 侧复制出新 fd）
    struct ub_hdr h = { UB_MAGIC, 1, (uint32_t)wlen, (uint32_t)bwr->read_size };
    if (ub_send_hdr(fd, &h, sfds, snfd) < 0) {
        if (getenv("UB_TRACE")) { char b[64]; snprintf(b, sizeof(b), "SEND_FAIL errno=%d", errno); shim_trace("", b); }
        return -1;
    }
    if (wlen && ub_write_all(fd, wb, wlen) < 0) return -1;
    struct ub_hdr oh;
    int rrc = ub_recv_hdr(fd, &oh, g_in_fds, &g_in_nfd);
    if (rrc < 0 || oh.magic != UB_MAGIC) {
        if (getenv("UB_TRACE")) {
            char b[80];
            snprintf(b, sizeof(b), "RECV_FAIL rc=%d errno=%d magic=%x", rrc, errno, oh.magic);
            shim_trace("", b);
        }
        drop_in_fds(); return -1;
    }
    if (oh.type != 2) { drop_in_fds(); return -1; }
    bwr->write_consumed = wlen_orig;
    if (oh.read_size) {
        // 单程（read_size=0）请求根本没有读缓冲区；多出来的回复必须丢弃，
        // 否则会写穿客户端的 NULL/短缓冲（实测把 AIBinder 打崩成 -129）。
        if (bwr->read_size >= oh.read_size && bwr->read_buffer) {
            if (ub_read_all(fd, (void *)bwr->read_buffer, oh.read_size) < 0) { drop_in_fds(); return -1; }
            dump_pass_parcel((uint8_t *)bwr->read_buffer, oh.read_size);
            bwr->read_consumed = fixup_read_buf((uint8_t *)bwr->read_buffer, oh.read_size);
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
                if (ub_read_all(fd, discard, chunk) < 0) { drop_in_fds(); return -1; }
                left -= chunk;
            }
            bwr->read_consumed = 0;
        }
    } else {
        bwr->read_consumed = 0;
    }
    drop_in_fds();   // 读缓冲没有用掉的 fd（不是 BR_REPLY/BR_TRANSACTION 等）一律关掉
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
                    {
                        char tb[128];
                        int tn = snprintf(tb, sizeof(tb), "code=%u flags=0x%x pid=%d euid=%u dsize=%llu osize=%llu",
                                          t2.code, t2.flags, t2.sender_pid, t2.sender_euid,
                                          (unsigned long long)t2.data_size, (unsigned long long)t2.offsets_size);
                        if (tn > 0) shim_trace("TR_REAL ", tb);
                    }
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
        int sock = conn_for_thread(fd);
        if (sock < 0) return -1;
        int rc = binder_roundtrip(sock, (struct binder_write_read *)arg);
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
