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

cleanup() { pkill -x broker; pkill -x server; rm -f /data/local/tmp/usbinder.sock; }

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

# 6) DUMP_TRANSACTION：真实 dumpsys 把自己的输出 fd 随事务交给我们的服务（SCM_RIGHTS），
#    服务写入后 dumpsys 打印出来。注册名必须是 activity 才会被 dumpsys 选中。
cleanup
setsid ./broker </dev/null >/dev/null 2>&1 &
sleep 1
setsid env LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so ./server_aidl activity </dev/null >/dev/null 2>&1 &
sleep 2
out=$(LD_PRELOAD=/data/local/tmp/usbinder/libbinder_shim.so timeout 10 /system/bin/dumpsys activity 2>&1 | head -5)
check "dumpsys activity (fd passthrough)" "usbinder-dump-ok svc=activity" "$out"

cleanup
[ "$fail" = 0 ] && echo "ALL PASS" || echo "SOME FAILED"
exit $fail
