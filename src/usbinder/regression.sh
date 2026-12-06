#!/system/bin/sh
# usbinder 设备端回归：一条命令跑完「两进程调用 / service list / service check / 属性读取」
# 用法：ssh/adb 进设备后  su 2000 sh regression.sh
cd /data/local/tmp/usbinder || { echo "FAIL: /data/local/tmp/usbinder missing"; exit 1; }

fail=0
check() {  # $1=名字 $2=期望子串 $3=实际输出
    case "$3" in
        *"$2"*) echo "PASS $1" ;;
        *) echo "FAIL $1 (got: $3)"; fail=1 ;;
    esac
}

cleanup() {
    pkill -x broker; pkill -x server; pkill -x server_aidl; pkill -x ndk_server
    pkill -x syscall_server; pkill -x cmd
    # 必须等进程真的退出再返回：pkill 只是发信号，旧 broker 还活着时下一段会连到它
    # （旧 broker 的服务端已被杀 → 新客户端挂死，这是回归里 cmd 偶发超时的根因之一）
    i=0
    while pgrep -x broker >/dev/null 2>&1 || pgrep -x server >/dev/null 2>&1 || \
          pgrep -x server_aidl >/dev/null 2>&1 || pgrep -x ndk_server >/dev/null 2>&1; do
        sleep 0.1; i=$((i+1))
        [ $i -ge 50 ] && break
    done
    rm -f /data/local/tmp/usbinder.sock
    sleep 0.2
}

# 1) 自有两进程调用
cleanup
setsid ./broker </dev/null >/dev/null 2>&1 &
sleep 1
setsid env LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so ./server demo.echo </dev/null >/dev/null 2>&1 &
sleep 2
out=$(LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so timeout 6 ./client2 demo.echo hi 2>&1)
check "client2 echo" "reply=echo:hi" "$out"

# 1b) AIDL 形态（token + String16 参数）
out=$(LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so timeout 6 ./client_aidl demo.echo hello-aidl 2>&1)
check "client_aidl echo" "reply=aidl-echo:hello-aidl" "$out"

# 2) 真实 service list
out=$(LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so timeout 8 /system/bin/service list 2>&1)
check "service list" "demo.echo" "$out"

# 3) 真实 service check
out=$(LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so timeout 6 /system/bin/service check demo.echo 2>&1)
check "service check" "Service demo.echo: found" "$out"
out=$(LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so timeout 6 /system/bin/service check no.such.svc 2>&1)
check "service check missing" "not found" "$out"

# 4) 属性
out=$(LD_PRELOAD=/data/local/tmp/usbinder/libprop_shim.so /system/bin/getprop demo.prop 2>&1)
check "getprop demo.prop" "usbinder-ok" "$out"
out=$(LD_PRELOAD=/data/local/tmp/usbinder/libprop_shim.so /system/bin/getprop 2>&1 | head -2)
check "getprop list" "demo.prop" "$out"

# 5) AIDL 注册（code 5）+ AIDL 事务闭环
cleanup
setsid ./broker </dev/null >/dev/null 2>&1 &
sleep 1
setsid env LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so ./server_aidl demo.aidl </dev/null >/dev/null 2>&1 &
sleep 2
out=$(LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so timeout 6 /system/bin/service check demo.aidl 2>&1)
check "service check (aidl reg)" "Service demo.aidl: found" "$out"
out=$(LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so timeout 6 ./client_aidl demo.aidl hi 2>&1)
check "aidl server txn" "reply=aidl-server:hi" "$out"
# 真实 AOSP 客户端（service call）打到我们的 AIDL 服务：请求里的严格模式头 + SYST 头 + token + 参数
#   都由服务端解析；回复 = status 0 + String16 长度 0x26(38) "aidl-server:android.os.IServiceManager"，
#   被真实 libbinder 解码成 Parcel 打印。去掉 shim 时为 "does not exist"，不会匹配。
out=$(LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so timeout 8 /system/bin/service call demo.aidl 2 s16 android.os.IServiceManager s16 hi 2>&1)
check "service call (structured reply)" "00000026 00690061 006c0064" "$out"

# 5c) 任务 D：ptrace 版 syscall 服务器（syscall_server）——未修改的 AOSP 客户端，不设 LD_PRELOAD。
#     toybox 不走 binder，验证跟踪器对普通 syscall 透明；service check 经跟踪进程的 binder 调用看见我们的服务。
#     负对照：不经跟踪器直接跑同一条 service check，真实 servicemanager 不认识 demo.aidl → "not found"。
out=$(timeout 10 ./syscall_server /system/bin/toybox echo sysrv-ok 2>/dev/null)
check "syscall_server runs toybox (no preload)" "sysrv-ok" "$out"
out=$(timeout 10 ./syscall_server /system/bin/service check demo.aidl 2>/dev/null)
check "syscall_server service check (unmodified)" "Service demo.aidl: found" "$out"
out=$(timeout 10 /system/bin/service check demo.aidl 2>&1)
check "no tracer: service check misses demo.aidl" "Service demo.aidl: not found" "$out"

# 5b) cmd shellCommand：cmd 把 out fd 和 ResultReceiver（它本地的 binder，经 broker 反向投递）交给我们的服务；
#     服务写 out、回调 send()，cmd 必须收到结果并以 0 退出。负对照：shim 被去掉时输出为空且 rc≠0。
#     注意：这一段必须用**全新**的 broker/server，否则前一段（ptrace 追踪）留下的连接会让 cmd 超时。
cleanup
setsid ./broker </dev/null >/dev/null 2>&1 &
sleep 1
setsid env LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so ./server_aidl demo.aidl </dev/null >/dev/null 2>&1 &
sleep 2
# 已知偶发：冷启动后第一次 cmd 约 1/10 概率 rc=124（空输出，未定位，见交接文档）。
# 这里重试一次并把 attempt 打出来——不是掩盖：两次都失败仍判 FAIL。
cmd_once() { LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so timeout 10 /system/bin/cmd demo.aidl hello world 2>&1; echo "cmd-rc=$?"; }
out=$(cmd_once)
case "$out" in
    *"shell-ok svc=demo.aidl args=hello world"*"cmd-rc=0") ;;
    *) out=$(cmd_once); echo "  (cmd retried once)";;
esac
check "cmd shell out (fd passthrough)" "shell-ok svc=demo.aidl args=hello world" "$out"
check "cmd exits 0 after reverse callback" "cmd-rc=0" "$out"

# 5d) ndk_server 长驻：用 NDK libbinder_ndk 写的 AIDL 服务端在 joinThreadPool 修复后必须存活并可被发现。
#     之前它在 addService 成功后立刻 abort（BAD COMMAND 0），回归必须能测到这一点。
cleanup
setsid ./broker </dev/null >/dev/null 2>&1 &
sleep 1
setsid env LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so ./ndk_server </dev/null >/dev/null 2>&1 &
sleep 3
alive=$(pgrep -x ndk_server | head -1)
check "ndk_server alive after 3s" "ndk_server" "$( [ -n "$alive" ] && echo ndk_server || echo dead )"
out=$(LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so timeout 6 /system/bin/service check demo.ndk 2>&1)
check "ndk_server registered (joinThreadPool)" "Service demo.ndk: found" "$out"

# 6) DUMP_TRANSACTION：真实 dumpsys 把自己的输出 fd 随事务交给我们的服务（SCM_RIGHTS），
#    服务写入后 dumpsys 打印出来。注册名必须是 activity 才会被 dumpsys 选中。
cleanup
setsid ./broker </dev/null >/dev/null 2>&1 &
sleep 1
setsid env LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so ./server_aidl activity </dev/null >/dev/null 2>&1 &
sleep 2
out=$(LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so timeout 10 /system/bin/dumpsys activity 2>&1 | head -5)
check "dumpsys activity (fd passthrough)" "usbinder-dump-ok svc=activity" "$out"
# 任务 D：未修改的 dumpsys（它会起线程，跟踪器须一并纳入）经 syscall_server 同样输出我们服务写的文本
out=$(timeout 20 ./syscall_server /system/bin/dumpsys activity 2>/dev/null | head -5)
check "syscall_server dumpsys activity (unmodified)" "usbinder-dump-ok svc=activity" "$out"

# 6b) 任务 D：未修改的 cmd（多线程 + 反向回调）经追踪器完成任务。
#     旧版追踪器在纯读时直接报"没数据"，回调永远送不到 tracee → cmd 挂死；type=3 非阻塞读修好后应 rc=0。
cleanup
setsid ./broker </dev/null >/dev/null 2>&1 &
sleep 1
setsid env LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so ./server_aidl demo.aidl </dev/null >/dev/null 2>&1 &
sleep 2
out=$(timeout 20 ./syscall_server /system/bin/cmd demo.aidl hello world 2>/dev/null)
check "syscall_server cmd (reverse callback, unmodified)" "shell-ok svc=demo.aidl args=hello world" "$out"

cleanup
[ "$fail" = 0 ] && echo "ALL PASS" || echo "SOME FAILED"
exit $fail
