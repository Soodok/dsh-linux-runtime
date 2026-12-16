#!/system/bin/sh
# ldr_bench_setup.sh —— 在设备上准备 ldr_bench.sh 的工作目录（adb shell，shell 域即可）。
#
# 用法：sh ldr_bench_setup.sh <工作目录>
#
# 事先 adb push 到 <工作目录>：
#   alpine.tar      Alpine minirootfs（.tar.gz 也行，tar -xzf 照解）
#   ldr_bench       bench/ldr_bench.c 的设备架构静态产物（同一份同时进 rootfs）
#   wl.sh           bench/ldr_bench_wl.sh
#   symtest.sh      bench/ldr_symlink_test.sh（可选，符号链接语义差分）
#   <loader 变体>   各 loader 产物（chmod 755）
#
# 做的事：解包 rootfs，并**像 App 部署期一样把绝对软链改写成相对软链**
#   （/bin/sh -> /bin/busybox 变 ../bin/busybox）。不改写的话宿主内核按宿主根
#   解析这些链接，loader 侧的结果和真机 App 里不可比。
set -u
T="${1:?用法: $0 <工作目录（绝对路径）>}"
case "$T" in /*) ;; *) echo "工作目录必须是绝对路径"; exit 2 ;; esac
rm -rf "$T/rootfs" && mkdir -p "$T/rootfs" "$T/tmp" && cd "$T/rootfs" || exit 1
tar -xzf "$T/alpine.tar" 2>/dev/null || tar -xf "$T/alpine.tar" || { echo TAR_FAIL; exit 1; }
n=0
for l in $(find . -type l); do
  t=$(readlink "$l")
  case "$t" in
    /*) d=$(dirname "${l#./}"); up=""
        old=$IFS; IFS=/
        for c in $d; do [ "$c" = "." ] || [ -z "$c" ] || up="../$up"; done
        IFS=$old; [ -z "$up" ] && up="./"
        ln -sfn "${up}${t#/}" "$l"; n=$((n+1)) ;;
  esac
done
for f in ldr_bench wl.sh symtest.sh; do
  [ -f "$T/$f" ] && cp "$T/$f" "$T/rootfs/$f" && chmod 755 "$T/rootfs/$f"
done
chmod 755 "$T/ldr_bench" 2>/dev/null
echo "rewritten=$n files=$(find . | wc -l) release=$(cat etc/alpine-release 2>/dev/null)"
