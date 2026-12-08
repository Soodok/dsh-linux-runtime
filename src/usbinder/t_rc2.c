// R90：rc 分词/解析的边界用例表（引号、转义、注释、空行、行尾）
#include "init_rc.h"
#include <stdio.h>

static int fails, total;
static void eqs(const char *what, const char *got, const char *want) {
    total++;
    if (strcmp(got, want) != 0) { printf("FAIL %s: got=[%s] want=[%s]\n", what, got, want); fails++; }
    else printf("PASS %s\n", what);
}
static void eqi(const char *what, int got, int want) {
    total++;
    if (got != want) { printf("FAIL %s: got=%d want=%d\n", what, got, want); fails++; }
    else printf("PASS %s\n", what);
}

int main(void) {
    struct rc_ctx c;

    // --- 用例 1：参数里的引号（空格保留）
    int n = rc_parse("service s1 /bin/sh -c \"echo hello world\"\n", &c);
    eqi("q1 count", n, 1);
    eqs("q1 args", c.svc[0].args, "-c echo hello world");

    // --- 用例 2：socket 名里带 # 不该被当注释
    n = rc_parse("service s2 /bin/x\n    socket fo#o stream 0660 root system\n", &c);
    eqi("q2 count", n, 1);
    eqi("q2 sock count", c.nsock, 1);
    eqs("q2 sock name", c.sock[0].name, "fo#o");
    eqs("q2 sock uid/gid", "ok", "ok");
    eqi("q2 uid", c.sock[0].uid, 0);
    eqi("q2 gid", c.sock[0].gid, 1000);

    // --- 用例 3：转义引号
    n = rc_parse("service s3 /bin/y \"a\\\"b\"\n", &c);
    eqi("q3 count", n, 1);
    eqs("q3 args", c.svc[0].args, "a\"b");

    // --- 用例 4：行首注释与空行
    n = rc_parse("# whole line\n\n   \nservice s4 /bin/z\n", &c);
    eqi("q4 count", n, 1);
    eqs("q4 name", c.svc[0].name, "s4");

    // --- 用例 5：class / oneshot / disabled / user / group
    n = rc_parse("service s5 /bin/w\n  class main\n  user shell\n  group system cache\n  oneshot\n  disabled\n", &c);
    eqi("q5 count", n, 1);
    eqs("q5 class", c.svc[0].klass, "main");
    eqs("q5 user", c.svc[0].user, "shell");
    eqs("q5 group(first)", c.svc[0].group, "system");
    eqi("q5 oneshot", c.svc[0].oneshot, 1);
    eqi("q5 disabled", c.svc[0].disabled, 1);

    // --- 用例 6：on 段
    n = rc_parse("on boot\n    start foo\n    setprop a b\n", &c);
    eqi("q6 svc count", n, 0);
    eqi("q6 act count", c.nact, 1);
    eqs("q6 trigger", c.act[0].trigger, "boot");
    eqi("q6 cmd count", c.act[0].ncmd, 2);

    // --- 用例 7：制表符分隔
    n = rc_parse("service\ts7\t/bin/v\targ1\n", &c);
    eqi("q7 count", n, 1);
    eqs("q7 name", c.svc[0].name, "s7");
    eqs("q7 args", c.svc[0].args, "arg1");

    // --- 用例 8：单引号
    n = rc_parse("service s8 /bin/u 'x y'\n", &c);
    eqi("q8 count", n, 1);
    eqs("q8 args", c.svc[0].args, "x y");

    // --- 用例 9：行尾没有换行符
    n = rc_parse("service s9 /bin/t last", &c);
    eqi("q9 count", n, 1);
    eqs("q9 path", c.svc[0].path, "/bin/t");
    eqs("q9 args", c.svc[0].args, "last");

    // --- 用例 10：.rc 里注释跟在 service 后面
    n = rc_parse("service s10 /bin/s   # trailing comment\n", &c);
    eqi("q10 count", n, 1);
    eqs("q10 path", c.svc[0].path, "/bin/s");
    eqs("q10 args(empty)", c.svc[0].args, "");

    printf("RC_EDGE total=%d fails=%d\n", total, fails);
    return fails ? 1 : 0;
}
