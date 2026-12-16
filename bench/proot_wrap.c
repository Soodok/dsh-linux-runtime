// proot_wrap.c —— 让 PRoot 以和 dsh_alpine 完全相同的参数约定进入 ldr_bench.sh 的对比。
//
//   loader 的约定：  <loader> <rootfs> <interp> <prog> [args...]
//   本包装器执行：   proot -r <rootfs> -w / -b /dev -b /proc -b /sys <prog> [args...]   （interp 由 PRoot 自己按 PT_INTERP 处理）
//
// 无 libc、静态、裸 syscall（x86_64），自身只多一次极轻的 execve，避免用 shell 脚本
// 包装把 /system/bin/sh 的启动成本（毫秒级）算进 spawn / wl。
//
// 编译期参数（-D）：
//   PROOT_PREFIX   Termux 包解出来的 usr 目录（设备上的绝对路径）
//   NO_SECCOMP     定义则设 PROOT_NO_SECCOMP=1（关掉 PRoot 的 seccomp 加速，纯 ptrace）
//
// 编译（Git Bash 下要 MSYS_NO_PATHCONV=1，否则 -D 里的 /data/... 会被改写成 C:/Program Files/Git/data/...）：
//   x86_64-linux-android28-clang -O2 -static -nostdlib -ffreestanding -fno-builtin \
//     -fno-stack-protector -fno-pie -Wl,-e,_start \
//     -DPROOT_PREFIX='"/data/local/tmp/ldrb/proot/usr"' -o proot_sc proot_wrap.c
#ifndef PROOT_PREFIX
#error "need -DPROOT_PREFIX"
#endif
#if !defined(__x86_64__)
#error "x86_64 only (aarch64: swap the syscall stub)"
#endif

typedef unsigned long u64;

static long sc3(long n, long a, long b, long c) {
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return r;
}
#define NR_write 1
#define NR_execve 59
#define NR_exit_group 231

static const char k_proot[]  = PROOT_PREFIX "/bin/proot";
static const char k_ldpath[] = "LD_LIBRARY_PATH=" PROOT_PREFIX "/lib";
static const char k_loader[] = "PROOT_LOADER=" PROOT_PREFIX "/libexec/proot/loader";
static const char k_tmp[]    = "PROOT_TMP_DIR=" PROOT_PREFIX "/../tmp";
// 与 dsh_alpine 的 DSH_DEFAULT_PATH 对齐：宿主（Android）的 PATH 换成 Linux 标准 PATH，
// 否则 guest 里的 sh 找不到 cat/find（loader 会做同样的替换，对比才公平）。
static const char k_path[]   = "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
#ifdef NO_SECCOMP
static const char k_nosc[]   = "PROOT_NO_SECCOMP=1";
#endif

static char *g_argv[256];
static char *g_envp[256];

__attribute__((used)) static void wrap_main(u64 *sp) {
    long argc = (long)sp[0];
    char **argv = (char **)(sp + 1);
    char **envp = argv + argc + 1;
    if (argc < 4) {
        static const char m[] = "usage: proot_wrap <rootfs> <interp> <prog> [args...]\n";
        sc3(NR_write, 2, (long)m, sizeof m - 1);
        sc3(NR_exit_group, 2, 0, 0);
    }
    int n = 0;
    g_argv[n++] = (char *)k_proot;
    g_argv[n++] = (char *)"-r";
    g_argv[n++] = argv[1];
    g_argv[n++] = (char *)"-w";
    g_argv[n++] = (char *)"/";
    // 与 proot-distro 一致地绑定伪文件系统（dsh_alpine 对 /dev /proc /sys 是透传的）
    g_argv[n++] = (char *)"-b"; g_argv[n++] = (char *)"/dev";
    g_argv[n++] = (char *)"-b"; g_argv[n++] = (char *)"/proc";
    g_argv[n++] = (char *)"-b"; g_argv[n++] = (char *)"/sys";
    for (long i = 3; i < argc && n < 254; i++) g_argv[n++] = argv[i];
    g_argv[n] = 0;

    int e = 0;
    g_envp[e++] = (char *)k_ldpath;
    g_envp[e++] = (char *)k_loader;
    g_envp[e++] = (char *)k_tmp;
#ifdef NO_SECCOMP
    g_envp[e++] = (char *)k_nosc;
#endif
    g_envp[e++] = (char *)k_path;
    for (char **p = envp; *p && e < 254; p++) {
        const char *v = *p;
        if (v[0] == 'P' && v[1] == 'A' && v[2] == 'T' && v[3] == 'H' && v[4] == '=') continue;
        g_envp[e++] = *p;
    }
    g_envp[e] = 0;

    long r = sc3(NR_execve, (long)k_proot, (long)g_argv, (long)g_envp);
    static const char m[] = "proot_wrap: execve failed\n";
    sc3(NR_write, 2, (long)m, sizeof m - 1);
    sc3(NR_exit_group, (int)(-r) & 0x7f, 0, 0);
}

__asm__(".global _start\n_start:\n  mov %rsp, %rdi\n  and $-16, %rsp\n  call wrap_main\n  hlt\n");
