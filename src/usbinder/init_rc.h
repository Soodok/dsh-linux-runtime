// init_rc.h —— M3 的 .rc 解析器（先只支持 service / socket / class / oneshot / disabled）
#ifndef USH_INIT_RC_H
#define USH_INIT_RC_H

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <stdlib.h>

#define RC_MAX 64

struct rc_service {
    char name[64];
    char path[256];
    char args[384];
    char klass[32];
    char user[32];
    char group[32];
    int oneshot;
    int disabled;
};

struct rc_socket {
    char name[64];
    char type[32];
    char perm[16];
    int uid;
    int gid;
};

struct rc_action {
    char trigger[96];      // "demo.go=1"（来自 on property:NAME=VALUE）
    char cmds[8][96];
    int ncmd;
};

struct rc_ctx {
    struct rc_service svc[RC_MAX];
    int nsvc;
    struct rc_socket sock[RC_MAX];
    int nsock;
    struct rc_action act[RC_MAX];
    int nact;
};

// uid/gid 可能是数字或用户名（init 支持 root/system/shell 等）
static inline int rc_id(const char *t) {
    if (!t || !*t) return -1;
    if (t[0] >= '0' && t[0] <= '9') return atoi(t);
    if (strcmp(t, "root") == 0) return 0;
    if (strcmp(t, "system") == 0) return 1000;
    if (strcmp(t, "shell") == 0) return 2000;
    if (strcmp(t, "nobody") == 0) return 9999;
    return -1;
}


// ================= 行内分词（R90：引号 / 转义 / 注释边界）=================
//
// 为什么要单独一层：旧实现用 strchr/rstrip + strtok_r，等于「空白切 + # 一律砍」。
// 这在真实 .rc 上会出错，实测三类：
//   1. service x /bin/sh -c "echo hello world"   → args 被切成 3 段（引号失效）
//   2. socket name "foo#bar"                     → # 之后被当注释砍掉
//   3. 带 \" 的转义串                            → 引号配对错乱
// init 的规则（tokenizer.cpp）：
//   · 空白（空格/制表/回车）在引号外是分隔符，引号内原样保留；
//   · " 与 ' 都切换「引号内」状态（不做嵌套配对，与 init 一致）；
//   · 反斜杠：\n→换行、\t→制表、\r→回车、\\→反斜杠、\"→引号、\'→单引号，
//     其余字符保留该字符本身（init 也是这么做的，不报错）；
//   · # 只在**token 起始位置**（且不在引号内）起注释；出现在 token 中间是普通字符。
//
// 返回 token 数；buf 被写成 NUL 分隔的连续串，argv 指向各自起点。
#define RC_MAXARG 24
static inline int rc_tokenize(const char *line, char *buf, int bufsz,
                              char **argv, int maxargv) {
    int bi = 0;
    int ac = 0;
    int quoted = 0;      // 0 无引号，1 双引号，2 单引号
    int started = 0;     // 当前 token 是否已开始（用于「# 仅在 token 起始」判断）
    if (maxargv <= 0 || bufsz <= 1) return 0;
    for (const char *p = line; *p; p++) {
        char ch = *p;
        if (!quoted && (ch == ' ' || ch == '\t' || ch == '\r')) {
            if (started) { if (bi < bufsz - 1) buf[bi++] = 0; started = 0; }
            continue;
        }
        if (!quoted && ch == '#') {
            if (!started) break;          // token 起始处的注释：本行到此为止
            // token 中间：按普通字符处理（见下方通用追加）
        }
        if (ch == '\\') {
            p++;
            if (!*p) break;               // 行尾孤反斜杠：忽略
            char n = *p;
            char o = n;
            if (n == 'n') o = '\n';
            else if (n == 't') o = '\t';
            else if (n == 'r') o = '\r';
            else if (n == '\\') o = '\\';
            else if (n == '"') o = '"';
            else if (n == '\'') o = '\'';
            // 其余：保留字符本身（去掉了反斜杠）
            if (!started) { if (ac >= maxargv) return ac; argv[ac++] = buf + bi; started = 1; }
            if (bi < bufsz - 1) buf[bi++] = o;
            continue;
        }
        if (ch == '"') { quoted = (quoted == 1) ? 0 : (quoted ? quoted : 1); continue; }
        if (ch == '\'') { quoted = (quoted == 2) ? 0 : (quoted ? quoted : 2); continue; }
        // 普通字符（含引号内的空白与 #）
        if (!started) { if (ac >= maxargv) return ac; argv[ac++] = buf + bi; started = 1; }
        if (bi < bufsz - 1) buf[bi++] = ch;
    }
    if (started && bi < bufsz) buf[bi] = 0;
    else if (bi < bufsz) buf[bi] = 0;
    return ac;
}

// 返回解析出的 service 数（<0 表示行太长等硬错误）
static inline int rc_parse(const char *text, struct rc_ctx *c) {
    memset(c, 0, sizeof(*c));
    const char *p = text;
    struct rc_service *cur = NULL;
    struct rc_action *cur_act = NULL;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len > 400 * 2) len = 400 * 2;
        char line[840];
        memcpy(line, p, len);
        line[len] = 0;
        if (eol) p = eol + 1; else p += len;

        // ★行首缩进判定：init 用缩进来区分「属于上一个块的命令」与「新语句」。
        //   旧实现没有这个判据，导致 on 段会把后面所有 service 行都当成命令吞掉
        //   （实测：.rc 里 on boot 之后写 service，解析结果 0 services / 6 cmds）。
        int indented = 0;
        for (const char *q = line; *q; q++) {
            if (*q == ' ' || *q == '\t') { indented = 1; continue; }
            break;
        }

        // ★R90：分词统一交给 rc_tokenize —— 引号内的空白与 # 都按字面，
        //   反斜杠按 init 的转义表处理，# 只在 token 起始处起注释。
        char tbuf[840];
        char *argv[RC_MAXARG];
        int ac = rc_tokenize(line, tbuf, (int)sizeof(tbuf), argv, RC_MAXARG);
        if (ac <= 0) continue;
        const char *s0 = argv[0];

        if (strcmp(s0, "on") == 0 && ac >= 2) {
            if (c->nact >= RC_MAX) continue;
            cur = NULL;
            cur_act = &c->act[c->nact++];
            // 触发器可能是 "property:name=value" 或 "boot" 这类单词
            snprintf(cur_act->trigger, sizeof(cur_act->trigger), "%s", argv[1]);
            continue;
        }
        if (!indented) cur_act = NULL;   // 顶格的新语句：结束上一个 on 块
        if (cur_act && !cur) {
            // on 段里的命令（start/stop/setprop），逐行保留原样（命令内部不再分词）
            if (cur_act->ncmd < 8) {
                char joined[96]; int j = 0;
                for (int i = 0; i < ac && j < 94; i++) {
                    if (i) joined[j++] = ' ';
                    for (const char *q = argv[i]; *q && j < 94; q++) joined[j++] = *q;
                }
                joined[j] = 0;
                snprintf(cur_act->cmds[cur_act->ncmd++], 96, "%s", joined);
            }
            continue;
        }
        if (strcmp(s0, "service") == 0 && ac >= 3) {
            if (c->nsvc >= RC_MAX) continue;
            cur_act = NULL;
            cur = &c->svc[c->nsvc++];
            snprintf(cur->name, sizeof(cur->name), "%s", argv[1]);
            snprintf(cur->path, sizeof(cur->path), "%s", argv[2]);
            // 参数：从 argv[3] 起原样拼回（★引号已在分词阶段剥掉，
            //   这里重新拼是用空格连接，正是 exec 需要的形态；
            //   需要保留空格的参数应在 .rc 里用引号，分词后仍是一个 token）
            char args[384]; int ai = 0;
            for (int i = 3; i < ac; i++) {
                if (i > 3 && ai < 383) args[ai++] = ' ';
                for (const char *q = argv[i]; *q && ai < 383; q++) args[ai++] = *q;
            }
            args[ai] = 0;
            snprintf(cur->args, sizeof(cur->args), "%s", args);
            continue;
        }
        if (!cur) continue;
        if (strcmp(s0, "class") == 0 && ac >= 2) { snprintf(cur->klass, sizeof(cur->klass), "%s", argv[1]); continue; }
        if (strcmp(s0, "user") == 0 && ac >= 2) { snprintf(cur->user, sizeof(cur->user), "%s", argv[1]); continue; }
        if (strcmp(s0, "group") == 0 && ac >= 2) { snprintf(cur->group, sizeof(cur->group), "%s", argv[1]); continue; }
        if (strcmp(s0, "oneshot") == 0) { cur->oneshot = 1; continue; }
        if (strcmp(s0, "disabled") == 0) { cur->disabled = 1; continue; }
        if (strcmp(s0, "socket") == 0 && ac >= 3) {
            if (c->nsock >= RC_MAX) continue;
            struct rc_socket *k = &c->sock[c->nsock++];
            snprintf(k->name, sizeof(k->name), "%s", argv[1]);
            snprintf(k->type, sizeof(k->type), "%s", argv[2]);
            if (ac >= 4) snprintf(k->perm, sizeof(k->perm), "%s", argv[3]);
            if (ac >= 5) k->uid = rc_id(argv[4]);
            if (ac >= 6) k->gid = rc_id(argv[5]);
            continue;
        }
    }
    return c->nsvc;
}

#endif
