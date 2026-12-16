#!/bin/sh
# 真实负载：容器内一次典型 shell 活动的缩影（目录遍历、读小文件、长列表、反复 exec）。
# 放进 rootfs 作为 /wl.sh，由 ldr_bench.sh 经 loader 执行；退出码必须为 0。
set -e
find / -xdev > /dev/null 2>&1 || true
for f in /etc/*; do [ -f "$f" ] && cat "$f" > /dev/null; done
ls -lR /usr /lib > /dev/null
i=0
while [ "$i" -lt 50 ]; do /bin/true; i=$((i + 1)); done
exit 0
