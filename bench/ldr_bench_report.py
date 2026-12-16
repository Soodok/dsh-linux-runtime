#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""汇总 ldr_bench.sh 的输出：每个 (变体, 维度) 取各轮中位数，并对照原生基线。

用法：python ldr_bench_report.py <日志文件> [基准变体名]

纪律（docs/benchmark.md）：
  - 任何一轮某维 *_fail != 0，该维整列标 FAIL，不给数字（不能拿失败的命令当性能）；
  - 取中位数而不是均值：模拟器/真机都会被调度和限频打出离群点。
"""
import re
import statistics
import sys
from collections import defaultdict

LINE = re.compile(r'^R(\d+)\s+(\S+)\s+(micro|spawn|wl)\s+(.*)$')
KV = re.compile(r'(\w+)=([\d.]+)')

# 输出顺序 + 中文说明
DIMS = [
    ('getpid', '未登记 syscall（getpid）'),
    ('read_zero', '未登记 fd 读（read /dev/zero 64B）'),
    ('stat', 'stat 绝对路径'),
    ('stat_dotdot', 'stat 含 ../ 的路径'),
    ('stat_miss', 'stat 不存在（ENOENT）'),
    ('access', 'faccessat X_OK'),
    ('open_read', 'open+read+close'),
    ('openat_dirfd', 'openat(dirfd, 相对名)'),
    ('fstatat_dirfd', 'fstatat(dirfd, 相对名)'),
    ('readdir', '读目录 /bin（~84 项）'),
    ('getcwd', 'getcwd'),
    ('readlink_self', 'readlink /proc/self/exe'),
    ('write', 'open(O_TRUNC)+write+close'),
    ('cpu', '纯计算（零 syscall）'),
    ('exec', 'fork+execve(/bin/true)+wait'),
    ('spawn', '宿主→进容器跑 /bin/true'),
    ('wl', '真实负载 wl.sh（每次）'),
]


def parse(path):
    data = defaultdict(lambda: defaultdict(list))   # data[variant][dim] = [ns,...]
    fails = defaultdict(lambda: defaultdict(int))
    for raw in open(path, encoding='utf-8', errors='replace'):
        m = LINE.match(raw.strip())
        if not m:
            continue
        _, variant, kind, rest = m.groups()
        kv = dict(KV.findall(rest))
        for k, v in kv.items():
            if not k.endswith('_ns'):
                continue
            dim = k[:-3]
            if kind == 'wl' and dim == 'spawn':
                dim = 'wl'
            src = 'spawn' if kind in ('spawn', 'wl') else dim
            fail = int(float(kv.get(src + '_fail', '0')))
            data[variant][dim].append(float(v))
            fails[variant][dim] += fail
    return data, fails


def fmt(ns):
    if ns >= 1e6:
        return '%.3f ms' % (ns / 1e6)
    if ns >= 1e3:
        return '%.2f µs' % (ns / 1e3)
    return '%.1f ns' % ns


def main():
    # Windows 控制台默认 cp1252/gbk，中文表头会 UnicodeEncodeError
    if hasattr(sys.stdout, 'reconfigure'):
        sys.stdout.reconfigure(encoding='utf-8')
    path = sys.argv[1]
    data, fails = parse(path)
    variants = [v for v in data if v != 'native']
    base = sys.argv[2] if len(sys.argv) > 2 else (variants[0] if variants else None)
    cols = variants + (['native'] if 'native' in data else [])
    rounds = max((len(x) for v in data.values() for x in v.values()), default=0)

    print('轮数: %d（每格为各轮中位数）\n' % rounds)
    head = '| 维度 | ' + ' | '.join(cols)
    if base and len(variants) > 1:
        head += ' | ' + ' | '.join('%s vs %s' % (v, base) for v in variants if v != base)
    if 'native' in data and base:
        head += ' | %s 相对原生' % base
    print(head + ' |')
    print('|' + '---|' * (head.count('|') - 1))
    for dim, desc in DIMS:
        row = ['%s<br><sub>%s</sub>' % (dim, desc)]
        med = {}
        for v in cols:
            xs = data[v].get(dim)
            if not xs:
                row.append('—')
                continue
            if fails[v][dim]:
                row.append('**FAIL×%d**' % fails[v][dim])
                continue
            med[v] = statistics.median(xs)
            row.append(fmt(med[v]))
        if base and len(variants) > 1:
            for v in variants:
                if v == base:
                    continue
                if v in med and base in med and med[base] > 0:
                    row.append('%+.1f%%' % ((med[v] - med[base]) / med[base] * 100))
                else:
                    row.append('—')
        if 'native' in data and base:
            if base in med and 'native' in med and med['native'] > 0:
                row.append('%.2f×' % (med[base] / med['native']))
            else:
                row.append('—')
        print('| ' + ' | '.join(row) + ' |')


if __name__ == '__main__':
    main()
