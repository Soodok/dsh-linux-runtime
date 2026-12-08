// prop_shim.c —— 用户态属性服务（只给 getprop/setprop 类测试用，单独加载）
//
// 为什么不放进 libbinder_shim.so：service/list 这类工具启动时要读真实属性，
// 全局覆盖 find/foreach 会让它们拿不到真属性而卡死（实测 service list 超时）。
//
// 存储：一个简单的 name=value 文件（UB_PROP_FILE，默认 /data/local/tmp/guest/dev/props.txt）。
// 语义：
//   get   → 先查文件；没有就空串（不回落真实属性，避免和系统属性混在一起）
//   set   → 写文件（ro.* 拒绝）
//   find/foreach → 基于文件内容
#include "usbinder.h"
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#define PROP_MAX 64

// R109：可选查询记录 —— UB_PROP_TRACE=<file> 时把每次属性查询写一行。
// 用来盘点「zygote / system_server 到底依赖哪些属性」，只追加、不阻塞。
static void trace_query(const char *kind, const char *name) {
    const char *f = getenv("UB_PROP_TRACE");
    if (!f || !f[0]) return;
    FILE *fp = fopen(f, "a");
    if (!fp) return;
    fprintf(fp, "%s %s\n", kind, name ? name : "(null)");
    fclose(fp);
}

static const char *prop_file(void) {
    const char *p = getenv("UB_PROP_FILE");
    return (p && p[0]) ? p : "/data/local/tmp/guest/dev/props.txt";
}

static int load(char names[PROP_MAX][64], char vals[PROP_MAX][128], int *n) {
    *n = 0;
    FILE *f = fopen(prop_file(), "r");
    if (!f) return 0;
    char line[256];
    while (fgets(line, sizeof(line), f) && *n < PROP_MAX) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *nl = strchr(eq + 1, '\n');
        if (nl) *nl = 0;
        snprintf(names[*n], 64, "%s", line);
        snprintf(vals[*n], 128, "%s", eq + 1);
        (*n)++;
    }
    fclose(f);
    return *n;
}

static int store(const char *name, const char *val) {
    if (!name || !name[0]) return -1;
    if (strncmp(name, "ro.", 3) == 0 && val) return -1;   // ro.* 只读
    static char names[PROP_MAX][64], vals[PROP_MAX][128];
    int n = 0;
    load(names, vals, &n);
    int found = -1;
    for (int i = 0; i < n; i++) if (strcmp(names[i], name) == 0) { found = i; break; }
    if (found < 0) {
        if (n >= PROP_MAX) return -1;
        found = n++;
        snprintf(names[found], 64, "%s", name);
    }
    snprintf(vals[found], 128, "%s", val ? val : "");
    FILE *f = fopen(prop_file(), "w");
    if (!f) return -1;
    for (int i = 0; i < n; i++) fprintf(f, "%s=%s\n", names[i], vals[i]);
    fclose(f);
    return 0;
}

// getprop 实际走 find + read_callback（base::GetProperty），所以两个都要接。
static char g_prop_name[64], g_prop_val[128];

const void *__system_property_find(const char *name) {
    trace_query("find", name);
    static char names[PROP_MAX][64], vals[PROP_MAX][128];
    int n = 0;
    load(names, vals, &n);
    for (int i = 0; i < n; i++) {
        if (strcmp(names[i], name) == 0) {
            snprintf(g_prop_name, sizeof(g_prop_name), "%s", names[i]);
            snprintf(g_prop_val, sizeof(g_prop_val), "%s", vals[i]);
            return (const void *)g_prop_name;
        }
    }
    return NULL;
}

void __system_property_read_callback(const void *pi,
        void (*callback)(void *, const char *, const char *, unsigned),
        void *cookie) {
    if (pi == (const void *)g_prop_name && callback)
        callback(cookie, g_prop_name, g_prop_val, 0);
}

void __system_property_foreach(void (*propfn)(const void *, void *), void *cookie) {
    static char names[PROP_MAX][64], vals[PROP_MAX][128];
    int n = 0;
    load(names, vals, &n);
    for (int i = 0; i < n; i++) {
        snprintf(g_prop_name, sizeof(g_prop_name), "%s", names[i]);
        snprintf(g_prop_val, sizeof(g_prop_val), "%s", vals[i]);
        if (propfn) propfn((const void *)g_prop_name, cookie);
    }
}

int __system_property_get(const char *name, char *value) {
    trace_query("get", name);
    static char names[PROP_MAX][64], vals[PROP_MAX][128];
    int n = 0;
    load(names, vals, &n);
    for (int i = 0; i < n; i++) {
        if (strcmp(names[i], name) == 0) {
            size_t l = strlen(vals[i]);
            if (value) memcpy(value, vals[i], l + 1);
            return (int)l;
        }
    }
    if (value) value[0] = 0;
    return 0;
}

int __system_property_set(const char *name, const char *value) {
    trace_query("set", name);
    return store(name, value);
}
