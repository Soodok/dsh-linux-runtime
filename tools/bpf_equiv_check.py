#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""两棵 cBPF 树的穷举等价性检查 + 内核位图缓存可命中率统计。

用法：python bpf_equiv_check.py <旧树.inc> <新树.inc> <aarch64|x86_64>

为什么单独写：verify_bpf_semantics.py 是「抽样断言」（若干登记号 + 若干未登记号 +
openat 一条桩 IP）。重排序言（把 IP 豁免挪到 TRAP 出口）这类结构性改动，需要
证明**每一个**输入组合的判决都不变：
    nr ∈ [0, 1024) × IP ∈ {loader 桩, 其他} × clone 参数形状 ∈ {普通 fork, vfork, posix_spawn 形, 高位非零}

第二个输出是「可缓存号数」：路径上只读 arch/nr 且判 ALLOW 的号。内核 5.11+
（seccomp_cache_prepare）会把这些号放进位图，之后直接放行、不再执行 BPF。
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import verify_bpf_semantics as V   # noqa: E402

STUB = (0x1111, V.LOADER_BASE_HI)
OTHER = (0x1111, 0x5678)
CLONE_SHAPES = [            # (arg0 flags, arg1_lo, arg1_hi)
    (17, 0, 0),             # fork：SIGCHLD
    (0x4111, 0, 0),         # vfork：CLONE_VM|CLONE_VFORK|SIGCHLD
    (0x4111, 0x1000, 0),    # posix_spawn 形：带子栈
    (0x4111, 0, 1),         # 子栈高 32 位非零
]


def _trace(ins, nr, arch):
    """与 V.simulate 相同的执行语义，只额外记录读过哪些字段。"""
    import re
    seen = set()
    i, acc, guard = 0, 0, 0
    while i < len(ins):
        guard += 1
        if guard > 10000:
            break
        line = ins[i]
        if 'BPF_RET' in line:
            break
        if 'BPF_JA' in line:
            i = i + 1 + int(line.rsplit(',', 1)[1].rstrip(')'))
            continue
        m = re.search(r'BPF_(JGT|JEQ|JGE)\|BPF_K, (.+?), (\d+), (\d+)\)', line)
        if not m:
            if 'BPF_LD' in line:
                if 'arch' in line:
                    seen.add('arch'); acc = V.AUDIT[arch]
                elif 'instruction_pointer' in line:
                    seen.add('ip'); acc = OTHER[1]
                elif 'args' in line:
                    seen.add('args'); acc = 0
                else:
                    seen.add('nr'); acc = nr
            elif 'BPF_ALU' in line and '0x4000' in line:
                acc &= V.CLONE_VFORK
            i += 1
            continue
        op, kk = m.group(1), m.group(2).strip()
        jt, jf = int(m.group(3)), int(m.group(4))
        if kk.startswith('SYS_'):
            v = V.gen.NR_NAMES[kk[4:]]
        elif kk == 'LOADER_BASE_HI':
            v = V.LOADER_BASE_HI
        elif kk.startswith('AUDIT_ARCH_'):
            v = V.AUDIT[arch]
        elif kk.startswith('0x'):
            v = int(kk, 16)
        else:
            v = int(kk)
        a, c = acc & 0xFFFFFFFF, v & 0xFFFFFFFF
        go = a > c if op == 'JGT' else (a >= c if op == 'JGE' else a == c)
        i = i + 1 + (jt if go else jf)
    return seen


def main():
    if hasattr(sys.stdout, 'reconfigure'):
        sys.stdout.reconfigure(encoding='utf-8')
    old_p, new_p, arch = sys.argv[1], sys.argv[2], sys.argv[3]
    # 编号表按目标架构加载（与 verify_bpf_semantics.main 一致：填充 gen.NR_NAMES）
    V.gen.load_numbers(arch)
    old, new = V.parse(old_p), V.parse(new_p)

    diffs, total = [], 0
    for nr in range(1024):
        for ip in (STUB, OTHER):
            for a0, lo, hi in CLONE_SHAPES:
                total += 1
                ro = V.simulate(old, nr, a0, lo, hi, ip=ip, arch=arch)
                rn = V.simulate(new, nr, a0, lo, hi, ip=ip, arch=arch)
                if ro != rn:
                    diffs.append((nr, 'stub' if ip is STUB else 'other', hex(a0), lo, hi, ro, rn))
    print('%s: 穷举 %d 个输入组合，判决不同 %d 个' % (arch, total, len(diffs)))
    for d in diffs[:20]:
        print('  DIFF nr=%d ip=%s a0=%s lo=%d hi=%d  old=%s new=%s' % d)

    for name, tree in (('旧', old), ('新', new)):
        cacheable = 0
        allow = 0
        for nr in range(1024):
            if V.simulate(tree, nr, 0, ip=OTHER, arch=arch) != 'ALLOW':
                continue
            allow += 1
            if _trace(tree, nr, arch) <= {'arch', 'nr'}:
                cacheable += 1
        print('  %s树：放行号 %d 个，其中可进内核位图缓存 %d 个' % (name, allow, cacheable))
    sys.exit(1 if diffs else 0)


if __name__ == '__main__':
    main()
