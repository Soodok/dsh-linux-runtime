// miniinit —— M3 的最小 init：读 .rc → 建 socket → 拉起服务 → 死了重拉
// 用法：miniinit <rc 文件> [--sockdir DIR] [--run-seconds N]
// 限制（原型）：只支持 service/socket/class/oneshot/disabled；参数按空格切分（不支持引号）；
//               不实现 on 段、seclabel、capabilities、cgroup。
#include "init_rc.h"
#include "usbinder.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/un.h>
#include <grp.h>
#include <sys/syscall.h>
#include <stdarg.h>
#include <time.h>
#include <unistd.h>

#define MAXP 64
struct proc {
    int idx;         // 在 rc svc 数组里的下标
    pid_t pid;
    int started;
    int done;        // oneshot 跑完
    int restarts;
    long long next_ms;   // 下次允许重拉的时间（退避）
};

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static struct rc_ctx g_rc;
static struct proc g_p[MAXP];
static int g_np;
static const char *g_sockdir = "/data/local/tmp/guest/dev/socket";
static int g_sockfd[RC_MAX];
static int g_run_seconds = 0;

// 逐级建目录（/data/local/tmp/guest/dev/socket 这种多级路径）
static void mkdir_p(const char *path) {
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char *q = buf + 1; *q; q++) {
        if (*q == '/') { *q = 0; mkdir(buf, 0777); *q = '/'; }
    }
    mkdir(buf, 0777);
}

// R79：按 class 排序启动（真实 init 的 class_start 语义的简化）
static int class_rank(const char *k) {
    if (!k || !k[0]) return 5;
    if (strcmp(k, "core") == 0) return 0;
    if (strcmp(k, "early_services") == 0) return 1;
    if (strcmp(k, "hal") == 0) return 2;
    if (strcmp(k, "main") == 0) return 3;
    if (strcmp(k, "late_start") == 0) return 4;
    return 5;
}

static int mksock(const struct rc_socket *k) {
    int fd;
    if (strcmp(k->type, "dgram") == 0) fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    else if (strcmp(k->type, "seqpacket") == 0) fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    else fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s/%s", g_sockdir, k->name);
    unlink(sa.sun_path);
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { close(fd); return -1; }
    // ★真 init 对 stream 与 seqpacket 都做 listen（tombstoned 用的就是 seqpacket）。
    //   原来只对 stream 做，导致 init 交给服务的 seqpacket socket 处于「已绑定但未监听」，
    //   服务如果依赖 init 的 listen（而不是自己再 listen）就会 accept 失败。
    //   实测（R37）：SOCKTEST_TYPE=5（SOCK_SEQPACKET）但 SO_ACCEPTCONN=0。
    if ((strcmp(k->type, "stream") == 0 || strcmp(k->type, "seqpacket") == 0)
        && listen(fd, 8) < 0) { close(fd); return -1; }
    int fl = fcntl(fd, F_GETFD);
    if (fl >= 0) fcntl(fd, F_SETFD, fl & ~FD_CLOEXEC);   // init 的 socket 必须被继承
    chmod(sa.sun_path, 0660);
    // R80：按 rc 的 uid/gid 设置属主（真实 init 也这么做）
    if (k->uid >= 0 || k->gid >= 0) chown(sa.sun_path, (uid_t)k->uid, (gid_t)k->gid);
    return fd;
}

// R75：结构化状态与事件日志
// 路径都支持用环境变量覆盖，测试脚本才能把它们放进自己的临时目录，
// 不去碰全局的 /data/local/tmp/guest/dev（R89 的用例脚本就是被这个坑到的）。
static const char *g_statef = "/data/local/tmp/guest/dev/init.state";
static const char *g_logf = "/data/local/tmp/guest/dev/init.log";

static void log_event(const char *fmt, ...) {
    FILE *f = fopen(g_logf, "a");
    if (!f) return;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    fprintf(f, "%lld.%03ld ", (long long)ts.tv_sec, ts.tv_nsec / 1000000);
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f);
    fclose(f);
}

// R82/R83：崩溃统计与失败上报
static const char *g_statsf = "/data/local/tmp/guest/dev/init.stats";
static int g_starts[MAXP], g_exits[MAXP], g_fails[MAXP], g_lastrc[MAXP];
static long long g_started_at[MAXP];

static void stats_dump(void) {
    FILE *f = fopen(g_statsf, "w");
    if (!f) return;
    for (int i = 0; i < g_np; i++) {
        const struct rc_service *s = &g_rc.svc[g_p[i].idx];
        fprintf(f, "service %s starts=%d exits=%d fails=%d last_rc=%d restarts=%d\n",
                s->name, g_starts[i], g_exits[i], g_fails[i], g_lastrc[i], g_p[i].restarts);
    }
    fclose(f);
}

static void state_dump(void) {
    FILE *f = fopen(g_statef, "w");
    if (!f) return;
    for (int i = 0; i < g_np; i++) {
        const struct rc_service *s = &g_rc.svc[g_p[i].idx];
        const char *st = g_p[i].done ? "done" : (g_p[i].pid ? "running" : "stopped");
        fprintf(f, "service %s pid=%d restarts=%d state=%s class=%s\n",
                s->name, (int)g_p[i].pid, g_p[i].restarts, st, s->klass);
    }
    fclose(f);
}

// R78：属性触发器。属性存在一个 name=value 文件里（与 prop_shim 同源）。
static const char *prop_file(void) {
    const char *e = getenv("UB_PROP_FILE");
    return (e && e[0]) ? e : "/data/local/tmp/guest/dev/props.txt";
}

static int prop_lookup(const char *key, char *out, size_t cap) {
    FILE *f = fopen(prop_file(), "r");
    if (!f) return 0;
    char line[256];
    int hit = 0;
    size_t kl = strlen(key);
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, key, kl) == 0 && line[kl] == '=') {
            char *v = line + kl + 1;
            char *nl = strchr(v, '\n');
            if (nl) *nl = 0;
            snprintf(out, cap, "%s", v);
            hit = 1;
            break;
        }
    }
    fclose(f);
    return hit;
}

static int svc_by_name(const char *name) {
    for (int i = 0; i < g_rc.nsvc; i++) if (strcmp(g_rc.svc[i].name, name) == 0) return i;
    return -1;
}

static pid_t spawn(int i);   // 定义在后部

// R97：on 段里的动作指令（chmod/mkdir/chown/write/copy/setprop）
static void run_cmd(const char *cmd) {
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", cmd);
    char *tok[8]; int nt = 0;
    for (char *t = strtok(buf, " \t"); t && nt < 8; t = strtok(NULL, " \t")) tok[nt++] = t;
    if (nt == 0) return;

    if (strcmp(tok[0], "mkdir") == 0 && nt >= 2) {
        int mode = (nt >= 3) ? (int)strtol(tok[2], NULL, 8) : 0755;
        mkdir_p(tok[1]);
        chmod(tok[1], (mode_t)mode);
        log_event("mkdir %s mode=%04o", tok[1], mode);
    } else if (strcmp(tok[0], "chmod") == 0 && nt >= 3) {
        int mode = (int)strtol(tok[1], NULL, 8);
        chmod(tok[2], (mode_t)mode);
        log_event("chmod %04o %s", mode, tok[2]);
    } else if (strcmp(tok[0], "chown") == 0 && nt >= 4) {
        int uid = rc_id(tok[1]), gid = rc_id(tok[2]);
        if (uid >= 0 || gid >= 0) chown(tok[3], (uid_t)uid, (gid_t)gid);
        log_event("chown %s %s %s", tok[1], tok[2], tok[3]);
    } else if (strcmp(tok[0], "write") == 0 && nt >= 3) {
        FILE *f = fopen(tok[1], "w");
        if (f) { fputs(tok[2], f); fputc('\n', f); fclose(f); }
        log_event("write %s \"%s\"", tok[1], tok[2]);
    } else if (strcmp(tok[0], "copy") == 0 && nt >= 3) {
        FILE *in = fopen(tok[1], "rb");
        if (in) {
            FILE *out = fopen(tok[2], "wb");
            if (out) {
                char b[4096]; size_t n;
                while ((n = fread(b, 1, sizeof(b), in)) > 0) fwrite(b, 1, n, out);
                fclose(out);
            }
            fclose(in);
        }
        log_event("copy %s %s", tok[1], tok[2]);
    } else if ((strcmp(tok[0], "exec") == 0 || strcmp(tok[0], "exec_background") == 0) && nt >= 2) {
        // R99：exec 等待退出，exec_background 不等
        pid_t c = fork();
        if (c == 0) {
            char *av[8];
            for (int i = 1; i < nt && i < 8; i++) av[i - 1] = tok[i];
            av[nt - 1] = NULL;
            execve(tok[1], av, environ);
            _exit(127);
        }
        if (c > 0) {
            if (strcmp(tok[0], "exec") == 0) {
                int st = 0; waitpid(c, &st, 0);
                log_event("exec %s rc=%d", tok[1], WIFEXITED(st) ? WEXITSTATUS(st) : -1);
            } else {
                log_event("exec_background %s pid=%d", tok[1], (int)c);
            }
        } else {
            log_event("exec %s failed to fork", tok[1]);
        }
    } else if (strcmp(tok[0], "exec_start") == 0 && nt >= 2) {
        int i = svc_by_name(tok[1]);
        if (i >= 0) {
            pid_t c = spawn(i);
            int st = 0;
            if (c > 0) waitpid(c, &st, 0);
            log_event("exec_start %s rc=%d", tok[1], WIFEXITED(st) ? WEXITSTATUS(st) : -1);
        }
    } else if (strcmp(tok[0], "setprop") == 0 && nt >= 3) {
        // 写进属性文件（与 prop_shim 同一个存储）
        FILE *f = fopen(prop_file(), "a");
        if (f) { fprintf(f, "%s=%s\n", tok[1], tok[2]); fclose(f); }
        log_event("setprop %s=%s", tok[1], tok[2]);
    }
}

static void run_actions(void) {
    static int fired[RC_MAX];
    for (int a = 0; a < g_rc.nact; a++) {
        if (fired[a]) continue;
        char key[96], want[96];
        const char *trig = g_rc.act[a].trigger;
        if (strncmp(trig, "property:", 9) == 0) trig += 9;   // on property:NAME=VALUE
        snprintf(key, sizeof(key), "%s", trig);
        char *eq = strchr(key, '=');
        if (!eq) {
            // R97：on boot —— 启动时执行一次
            if (strcmp(key, "boot") == 0) {
                fired[a] = 1;
                log_event("trigger boot (%d cmds)", g_rc.act[a].ncmd);
                for (int c = 0; c < g_rc.act[a].ncmd; c++) run_cmd(g_rc.act[a].cmds[c]);
            }
            continue;
        }
        *eq = 0;
        snprintf(want, sizeof(want), "%s", eq + 1);
        char cur[128];
        if (!prop_lookup(key, cur, sizeof(cur))) continue;
        if (strcmp(cur, want) != 0) continue;
        fired[a] = 1;
        log_event("trigger %s=%s (%d cmds)", key, want, g_rc.act[a].ncmd);
        for (int c = 0; c < g_rc.act[a].ncmd; c++) {
            const char *cmd = g_rc.act[a].cmds[c];
            if (strncmp(cmd, "start ", 6) == 0) {
                int i = svc_by_name(cmd + 6);
                if (i < 0) continue;
                // disabled 的服务不在 g_p 里：触发器启动时补一条记录（真实 init 也是这样"升格"启动）
                int k = -1;
                for (int j = 0; j < g_np; j++) if (g_p[j].idx == i) { k = j; break; }
                if (k < 0) {
                    if (g_np >= MAXP) continue;
                    k = g_np++;
                    memset(&g_p[k], 0, sizeof(g_p[k]));
                    g_p[k].idx = i;
                    g_starts[k] = 0; g_exits[k] = 0; g_fails[k] = 0; g_lastrc[k] = 0;
                }
                if (g_p[k].pid) continue;
                g_p[k].pid = spawn(i);
                g_starts[k]++; g_started_at[k] = now_ms();
                g_p[k].done = 0;
                printf("trigger-start %s pid=%d\n", g_rc.svc[i].name, (int)g_p[k].pid);
                log_event("start %s pid=%d (trigger)", g_rc.svc[i].name, (int)g_p[k].pid);
            } else if (strncmp(cmd, "stop ", 5) == 0) {
                int i = svc_by_name(cmd + 5);
                for (int k = 0; k < g_np; k++) {
                    if (g_p[k].idx == i && g_p[k].pid) {
                        kill(g_p[k].pid, SIGKILL);
                        log_event("stop %s pid=%d (trigger)", g_rc.svc[i].name, (int)g_p[k].pid);
                    }
                }
            } else {
                run_cmd(cmd);
            }
        }
    }
}

static pid_t spawn(int i) {
    const struct rc_service *s = &g_rc.svc[i];
    char argbuf[384];
    snprintf(argbuf, sizeof(argbuf), "%s", s->args);
    char *argv[32];
    int an = 0;
    argv[an++] = (char *)s->path;
    for (char *t = strtok(argbuf, " "); t && an < 31; t = strtok(NULL, " ")) argv[an++] = t;
    argv[an] = NULL;

    // 环境：把每个 socket 的 fd 以 ANDROID_SOCKET_<name> 传下去
    char envs[RC_MAX][96];
    static char *envp[RC_MAX + 256];
    extern char **environ;
    int en = 0;
    // 必须把**父进程全部环境**传下去：早先只拷了前 8 个，LD_PRELOAD/USBINDER_SOCK 落在后面，
    // 结果被 miniinit 拉起的服务拿不到 shim，binder 调用全走真实内核（表现得像"没注册"）。
    for (char **e = environ; *e && en < 250; e++) envp[en++] = *e;
    for (int k = 0; k < g_rc.nsock && k < RC_MAX; k++) {
        if (g_sockfd[k] < 0) continue;
        snprintf(envs[k], sizeof(envs[k]), "ANDROID_SOCKET_%s=%d", g_rc.sock[k].name, g_sockfd[k]);
        envp[en++] = envs[k];
    }
    envp[en] = NULL;

    pid_t pid = fork();
    if (pid == 0) {
        // 真实 init 也这么做：只把 rc 声明的 socket 留给服务，其余继承来的 fd 全关掉。
        // 不关的话，zygote 会把继承到的匿名 socketpair（例如 adb shell 的 pty 对）当成
        // 非法 fd，报 "Unsupported AF_UNIX socket (fd=N) with empty path" 然后 abort。
        for (int fd = 3; fd < 1024; fd++) {
            int keep = 0;
            for (int k = 0; k < g_rc.nsock; k++) if (g_sockfd[k] == fd) { keep = 1; break; }
            if (!keep) close(fd);
        }
        // 按 rc 的 user/group 降权（真实 init 也这么做）
        const char *un = s->user[0] ? s->user : (s->group[0] ? s->group : NULL);
        const char *gn = s->group[0] ? s->group : (s->user[0] ? s->user : NULL);
        if (gn) {
            int gid = rc_id(gn);
            if (gid >= 0) { gid_t g = (gid_t)gid; setgroups(1, &g); setgid(g); }
        }
        if (un) {
            int uid = rc_id(un);
            if (uid >= 0) setuid((uid_t)uid);
        }
        // R92：服务输出重定向到自己的日志文件（真实 init 也把服务输出收走）
        // ★R87：日志目录也要能覆盖 —— 否则测试脚本用 UB_LOG_FILE 隔离了 init 日志，
        //   服务日志还固定在 /data/local/tmp/guest/dev/log，两边对不上，
        //   「服务为什么挂了」完全看不到（tombstoned 就是这样白跑一轮的）。
        char logpath[256];
        const char *logdir_env = getenv("UB_SVC_LOGDIR");
        if (logdir_env && logdir_env[0]) snprintf(logpath, sizeof(logpath), "%s", logdir_env);
        else snprintf(logpath, sizeof(logpath), "/data/local/tmp/guest/dev/log");
        mkdir_p(logpath);
        char logfile[320];
        snprintf(logfile, sizeof(logfile), "%s/%s.log", logpath, s->name);
        // UB_SVC_LOG=null 时把服务输出丢到 /dev/null：zygote 对继承的 fd 有白名单校验，
        // 一个普通日志文件会被判 "Not allowlisted" 然后 abort。
        const char *logmode = getenv("UB_SVC_LOG");
        int lf = -1;
        if (logmode && strcmp(logmode, "null") == 0) lf = open("/dev/null", O_WRONLY);
        else lf = open(logfile, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (lf >= 0) { dup2(lf, 1); dup2(lf, 2); if (lf > 2) close(lf); }
        execve(s->path, argv, envp);
        fprintf(stderr, "miniinit: exec %s failed: %s\n", s->path, strerror(errno));
        _exit(127);
    }
    return pid;
}

static void usage(const char *a0) {
    printf("miniinit —— 用户态 init（usbinder 实验用）\n\n");
    printf("用法: %s <rc 文件> [选项]\n\n", a0);
    printf("选项:\n");
    printf("  --sockdir DIR       socket 目录（默认 /data/local/tmp/guest/dev/socket）\n");
    printf("  --run-seconds N     跑 N 秒后退出（默认一直跑）\n");
    printf("  --check             只解析并打印摘要，不启动任何服务\n");
    printf("  -h, --help          显示本帮助\n\n");
    printf("支持的服务字段: class oneshot disabled user group socket\n");
    printf("支持的事件:     on property:NAME=VALUE { start / stop }\n");
    printf("状态文件:       /data/local/tmp/guest/dev/{init.state,init.stats,init.log}\n");
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(argv[0]); return 2; }
    int check_only = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) { usage(argv[0]); return 0; }
    }
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--sockdir") == 0 && i + 1 < argc) g_sockdir = argv[++i];
        else if (strcmp(argv[i], "--run-seconds") == 0 && i + 1 < argc) g_run_seconds = atoi(argv[++i]);
        else if (strcmp(argv[i], "--check") == 0) check_only = 1;
    }

    {
        const char *e;
        if ((e = getenv("UB_STATE_FILE")) && e[0]) g_statef = e;
        if ((e = getenv("UB_LOG_FILE"))   && e[0]) g_logf   = e;
        if ((e = getenv("UB_STATS_FILE")) && e[0]) g_statsf = e;
        // 日志/状态文件所在目录要先建出来，否则 miniinit 静默丢日志
        char dd[512]; snprintf(dd, sizeof dd, "%s", g_logf);
        char *sl = strrchr(dd, '/');
        if (sl) { *sl = 0; mkdir_p(dd); }
    }

    FILE *f = fopen(argv[1], "r");
    if (!f) { perror("open rc"); return 1; }
    static char text[64 * 1024];
    size_t n = fread(text, 1, sizeof(text) - 1, f);
    text[n] = 0;
    fclose(f);

    if (rc_parse(text, &g_rc) < 0) { fprintf(stderr, "rc parse failed\n"); return 1; }
    printf("miniinit: %d services, %d sockets, %d actions\n", g_rc.nsvc, g_rc.nsock, g_rc.nact);
    if (check_only) {
        for (int i = 0; i < g_rc.nsvc; i++) {
            const struct rc_service *v = &g_rc.svc[i];
            printf("  svc %-16s class=%-12s %s%s%s\n", v->name, v->klass[0] ? v->klass : "-",
                   v->oneshot ? "oneshot " : "", v->disabled ? "disabled " : "",
                   v->user[0] ? v->user : "");
        }
        for (int i = 0; i < g_rc.nsock; i++)
            printf("  sock %-15s type=%s\n", g_rc.sock[i].name, g_rc.sock[i].type);
        for (int i = 0; i < g_rc.nact; i++) {
            // trigger 里已经带了 "property:" 前缀（on property:NAME=VALUE），
            // 这里不能再加一次，否则打印成 property:property:xxx=1（R68 发现的显示 bug）
            const char *tg = g_rc.act[i].trigger;
            if (strncmp(tg, "property:", 9) == 0)
                printf("  on   %s (%d cmds)\n", tg, g_rc.act[i].ncmd);
            else
                printf("  on   property:%s (%d cmds)\n", tg, g_rc.act[i].ncmd);
        }
        printf("check ok\n");
        return 0;
    }

    mkdir_p(g_sockdir);
    for (int k = 0; k < g_rc.nsock; k++) {
        g_sockfd[k] = mksock(&g_rc.sock[k]);
        printf("socket %s -> fd=%d\n", g_rc.sock[k].name, g_sockfd[k]);
    }

    // R79：按 class 顺序启动（稳定排序：同 class 保持 rc 里的先后）
    int order[RC_MAX];
    for (int i = 0; i < g_rc.nsvc; i++) order[i] = i;
    for (int i = 0; i < g_rc.nsvc; i++)
        for (int j = i + 1; j < g_rc.nsvc; j++)
            if (class_rank(g_rc.svc[order[j]].klass) < class_rank(g_rc.svc[order[i]].klass)) {
                int t = order[i]; order[i] = order[j]; order[j] = t;
            }
    for (int oi = 0; oi < g_rc.nsvc && g_np < MAXP; oi++) {
        int i = order[oi];
        if (g_rc.svc[i].disabled) { printf("skip %s (disabled)\n", g_rc.svc[i].name); continue; }
        g_p[g_np].idx = i;
        g_starts[g_np] = 0; g_exits[g_np] = 0; g_fails[g_np] = 0; g_lastrc[g_np] = 0;
        g_p[g_np].pid = spawn(i);
        g_starts[g_np]++; g_started_at[g_np] = now_ms();
        g_p[g_np].started = 1;
        printf("start %s pid=%d\n", g_rc.svc[i].name, (int)g_p[g_np].pid);
        log_event("start %s pid=%d class=%s", g_rc.svc[i].name, (int)g_p[g_np].pid, g_rc.svc[i].klass);
        g_np++;
    }

    time_t t0 = time(NULL);
    for (;;) {
        int st = 0;
        pid_t p = waitpid(-1, &st, WNOHANG);
        if (p > 0) {
            for (int i = 0; i < g_np; i++) {
                if (g_p[i].pid != p) continue;
                const struct rc_service *s = &g_rc.svc[g_p[i].idx];
                int rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
                int uptime = (g_started_at[i] && now_ms() > g_started_at[i]) ? (int)(now_ms() - g_started_at[i]) : -1;
                g_exits[i]++;
                g_lastrc[i] = rc;
                // oneshot 本来就是短命命令，只有 rc≠0 才算失败
                int failed = (rc != 0 || (!s->oneshot && uptime >= 0 && uptime < 1000));
                if (failed) g_fails[i]++;
                printf("exit %s pid=%d rc=%d uptime=%d%s\n", s->name, (int)p, rc, uptime, failed ? " FAILED" : "");
                log_event("exit %s pid=%d rc=%d uptime=%d%s", s->name, (int)p, rc, uptime, failed ? " failed" : "");
                if (s->oneshot) { g_p[i].done = 1; g_p[i].pid = 0; break; }
                // 非 oneshot：按退避重拉（200ms 起，最长 5s；真实 init 是 5s 固定）
                g_p[i].restarts++;
                int delay = 200 * (g_p[i].restarts < 10 ? g_p[i].restarts : 10);
                if (delay > 5000) delay = 5000;
                g_p[i].next_ms = now_ms() + delay;
                g_p[i].pid = 0;
                printf("schedule %s in %dms (#%d)\n", s->name, delay, g_p[i].restarts);
                log_event("schedule %s in %dms restart=%d", s->name, delay, g_p[i].restarts);
                break;
            }
        }
        // 到点的服务重拉
        for (int i = 0; i < g_np; i++) {
            if (g_p[i].pid == 0 && !g_p[i].done && g_p[i].next_ms && now_ms() >= g_p[i].next_ms) {
                g_p[i].next_ms = 0;
                g_p[i].pid = spawn(g_p[i].idx);
                g_starts[i]++; g_started_at[i] = now_ms();
                printf("restart %s pid=%d (#%d)\n", g_rc.svc[g_p[i].idx].name, (int)g_p[i].pid, g_p[i].restarts);
                log_event("restart %s pid=%d restart=%d", g_rc.svc[g_p[i].idx].name, (int)g_p[i].pid, g_p[i].restarts);
            }
        }
        run_actions();
        state_dump();
        stats_dump();
        if (g_run_seconds && (time(NULL) - t0) >= g_run_seconds) break;
        usleep(100 * 1000);
    }

    printf("miniinit: summary\n");
    for (int i = 0; i < g_np; i++)
        printf("  %s: restarts=%d done=%d\n", g_rc.svc[g_p[i].idx].name, g_p[i].restarts, g_p[i].done);
    return 0;
}
