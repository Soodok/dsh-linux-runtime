#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <pty.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

static void free_strings(char **values) {
    if (!values) return;
    for (char **value = values; *value; ++value) free(*value);
    free(values);
}

static char **read_strings(JNIEnv *env, jobjectArray array) {
    jsize count = (*env)->GetArrayLength(env, array);
    char **values = calloc((size_t)count + 1, sizeof(*values));
    if (!values) return NULL;
    for (jsize i = 0; i < count; i++) {
        jstring item = (*env)->GetObjectArrayElement(env, array, i);
        const char *text = item ? (*env)->GetStringUTFChars(env, item, NULL) : NULL;
        if (text) {
            values[i] = strdup(text);
            (*env)->ReleaseStringUTFChars(env, item, text);
        }
        if (item) (*env)->DeleteLocalRef(env, item);
        if (!values[i]) {
            free_strings(values);
            return NULL;
        }
    }
    return values;
}

static void close_inherited_fds(void) {
    DIR *fds = opendir("/proc/self/fd");
    if (!fds) return;
    const int directory = dirfd(fds);
    struct dirent *entry;
    while ((entry = readdir(fds)) != NULL) {
        const int fd = atoi(entry->d_name);
        if (fd > STDERR_FILENO && fd != directory) close(fd);
    }
    closedir(fds);
}

JNIEXPORT jlong JNICALL Java_app_dsh_runtime_Pty_open(
        JNIEnv *env, jobject self, jobjectArray command, jobjectArray environment,
        jstring jcwd, jint rows, jint columns) {
    (void)self;
    char **argv = read_strings(env, command);
    char **envp = (*env)->ExceptionCheck(env) ? NULL : read_strings(env, environment);
    const char *cwd = (*env)->ExceptionCheck(env) ? NULL : (*env)->GetStringUTFChars(env, jcwd, NULL);
    jlong result = -ENOMEM;
    if (argv && argv[0] && envp && cwd) {
        struct winsize size = {.ws_row = rows, .ws_col = columns};
        int master;
        pid_t parent = getpid();
        pid_t child = forkpty(&master, NULL, NULL, &size);
        if (child == 0) {
            if (prctl(PR_SET_PDEATHSIG, SIGHUP) != 0 || getppid() != parent) _exit(125);
            close_inherited_fds();
            // ★忽略 SIGTTOU（v0.1.23，模拟器 PTY 实测）。
            //
            // 症状：交互 shell 里任何子命令执行后立刻显示 [1]+ Stopped，
            //   之后输入只回显不执行，终端等于不能用了。
            //
            // 取证（模拟器 x86_64，最终包）：
            //   - 被停进程的 /proc/<pid>/syscall 是
            //       16 0xff 0x5410 ...      -> ioctl(fd, TIOCSPGRP)
            //     而 /proc/<pid>/wchan 是 do_signal_stop；
            //   - ps 显示 bash 自身 S<s+（前台），子作业 T<（已停）；
            //   - 在同一会话里先 trap 掉 TTOU 再执行命令，ls /sdcard、ls /usr
            //     全部正常，且不再出现 Stopped。
            // 结论：作业在把前台进程组交还给 shell（tcsetpgrp -> TIOCSPGRP）时
            //   收到 SIGTTOU 而停止。原因是本 runtime 里 guest 进程组/会话关系
            //   与最终 PTY 不完全一致（loader 隔着 re-exec 与 fork），
            //   内核判定它属于「后台进程组」。
            //
            // 修法：PTY 的 shell 启动时忽略 SIGTTOU。忽略态会被 fork/exec 继承，
            //   等价于用户手打 trap 忽略 TTOU，但不需要用户知道这件事。
            //   只影响「后台进程组写终端」这一种情况 —— 本 runtime 的前台语义
            //   完全由 App 决定，这个保护没有实际价值，忽略它是安全的。
            //   SIGTTIN 不忽略：那会把「读终端」变成 EIO，反而让 read 行为变形。
            signal(SIGTTOU, SIG_IGN);
            if (chdir(cwd) != 0) _exit(125);
            execve(argv[0], argv, envp);
            _exit(127);
        }
        if (child < 0) {
            result = -errno;
        } else {
            fcntl(master, F_SETFD, FD_CLOEXEC);
            result = ((uint64_t)(uint32_t)child << 32) | (uint32_t)master;
        }
    }
    if (cwd) (*env)->ReleaseStringUTFChars(env, jcwd, cwd);
    free_strings(envp);
    free_strings(argv);
    return result;
}

JNIEXPORT void JNICALL Java_app_dsh_runtime_Pty_resize(
        JNIEnv *env, jobject self, jint fd, jint rows, jint columns) {
    (void)env;
    (void)self;
    struct winsize size = {.ws_row = rows, .ws_col = columns};
    ioctl(fd, TIOCSWINSZ, &size);
}

JNIEXPORT jint JNICALL Java_app_dsh_runtime_Pty_checkExit(
        JNIEnv *env, jobject self, jint pid) {
    (void)env;
    (void)self;
    int status;
    pid_t result;
    do {
        result = waitpid(pid, &status, WNOHANG);
    } while (result < 0 && errno == EINTR);
    if (result == 0) return -1;
    if (result < 0) return 255;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 255;
}
