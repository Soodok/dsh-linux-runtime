// 探针：路径重写表的语义（最长前缀 + 分隔符边界 + 只读标记 + 合成）
#include "pathmap.h"
#include <stdio.h>
#include <string.h>

static int fails;
static void expect(int got, int want, const char *what) {
    if (got != want) { printf("FAIL %s: got=%d want=%d\n", what, got, want); fails++; }
    else printf("PASS %s\n", what);
}

int main(void) {
    char out[512]; int ro = -1;

    ro = -1;
    expect(pm_resolve("/system/build.prop", out, sizeof(out), &ro), PM_REWRITE, "system file rewritten");
    expect(strcmp(out, "/data/local/tmp/guest/system/build.prop") == 0, 1, "system file target");
    expect(ro, 1, "system is read-only");

    ro = -1;
    expect(pm_resolve("/system", out, sizeof(out), &ro), PM_REWRITE, "system root rewritten");
    expect(strcmp(out, "/data/local/tmp/guest/system") == 0, 1, "system root target");

    expect(pm_resolve("/systemx/foo", out, sizeof(out), &ro), PM_PASS, "systemx is not /system (boundary)");
    expect(pm_resolve("/data/local/tmp/x", out, sizeof(out), &ro), PM_PASS, "data passes through (guest tree lives under it)");
    expect(pm_resolve("/proc/self/status", out, sizeof(out), &ro), PM_SYNTH, "proc needs synthesis");
    expect(pm_resolve("/bin/sh", out, sizeof(out), &ro), PM_PASS, "unknown path passes through");

    printf("fails=%d\n", fails);
    return fails ? 1 : 0;
}
