// regs_probe.c —— 检查「被拦截的 syscall 返回后，入参寄存器是否保持原值」（x86_64）。
//
// x86_64 syscall ABI：内核只改 rax / rcx / r11，rdi/rsi/rdx/r10/r8/r9 必须原样保留。
// 编译器与 libc 的内联 syscall 都依赖这一点（asm 把它们声明成纯输入，会跨 syscall
// 复用寄存器里的指针）。拦截层（ptrace / SIGSYS handler）若把翻译后的路径指针留在
// rsi 里不恢复，循环里第 2 次起就会用到失效指针 —— dsh_alpine 2026-12-16 修过同类 bug
// （RDI 被写成返回值），这个探针把它变成一行输出的硬证据。
//
// 用法（guest 内）：/regs_probe      → 每行：调用 名称 rv 以及变化了的寄存器
// 编译：同 ldr_bench（-static -nostdlib -ffreestanding ...，见 ldr_bench_setup.sh 注释）
typedef unsigned long u64;
typedef long i64;

#define NR_write 1
#define NR_openat 257
#define NR_close 3
#define NR_newfstatat 262
#define NR_faccessat 269
#define NR_readlinkat 267
#define NR_exit_group 231
#define AT_FDCWD (-100)

struct regs { u64 rax, rdi, rsi, rdx, r10; };

// 发 syscall，并把**返回后**的 rdi/rsi/rdx/r10 原样带出来
static struct regs sc_trace(i64 nr, u64 a, u64 b, u64 c, u64 d) {
    struct regs o;
    register u64 r10 __asm__("r10") = d;
    u64 rdi = a, rsi = b, rdx = c, rax = (u64)nr;
    __asm__ volatile("syscall"
                     : "+a"(rax), "+D"(rdi), "+S"(rsi), "+d"(rdx), "+r"(r10)
                     : : "rcx", "r11", "memory");
    o.rax = rax; o.rdi = rdi; o.rsi = rsi; o.rdx = rdx; o.r10 = r10;
    return o;
}
static i64 sc(i64 nr, u64 a, u64 b, u64 c, u64 d) { return (i64)sc_trace(nr, a, b, c, d).rax; }

static void out(const char *s) { u64 n = 0; while (s[n]) n++; sc(NR_write, 1, (u64)s, n, 0); }
static void out_i(i64 v) {
    char b[24]; int i = 23; b[i] = 0; int neg = v < 0; u64 u = neg ? (u64)-v : (u64)v;
    do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) b[--i] = '-';
    out(b + i);
}
static void out_x(u64 v) {
    char b[20]; int i = 19; b[i] = 0;
    do { int d = (int)(v & 15); b[--i] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v >>= 4; } while (v);
    b[--i] = 'x'; b[--i] = '0'; out(b + i);
}

static char g_st[256];
static char g_buf[512];
static int g_bad;

static void check(const char *name, i64 nr, u64 a, u64 b, u64 c, u64 d) {
    for (int it = 1; it <= 3; it++) {
        struct regs o = sc_trace(nr, a, b, c, d);
        out(name); out(" #"); out_i(it); out(" rv="); out_i((i64)o.rax);
        int changed = 0;
        if (o.rdi != a) { out(" rdi:"); out_x(a); out("->"); out_x(o.rdi); changed = 1; }
        if (o.rsi != b) { out(" rsi:"); out_x(b); out("->"); out_x(o.rsi); changed = 1; }
        if (o.rdx != c) { out(" rdx:"); out_x(c); out("->"); out_x(o.rdx); changed = 1; }
        if (o.r10 != d) { out(" r10:"); out_x(d); out("->"); out_x(o.r10); changed = 1; }
        out(changed ? "  CLOBBERED\n" : "  ok\n");
        g_bad += changed;
    }
}

static const char p_passwd[] = "/etc/passwd";
static const char p_bin[] = "/bin/sh";

__attribute__((used)) static void probe_main(void) {
    check("newfstatat", NR_newfstatat, (u64)AT_FDCWD, (u64)p_passwd, (u64)g_st, 0);
    check("faccessat ", NR_faccessat, (u64)AT_FDCWD, (u64)p_bin, 1 /*X_OK*/, 0);
    check("readlinkat", NR_readlinkat, (u64)AT_FDCWD, (u64)p_bin, (u64)g_buf, sizeof g_buf);
    for (int it = 1; it <= 3; it++) {
        struct regs o = sc_trace(NR_openat, (u64)AT_FDCWD, (u64)p_passwd, 0x80000 /*O_CLOEXEC*/, 0);
        out("openat     #"); out_i(it); out(" rv="); out_i((i64)o.rax);
        int changed = o.rdi != (u64)AT_FDCWD || o.rsi != (u64)p_passwd || o.rdx != 0x80000 || o.r10 != 0;
        if (o.rsi != (u64)p_passwd) { out(" rsi:"); out_x((u64)p_passwd); out("->"); out_x(o.rsi); }
        out(changed ? "  CLOBBERED\n" : "  ok\n");
        g_bad += changed;
        if ((i64)o.rax >= 0) sc(NR_close, o.rax, 0, 0, 0);
    }
    out("clobbered_calls="); out_i(g_bad); out("\n");
    sc(NR_exit_group, g_bad ? 1 : 0, 0, 0, 0);
}

__asm__(".global _start\n_start:\n  and $-16, %rsp\n  call probe_main\n  hlt\n");
