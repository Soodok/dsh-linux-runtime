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
