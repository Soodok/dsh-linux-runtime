// 探针：.rc 解析器
#include "init_rc.h"
#include <stdio.h>

static int fails;
static void eqs(const char *what, const char *got, const char *want) {
    if (strcmp(got, want) != 0) { printf("FAIL %s: got=[%s] want=[%s]\n", what, got, want); fails++; }
    else printf("PASS %s\n", what);
}
static void eqi(const char *what, int got, int want) {
    if (got != want) { printf("FAIL %s: got=%d want=%d\n", what, got, want); fails++; }
    else printf("PASS %s\n", what);
}

int main(void) {
    const char *text =
        "# 测试用 rc\n"
        "service tombstoned /system/bin/tombstoned\n"
        "    class main\n"
        "    socket tombstoned stream 0660 root system\n"
        "    oneshot\n"
        "\n"
        "service drmserver /system/bin/drmserver\n"
        "    class main\n"
        "    disabled\n"
        "service traced /system/bin/traced -o /data/local/tmp/trace\n"
        "    class main\n";

    struct rc_ctx c;
    int n = rc_parse(text, &c);
    eqi("service count", n, 3);
    eqs("svc0 name", c.svc[0].name, "tombstoned");
    eqs("svc0 path", c.svc[0].path, "/system/bin/tombstoned");
    eqs("svc0 class", c.svc[0].klass, "main");
    eqi("svc0 oneshot", c.svc[0].oneshot, 1);
    eqi("socket count", c.nsock, 1);
    eqs("sock name", c.sock[0].name, "tombstoned");
    eqs("sock type", c.sock[0].type, "stream");
    eqs("sock perm", c.sock[0].perm, "0660");
    eqi("sock uid", c.sock[0].uid, 0);
    eqi("sock gid", c.sock[0].gid, 1000);
    eqs("svc1 name", c.svc[1].name, "drmserver");
    eqi("svc1 disabled", c.svc[1].disabled, 1);
    eqs("svc2 args", c.svc[2].args, "-o /data/local/tmp/trace");

    printf("fails=%d\n", fails);
    return fails ? 1 : 0;
}
