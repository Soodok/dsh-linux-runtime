#!/bin/sh
# ldr_symlink_test.sh —— 容器内符号链接 / 路径语义差分测试（在 guest 里跑）。
#
# 用法（设备上）：
#   for L in ldr_old ldr_new; do
#     $T/$L $T/rootfs /lib/ld-musl-x86_64.so.1 /bin/sh /symtest.sh $L 2>&1 \
#       | sed s/$L/X/g > $T/sym_$L.txt
#   done; diff $T/sym_ldr_old.txt $T/sym_ldr_new.txt
#
# 期望：每一行都和真 Linux 一致（lstat 看链接本身、stat/open 跟随、末尾 / 强制
# 跟随、悬空/环链接可 ls -l 可 rm、绝对目标按 guest 根、.. 夹到 /、指向宿主路径
# 的链接打不开）。diff 只应出现时间戳差异，或你**有意**修正的语义。
# 符号链接语义差分测试：同一脚本分别在两个 loader 下跑，输出逐行比对
W=/tmp/st_$1; rm -rf $W; mkdir $W; cd $W
mkdir -p d/sub; echo data > d/f; echo sub > d/sub/g
ln -s $W/d/f absf          # 绝对目标
ln -s d/f relf                  # 相对目标
ln -s missing dang              # 悬空
ln -s absf chain                # 链
ln -s d dl                      # 目录链接
ln -s /system/build.prop esc1   # 宿主路径（rootfs 内不存在）→ 必须失败
ln -s ../../../../../../etc/os-release esc2  # .. 越界夹到 /
ln -s loop1 loop2; ln -s loop2 loop1
t() { printf '%-28s' "$*"; out=$("$@" 2>&1); echo "rc=$? $(echo "$out" | head -1 | cut -c1-60)"; }
for p in absf relf dang chain dl dl/sub/g esc1 esc2 loop1 d/f; do
  t cat $p; t stat -c '%F %s' $p; t stat -L -c '%F %s' $p; t readlink $p; t test -e $p; t test -L $p; t ls -ld $p
done
t ls dl/; t ls -l dl/sub
echo new > dang; t cat missing                 # O_CREAT 穿过悬空链接创建目标
t sh -c 'echo x > relf; cat d/f'               # O_TRUNC 穿过链接
t sh -c 'cd dl/sub && pwd && cat g'
t sh -c 'mkdir dl/new && ls d'
t sh -c 'rm chain && ls'
t head -1 esc2
t sh -c 'find $W | sort | tr "\n" " "'
t sh -c 'find -L $W -type f 2>/dev/null | sort | tr "\n" " "'
t ls -l absf dang
t readlink -f chain
t rm dang
t rm loop1 loop2
t sh -c 'rm -rf dl && test -d d && echo d-kept'
t sh -c 'ls | tr "\n" " "'
cd /; rm -rf $W; t test -e $W
W=/tmp/st2_$1; mkdir -p $W/d; cd $W; echo q > d/f; ln -s d dl; ln -s d/f fl
t ls dl/; t ls -ld dl/; t stat -c %F dl/; t stat -c %F dl; t cat dl/f; t cat fl/; t ls -d dl/.
t sh -c 'cd dl/ && pwd'; t sh -c 'for f in dl/*; do echo $f; done'; t find dl/ -type f; t test -d dl/
cd /; rm -rf $W; t test -e $W
