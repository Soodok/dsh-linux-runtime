#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""dshgui vm-exec 的串口文本回路探针（宿主可跑，不需要真 QEMU）。

被测对象：scripts/dshgui.sh 的 cmd_vm_exec / vm_strip_ansi / cmd_vm_log
判据：
  V1 没有状态文件        → exit 4（未启动）
  V2 旧格式状态(pid:port) → exit 3，并提示重新 vm-start
  V3 正常回包            → 只输出命令结果，去掉回显行、marker、ANSI、CR
  V4 guest 没回 marker   → exit 7，并给出 inittab 提示
  V5 空命令              → exit 1（用法错误）
  V6 vm-log 无日志文件    → exit 3
  V7 vm-log 正常          → 打印最后 n 行
负对照：
  V3b 把 marker 从回包里去掉（模拟"读不到结束符"），必须转红为 exit 7
"""
import os, subprocess, sys, tempfile, textwrap

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SH = os.path.join(REPO, "scripts", "dshgui.sh")
PASS = 0
FAIL = 0

def check(name, cond, detail=""):
    cond = bool(cond)
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  PASS  " + name)
    else:
        FAIL += 1
        print("  FAIL  " + name + ("  <<< " + detail if detail else ""))

def run(env, args):
    # 必须显式 utf-8：Windows 默认按 GBK 解码，中文 stderr 会直接抛 UnicodeDecodeError
    return subprocess.run(["sh", SH] + args, env=env, capture_output=True,
                          encoding="utf-8", errors="replace", timeout=60)

def stub_dir(emit_marker=True, banner="Linux guest 6.6.0 #1 SMP aarch64 GNU/Linux"):
    """假 nc：真读 stdin，回显第一行命令，输出带 ANSI/CR 的横幅，再回 marker。

    为什么必须"读 stdin 再回显 marker"：vm-exec 的 marker 是每次运行现生成的
    （__DSH_EOF_<pid>_<ts>__），写死的假回包永远对不上，只会得到 exit 7。
    """
    d = tempfile.mkdtemp(prefix="dshguiprobe-")
    nc = os.path.join(d, "nc")
    body = """#!/bin/sh
data=$(cat)
cmd=$(printf '%s\\n' "$data" | head -1)
marker=$(printf '%s\\n' "$data" | sed -n 's/^echo //p' | head -1)
printf '%s\\r\\n' "$cmd"
printf '\\033[1;32m__BANNER__\\033[0m\\r\\n'
if [ "__EMIT__" = "1" ] && [ -n "$marker" ]; then printf '%s\\r\\n' "$marker"; fi
"""
    body = body.replace("__BANNER__", banner).replace("__EMIT__", "1" if emit_marker else "0")
    with open(nc, "w", encoding="utf-8") as f:
        f.write(body)
    os.chmod(nc, 0o755)
    return d

def base_env(stub, state):
    env = dict(os.environ)
    env["PATH"] = stub + os.pathsep + env.get("PATH", "")
    env["DSH_VM_STATE"] = state
    env["DSH_VM_LOG"] = os.path.join(os.path.dirname(state), "vm.log")
    env["PYTHONIOENCODING"] = "utf-8"
    env["LANG"] = "C.UTF-8"
    return env

def main():
    tmp = tempfile.mkdtemp(prefix="dshguiprobe-state-")
    # 必须用 sh 起 sleeper：MSYS 的 kill -0 只认 MSYS pid，
    # 直接用 Windows 进程的 pid 会永远判"进程不在"，导致整组假红。
    spid = int(subprocess.check_output(
        ["sh", "-c", "sleep 120 >/dev/null 2>&1 & echo $!"], text=True).strip())
    class _S:
        pid = spid
        def kill(self): subprocess.run(["sh", "-c", "kill -9 %d 2>/dev/null" % spid])
    sleeper = _S()
    try:
        # V1: 无状态文件
        state = os.path.join(tmp, "none.state")
        stub = stub_dir()
        r = run(base_env(stub, state), ["vm-exec", "uname", "-a"])
        check("V1 未启动 → exit 4", r.returncode == 4, "rc=%d err=%s" % (r.returncode, r.stderr.strip()[:80]))

        # V2: 旧格式 pid:port（没有串口段）
        state2 = os.path.join(tmp, "old.state")
        with open(state2, "w") as f:
            f.write("%d:4492\n" % sleeper.pid)
        r = run(base_env(stub, state2), ["vm-exec", "uname", "-a"])
        check("V2 旧状态无串口 → exit 3", r.returncode == 3, "rc=%d" % r.returncode)
        check("V2 明确说没串口", "串口" in (r.stderr or ""), (r.stderr or "").strip()[:80])

        # V3: 正常回包（含回显、CR、ANSI 颜色、marker）
        state3 = os.path.join(tmp, "good.state")
        with open(state3, "w") as f:
            f.write("%d:4492:4599\n" % sleeper.pid)
        stub3 = stub_dir()
        r = run(base_env(stub3, state3), ["vm-exec", "uname", "-a"])
        out = r.stdout
        ok = r.returncode == 0
        check("V3 exit 0", ok, "rc=%d err=%s" % (r.returncode, r.stderr.strip()[:80]))
        # 下面几条必须挂在 ok 上：否则空输出会让"不含回显/不含 marker"假绿
        check("V3 输出含 Linux 行", ok and "Linux guest 6.6.0" in out, repr(out[:120]))
        check("V3 去掉回显行", ok and "uname -a" not in out, repr(out[:120]))
        check("V3 去掉 marker", ok and "DSH_EOF" not in out, repr(out[:120]))
        check("V3 去掉 ANSI", ok and "\x1b[" not in out, repr(out[:120]))
        check("V3 去掉 CR", ok and "\r" not in out, repr(out[:120]))

        # V3b 负对照：回包里没有 marker → 必须 exit 7
        stub3b = stub_dir(emit_marker=False)
        r = run(base_env(stub3b, state3), ["vm-exec", "uname", "-a"])
        check("V3b 无 marker → exit 7（负对照）", r.returncode == 7, "rc=%d" % r.returncode)

        # V4: marker 缺失时的提示内容
        check("V4 提示 inittab", "inittab" in (r.stderr or ""), (r.stderr or "").strip()[:100])

        # V5: 空命令
        r = run(base_env(stub3, state3), ["vm-exec"])
        check("V5 空命令 → exit 1", r.returncode == 1, "rc=%d" % r.returncode)

        # V8: qemu 二进制按宿主架构推导；DSH_VM_QEMU 覆盖生效且缺失时明确报名字
        env8 = base_env(stub, state)
        env8["DSH_VM_QEMU"] = "qemu-system-nonexistent"
        r = run(env8, ["vm-start"])
        check("V8 缺 qemu → exit 2", r.returncode == 2, "rc=%d err=%s" % (r.returncode, (r.stderr or "").strip()[:80]))
        check("V8 报出二进制名", "qemu-system-nonexistent" in (r.stderr or ""), (r.stderr or "").strip()[:80])

        # V9: 通用 guest 参数（--kernel/--initrd/--append/--disk）必须原样落到 qemu argv
        #     用假 qemu 记录 argv：这是"拼参数"这一层唯一能离线验证的地方。
        argsfile = os.path.join(tmp, "qemu-args.txt")
        qdir = tempfile.mkdtemp(prefix="dshguiprobe-qemu-")
        qemu = os.path.join(qdir, "qemu-system-stub")
        with open(qemu, "w", encoding="utf-8") as f:
            f.write("#!/bin/sh\nprintf '%s\\n' \"$@\" > '" + argsfile + "'\nsleep 60\n")
        os.chmod(qemu, 0o755)
        env9 = base_env(stub, os.path.join(tmp, "boot.state"))
        env9["DSH_VM_QEMU"] = qemu
        env9["DSH_VM_MON"] = "4591"
        env9["DSH_VM_SER"] = "4592"
        r = run(env9, ["vm-start", "--kernel", "/tmp/vmlinuz-lts", "--initrd", "/tmp/initrd.img",
                       "--append", "console=ttyS0,115200 root=/dev/vda rw", "--disk", "/tmp/guest.img"])
        argv = ""
        if os.path.exists(argsfile):
            argv = open(argsfile, encoding="utf-8", errors="replace").read()
        check("V9 exit 0", r.returncode == 0, "rc=%d err=%s" % (r.returncode, (r.stderr or "").strip()[:80]))
        check("V9 argv 带 -kernel", "-kernel" in argv, argv[:120])
        check("V9 argv 带 --append 原文（含空格不被切词）",
              "console=ttyS0,115200 root=/dev/vda rw" in argv, argv[:200])
        check("V9 argv 带 virtio-blk 盘", "virtio-blk-pci" in argv and "/tmp/guest.img" in argv, argv[:200])
        check("V9 argv 带串口", "tcp:127.0.0.1:4592" in argv, argv[:200])
        # 清理 stub qemu
        subprocess.run(["sh", "-c", "kill -9 $(cat '" + os.path.join(tmp, "boot.state") + "' 2>/dev/null | cut -d: -f1) 2>/dev/null"])

        # V6: vm-log 无文件
        env6 = base_env(stub, state3)
        env6["DSH_VM_LOG"] = os.path.join(tmp, "nope.log")
        r = run(env6, ["vm-log"])
        check("V6 无日志 → exit 3", r.returncode == 3, "rc=%d" % r.returncode)

        # V7: vm-log 正常
        logp = os.path.join(tmp, "vm.log")
        with open(logp, "w") as f:
            f.write("line1\nline2\nline3\n")
        r = run(base_env(stub, state3), ["vm-log", "2"])
        check("V7 打印末 2 行", r.stdout.strip().splitlines() == ["line2", "line3"], repr(r.stdout))

    finally:
        sleeper.kill()
    print()
    print("%d passed, %d failed" % (PASS, FAIL))
    return 0 if FAIL == 0 else 1

if __name__ == "__main__":
    sys.exit(main())
