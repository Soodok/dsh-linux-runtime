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

// 返回解析出的 service 数（<0 表示行太长等硬错误）
static inline int rc_parse(const char *text, struct rc_ctx *c) {
    memset(c, 0, sizeof(*c));
    const char *p = text;
    struct rc_service *cur = NULL;
    struct rc_action *cur_act = NULL;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len > 400) len = 400;
        char line[420];
        memcpy(line, p, len);
        line[len] = 0;
        if (eol) p = eol + 1; else p += len;

        // 去注释与首尾空白
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char *s = line;
        while (*s && isspace((unsigned char)*s)) s++;
        size_t l = strlen(s);
        while (l && isspace((unsigned char)s[l - 1])) s[--l] = 0;
        if (!*s) continue;

        if (strncmp(s, "on property:", 12) == 0) {
            if (c->nact >= RC_MAX) continue;
            cur = NULL;
            cur_act = &c->act[c->nact++];
            snprintf(cur_act->trigger, sizeof(cur_act->trigger), "%s", s + 12);
            continue;
        }
        if (cur_act && !cur) {
            // on 段里的命令（start/stop/setprop）
            if (cur_act->ncmd < 8) snprintf(cur_act->cmds[cur_act->ncmd++], 96, "%s", s);
            continue;
        }
        if (strncmp(s, "service ", 8) == 0) {
            if (c->nsvc >= RC_MAX) continue;
            cur_act = NULL;
            cur = &c->svc[c->nsvc++];
            char *tok = s + 8;
            char *sp = strchr(tok, ' ');
            if (!sp) continue;
            *sp = 0;
            snprintf(cur->name, sizeof(cur->name), "%s", tok);
            char *rest = sp + 1;
            while (*rest == ' ') rest++;
            char *sp2 = strchr(rest, ' ');
            if (sp2) {
                *sp2 = 0;
                snprintf(cur->path, sizeof(cur->path), "%s", rest);
                rest = sp2 + 1;
                while (*rest == ' ') rest++;
                snprintf(cur->args, sizeof(cur->args), "%s", rest);
            } else {
                snprintf(cur->path, sizeof(cur->path), "%s", rest);
            }
            continue;
        }
        if (!cur) continue;
        if (strncmp(s, "class ", 6) == 0) { snprintf(cur->klass, sizeof(cur->klass), "%s", s + 6); continue; }
        if (strncmp(s, "user ", 5) == 0) { snprintf(cur->user, sizeof(cur->user), "%s", s + 5); continue; }
        if (strncmp(s, "group ", 6) == 0) {
            char g[32]; int f = 0; char *save = NULL; g[0] = 0;
            for (char *t = strtok_r(s + 6, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
                if (f == 0) snprintf(g, sizeof(g), "%s", t);
                f++;
            }
            snprintf(cur->group, sizeof(cur->group), "%s", g);
            continue;
        }
        if (strncmp(s, "oneshot", 7) == 0) { cur->oneshot = 1; continue; }
        if (strncmp(s, "disabled", 8) == 0) { cur->disabled = 1; continue; }
        if (strncmp(s, "socket ", 7) == 0) {
            if (c->nsock >= RC_MAX) continue;
            struct rc_socket *k = &c->sock[c->nsock++];
            char *tok = s + 7;
            int f = 0;
            char *save = NULL;
            for (char *t = strtok_r(tok, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
                if (f == 0) snprintf(k->name, sizeof(k->name), "%s", t);
                else if (f == 1) snprintf(k->type, sizeof(k->type), "%s", t);
                else if (f == 2) snprintf(k->perm, sizeof(k->perm), "%s", t);
                else if (f == 3) k->uid = rc_id(t);
                else if (f == 4) k->gid = rc_id(t);
                f++;
            }
            continue;
        }
    }
    return c->nsvc;
}

#endif
