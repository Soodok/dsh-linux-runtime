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

static int hook_open(const char *path, int flags, mode_t mode) {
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

int open64(const char *path, int flags, ...) {
    va_list ap; va_start(ap, flags); mode_t mode = (mode_t)va_arg(ap, int); va_end(ap);
    return hook_open(path, flags, mode);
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

static int binder_roundtrip(int fd, struct binder_write_read *bwr) {
    struct ub_hdr h = { UB_MAGIC, 1, (uint32_t)bwr->write_size, (uint32_t)bwr->read_size };
    if (ub_write_all(fd, &h, sizeof(h)) < 0) return -1;
    if (bwr->write_size && ub_write_all(fd, (const void *)bwr->write_buffer, bwr->write_size) < 0) return -1;
    struct ub_hdr oh;
    if (ub_read_all(fd, &oh, sizeof(oh)) < 0 || oh.magic != UB_MAGIC) return -1;
    if (oh.type != 2) return -1;
    if (oh.read_size) {
        if (ub_read_all(fd, (void *)bwr->read_buffer, oh.read_size) < 0) return -1;
    }
    bwr->read_consumed = oh.read_size;
    return 0;
}

// bionic 的签名是 int ioctl(int, int, ...)
int ioctl(int fd, int req, ...) {
    va_list ap; va_start(ap, req);
    void *arg = va_arg(ap, void *); va_end(ap);

    if (!is_binder_fd(fd)) return (int)syscall(SYS_ioctl, fd, req, arg);

    switch ((unsigned)(unsigned int)req) {
    case BINDER_VERSION: {
        struct binder_version *v = (struct binder_version *)arg;
        if (v) v->protocol_version = 8;
        return 0;
    }
    case BINDER_SET_CONTEXT_MGR:
    case BINDER_SET_CONTEXT_MGR_EXT:
    case BINDER_SET_MAX_THREADS:
        return 0;
    case BINDER_WRITE_READ:
        return binder_roundtrip(fd, (struct binder_write_read *)arg);
    default:
        return -1;
    }
}
