#!/system/bin/sh
# ldr_bench.sh —— 在设备上对一个或多个 loader 变体做交替轮次基准（docs/benchmark.md 纪律 5）。
#
# 用法（adb shell，shell 域即可，不需要 root）：
#   sh ldr_bench.sh <工作目录> <轮数> <scale> <loader1> [loader2 ...]
#
# 工作目录约定（见 bench/ldr_bench_setup.sh）：
#   $T/rootfs            已解包、绝对软链已改相对的 Alpine rootfs
#   $T/rootfs/ldr_bench  基准程序（无 libc 静态 ELF）
#   $T/rootfs/wl.sh      真实负载脚本
#
# 每轮输出：
#   R<轮> <变体> micro  <bench 各维 key=value>
#   R<轮> <变体> spawn  进入容器跑 /bin/true 的端到端耗时
#   R<轮> <变体> wl     真实负载（find + cat + ls -lR + 50 次 exec）
#   R<轮> native micro  同一程序在宿主原生跑的基线
# 汇总用 bench/ldr_bench_report.py。
#
# ★rootfs 用绝对路径：2026-12-16 之前的 loader 拿参数原文剥前缀做宿主→guest
#   映射，相对路径会让 getcwd 漏出宿主路径、cd 之后的 exec 报「rootfs 重开失败」。
#   新 loader 已用 /proc/self/fd 反查规范路径，但要和旧产物 A/B 就必须给绝对路径。
set -u
T="${1:?workdir}"; ROUNDS="${2:-3}"; SCALE="${3:-1}"; shift 3
F="$T/rootfs"
I=/lib/ld-musl-x86_64.so.1
[ "$(uname -m)" = "aarch64" ] && I=/lib/ld-musl-aarch64.so.1
B="$T/ldr_bench"
case "$F" in /*) ;; *) echo "workdir must be absolute"; exit 2 ;; esac
# 前置检查：任何一项不可执行都会让某一列静默变空，宁可直接失败
for x in "$B" "$F/ldr_bench" "$@"; do
  [ -x "$x" ] || { echo "not executable: $x (adb push 之后记得 chmod 755)"; exit 2; }
done
[ -f "$F/wl.sh" ] || { echo "missing $F/wl.sh"; exit 2; }

r=1
while [ "$r" -le "$ROUNDS" ]; do
  for L in "$@"; do
    tag=$(basename "$L")
    echo "R$r $tag micro $("$L" "$F" "$I" /ldr_bench bench "$SCALE" "" /bin/true | tr '\n' ' ')"
    echo "R$r $tag spawn $("$B" spawn $((200 * SCALE)) "$L" "$F" "$I" /bin/true | tr '\n' ' ')"
    echo "R$r $tag wl $("$B" spawn $((5 * SCALE)) "$L" "$F" "$I" /bin/sh /wl.sh | tr '\n' ' ')"
  done
  echo "R$r native micro $("$B" bench "$SCALE" "$F" /system/bin/true | tr '\n' ' ')"
  r=$((r + 1))
done
