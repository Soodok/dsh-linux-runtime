#!/system/bin/sh
# 真实服务矩阵（M1）：drmserver 注册 → 真实客户端可见 → 杀进程后注册清理
# 用法：sh matrix.sh [negative]
#   negative：**故意不加载 shim**，走真实系统 servicemanager，用来证明判据能转红
cd /data/local/tmp/usbinder || exit 1
export USBINDER_SOCK=/data/local/tmp/usbinder/usbinder.sock
mode="${1:-}"
pass=0; fail=0
chk() {
    case "$3" in
        *"$2"*) echo "PASS $1"; pass=$((pass+1));;
        *) echo "FAIL $1 (got: $3)"; fail=$((fail+1));;
    esac
}
cleanup() {
    pkill -x broker; pkill -x drmserver
    i=0
    while pgrep -x broker >/dev/null 2>&1 && [ $i -lt 30 ]; do sleep 0.1; i=$((i+1)); done
    rm -f usbinder.sock
}
cleanup
if [ "$mode" = "demo" ]; then
    # 演示/录屏用：把每一步命令也打出来，方便对着看
    set -x
    ./broker </dev/null >/dev/null 2>&1 &
    sleep 1
    LD_PRELOAD=./libbinder_shim.so /system/bin/drmserver </dev/null >/dev/null 2>&1 &
    sleep 2
    LD_PRELOAD=./libbinder_shim.so /system/bin/service list
    LD_PRELOAD=./libbinder_shim.so /system/bin/service check drm.drmManager
    set +x
    cleanup
    exit 0
fi

if [ "$mode" = "negative" ]; then
    # 负对照：不加载 shim，客户端会直接问真实系统 servicemanager（那里有 287 个服务）
    out=$(timeout 8 /system/bin/service list 2>&1)
    chk "negative: real system has many services (so our 1-service list is discriminating)" "Found 2" "$out"
    # 负对照：不加载 shim 时 UB_FAKE_UID 不该生效（证明 uid 合成是我们做的，不是系统给的）
    out=$(UB_FAKE_UID=10123 /system/bin/toybox id 2>&1)
    chk "negative: fake uid needs shim" "uid=0" "$out"
    echo "pass=$pass fail=$fail"
    [ $fail -eq 0 ] && echo NEGATIVE_CONTROL_OK || echo NEGATIVE_CONTROL_BAD
    exit 0
fi

./broker </dev/null >broker_matrix.log 2>&1 &
sleep 1
LD_PRELOAD=./libbinder_shim.so /system/bin/drmserver </dev/null >/dev/null 2>&1 &
sleep 2
# 判据 1：broker 自己的日志（唯一证据，真实系统不会有这行）
chk "drmserver registered (broker log)" "addService drm.drmManager -> handle 1" "$(cat broker_matrix.log)"
# 判据 2：真实客户端看到的是**我们这一个**服务（不是真实系统的 287 个）
out=$(LD_PRELOAD=./libbinder_shim.so timeout 8 /system/bin/service list 2>&1)
chk "service list is ours (exactly 1)" "Found 1 services" "$out"
chk "service list shows drmserver" "drm.drmManager" "$out"
# 判据 3：不存在的服务要报 not found（check 的 nullable-binder 语义）
out=$(LD_PRELOAD=./libbinder_shim.so timeout 8 /system/bin/service check no.such.service 2>&1)
chk "missing service is not found" "Service no.such.service: not found" "$out"
# 判据 3b：ptrace 追踪器下，真实客户端（不设 LD_PRELOAD）也走我们的 broker
if [ -x ./syscall_server ]; then
    out=$(timeout 20 ./syscall_server /system/bin/service list 2>/dev/null)
    chk "tracer list is ours (no preload)" "Found 1 services" "$out"
    chk "tracer list shows drmserver" "drm.drmManager" "$out"
fi
# 判据 4：杀进程后注册被清理（真实系统里该服务仍在 → 这条能区分）
pkill -x drmserver
sleep 1
out=$(LD_PRELOAD=./libbinder_shim.so timeout 8 /system/bin/service check drm.drmManager 2>&1)
chk "registration dropped after crash" "Service drm.drmManager: not found" "$out"
# ---- M2：文件视图（guest 树存在时才有意义）----
if [ -e /data/local/tmp/guest/system ]; then
    out=$(LD_PRELOAD=./libbinder_shim.so /system/bin/toybox ls /system/bin 2>/dev/null | wc -l)
    chk "M2: ls /system/bin has entries" "4" "$(echo "$out" | cut -c1)"
    out=$(LD_PRELOAD=./libbinder_shim.so /system/bin/toybox stat -c '%s %n' /system/build.prop 2>&1)
    chk "M2: stat /system/build.prop" "/system/build.prop" "$out"
    out=$(LD_PRELOAD=./libbinder_shim.so /system/bin/toybox touch /system/zz 2>&1)
    chk "M2: write /system is EROFS" "Read-only file system" "$out"
    out=$(UB_FAKE_UID=10123 LD_PRELOAD=./libbinder_shim.so /system/bin/toybox id 2>&1)
    chk "M2: fake uid" "uid=10123" "$out"
    out=$(UB_FAKE_LABEL=u:r:shell:s0 LD_PRELOAD=./libbinder_shim.so /system/bin/toybox cat /proc/self/attr/current 2>&1)
    chk "M2: fake selinux label" "u:r:shell:s0" "$out"
fi

cleanup
echo "pass=$pass fail=$fail"
[ $fail -eq 0 ] && echo MATRIX_PASS || echo MATRIX_FAIL
