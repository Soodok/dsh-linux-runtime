// pathmap.h —— M2 路径重写表（guest 视图 → 宿主路径）
//
// 目标：让未修改的 Android 二进制看到"我们的"文件视图，而不是宿主的真实根。
// 规则（按最长前缀、且必须在路径分隔符边界上匹配）：
//   guest 路径命中表项 → 重写成 host 前缀 + 剩余部分；标记 ro 的拒绝写
//   /proc 下的条目先走合成层（未实现前一律透传）
//   未命中 → 透传（原型阶段先不隐藏宿主，M2 后面再收紧）
//
// 注：暂不映射 /data —— 我们的 guest 树本身就在 /data/local/tmp/guest 下，
// 映射 /data 会造成 /data/local/tmp/... 被递归重写。真实 guest 布局留给 M3。
#ifndef USH_PATHMAP_H
#define USH_PATHMAP_H

#include <stdio.h>
#include <string.h>

#define PM_MAX 16
#define PM_PASS   1   // 透传
#define PM_REWRITE 0  // 重写
#define PM_SYNTH   2  // 需要合成（/proc 等）

struct pm_entry {
    const char *guest;   // 例如 "/system"
    const char *host;    // 例如 "/data/local/tmp/guest/system"，NULL 表示合成
    int ro;              // 1 = 只读
};

static const struct pm_entry pm_table[] = {
    { "/system",      "/data/local/tmp/guest/system", 1 },
    { "/system_ext",  "/data/local/tmp/guest/system_ext", 1 },
    { "/vendor",      "/data/local/tmp/guest/vendor", 1 },
    { "/product",     "/data/local/tmp/guest/product", 1 },
    { "/apex",        "/data/local/tmp/guest/apex", 1 },
    { "/odm",         "/data/local/tmp/guest/odm", 1 },
    { "/proc",        NULL, 1 },
};
static const int pm_count = (int)(sizeof(pm_table) / sizeof(pm_table[0]));

// 返回 PM_*；命中时 out = 重写后的路径，out_ro = 是否只读
static inline int pm_resolve(const char *path, char *out, size_t cap, int *out_ro) {
    int best = -1;
    size_t best_len = 0;
    for (int i = 0; i < pm_count; i++) {
        const char *g = pm_table[i].guest;
        size_t gl = strlen(g);
        if (strncmp(path, g, gl) != 0) continue;
        // 必须在分隔符边界：/system 匹配 /system、/system/... 但不匹配 /systemx
        if (path[gl] != 0 && path[gl] != '/') continue;
        if (gl > best_len) { best = i; best_len = gl; }
    }
    if (best < 0) return PM_PASS;
    const struct pm_entry *e = &pm_table[best];
    if (!e->host) return PM_SYNTH;
    if (out) snprintf(out, cap, "%s%s", e->host, path + best_len);
    if (out_ro) *out_ro = e->ro;
    return PM_REWRITE;
}

#endif
