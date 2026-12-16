/*
 * ldr_bench.c —— dsh_alpine loader 的工程化微基准（无 libc、裸 syscall）。
 *
 * 为什么不用 libc：
 *   - bionic 程序会被 loader 识别（PT_INTERP=linker64）交给 cleaner 按宿主路径代跑，
 *     测到的不是容器路径（pitfalls #41）；
 *   - musl 程序要在容器里装 gcc 才能编。
 *   无 PT_INTERP 的静态 ELF 会被 loader 当作 guest 直接装载，所以这里用 NDK clang
 *   `-static -nostdlib` 编一个不依赖任何 libc 的程序：**同一个二进制**既能经 loader
 *   跑（测拦截路径），也能直接在宿主跑（测原生基线），两边口径完全一致。
 *
 * 用法：
 *   ldr_bench bench <scale> <prefix> <exec目标>
 *       scale  : 迭代次数倍率（1 = 默认规模）
 *       prefix : 路径前缀。经 loader 跑时给 ""（guest 视角）；宿主原生跑时给 rootfs
 *                绝对路径，这样两边访问的是同一批文件
 *       exec目标: exec 维度要 fork+execve 的程序（loader 内用 /bin/true）
 *   ldr_bench spawn <N> <prog> [args...]
 *       在宿主侧 fork+execve 整条命令 N 次（如 loader rootfs interp /bin/true），
 *       测「进入容器跑一条命令」的端到端耗时。
 *
 * 输出 key=value，每一维带 *_fail 计数：**fail 必须为 0 才采信**（docs/benchmark.md 纪律 3）。
 *
 * 编译（x86_64；aarch64 换成 aarch64-linux-android28-clang）：
 *   clang -O2 -static -nostdlib -ffreestanding -fno-builtin -fno-stack-protector \
 *         -fno-pie -no-pie -Wl,-e,_start -o ldr_bench ldr_bench.c
 */

typedef unsigned long u64;
typedef long i64;

/* ==================== syscall 号 ==================== */
#if defined(__x86_64__)
#  define NR_read 0
#  define NR_write 1
#  define NR_close 3
#  define NR_getpid 39
#  define NR_fork 57
#  define NR_execve 59
#  define NR_exit_group 231
#  define NR_wait4 61
#  define NR_getcwd 79
#  define NR_getdents64 217
#  define NR_clock_gettime 228
#  define NR_openat 257
#  define NR_newfstatat 262
#  define NR_unlinkat 263
#  define NR_readlinkat 267
#  define NR_faccessat 269
#elif defined(__aarch64__)
#  define NR_getcwd 17
#  define NR_unlinkat 35
#  define NR_faccessat 48
#  define NR_openat 56
#  define NR_close 57
#  define NR_getdents64 61
#  define NR_read 63
#  define NR_write 64
#  define NR_readlinkat 78
#  define NR_newfstatat 79
#  define NR_exit_group 94
#  define NR_clock_gettime 113
#  define NR_getpid 172
#  define NR_clone 220
#  define NR_execve 221
#  define NR_wait4 260
#else
#  error "unsupported arch"
#endif

#define AT_FDCWD (-100)
#define O_RDONLY 0
#define O_WRONLY 1
#define O_CREAT 0100
#define O_TRUNC 01000
#define O_DIRECTORY 0200000
#define O_CLOEXEC 02000000
#define X_OK 1
#define CLOCK_MONOTONIC 1
#define SIGCHLD 17

// -DLDR_BENCH_CLOBBER_SAFE：把入参寄存器声明成「可能被改」（"+"），每次调用都重新装载。
//   默认版按 x86_64 ABI 只声明为输入 —— 编译器会跨 syscall 复用寄存器里的指针，所以
//   拦截层只要没恢复入参寄存器，循环里第 2 次起就失败（这正是它能抓到 dsh_alpine 旧版
//   RDI 被覆盖、PRoot seccomp 模式 RSI 不恢复的原因，见 regs_probe.c）。
//   和 PRoot 等「已知会改入参寄存器」的实现比**开销**时用 SAFE 版，三方都用同一份。
static inline i64 sc6(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e, i64 f) {
#if defined(__x86_64__)
    i64 ret;
    register i64 r10 __asm__("r10") = d;
    register i64 r8 __asm__("r8") = e;
    register i64 r9 __asm__("r9") = f;
#  ifdef LDR_BENCH_CLOBBER_SAFE
    ret = n;
    __asm__ volatile("syscall"
                     : "+a"(ret), "+D"(a), "+S"(b), "+d"(c), "+r"(r10), "+r"(r8), "+r"(r9)
                     : : "rcx", "r11", "memory");
#  else
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
#  endif
    return ret;
#else
    register i64 x8 __asm__("x8") = n;
    register i64 x0 __asm__("x0") = a;
    register i64 x1 __asm__("x1") = b;
    register i64 x2 __asm__("x2") = c;
    register i64 x3 __asm__("x3") = d;
    register i64 x4 __asm__("x4") = e;
    register i64 x5 __asm__("x5") = f;
    __asm__ volatile("svc 0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                     : "memory");
    return x0;
#endif
}
#define sc0(n) sc6(n, 0, 0, 0, 0, 0, 0)
#define sc1(n, a) sc6(n, (i64)(a), 0, 0, 0, 0, 0)
#define sc2(n, a, b) sc6(n, (i64)(a), (i64)(b), 0, 0, 0, 0)
#define sc3(n, a, b, c) sc6(n, (i64)(a), (i64)(b), (i64)(c), 0, 0, 0)
#define sc4(n, a, b, c, d) sc6(n, (i64)(a), (i64)(b), (i64)(c), (i64)(d), 0, 0)

/* ==================== 最小工具 ==================== */
static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static int seq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static void out(const char *s) { sc3(NR_write, 1, s, slen(s)); }
static void out_u(u64 v) {
    char b[24]; int i = 23; b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    out(b + i);
}
static void out_i(i64 v) { if (v < 0) { out("-"); out_u((u64)-v); } else out_u((u64)v); }
static u64 parse_u(const char *s) { u64 v = 0; while (*s >= '0' && *s <= '9') v = v * 10 + (u64)(*s++ - '0'); return v; }

/* 前缀拼接到静态缓冲：宿主跑时 prefix=rootfs，loader 内 prefix="" */
static char g_prefix[1024];
static char *P(char *buf, const char *path) {
    u64 i = 0, j = 0;
    while (g_prefix[i]) { buf[i] = g_prefix[i]; i++; }
    while (path[j]) buf[i++] = path[j++];
    buf[i] = 0;
    return buf;
}

struct ts { i64 sec, nsec; };
static u64 now_ns(void) {
    struct ts t;
    sc2(NR_clock_gettime, CLOCK_MONOTONIC, &t);
    return (u64)t.sec * 1000000000ull + (u64)t.nsec;
}

/** 打印一维：name_ns=每次耗时（保留 1 位小数）name_n=次数 name_fail=失败数 */
static void report(const char *name, u64 total_ns, u64 n, u64 fail) {
    u64 tenths = n ? (total_ns * 10) / n : 0;
    out(name); out("_ns="); out_u(tenths / 10); out("."); out_u(tenths % 10);
    out(" "); out(name); out("_n="); out_u(n);
    out(" "); out(name); out("_fail="); out_u(fail); out("\n");
}

static char **g_envp;

static i64 do_fork(void) {
#if defined(__x86_64__)
    return sc0(NR_fork);
#else
    return sc6(NR_clone, SIGCHLD, 0, 0, 0, 0, 0);
#endif
}

/** fork + execve(argv) + wait4；子进程退出码非 0 计为失败 */
static int run_once(char **argv) {
    i64 pid = do_fork();
    if (pid == 0) {
        sc3(NR_execve, argv[0], argv, g_envp);
        sc1(NR_exit_group, 127);
    }
    if (pid < 0) return 0;
    int st = 0;
    if (sc4(NR_wait4, pid, &st, 0, 0) != pid) return 0;
    return (st & 0x7f) == 0 && ((st >> 8) & 0xff) == 0;
}

/*
 * ★必须有一段非零初始化的 .data：否则 .text 是文件里最后一段内容，代码段末页越过
 *   EOF，触发 loader map_seg_file 的慢路径 —— 该路径（修复前）把代码 pread 进
 *   **不可执行**的匿名区，取指即 SIGSEGV。有了这段，基准在修复前后的 loader 上都能跑，
 *   A/B 才有可比性。慢路径本身由 `ldr_bench` 的无 .data 变体专门回归（见 ldr_bench.sh）。
 */
#ifndef LDR_BENCH_NO_DATA
__attribute__((used)) static volatile char g_pad[8192] = { 1 };
#endif

static char g_io[8192];
static struct { u64 w[32]; } g_st; /* struct stat 两个架构都不超过 144 字节 */

/* ==================== 各维度 ==================== */
#define BENCH(name, count, body)                                           \
    do {                                                                   \
        u64 _n = (count), _fail = 0;                                       \
        for (u64 _i = 0; _i < (_n / 20 + 1); _i++) { body; } /* 预热 */   \
        _fail = 0;                                                         \
        u64 _t0 = now_ns();                                                \
        for (u64 _i = 0; _i < _n; _i++) { body; }                          \
        report(name, now_ns() - _t0, _n, _fail);                           \
    } while (0)

static void bench(u64 scale, const char *exec_target) {
    char p1[1200], p2[1200], p3[1200], p4[1200], p5[1200], p6[1200];
    P(p1, "/etc/passwd");
    P(p2, "/usr/lib/../bin/../../etc/./passwd");
    P(p3, "/usr/local/bin/definitely-missing");
    P(p4, "/bin/sh");
    P(p5, "/etc");
    P(p6, "/tmp/.ldr_bench.tmp");

    /* 纯 syscall：不在 BPF 登记表里，应直通内核（底噪） */
    BENCH("getpid", 200000 * scale, { sc0(NR_getpid); });
    /* 未登记的 fd 类 syscall（read/write/mmap/futex 这一大类的代表） */
    i64 zfd = sc4(NR_openat, AT_FDCWD, "/dev/zero", O_RDONLY | O_CLOEXEC, 0);
    BENCH("read_zero", 200000 * scale, { if (sc3(NR_read, zfd, g_io, 64) != 64) _fail++; });
    if (zfd >= 0) sc1(NR_close, zfd);

    /* 路径类：都会被 trap → SIGSYS → 路径翻译 → 重发 */
    BENCH("stat", 20000 * scale, { if (sc4(NR_newfstatat, AT_FDCWD, p1, &g_st, 0) != 0) _fail++; });
    BENCH("stat_dotdot", 20000 * scale, { if (sc4(NR_newfstatat, AT_FDCWD, p2, &g_st, 0) != 0) _fail++; });
    /* ENOENT 是 PATH 搜索 / 动态库查找的常态，必须同样便宜；这里「失败」才是预期 */
    BENCH("stat_miss", 20000 * scale, { if (sc4(NR_newfstatat, AT_FDCWD, p3, &g_st, 0) == 0) _fail++; });
    BENCH("access", 20000 * scale, { if (sc4(NR_faccessat, AT_FDCWD, p4, X_OK, 0) != 0) _fail++; });
    BENCH("open_read", 20000 * scale, {
        i64 fd = sc4(NR_openat, AT_FDCWD, p1, O_RDONLY | O_CLOEXEC, 0);
        if (fd < 0) _fail++; else { sc3(NR_read, fd, g_io, sizeof g_io); sc1(NR_close, fd); }
    });

    /* dirfd 形态：12-15 加固后同样全量 trap（旧规则放行 fd 形态） */
    i64 dfd = sc4(NR_openat, AT_FDCWD, p5, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
    BENCH("openat_dirfd", 20000 * scale, {
        i64 fd = sc4(NR_openat, dfd, "passwd", O_RDONLY | O_CLOEXEC, 0);
        if (fd < 0) _fail++; else sc1(NR_close, fd);
    });
    BENCH("fstatat_dirfd", 20000 * scale, { if (sc4(NR_newfstatat, dfd, "passwd", &g_st, 0) != 0) _fail++; });
    if (dfd >= 0) sc1(NR_close, dfd);

    BENCH("write", 2000 * scale, {
        i64 fd = sc4(NR_openat, AT_FDCWD, p6, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd < 0) _fail++; else { if (sc3(NR_write, fd, g_io, 64) != 64) _fail++; sc1(NR_close, fd); }
    });
    sc3(NR_unlinkat, AT_FDCWD, p6, 0);

    u64 entries = 0;
    char pbin[1200];
    P(pbin, "/bin");
    BENCH("readdir", 2000 * scale, {
        i64 fd = sc4(NR_openat, AT_FDCWD, pbin, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
        if (fd < 0) _fail++;
        else {
            i64 r;
            while ((r = sc3(NR_getdents64, fd, g_io, sizeof g_io)) > 0) {
                for (i64 off = 0; off < r;) { entries++; off += *(unsigned short *)(g_io + off + 16); }
            }
            sc1(NR_close, fd);
        }
    });
    out("readdir_entries_per_op="); out_u(entries / (2000 * scale + 2000 * scale / 20 + 1)); out("\n");

    i64 cwd_last = 0;
    BENCH("getcwd", 50000 * scale, { cwd_last = sc2(NR_getcwd, g_io, sizeof g_io); if (cwd_last <= 0) _fail++; });
    out("getcwd_last_ret="); out_i(cwd_last); out("\n");
    BENCH("readlink_self", 20000 * scale, {
        if (sc4(NR_readlinkat, AT_FDCWD, "/proc/self/exe", g_io, sizeof g_io) <= 0) _fail++;
    });

    /* 零 syscall：检查 loader 对纯计算没有任何额外成本 */
    BENCH("cpu", 20 * scale, {
        volatile u64 acc = 0;
        for (u64 k = 0; k < 1000000; k++) acc += k ^ (acc >> 3);
    });

    /* exec：fork + execve + wait4（loader 内要装载 guest ELF + 解释器） */
    char *xargv[2] = { (char *)exec_target, 0 };
    BENCH("exec", 300 * scale, { if (!run_once(xargv)) _fail++; });
}

static void spawn(u64 n, char **argv) {
    BENCH("spawn", n, { if (!run_once(argv)) _fail++; });
}

/** 打印几个关键调用的原始返回值（负数即 -errno），用于核对语义而不是测速。 */
static void probe(void) {
    char p[1200];
    i64 dfd = sc4(NR_openat, AT_FDCWD, P(p, "/etc"), O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
    out("openat(AT_FDCWD,/etc,O_DIRECTORY)="); out_i(dfd); out("\n");
    i64 fd = sc4(NR_openat, dfd, "passwd", O_RDONLY | O_CLOEXEC, 0);
    out("openat(dfd,passwd)="); out_i(fd); out("\n");
    if (fd >= 0) sc1(NR_close, fd);
    out("newfstatat(dfd,passwd)="); out_i(sc4(NR_newfstatat, dfd, "passwd", &g_st, 0)); out("\n");
    out("newfstatat(dfd,../etc/passwd)="); out_i(sc4(NR_newfstatat, dfd, "../etc/passwd", &g_st, 0)); out("\n");
    out("newfstatat(dfd,/etc/passwd)="); out_i(sc4(NR_newfstatat, dfd, P(p, "/etc/passwd"), &g_st, 0)); out("\n");
    i64 r = sc2(NR_getcwd, g_io, sizeof g_io);
    out("getcwd()="); out_i(r); out(" buf="); if (r != 0 || g_io[0]) out(g_io); out("\n");
    r = sc4(NR_readlinkat, AT_FDCWD, "/proc/self/fd/0", g_io, sizeof g_io);
    out("readlink(/proc/self/fd/0)="); out_i(r); out("\n");
    if (dfd >= 0) {
        char fdp[64] = "/proc/self/fd/";
        u64 i = slen(fdp); i64 v = dfd; char t[24]; int k = 0;
        do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (k) fdp[i++] = t[--k];
        fdp[i] = 0;
        r = sc4(NR_readlinkat, AT_FDCWD, fdp, g_io, sizeof g_io - 1);
        if (r > 0) g_io[r] = 0;
        out("readlink(/proc/self/fd/<dfd>)="); out_i(r); out(" -> "); if (r > 0) out(g_io); out("\n");
    }
    /* 连续调用：语义必须稳定（曾观察到首次成功、之后全失败） */
    out("getcwd x4 =");
    for (int k = 0; k < 4; k++) { out(" "); out_i(sc2(NR_getcwd, g_io, sizeof g_io)); }
    out("\n");
}

int cmain(i64 *sp) {
    int argc = (int)sp[0];
    char **argv = (char **)(sp + 1);
    g_envp = argv + argc + 1;
    if (argc >= 5 && seq(argv[1], "bench")) {
        const char *pre = argv[3];
        u64 i = 0;
        while (pre[i] && i < sizeof g_prefix - 1) { g_prefix[i] = pre[i]; i++; }
        g_prefix[i] = 0;
        u64 scale = parse_u(argv[2]);
        bench(scale ? scale : 1, argv[4]);
        return 0;
    }
    if (argc >= 3 && seq(argv[1], "probe")) {
        const char *pre = argv[2];
        u64 i = 0;
        while (pre[i] && i < sizeof g_prefix - 1) { g_prefix[i] = pre[i]; i++; }
        g_prefix[i] = 0;
        probe();
        return 0;
    }
    if (argc >= 4 && seq(argv[1], "spawn")) {
        spawn(parse_u(argv[2]), argv + 3);
        return 0;
    }
    out("usage: ldr_bench bench <scale> <prefix> <exec_target>\n"
        "       ldr_bench spawn <N> <prog> [args...]\n");
    return 2;
}

/* 入口：把初始栈指针交给 cmain（argc/argv/envp 都在栈上） */
#if defined(__x86_64__)
__asm__(".globl _start\n_start:\n"
        "  xor %rbp, %rbp\n"
        "  mov %rsp, %rdi\n"
        "  and $-16, %rsp\n"
        "  call cmain\n"
        "  mov %eax, %edi\n"
        "  mov $231, %eax\n"
        "  syscall\n");
#else
__asm__(".globl _start\n_start:\n"
        "  mov x29, #0\n"
        "  mov x0, sp\n"
        "  bl cmain\n"
        "  mov x8, #94\n"
        "  svc 0\n");
#endif
