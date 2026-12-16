#!/bin/sh
# ldr_dirfd_test.sh —— 在 guest 里建 dirfd_test 的夹具，然后跑 /dirfd_test。
#
# 用法（设备上，新旧 loader 各一遍再 diff）：
#   $L $T/rootfs <interp> /bin/sh /ldr_dirfd_test.sh 3< /data/local/tmp > out_$L.txt 2>&1
W=/tmp/dt
rm -rf $W; mkdir -p $W/d/sub; cd $W
echo data > f; echo sub > d/sub/g
ln -s f rel                     # 相对目标
ln -s /tmp/dt/f abs             # 绝对目标（loader 创建时会改写成相对）
ln -s d dl                      # 目录链接（作中间段）
ln -s missing dang              # 悬空
ln -s ../../../../../etc/os-release esc   # .. 越界，夹到 guest /
ln -s /system/build.prop hostesc          # 宿主路径：guest 里必须不存在
ln -s loop2 loop1; ln -s loop1 loop2
ln -s sub d/subl                # 中间段在子目录里是链接
/dirfd_test
cd /; rm -rf $W
