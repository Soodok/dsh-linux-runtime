// dirfd_test.c —— dirfd 相对路径的语义差分测试（guest 内运行，无 libc，x86_64/aarch64）。
//
// 用法（设备上，先在 guest 里用 sh 建好 /tmp/dt 夹具，见 ldr_dirfd_test.sh）：
//   $L $T/rootfs <interp> /dirfd_test 3< /data/local/tmp     # fd 3 = 继承来的宿主目录
// 新旧 loader 各跑一遍逐行 diff：每个操作做两遍（第二遍命中 dirfd 校验缓存），
// 输出 rv / errno、stat 的类型与大小、readlink 目标、read 的前几个字节。
typedef unsigned long u64;
typedef long i64;

#if defined(__x86_64__)
#  define NR_read 0
#  define NR_write 1
#  define NR_close 3
#  define NR_exit_group 231
#  define NR_openat 257
#  define NR_mkdirat 258
#  define NR_newfstatat 262
#  define NR_unlinkat 263
#  define NR_readlinkat 267
#  define NR_faccessat 269
#  define ST_MODE_OFF 24
#  define ST_SIZE_OFF 48
#  define O_NOFOLLOW_ 0400000
#  define O_DIRECTORY_ 0200000
#elif defined(__aarch64__)
#  define NR_read 63
#  define NR_write 64
#  define NR_close 57
#  define NR_exit_group 94
#  define NR_openat 56
#  define NR_mkdirat 34
#  define NR_newfstatat 79
#  define NR_unlinkat 35
#  define NR_readlinkat 78
#  define NR_faccessat 48
#  define ST_MODE_OFF 16
#  define ST_SIZE_OFF 48
#  define O_NOFOLLOW_ 0100000
#  define O_DIRECTORY_ 040000
#endif
#define AT_FDCWD (-100)
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_REMOVEDIR 0x200

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d) {
#if defined(__x86_64__)
    i64 r;
    register i64 r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10) : "rcx", "r11", "memory");
    return r;
#else
    register i64 x8 __asm__("x8") = n;
    register i64 x0 __asm__("x0") = a;
    register i64 x1 __asm__("x1") = b;
    register i64 x2 __asm__("x2") = c;
    register i64 x3 __asm__("x3") = d;
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0;
#endif
}

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { sc(NR_write, 1, (i64)s, (i64)slen(s), 0); }
static void out_i(i64 v) {
    char b[24]; int i = 23; b[i] = 0; int neg = v < 0; u64 u = neg ? (u64)-v : (u64)v;
    do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) b[--i] = '-';
    out(b + i);
}
static void pad(const char *s, int w) { out(s); for (int n = (int)slen(s); n < w; n++) out(" "); }

static unsigned char g_st[256];
static char g_buf[256];

static const char *ftype(unsigned m) {
    switch (m & 0170000) {
    case 0040000: return "dir"; case 0100000: return "reg"; case 0120000: return "lnk";
    case 0020000: return "chr"; default: return "other";
    }
}

static void t_stat(const char *dn, i64 dfd, const char *p, int flags) {
    for (int it = 0; it < 2; it++) {
        i64 r = sc(NR_newfstatat, dfd, (i64)p, (i64)g_st, flags);
        pad(dn, 8); pad(flags ? "lstat" : "stat", 7); pad(p, 22); out("rv="); out_i(r);
        if (r == 0) {
            out(" "); out(ftype(*(unsigned *)(g_st + ST_MODE_OFF)));
            if ((*(unsigned *)(g_st + ST_MODE_OFF) & 0170000) != 0040000) { out(" size="); out_i(*(i64 *)(g_st + ST_SIZE_OFF)); }
        }
        out(it ? " (2)\n" : "\n");
    }
}
static void t_open(const char *dn, i64 dfd, const char *p, i64 fl, const char *tag) {
    for (int it = 0; it < 2; it++) {
        i64 fd = sc(NR_openat, dfd, (i64)p, fl | 02000000 /*O_CLOEXEC*/, 0644);
        pad(dn, 8); pad(tag, 7); pad(p, 22); out("rv="); out_i(fd < 0 ? fd : 0);
        if (fd >= 0) {
            i64 n = sc(NR_read, fd, (i64)g_buf, 12, 0);
            if (n > 0) { for (i64 i = 0; i < n; i++) if (g_buf[i] == '\n' || g_buf[i] < 32) g_buf[i] = '.'; g_buf[n] = 0; out(" data="); out(g_buf); }
            else { out(" read="); out_i(n); }
            sc(NR_close, fd, 0, 0, 0);
        }
        out(it ? " (2)\n" : "\n");
    }
}
static void t_access(const char *dn, i64 dfd, const char *p) {
    for (int it = 0; it < 2; it++) {
        i64 r = sc(NR_faccessat, dfd, (i64)p, 4 /*R_OK*/, 0);
        pad(dn, 8); pad("access", 7); pad(p, 22); out("rv="); out_i(r); out(it ? " (2)\n" : "\n");
    }
}
static void t_readlink(const char *dn, i64 dfd, const char *p) {
    for (int it = 0; it < 2; it++) {
        i64 r = sc(NR_readlinkat, dfd, (i64)p, (i64)g_buf, sizeof g_buf - 1);
        pad(dn, 8); pad("rdlink", 7); pad(p, 22); out("rv="); out_i(r);
        if (r > 0) { g_buf[r] = 0; out(" -> "); out(g_buf); }
        out(it ? " (2)\n" : "\n");
    }
}
static void t_rw(const char *dn, i64 dfd) {
    i64 fd = sc(NR_openat, dfd, (i64)"newfile", 01 | 0100 | 01000 /*WRONLY|CREAT|TRUNC*/, 0644);
    pad(dn, 8); out("create newfile rv="); out_i(fd < 0 ? fd : 0); out("\n");
    if (fd >= 0) { sc(NR_write, fd, (i64)"hello\n", 6, 0); sc(NR_close, fd, 0, 0, 0); }
    t_stat(dn, dfd, "newfile", 0);
    pad(dn, 8); out("unlink newfile rv="); out_i(sc(NR_unlinkat, dfd, (i64)"newfile", 0, 0)); out("\n");
    t_stat(dn, dfd, "newfile", 0);
    pad(dn, 8); out("mkdir nd rv="); out_i(sc(NR_mkdirat, dfd, (i64)"nd", 0755, 0)); out("\n");
    t_stat(dn, dfd, "nd", 0);
    pad(dn, 8); out("rmdir nd rv="); out_i(sc(NR_unlinkat, dfd, (i64)"nd", AT_REMOVEDIR, 0)); out("\n");
    // 穿过悬空链接创建：Linux 语义是创建链接目标
    fd = sc(NR_openat, dfd, (i64)"dang", 01 | 0100, 0644);
    pad(dn, 8); out("create via dang rv="); out_i(fd < 0 ? fd : 0); out("\n");
    if (fd >= 0) sc(NR_close, fd, 0, 0, 0);
    t_stat(dn, dfd, "missing", 0);
    sc(NR_unlinkat, dfd, (i64)"missing", 0, 0);
}

static const char *const names[] = {
    "f", "rel", "abs", "dl", "dl/sub/g", "d/sub/g", "dang", "missing", "esc", "hostesc",
    "d/../f", "./f", "d/sub", "dl/", "f/", "loop1", "d/subl/g",
};

static void suite(const char *dn, i64 dfd) {
    pad(dn, 8); out("dfd="); out_i(dfd < 0 ? dfd : 0); out("\n");
    if (dfd < 0) return;
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
        t_stat(dn, dfd, names[i], 0);
        t_stat(dn, dfd, names[i], AT_SYMLINK_NOFOLLOW);
        t_open(dn, dfd, names[i], 0, "open");
        t_access(dn, dfd, names[i]);
        t_readlink(dn, dfd, names[i]);
    }
    t_open(dn, dfd, "dl", O_DIRECTORY_, "opendir");
    t_open(dn, dfd, "rel", O_NOFOLLOW_, "nofoll");
    t_rw(dn, dfd);
}

__attribute__((used)) static void test_main(void) {
    // 1) rootfs 内的普通目录（快速路径的主场景）
    suite("dt", sc(NR_openat, AT_FDCWD, (i64)"/tmp/dt", O_DIRECTORY_, 0));
    // 2) 子目录
    i64 sub = sc(NR_openat, AT_FDCWD, (i64)"/tmp/dt/d", O_DIRECTORY_, 0);
    t_stat("dt/d", sub, "sub/g", 0); t_stat("dt/d", sub, "../f", 0); t_stat("dt/d", sub, "../../../../etc/os-release", 0);
    // 3) 根目录：其下有 /proc /dev 等挂载点，必须走慢路径
    i64 root = sc(NR_openat, AT_FDCWD, (i64)"/", O_DIRECTORY_, 0);
    t_stat("root", root, "etc/passwd", 0); t_stat("root", root, "proc/self/status", 0);
    t_stat("root", root, "dev/null", 0); t_open("root", root, "etc/alpine-release", 0, "open");
    // 4) 透传目录
    i64 dev = sc(NR_openat, AT_FDCWD, (i64)"/dev", O_DIRECTORY_, 0);
    pad("dev", 8); out("dfd="); out_i(dev < 0 ? dev : 0); out("\n");
    if (dev >= 0) t_stat("dev", dev, "null", 0);
    i64 proc = sc(NR_openat, AT_FDCWD, (i64)"/proc/self", O_DIRECTORY_, 0);
    pad("proc", 8); out("dfd="); out_i(proc < 0 ? proc : 0); out("\n");
    if (proc >= 0) t_stat("proc", proc, "status", 0);
    // 4b) AT_FDCWD / 老式 open 的 O_NOFOLLOW：链接必须 -ELOOP
    t_open("cwd", AT_FDCWD, "/tmp/dt/rel", O_NOFOLLOW_, "nofoll");
    t_open("cwd", AT_FDCWD, "/tmp/dt/f", O_NOFOLLOW_, "nofoll");
#if defined(__x86_64__)
    for (int it = 0; it < 2; it++) {
        i64 fd = sc(2 /*SYS_open*/, (i64)"/tmp/dt/rel", O_NOFOLLOW_ | 02000000, 0, 0);
        pad("legacy", 8); out("open   /tmp/dt/rel (NOFOLLOW) rv="); out_i(fd < 0 ? fd : 0); out("\n");
        if (fd >= 0) sc(NR_close, fd, 0, 0, 0);
    }
#endif
    // 5) 继承来的宿主目录 fd 3：必须拒绝（不在 guest 视图内）
    t_stat("hostfd", 3, "ldrb", 0);
    t_open("hostfd", 3, "ldrb/alpine.tar", 0, "open");
    sc(NR_exit_group, 0, 0, 0, 0);
}

#if defined(__x86_64__)
__asm__(".global _start\n_start:\n  and $-16, %rsp\n  call test_main\n  hlt\n");
#else
__asm__(".global _start\n_start:\n  mov x29, #0\n  bl test_main\n  brk #0\n");
#endif
