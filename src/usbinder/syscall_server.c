// syscall_server.c —— ptrace 版 syscall 服务器雏形（任务 D）
//
// 目标：运行**未修改**的 AOSP 二进制，不设 LD_PRELOAD。本程序以 PTRACE_TRACEME 启动它，
// 在每次 syscall 的入口/出口改写（和 shim 做的是同一套翻译，只是搬到了进程外）：
//   openat("/dev/binder")               → 路径改成 /dev/null（内核给出一个真实 fd），登记为 binder fd，并连上 broker
//   ioctl(binder fd, BINDER_VERSION)    → 直接写 8，syscall 跳过（入口把 nr 改成 -1，出口写 x0）
//   ioctl(binder fd, BINDER_WRITE_READ) → 从被跟踪进程内存读出 parcel/offsets，组帧，经 broker 往返，
//                                         把回复写回被跟踪进程的读缓冲，并更新 write/read_consumed
//   ioctl(binder fd, SET_MAX_THREADS / ENABLE_ONEWAY_SPAM_DETECTION) → 返回 0（与 shim 一致）
//   mmap(binder fd)                     → 改成匿名私有映射（fd 换成 -1）
//   close(binder fd)                    → 释放登记
//
// 翻译规则与 shim.c 一致（帧格式、BR_* 的 read_consumed 语义、fd 随帧头 SCM_RIGHTS）。
// 差别只在内存与线程：被跟踪进程的指针用 /proc/<pid>/mem 读写（先去掉 tag）；
// parcel 里的 fd 是被跟踪进程的 fd 号，用 pidfd_getfd 复制到本进程再发出去；
// 被跟踪进程的所有线程都受控（PTRACE_O_TRACECLONE），每个线程各自维护 syscall 入口/出口状态。
// 所有线程串行经过本进程处理，因此一条 broker 连接就够（每次往返都在一个 syscall 内完成）。
//
// 限制（原型阶段，诚实列出）：
//   - 空的纯读 BWR（write=0，read>0，即线程池 looper 等待工作）不阻塞：立即返回 0 并让出 1ms，
//     所以**不会收到反向回调**（cmd 的 ResultReceiver 那条路径在本原型里不通）；
//   - 回复里若带 fd 对象，无法装进被跟踪进程的 fd 表，会丢弃并计数；
//   - 只在 arm64 上编译、测试；x86_64 未测。
//
// 用法（设备上，以 uid 2000）：  syscall_server /system/bin/service list
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/ptrace.h>
#include <linux/elf.h>
#include <linux/android/binder.h>
#include <asm/ptrace.h>
#if defined(__x86_64__)
#include <sys/user.h>
#endif
#include "usbinder.h"

#if defined(__x86_64__)
// x86_64 syscall 号（与 arm64 完全不同，必须分开）
#define NR_OPENAT      257
#define NR_CLOSE       3
#define NR_IOCTL       16
#define NR_MMAP        9
#define NR_CLONE       56
#define NR_CLONE3      435
#define NR_PIDFD_OPEN  434
#define NR_PIDFD_GETFD 438

// x86_64 没有 struct user_pt_regs：用 PTRACE_GETREGS 的 user_regs_struct，
// 再映射成与 arm64 同形的数组（regs[8]=syscall 号，regs[0]=返回值，regs[1..5]=参数，sp）。
struct user_pt_regs {
    uint64_t regs[31];
    uint64_t sp;
    uint64_t pc;
};
#else
// arm64 syscall 号（generic 表）
#define NR_OPENAT      56
#define NR_CLOSE       57
#define NR_IOCTL       29
#define NR_MMAP        222
#define NR_CLONE       220
#define NR_CLONE3      435
#define NR_PIDFD_OPEN  434
#define NR_PIDFD_GETFD 438
#endif

#define TRACE_SYSCALL_STOP (SIGTRAP | 0x80)
#define RW_MAX 16384
#define MAXB 16     // 同时存在的 binder fd 数
#define MAXT 64     // 被跟踪线程数上限

static pid_t g_pid;
static int g_mem = -1;        // /proc/<pid>/mem（线程共享同一地址空间）
static int g_pidfd = -1;      // 进程的 pidfd（线程共享 fd 表，pidfd_getfd 用它）
static int g_unsupported_fd_reply;
static int g_clone_seen;

static int trace_on(void);

// 被跟踪进程的 binder fd 登记：tracee fd 号 → broker 连接
static struct { int fd; int sock; } g_b[MAXB];
static int g_bn;

static int bfd_lookup(int fd) {
    for (int i = 0; i < g_bn; i++) if (g_b[i].fd == fd) return i;
    return -1;
}
static void bfd_remove(int i) {
    close(g_b[i].sock);
    g_b[i] = g_b[--g_bn];
}

// 每个被跟踪线程的状态：syscall 入口/出口配对，以及入口挂起的返回值
struct tst {
    pid_t tid;
    int started;          // 已收到它的初始 SIGSTOP
    int in_sys;           // 当前处于 syscall 入口与出口之间
    int pend_kind;        // 入口登记、出口需要处理的事情（见 PEND_*）
    int pend_sock;
    int pend_has_ret;     // 入口已经做掉了调用，出口要把结果写进 x0
    long pend_ret;
};
enum { PEND_NONE, PEND_OPEN_BINDER };
static struct tst g_t[MAXT];
static int g_tn;

static struct tst *tslot(pid_t tid) {
    for (int i = 0; i < g_tn; i++) if (g_t[i].tid == tid) return &g_t[i];
    if (g_tn >= MAXT) return NULL;
    struct tst *t = &g_t[g_tn++];
    memset(t, 0, sizeof(*t));
    t->tid = tid;
    return t;
}
static void tdel(pid_t tid) {
    for (int i = 0; i < g_tn; i++) if (g_t[i].tid == tid) { g_t[i] = g_t[--g_tn]; return; }
}

// ---- 被跟踪进程内存 ----
// 被跟踪进程的指针带 tag（Android 把最高字节用作标记，实测 0xb4…）：/proc/pid/mem 不认，要先去掉。
#define UNTAG(a) ((a) & 0x00ffffffffffffffULL)

static int rd(uint64_t addr, void *buf, size_t n) {
    if (!n) return 1;
    addr = UNTAG(addr);
    ssize_t k = pread(g_mem, buf, n, (off_t)addr);
    if (k != (ssize_t)n && trace_on())
        fprintf(stderr, "[sysrv] rd addr=%llx n=%zu -> %zd errno=%d\n", (unsigned long long)addr, n, k, errno);
    return k == (ssize_t)n;
}
static int wr(uint64_t addr, const void *buf, size_t n) {
    if (!n) return 1;
    addr = UNTAG(addr);
    ssize_t k = pwrite(g_mem, buf, n, (off_t)addr);
    if (k != (ssize_t)n && trace_on())
        fprintf(stderr, "[sysrv] wr addr=%llx n=%zu -> %zd errno=%d\n", (unsigned long long)addr, n, k, errno);
    return k == (ssize_t)n;
}

static int read_cstr(uint64_t addr, char *out, size_t cap) {
    for (size_t i = 0; i < cap - 1; i++) {
        char c;
        if (!rd(addr + i, &c, 1)) return 0;
        out[i] = c;
        if (!c) return 1;
    }
    out[cap - 1] = 0;
    return 1;
}

// ---- broker 连接（与 shim 的 connect_broker 相同）----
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

// ---- 写方向：被跟踪进程的 BWR 写缓冲 → 帧（指针改成帧内偏移，fd 对象收集为被跟踪进程的 fd 号）----
// 布局同 shim.c 的 rewrite_write_buf，区别只在 parcel/offsets 要从远端读。
static int xlate_write(const uint8_t *in, size_t inlen, uint8_t *out, size_t outcap, size_t *outlen,
                       int *tfds, int *ntf) {
    size_t ip = 0, op = 0;
    *ntf = 0;
    while (ip + 4 <= inlen) {
        uint32_t cmd;
        memcpy(&cmd, in + ip, 4);
        if (cmd == BC_TRANSACTION || cmd == BC_REPLY) {
            if (ip + 4 + sizeof(struct binder_transaction_data) > inlen) return -1;
            struct binder_transaction_data tr;
            memcpy(&tr, in + ip + 4, sizeof(tr));
            size_t dsz = (size_t)tr.data_size, osz = (size_t)tr.offsets_size;
            size_t need = 4 + sizeof(tr) + dsz + osz;
            if (op + need > outcap) return -1;
            uint8_t *dst = out + op;
            memcpy(dst, &cmd, 4);
            uint8_t *payload = dst + 4 + sizeof(tr);
            size_t poff = op + 4 + sizeof(tr);
            struct binder_transaction_data nt = tr;
            if (!rd(tr.data.ptr.buffer, payload, dsz)) return -1;      // parcel 在被跟踪进程里
            nt.data.ptr.buffer = (binder_uintptr_t)poff;
            if (osz) {
                uint8_t *od = payload + dsz;
                if (!rd(tr.data.ptr.offsets, od, osz)) return -1;      // offsets 表同理
                nt.data.ptr.offsets = (binder_uintptr_t)(poff + dsz);
                for (size_t j = 0; j + 8 <= osz; j += 8) {
                    uint64_t o;
                    memcpy(&o, od + j, 8);
                    if (o > dsz || dsz - o < 24) continue;
                    uint32_t t;
                    memcpy(&t, payload + o, 4);
                    if (t != BINDER_TYPE_FD) continue;
                    if (*ntf >= UB_MAXFD) return -1;
                    int32_t f;
                    memcpy(&f, payload + o + 8, 4);
                    tfds[(*ntf)++] = f;
                }
            } else {
                nt.data.ptr.offsets = 0;
            }
            memcpy(dst + 4, &nt, sizeof(nt));
            op += need;
            ip += 4 + sizeof(tr);
            continue;
        }
        // 其余命令：按 shim 的长度表原样拷贝
        size_t len = 4;
        if (cmd == BC_FREE_BUFFER || cmd == BC_DEAD_BINDER_DONE) len = 12;
        else if (cmd == BC_ACQUIRE || cmd == BC_RELEASE || cmd == BC_INCREFS || cmd == BC_DECREFS ||
                 cmd == BC_ATTEMPT_ACQUIRE) len = 8;
        else if (cmd == BC_REQUEST_DEATH_NOTIFICATION || cmd == BC_CLEAR_DEATH_NOTIFICATION) len = 16;
        if (ip + len > inlen || op + len > outcap) return -1;
        memcpy(out + op, in + ip, len);
        op += len; ip += len;
    }
    *outlen = op;
    return 0;
}

// ---- 读方向：回复帧 → 被跟踪进程的读缓冲（偏移变成远端绝对地址；read_consumed 语义同 shim）----
static size_t fix_reply(uint8_t *buf, size_t len, uint64_t rbase) {
    if (len < 4 + sizeof(struct binder_transaction_data)) return len;
    uint32_t cmd;
    memcpy(&cmd, buf, 4);
    if (cmd != BR_REPLY && cmd != BR_TRANSACTION) return len;
    struct binder_transaction_data tr;
    memcpy(&tr, buf + 4, sizeof(tr));
    uintptr_t p = (uintptr_t)tr.data.ptr.buffer, q = (uintptr_t)tr.data.ptr.offsets;
    if (tr.data_size && p + tr.data_size <= len) tr.data.ptr.buffer = (binder_uintptr_t)(rbase + p);
    if (tr.offsets_size && q + tr.offsets_size <= len) tr.data.ptr.offsets = (binder_uintptr_t)(rbase + q);
    memcpy(buf + 4, &tr, sizeof(tr));
    if (tr.data_size || tr.offsets_size) return 4 + sizeof(struct binder_transaction_data);
    return len;
}

// ---- 一次 BWR：从被跟踪进程读 bwr，转发，结果写回。返回 ioctl 的返回值（0 或 -errno）----
static long do_bwr(int sock, uint64_t bwr_addr) {
    struct binder_write_read bwr;
    if (!rd(bwr_addr, &bwr, sizeof(bwr))) {
        if (trace_on()) fprintf(stderr, "[sysrv] rd(bwr) failed addr=%llx\n", (unsigned long long)bwr_addr);
        return -EFAULT;
    }

    // 纯读（线程池 looper 在等工作）：用 type=3 向 broker 要一次「非阻塞读」——
    // 有排队帧就取回来（反向回调靠这条路径才送得到），没有就立刻回空。
    // 不能像旧原型那样直接报"没数据"：那样回调永远送不到 tracee，cmd 会挂死。
    if (bwr.write_size == 0 && bwr.read_size > 0) {
        struct ub_hdr h3 = { UB_MAGIC, 3, 0, (uint32_t)bwr.read_size };
        if (ub_send_hdr(sock, &h3, NULL, 0) < 0) return -EIO;
        struct ub_hdr oh;
        int rfds[UB_MAXFD], nrf = 0;
        if (ub_recv_hdr(sock, &oh, rfds, &nrf) < 0) { ub_close_fds(rfds, nrf); return -EIO; }
        if (nrf) { g_unsupported_fd_reply++; ub_close_fds(rfds, nrf); }
        if (oh.type != 2 || oh.read_size == 0) {
            uint64_t zero = 0;
            if (!wr(bwr_addr + 8, &zero, 8) || !wr(bwr_addr + 32, &zero, 8)) return -EFAULT;
            usleep(500);
            return 0;
        }
        static uint8_t rtmp[RW_MAX];
        size_t got = oh.read_size;
        if (got > sizeof(rtmp)) return -EIO;
        if (ub_read_all(sock, rtmp, got) < 0) return -EIO;
        uint64_t rconsumed = 0;
        if (bwr.read_buffer) {
            size_t keep = got < bwr.read_size ? got : (size_t)bwr.read_size;
            rconsumed = fix_reply(rtmp, got, bwr.read_buffer);
            if (rconsumed > keep) rconsumed = keep;
            if (!wr(bwr.read_buffer, rtmp, keep)) return -EFAULT;
        }
        uint64_t zero = 0;
        if (!wr(bwr_addr + 8, &zero, 8) || !wr(bwr_addr + 32, &rconsumed, 8)) return -EFAULT;
        return 0;
    }

    static uint8_t wbuf[RW_MAX], frame[RW_MAX];
    static uint8_t tmp[RW_MAX];
    if (bwr.write_size > RW_MAX) {
        if (trace_on()) fprintf(stderr, "[sysrv] bwr too large: %llu\n", (unsigned long long)bwr.write_size);
        return -EINVAL;
    }
    if (!rd(bwr.write_buffer, wbuf, bwr.write_size)) return -EFAULT;

    size_t flen = 0;
    int tfds[UB_MAXFD], ntf = 0;
    if (bwr.write_size && xlate_write(wbuf, bwr.write_size, frame, sizeof(frame), &flen, tfds, &ntf) < 0) {
        if (trace_on()) fprintf(stderr, "[sysrv] xlate_write failed wsize=%llu first=%02x%02x\n",
                                (unsigned long long)bwr.write_size, wbuf[0], wbuf[1]);
        return -EINVAL;
    }

    // parcel 里的 fd 是被跟踪进程的 fd 号：复制到本进程再随帧头发出
    int lfds[UB_MAXFD], nl = 0;
    for (int i = 0; i < ntf; i++) {
        int lf = (int)syscall(NR_PIDFD_GETFD, g_pidfd, tfds[i], 0);
        if (lf < 0) { ub_close_fds(lfds, nl); return -EBADF; }
        lfds[nl++] = lf;
    }

    struct ub_hdr h = { UB_MAGIC, 1, (uint32_t)flen, (uint32_t)bwr.read_size };
    int rc = 0;
    if (ub_send_hdr(sock, &h, lfds, nl) < 0) rc = -EIO;
    ub_close_fds(lfds, nl);                 // 内核已把 fd 挂在帧上，本进程副本可以关
    if (!rc && flen && ub_write_all(sock, frame, flen) < 0) rc = -EIO;
    if (rc) return rc;

    struct ub_hdr oh;
    int rfds[UB_MAXFD], nrf = 0;
    if (ub_recv_hdr(sock, &oh, rfds, &nrf) < 0 || oh.magic != UB_MAGIC) { ub_close_fds(rfds, nrf); return -EIO; }
    if (nrf) { g_unsupported_fd_reply++; ub_close_fds(rfds, nrf); }   // 原型不支持回复带 fd
    if (oh.type != 2) return -EIO;

    uint64_t wconsumed = bwr.write_size;
    uint64_t rconsumed = 0;
    if (oh.read_size) {
        size_t got = oh.read_size;
        if (got > sizeof(tmp)) return -EIO;
        if (ub_read_all(sock, tmp, got) < 0) return -EIO;
        if (bwr.read_size && bwr.read_buffer) {
            size_t keep = got < bwr.read_size ? got : (size_t)bwr.read_size;
            rconsumed = fix_reply(tmp, got, bwr.read_buffer);
            if (rconsumed > keep) rconsumed = keep;
            if (!wr(bwr.read_buffer, tmp, keep)) return -EFAULT;
        }
    }
    if (trace_on())
        fprintf(stderr, "[sysrv] bwr: wsize=%llu rsize=%llu -> reply len=%u consumed=%llu\n",
                (unsigned long long)bwr.write_size, (unsigned long long)bwr.read_size,
                (unsigned)oh.read_size, (unsigned long long)rconsumed);
    if (!wr(bwr_addr + 8, &wconsumed, 8)) return -EFAULT;    // write_consumed
    if (!wr(bwr_addr + 32, &rconsumed, 8)) return -EFAULT;   // read_consumed
    return 0;
}

static int trace_on(void) { return getenv("UB_TRACE") != NULL; }

// 入口：可能改写寄存器（路径、参数），也可能直接做掉调用（把 nr 改成 -1 跳过，出口再写 x0）
static void on_entry(struct tst *t, struct user_pt_regs *r, int *modified) {
    long nr = (long)r->regs[8];
    t->pend_kind = PEND_NONE;
    t->pend_has_ret = 0;

    if (nr == NR_OPENAT) {
        char path[64];
        if (!read_cstr(r->regs[1], path, sizeof(path))) return;
        if (strcmp(path, "/dev/binder") != 0) return;
        // 把路径换成 /dev/null：内核给一个真实 fd，之后的 binder 调用由我们接管
        // 暂存区放在 sp 下方（用户栈的未用部分）
        uint64_t scratch = r->sp - 256;
        static const char nul[] = "/dev/null";
        if (!wr(scratch, nul, sizeof(nul))) return;
        r->regs[1] = scratch;
        t->pend_sock = connect_broker();
        t->pend_kind = PEND_OPEN_BINDER;
        *modified = 1;
        if (trace_on()) fprintf(stderr, "[sysrv] openat(/dev/binder) -> /dev/null, broker sock=%d\n", t->pend_sock);
        return;
    }

    if (nr == NR_IOCTL) {
        int i = bfd_lookup((int)r->regs[0]);
        if (i < 0) return;
        unsigned long cmd = (unsigned long)r->regs[1];
        uint64_t arg = r->regs[2];
        long ret = 0;
        if (cmd == BINDER_VERSION) {
            int32_t v = 8;
            ret = wr(arg, &v, 4) ? 0 : -EFAULT;
        } else if (cmd == BINDER_WRITE_READ) {
            ret = do_bwr(g_b[i].sock, arg);
        } else if (cmd == BINDER_SET_MAX_THREADS || cmd == BINDER_ENABLE_ONEWAY_SPAM_DETECTION) {
            // 与 shim 一致：接受并不生效。SET_MAX_THREADS 返回 ENOTTY 会让 libbinder 认为线程上限为 0，
            // dumpsys 随即放弃（实测 "Error with service ... -25"）。
            ret = 0;
        } else {
            ret = -ENOTTY;   // 原型未实现的 binder ioctl，与 shim 默认分支一致
        }
        if (trace_on()) fprintf(stderr, "[sysrv] tid=%d ioctl(fd=%d, cmd=0x%lx) -> %ld\n",
                                (int)t->tid, (int)r->regs[0], cmd, ret);
        r->regs[8] = (uint64_t)-1;        // 跳过真实 ioctl
        t->pend_has_ret = 1;
        t->pend_ret = ret;
        *modified = 1;
        return;
    }

    if (nr == NR_MMAP) {
        if (bfd_lookup((int)r->regs[4]) < 0) return;
        // 与 shim 的 mmap 一致：binder fd 的映射改成匿名私有映射
        r->regs[3] = MAP_PRIVATE | MAP_ANONYMOUS;
        r->regs[4] = (uint64_t)-1;
        r->regs[5] = 0;
        *modified = 1;
        return;
    }

    if (nr == NR_CLONE || nr == NR_CLONE3) {
        // 新线程由 PTRACE_O_TRACECLONE 自动纳入跟踪（PTRACE_EVENT_CLONE 处理）
        g_clone_seen++;
        if (trace_on()) fprintf(stderr, "[sysrv] tid=%d clone(nr=%ld)\n", (int)t->tid, nr);
        return;
    }

    if (nr == NR_CLOSE) {
        int i = bfd_lookup((int)r->regs[0]);
        if (i >= 0) {
            if (trace_on()) fprintf(stderr, "[sysrv] close(binder fd=%d)\n", (int)r->regs[0]);
            bfd_remove(i);
        }
        return;
    }
}

// 出口：登记 openat 的结果；把被跳过的调用的返回值写进 x0
static void on_exit(struct tst *t, struct user_pt_regs *r, int *modified) {
    if (t->pend_kind == PEND_OPEN_BINDER) {
        long fd = (long)r->regs[0];
        if (fd >= 0 && t->pend_sock >= 0 && g_bn < MAXB) {
            g_b[g_bn].fd = (int)fd;
            g_b[g_bn].sock = t->pend_sock;
            g_bn++;
            if (trace_on()) fprintf(stderr, "[sysrv] binder fd registered: tracee fd=%ld\n", fd);
        } else if (t->pend_sock >= 0) {
            // 登记表满：broker 连接关掉，并把 openat 改成失败（不能假装成功）
            close(t->pend_sock);
            if (fd >= 0) { r->regs[0] = (uint64_t)-ENOSPC; *modified = 1; }
        }
        t->pend_kind = PEND_NONE;
        t->pend_sock = -1;
    }
    if (t->pend_has_ret) {
        r->regs[0] = (uint64_t)t->pend_ret;
        *modified = 1;
        t->pend_has_ret = 0;
    }
}

#if defined(__x86_64__)
// x86_64 的寄存器语义和 arm64 不同：
//   arm64  regs[0]=x0，既是第一个参数、也是返回值；参数依次 regs[0..5]
//   x86_64 参数在 rdi,rsi,rdx,r10,r8,r9；返回值在 rax
// 所以按「入口/出口」区分 regs[0]：入口取 rdi（arg0），出口取 rax（返回值）。
static int g_phase = 0;   // 0 = 入口，1 = 出口

static int get_regs(pid_t tid, struct user_pt_regs *r) {
    struct user_regs_struct x;
    if (ptrace(PTRACE_GETREGS, tid, NULL, &x) < 0) return -1;
    memset(r, 0, sizeof(*r));
    r->regs[8] = x.orig_rax;                                   // syscall 号
    r->regs[0] = (g_phase == 0) ? x.rdi : x.rax;               // arg0 / 返回值
    r->regs[1] = x.rsi; r->regs[2] = x.rdx; r->regs[3] = x.r10;
    r->regs[4] = x.r8;  r->regs[5] = x.r9;
    r->sp = x.rsp;
    r->pc = x.rip;
    return 0;
}
static int set_regs(pid_t tid, struct user_pt_regs *r) {
    struct user_regs_struct x;
    if (ptrace(PTRACE_GETREGS, tid, NULL, &x) < 0) return -1;
    x.orig_rax = r->regs[8];
    if (g_phase == 0) x.rdi = r->regs[0];
    else x.rax = r->regs[0];
    x.rsi = r->regs[1]; x.rdx = r->regs[2]; x.r10 = r->regs[3];
    x.r8 = r->regs[4];  x.r9 = r->regs[5];
    x.rsp = r->sp;
    return ptrace(PTRACE_SETREGS, tid, NULL, &x);
}
#else
static int get_regs(pid_t tid, struct user_pt_regs *r) {
    struct iovec iov = { r, sizeof(*r) };
    return ptrace(PTRACE_GETREGSET, tid, (void *)NT_PRSTATUS, &iov);
}
static int set_regs(pid_t tid, struct user_pt_regs *r) {
    struct iovec iov = { r, sizeof(*r) };
    return ptrace(PTRACE_SETREGSET, tid, (void *)NT_PRSTATUS, &iov);
}
#endif

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s prog [args...]\n", argv[0]); return 2; }

    pid_t pid = fork();
    if (pid < 0) { perror("fork"); return 1; }
    if (pid == 0) {
        if (ptrace(PTRACE_TRACEME, 0, NULL, NULL) < 0) { perror("TRACEME"); _exit(126); }
        execv(argv[1], argv + 1);
        perror("execv");
        _exit(127);
    }
    g_pid = pid;
    int st = 0;
    if (waitpid(pid, &st, 0) < 0 || !WIFSTOPPED(st)) { fprintf(stderr, "no initial stop\n"); return 1; }
    ptrace(PTRACE_SETOPTIONS, pid, NULL,
           (void *)(PTRACE_O_TRACESYSGOOD | PTRACE_O_TRACECLONE | PTRACE_O_EXITKILL));

    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/mem", pid);
    g_mem = open(path, O_RDWR);
    if (g_mem < 0) { perror("open /proc/pid/mem"); return 1; }
    g_pidfd = (int)syscall(NR_PIDFD_OPEN, pid, 0);
    if (g_pidfd < 0) { perror("pidfd_open"); return 1; }

    struct tst *mt = tslot(pid);
    mt->started = 1;
    ptrace(PTRACE_SYSCALL, pid, NULL, NULL);     // 主线程：从 exec 停止处恢复

    int nsys = 0, nbinder = 0, status_rc = 0;
    for (;;) {
        pid_t t = waitpid(-1, &st, __WALL);
        if (t < 0) break;                       // ECHILD：所有被跟踪线程都已结束
        if (WIFEXITED(st) || WIFSIGNALED(st)) {
            if (t == pid) {
                if (WIFEXITED(st)) { status_rc = WEXITSTATUS(st); fprintf(stderr, "[sysrv] tracee exited rc=%d (syscalls=%d, threads seen=%d)\n", status_rc, nsys, g_tn); }
                else fprintf(stderr, "[sysrv] tracee killed by signal %d\n", WTERMSIG(st));
                break;
            }
            tdel(t);
            continue;
        }
        if (!WIFSTOPPED(st)) continue;

        int s = WSTOPSIG(st);
        int ev = (st >> 16) & 0xff;
        struct tst *ts = tslot(t);
        if (!ts) { fprintf(stderr, "[sysrv] too many threads\n"); break; }

        if (ev == PTRACE_EVENT_CLONE) {
            unsigned long nt = 0;
            ptrace(PTRACE_GETEVENTMSG, t, NULL, &nt);
            tslot((pid_t)nt);                    // 新线程的初始 SIGSTOP 会单独到达
            ptrace(PTRACE_SYSCALL, t, NULL, NULL);
            continue;
        }
        if (!ts->started) {                      // 新线程的初始停止
            ts->started = 1;
            ptrace(PTRACE_SYSCALL, t, NULL, NULL);
            continue;
        }
        if (s != TRACE_SYSCALL_STOP) {           // 普通信号：原样交还
            ptrace(PTRACE_SYSCALL, t, NULL, (void *)(long)s);
            continue;
        }

        struct user_pt_regs regs;
#if defined(__x86_64__)
        g_phase = ts->in_sys ? 1 : 0;   // in_sys==1 表示下一条是出口
#endif
        if (get_regs(t, &regs) < 0) { perror("GETREGSET"); break; }
        int modified = 0;
        if (!ts->in_sys) {
            ts->in_sys = 1;
            nsys++;
            on_entry(ts, &regs, &modified);
            if (ts->pend_kind == PEND_OPEN_BINDER || ts->pend_has_ret) nbinder++;
        } else {
            ts->in_sys = 0;
            on_exit(ts, &regs, &modified);
        }
        if (modified && set_regs(t, &regs) < 0) { perror("SETREGSET"); break; }
        ptrace(PTRACE_SYSCALL, t, NULL, NULL);
    }
    if (g_unsupported_fd_reply) fprintf(stderr, "[sysrv] 回复带 fd 的事务：%d 次（原型不支持）\n", g_unsupported_fd_reply);
    fprintf(stderr, "[sysrv] binder-related syscalls=%d, clone=%d\n", nbinder, g_clone_seen);
    return 0;
}
