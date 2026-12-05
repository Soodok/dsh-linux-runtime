#!/bin/sh
# dshgui —— 容器内 GUI 环境的统一入口（给 AI 用的 API）
#
# 设计意图：AI 在容器里编译完软件后，需要「看得见 + 点得动」。
# 这个脚本把 Xvfb / 窗口管理 / 抓屏 / 输入注入收成几个幂等子命令，
# AI 只要记 dshgui capture / click / type 三件套即可完成功能实测。
#
# 用法：
#   dshgui start [WxHxD]      起 Xvfb（默认 800x600x24，display :99）
#   dshgui stop               关掉 Xvfb 与所有 X 客户端
#   dshgui run <cmd...>       在 :99 上后台跑一个 GUI 程序
#   dshgui capture [out.png]  抓整屏 → PNG（默认 /tmp/dshgui.png）
#   dshgui windows            列出可见窗口（含 pid / 几何）
#   dshgui focus <wid>        强制把输入焦点给该窗口
#   dshgui click <x> <y> [n]  鼠标移到 (x,y) 并点左键 n 次（默认 1）
#   dshgui type <text>        注入文本
#   dshgui key <keysym>       注入按键（如 Return / ctrl+c）
#
# —— 虚拟机（QEMU）系列：把「手机里跑模拟器」也纳进同一个入口 ——
#   dshgui demo-list              列出可演示的图形软件（已装/未装）
#   dshgui demo <name>            启动一个真实的图形界面软件
#   dshgui vm-start [--iso X] [--mem 768] [--vga std]
#                             启动 QEMU 虚拟机（默认 linux-lts + bochs DRM）
#   dshgui vm-stop            关掉虚拟机
#   dshgui vm-status          是否在跑 + monitor 端口 + 当前分辨率
#   dshgui vm-capture [out]   抓虚拟机整屏 → PNG（默认 /tmp/dshvm.png）
#   dshgui vm-key <k...>      注入按键（如 vm-key h e l l o）
#   dshgui vm-click <x> <y>   注入鼠标点击
#   dshgui vm-type <text>     注入文本（逐字符转 sendkey）
#   dshgui vm-log [n]         读 QEMU 进程日志（最后 n 行，默认 40）
#   dshgui vm-exec <cmd...>   在 guest 里执行一条命令并把文本读回来（走串口）
#   dshgui vm-console         连到 guest 串口控制台（交互；Ctrl-] 退出）
#
# ※ 虚拟机与 X11 是两套独立环境：vm-* 不需要 dshgui start，可同时使用。
#
# ※ vm-exec / vm-console 的前提：guest 在 ttyS0 上有 getty 或 shell。
#   Alpine guest 的 /etc/inittab 里要有：
#     ttyS0::respawn:/sbin/getty -L 115200 ttyS0 vt100
#   内核 cmdline 要有 console=ttyS0,115200（vm-start 已默认带上）。
#
# 环境变量：
#   DSH_DISPLAY  默认 :99
#   DSH_OUTDIR   抓屏目录（容器内路径），默认 /tmp
#   DSH_VM_MON   虚拟机 monitor 首选端口（默认 4492，占用则顺延）
#
# 退出码：0 成功；1 用法错误；2 GUI 未启动；3 操作失败；4 虚拟机未启动

set -u

DISPLAY_ID="${DSH_DISPLAY:-:99}"
OUTDIR="${DSH_OUTDIR:-/tmp}"
SIZE_DEFAULT="800x600x24"

have_bin() { command -v "$1" >/dev/null 2>&1; }

need_gui() {
    if ! have_bin xdotool; then
        echo "dshgui: 缺少 xdotool（apk add xdotool）" >&2
        exit 2
    fi
    if ! DISPLAY="$DISPLAY_ID" xdotool getdisplaygeometry >/dev/null 2>&1; then
        echo "dshgui: $DISPLAY_ID 上没有 X 服务器（先跑 dshgui start）" >&2
        exit 2
    fi
}

cmd_start() {
    size="${1:-$SIZE_DEFAULT}"
    if DISPLAY="$DISPLAY_ID" xdotool getdisplaygeometry >/dev/null 2>&1; then
        echo "already-running $DISPLAY_ID"
        DISPLAY="$DISPLAY_ID" xdotool getdisplaygeometry
        return 0
    fi
    have_bin Xvfb || { echo "dshgui: 缺少 Xvfb（apk add xvfb）" >&2; exit 2; }
    # -nolock：Android 的 SELinux 禁止在 app_data_file 上建 hardlink，
    # X 服务器默认会把 /tmp/.X<n>-lock 做 link(2)，实测必失败
    # （Fatal server error: Linking lock file in place failed: Permission denied）。
    Xvfb "$DISPLAY_ID" -screen 0 "$size" -nolock >/tmp/dshgui-xvfb.log 2>&1 &
    # 等 socket 出现，最多 10 秒
    i=0
    while [ $i -lt 100 ]; do
        if DISPLAY="$DISPLAY_ID" xdotool getdisplaygeometry >/dev/null 2>&1; then
            echo "started $DISPLAY_ID $size"
            DISPLAY="$DISPLAY_ID" xdotool getdisplaygeometry
            return 0
        fi
        sleep 0.1
        i=$((i + 1))
    done
    echo "dshgui: Xvfb 起不来，日志：" >&2
    tail -20 /tmp/dshgui-xvfb.log >&2 2>/dev/null
    exit 3
}

cmd_stop() {
    pkill -f "Xvfb $DISPLAY_ID" 2>/dev/null
    pkill -f xterm 2>/dev/null
    pkill -f xeyes 2>/dev/null
    rm -f /tmp/.X11-unix/X"${DISPLAY_ID#:}" 2>/dev/null
    echo "stopped $DISPLAY_ID"
}

cmd_run() {
    [ $# -gt 0 ] || { echo "dshgui run: 需要命令" >&2; exit 1; }
    need_gui
    DISPLAY="$DISPLAY_ID" "$@" >/tmp/dshgui-run.log 2>&1 &
    echo "spawned pid=$! log=/tmp/dshgui-run.log"
}

cmd_capture() {
    out="${1:-$OUTDIR/dshgui.png}"
    need_gui
    have_bin xwd || { echo "dshgui: 缺少 xwd（apk add xwd）" >&2; exit 2; }
    xwd_file="${out%.png}.xwd"
    DISPLAY="$DISPLAY_ID" xwd -root -out "$xwd_file" 2>/dev/null || {
        echo "dshgui: xwd 抓屏失败" >&2; exit 3; }
    if have_bin magick; then
        magick "$xwd_file" "$out" 2>/dev/null
    elif have_bin convert; then
        convert "$xwd_file" "$out" 2>/dev/null
    else
        # 没有 imagemagick 就保留 xwd（调用方自己转）
        echo "dshgui: 无 imagemagick，已保留 $xwd_file"
        rm -f "$out"
        echo "$xwd_file"
        return 0
    fi
    rm -f "$xwd_file"
    if [ -s "$out" ]; then
        echo "captured $out $(wc -c <"$out") bytes"
    else
        echo "dshgui: 抓屏产物为空" >&2; exit 3
    fi
}

cmd_windows() {
    need_gui
    for w in $(DISPLAY="$DISPLAY_ID" xdotool search --onlyvisible --name . 2>/dev/null); do
        name=$(DISPLAY="$DISPLAY_ID" xdotool getwindowname "$w" 2>/dev/null)
        pid=$(DISPLAY="$DISPLAY_ID" xdotool getwindowpid "$w" 2>/dev/null)
        geo=$(DISPLAY="$DISPLAY_ID" xdotool getwindowgeometry --shell "$w" 2>/dev/null |
              tr '\n' ' ')
        echo "WID=$w pid=${pid:-?} name=[$name] $geo"
    done
}

cmd_focus() {
    [ $# -ge 1 ] || { echo "dshgui focus: 需要窗口 id" >&2; exit 1; }
    need_gui
    # Xvfb 没有窗口管理器，_NET_ACTIVE_WINDOW 不存在，windowactivate 会报错，
    # 只有 windowfocus 能真正把键盘焦点挪过去（实测不 focus 的话 type 全被丢弃）。
    DISPLAY="$DISPLAY_ID" xdotool windowfocus --sync "$1" 2>/dev/null || {
        echo "dshgui: focus $1 失败" >&2; exit 3; }
    echo "focused $1 (now=$(
        DISPLAY="$DISPLAY_ID" xdotool getwindowfocus 2>/dev/null))"
}

cmd_click() {
    [ $# -ge 2 ] || { echo "dshgui click: 需要 x y [次数]" >&2; exit 1; }
    need_gui
    n="${3:-1}"
    DISPLAY="$DISPLAY_ID" xdotool mousemove "$1" "$2" 2>/dev/null || exit 3
    # 点窗口主体，否则无 WM 环境下事件可能投给根窗口
    i=0
    while [ $i -lt "$n" ]; do
        DISPLAY="$DISPLAY_ID" xdotool click 1 2>/dev/null || exit 3
        i=$((i + 1))
    done
    echo "clicked $1,$2 x$n"
}

cmd_type() {
    [ $# -ge 1 ] || { echo "dshgui type: 需要文本" >&2; exit 1; }
    need_gui
    # --clearmodifiers：避免上一次注入残留的修饰键污染
    DISPLAY="$DISPLAY_ID" xdotool type --clearmodifiers --delay 40 "$*" 2>/dev/null || exit 3
    echo "typed ${#*} chars"
}

cmd_key() {
    [ $# -ge 1 ] || { echo "dshgui key: 需要键名" >&2; exit 1; }
    need_gui
    DISPLAY="$DISPLAY_ID" xdotool key --clearmodifiers "$*" 2>/dev/null || exit 3
    echo "key $*"
}

# ============================================================
# 虚拟机（QEMU）系列
#
# 为什么用 monitor 而不是 VNC 取画面：
#   VNC 在 guest 尚未 drmModeSetCrtc 时报 desktop 0x0，只写出 16 字节帧头
#   （实测多次，QEMU 10 + -vga std）。monitor 的 screendump 直接读
#   framebuffer，9ms/帧，比 pmemsave 快 3.4 倍、体积小 5 倍。
#
# 为什么 screendump 的文件参数不能带 "/"：
#   HMP 把路径里的 / 当**除号**解析，报 invalid char 错误。
#   必须用相对名，靠 QEMU 进程的 cwd（这里是 /tmp）定位。
# ============================================================

# 状态/日志路径可用环境变量覆盖：探针要在宿主上跑，不能碰设备上的真状态。
VM_STATE="${DSH_VM_STATE:-/tmp/dshgui-vm.state}"   # 内容 "pid:monitor_port:serial_port"（第三段可空）
VM_SHOT=dshgui-vm-shot.ppm             # screendump 中转（相对名！别改成绝对路径）
VM_LOG="${DSH_VM_LOG:-/tmp/dshgui-vm.log}"         # QEMU 进程自身的 stderr/stdout

vm_load() {
    [ -f "$VM_STATE" ] || return 4
    VM_PID=$(cut -d: -f1 "$VM_STATE" 2>/dev/null)
    VM_PORT=$(cut -d: -f2 "$VM_STATE" 2>/dev/null)
    VM_SER=$(cut -d: -f3 "$VM_STATE" 2>/dev/null || true)
    [ -n "${VM_PID:-}" ] && [ -n "${VM_PORT:-}" ] || return 4
    kill -0 "$VM_PID" 2>/dev/null || return 4
    return 0
}

vm_port_free() {
    # 固定端口连续验证会撞 TIME_WAIT，QEMU 报
    # "Failed to find an available port: Address in use"，
    # 而外层脚本会把它伪装成"共享文件没生成"。必须逐端口探测。
    if have_bin netstat; then
        netstat -ltn 2>/dev/null | grep -q ":$1 " && return 1
    fi
    return 0
}

cmd_vm_start() {
    mem=768; vga=std; iso=""; kernel=""; initrd=""; append=""; disk="";
    while [ $# -gt 0 ]; do
        case "$1" in
            --mem) mem="$2"; shift 2 ;;
            --vga) vga="$2"; shift 2 ;;
            --iso) iso="$2"; shift 2 ;;
            --kernel) kernel="$2"; shift 2 ;;
            --initrd) initrd="$2"; shift 2 ;;
            --append) append="$2"; shift 2 ;;
            --disk) disk="$2"; shift 2 ;;
            *) echo "dshgui vm-start: 未知参数 $1" >&2; exit 1 ;;
        esac
    done
    if vm_load; then
        echo "already-running pid=$VM_PID port=$VM_PORT"
        return 0
    fi
    # 通用性：不能写死 x86_64 —— arm64 手机上只有 qemu-system-aarch64。
    # DSH_VM_QEMU 可覆盖（交叉测试/自定义 qemu 路径）。
    vm_qemu="${DSH_VM_QEMU:-qemu-system-$(uname -m)}"
    have_bin "$vm_qemu" || {
        echo "dshgui: 缺少 $vm_qemu（apk add $vm_qemu）" >&2; exit 2; }

    port=""
    for cand in "${DSH_VM_MON:-4492}" 4493 4494 4495 4496 4497 4498 4499 4500 4501 4502; do
        if vm_port_free "$cand"; then port="$cand"; break; fi
    done
    [ -n "$port" ] || { echo "dshgui: 找不到空闲 monitor 端口" >&2; exit 3; }

    # 串口端口：与 monitor 分开扫，避免和上一条抢同一段
    serport=""
    for cand in "${DSH_VM_SER:-4512}" 4513 4514 4515 4516 4517 4518 4519 4520 4521 4522; do
        if vm_port_free "$cand"; then serport="$cand"; break; fi
    done
    [ -n "$serport" ] || { echo "dshgui: 找不到空闲串口端口" >&2; exit 3; }

    cd /tmp || exit 3

    # 参数用 positional 拼，而不是拼字符串：--append 里有空格，
    # 拼成字符串再 $var 展开会被切词（内核参数就废了）。
    #
    # ★必须带 usb-ehci + usb-tablet：
    #   默认 QEMU 不给 guest 鼠标设备，
    #   guest 里 /proc/bus/input/devices 只有键盘。
    #   是 usb-ehci 不是 qemu-xhci —— 后者在
    #   TCG+SeaBIOS 下内核枚举不到。
    # -vga 只有 x86 有；arm64 的 -M virt 没有 VGA 设备，带上会直接启动失败。
    vm_arch=$(uname -m)
    set -- -m "$mem" -display none
    case "$vm_arch" in
        x86_64|i?86) set -- "$@" -vga "$vga" ;;
        # arm64 的 qemu-system-aarch64 没有默认机器，必须显式 -M virt；
        # -cpu max 打开 TCG 能模拟的全部特性（否则可能缺 pauth/ 原子指令）。
        *)           set -- "$@" -M virt -cpu max ;;
    esac
    set -- "$@" \
        -monitor "tcp:127.0.0.1:$port,server,nowait" \
        -serial "tcp:127.0.0.1:$serport,server=on,wait=off" \
        -device usb-ehci -device usb-tablet,id=tab0 \
        -accel tcg

    if [ -n "$iso" ]; then
        set -- "$@" -cdrom "$iso"
    elif [ -n "$kernel" ]; then
        set -- "$@" -kernel "$kernel"
        [ -n "$initrd" ] && set -- "$@" -initrd "$initrd"
        # 串口设备名随架构变：x86 是 ttyS0，arm64 的 virt 机器是 ttyAMA0。
        # 写错就一个字都收不到（内核照常跑，控制台却在别的 tty 上）。
        if [ -z "$append" ]; then
            case "$vm_arch" in
                # rootfstype/rootwait 不能省：Alpine 的 initramfs 没给类型时会
                # 自己去探测，探测失败就掉进 initramfs shell —— 表现为"连上了
                # 但 / 是 rootfs、/etc/os-release 不存在"这种很像成功的假象。
                x86_64|i?86) append="console=tty0 console=ttyS0,115200 root=/dev/vda rw rootfstype=ext4 rootwait" ;;
                *)           append="console=ttyAMA0,115200 root=/dev/vda rw rootfstype=ext4 rootwait" ;;
            esac
        fi
        set -- "$@" -append "$append"
        if [ -n "$disk" ]; then
            set -- "$@" -drive "file=$disk,if=none,id=vda,format=raw" \
                     -device virtio-blk-pci,drive=vda
        fi
        set -- "$@" -L /usr/share/qemu
    else
        [ -f /tmp/q.gz ] || {
            echo "dshgui: 缺 /tmp/q.gz（先跑 qemu_boot.sh 生成 initrd，或用 --iso / --kernel）" >&2
            exit 3; }
        set -- "$@" -kernel /boot/vmlinuz-lts -initrd /tmp/q.gz \
            -append "console=tty0 console=ttyS0,115200 rdinit=/init" \
            -L /usr/share/qemu
    fi

    # setsid 让 VM 脱离当前会话（容器里退出终端不会带走它）。
    # 但 MSYS/精简 rootfs 里可能没有 setsid —— 那时退化成普通后台进程，
    # 否则会得到「命令找不到 → 虚拟机起不来」这种与环境无关的假故障。
    if have_bin setsid; then
        setsid "$vm_qemu" "$@" >"$VM_LOG" 2>&1 &
    else
        "$vm_qemu" "$@" >"$VM_LOG" 2>&1 &
    fi
    vpid=$!
    echo "$vpid:$port:$serport" > "$VM_STATE"

    i=0
    while [ $i -lt 50 ]; do
        if have_bin netstat && netstat -ltn 2>/dev/null | grep -q ":$port "; then
            echo "started pid=$vpid monitor=127.0.0.1:$port serial=127.0.0.1:$serport"
            return 0
        fi
        sleep 0.2
        i=$((i+1))
    done
    if kill -0 "$vpid" 2>/dev/null; then
        echo "started pid=$vpid monitor=127.0.0.1:$port serial=127.0.0.1:$serport (netstat 不可用，端口未确认)"
        return 0
    fi
    echo "dshgui: 虚拟机起不来，日志：" >&2
    tail -20 /tmp/dshgui-vm.log >&2 2>/dev/null
    rm -f "$VM_STATE"
    exit 3
}

cmd_vm_stop() {
    if vm_load; then
        # ★不要用 pkill -f qemu-system：它会匹配到调用它的脚本自身
        #   （命令行里含该串），实测把整个 .sh 一起杀掉，表现为"脚本无输出"。
        kill -9 "$VM_PID" 2>/dev/null
    fi
    rm -f "$VM_STATE"
    echo "stopped"
}

cmd_vm_status() {
    if ! vm_load; then
        echo "not-running"
        exit 4
    fi
    echo "running pid=$VM_PID monitor=127.0.0.1:$VM_PORT"
    ( cd /tmp && printf 'screendump %s\n' "$VM_SHOT" | \
      nc 127.0.0.1 "$VM_PORT" >/dev/null 2>&1 )
    if [ -s "/tmp/$VM_SHOT" ]; then
        # PPM 头是 3 行（"P6" / "宽 高" / "maxval"），
        # 只取前两行会漏掉分辨率，显示成 "P6 720 400" 这种半截信息。
        head -3 "/tmp/$VM_SHOT" | tr '\n' ' '
        echo ""
    fi
}

cmd_vm_capture() {
    out="${1:-$OUTDIR/dshvm.png}"
    vm_load || { echo "dshgui: 虚拟机未启动（先跑 dshgui vm-start）" >&2; exit 4; }
    have_bin nc || { echo "dshgui: 缺少 nc（apk add netcat-openbsd）" >&2; exit 2; }

    ( cd /tmp && printf 'screendump %s\n' "$VM_SHOT" | \
      nc 127.0.0.1 "$VM_PORT" >/dev/null 2>&1 )
    [ -s "/tmp/$VM_SHOT" ] || { echo "dshgui: screendump 无产物" >&2; exit 3; }

    if have_bin magick; then
        magick "/tmp/$VM_SHOT" "$out" 2>/dev/null
    elif have_bin convert; then
        convert "/tmp/$VM_SHOT" "$out" 2>/dev/null
    else
        echo "dshgui: 无 imagemagick，已保留 /tmp/$VM_SHOT"
        echo "/tmp/$VM_SHOT"
        return 0
    fi
    if [ -s "$out" ]; then
        echo "captured $out $(wc -c <"$out") bytes"
    else
        echo "dshgui: 转换失败，PPM 保留在 /tmp/$VM_SHOT" >&2
        exit 3
    fi
}

cmd_vm_key() {
    [ $# -ge 1 ] || { echo "dshgui vm-key: 需要至少一个键名" >&2; exit 1; }
    vm_load || { echo "dshgui: 虚拟机未启动" >&2; exit 4; }
    # 一条长连接连发所有 sendkey：每次起 nc 要 207ms，连发只要 9ms/条
    {
        for k in "$@"; do echo "sendkey $k"; done
        sleep 1
    } | nc 127.0.0.1 "$VM_PORT" >/dev/null 2>&1
    echo "sent keys: $*"
}

cmd_vm_type() {
    [ $# -ge 1 ] || { echo "dshgui vm-type: 需要文本" >&2; exit 1; }
    vm_load || { echo "dshgui: 虚拟机未启动" >&2; exit 4; }
    # HMP sendkey 用小写键名；空格是 spc；大写靠 shift- 前缀
    {
        printf '%s' "$*" | while IFS= read -r -n1 ch; do
            case "$ch" in
                " ") echo "sendkey spc" ;;
                "-") echo "sendkey minus" ;;
                ".") echo "sendkey dot" ;;
                "/") echo "sendkey slash" ;;
                "") : ;;
                [A-Z]) lc=$(echo "$ch" | tr 'A-Z' 'a-z'); echo "sendkey shift-$lc" ;;
                *) echo "sendkey $ch" ;;
            esac
        done
        sleep 1
    } | nc 127.0.0.1 "$VM_PORT" >/dev/null 2>&1
    echo "typed ${#*} chars"
}

cmd_vm_click() {
    [ $# -ge 2 ] || { echo "dshgui vm-click: 需要 x y" >&2; exit 1; }
    vm_load || { echo "dshgui: 虚拟机未启动" >&2; exit 4; }
    # 鼠标链路已实测通，判据是 guest 侧读 /dev/input/mice 的 PS/2 包：
    #   单次左键点击 → 恰好 2 个包 [0x09 按下][0x08 松开]，bit3 同步位恒 1。
    #
    # 三个前提（缺任一都读不到事件，全部踩过）：
    #   1. QEMU 带 -device usb-ehci -device usb-tablet（见 vm-start）
    #   2. guest 里 insmod ehci-hcd/ehci-pci/hid/usbhid/hid-generic/mousedev/evdev
    #      这套内核里它们全是 =m，不加载等于主板没有 USB 控制器
    #   3. 读的是 /dev/input/mice（PS/2 协议），不是 /dev/input/event1 ——
    #      evdev 路径在这套配置下不产事件，这是之前一直"读不到"的真因
    #
    # HMP 的 mouse_move 是相对位移。接了 usb-tablet（绝对坐标设备）后
    # QEMU 会把相对位移换算成绝对位置，所以下面「先回左上角再相对移动」可用。
    {
        echo "mouse_move -10000 -10000"
        sleep 0.2
        echo "mouse_move $1 $2"
        sleep 0.2
        echo "mouse_button 1"
        sleep 0.1
        echo "mouse_button 0"
        sleep 0.5
    } | nc 127.0.0.1 "$VM_PORT" >/dev/null 2>&1
    echo "clicked $1,$2"
}

# ---- 串口文本通道（AI 调试 guest 的唯一可靠回路）----------------------
#
# 为什么必须有这一组：screendump 只能证明"画出来了"，读不到一个字。
# 调试靠的是文本：内核日志、getty、shell 输出。所以 vm-start 固定给
# ttyS0 开一个 TCP 串口，vm-exec 往里写命令、把回显和输出读回来。
#
# 判据（验收只看这条）：vm-exec 'uname -a' 必须打印出 guest 的
# "Linux ..." 行，且不依赖截图、不依赖 OCR。

cmd_vm_log() {
    n="${1:-40}"
    if [ ! -f "$VM_LOG" ]; then
        echo "dshgui: 还没有 $VM_LOG（虚拟机没起过？）" >&2
        exit 3
    fi
    tail -n "$n" "$VM_LOG"
}

# busybox 的 nc 没有 -q（只认 -w），GNU netcat 反过来。串口读完要等对端
# 结束，标志选错会要么立刻返回空、要么永远挂着 —— 先探测再选。
vm_nc_wait_flag() {
    if nc -h 2>&1 | grep -q -- "-q"; then echo "-q"; else echo "-w"; fi
}

# 从串口原始字节里剥 ANSI 转义与 CR；纯文本化交给 sed，别在 awk 里做。
vm_strip_ansi() {
    esc=$(printf '\033')
    sed -e "s/${esc}\[[0-9;?]*[a-zA-Z]//g" -e 's/${esc}\][^\007]*\007//g' -e 's/\r$//'
}

cmd_vm_exec() {
    [ $# -ge 1 ] || { echo "用法: dshgui vm-exec <命令>..." >&2; exit 1; }
    vm_load || { echo "dshgui: 虚拟机未启动（先跑 dshgui vm-start）" >&2; exit 4; }
    if [ -z "${VM_SER:-}" ]; then
        echo "dshgui: 这台 VM 没串口（状态文件是旧格式）；vm-stop 后重新 vm-start" >&2
        exit 3
    fi
    have_bin nc || { echo "dshgui: 缺少 nc（apk add netcat-openbsd）" >&2; exit 2; }

    cmdline="$*"
    marker="__DSH_EOF_$$_$(date +%s)__"

    # ★不能把命令写进文件再重定向给 nc：busybox nc 看到 stdin 立刻 EOF 就会
    #   半关闭并退出，读不到 guest 的任何回包（真机实测 0 字节）。必须用带
    #   间隔的生产者把连接"按住"几秒，等 guest 把输出吐完。
    ncflag=$(vm_nc_wait_flag)
    raw=$(CMD="$cmdline" MK="$marker" timeout 25 sh -c '
        {
            sleep 0.3
            printf "%s\n" "$CMD"
            sleep 1.2
            printf "echo %s\n" "$MK"
            sleep 2.5
        } | nc '"$ncflag"' 10 127.0.0.1 '"$VM_SER"'
    ' 2>/dev/null || true)

    printf '%s\n' "$raw" | vm_strip_ansi | awk -v m="$marker" '
        index($0, m) { found=1; exit }
        NR == 1 { next }
        { print }
        END { if (!found) exit 7 }
    '
    rc=$?
    if [ "$rc" -eq 7 ]; then
        echo "dshgui: 串口没回 marker —— guest 的串口上没有 shell/getty？" >&2
        echo "  检查 guest /etc/inittab（x86 是 ttyS0，arm64 virt 是 ttyAMA0），例如：" >&2
        echo "    ttyAMA0::respawn:/sbin/getty -L 115200 ttyAMA0 vt100" >&2
        exit 7
    fi
}

cmd_vm_console() {
    vm_load || { echo "dshgui: 虚拟机未启动（先跑 dshgui vm-start）" >&2; exit 4; }
    [ -n "${VM_SER:-}" ] || { echo "dshgui: 这台 VM 没串口" >&2; exit 3; }
    have_bin nc || { echo "dshgui: 缺少 nc（apk add netcat-openbsd）" >&2; exit 2; }
    echo "已连上 guest 串口 127.0.0.1:$VM_SER（Ctrl-C 退出）" >&2
    exec nc 127.0.0.1 "$VM_SER"
}

# ---- 真实图形界面软件演示 ----------------------------------------------
# 为什么单独一组：xterm/xcalc 这类是「最小 X11 客户端」，只能证明 X 协议通；
# NetSurf 与 Geany 是**真实桌面应用**（自带 HTML/CSS 引擎、GTK 控件树、
# 语法高亮、符号解析），能证明字体栈、图标主题、GTK 主题、剪贴板、
# 多窗口管理整条桌面链路都在工作。
DEMO_KNOWN="netsurf geany xterm xcalc xeyes xclock"

cmd_demo_list() {
    echo "已装/未装的图形软件："
    for b in $DEMO_KNOWN; do
        if command -v "$b" >/dev/null 2>&1; then
            echo "  [已装] $b"
        else
            echo "  [未装] $b"
        fi
    done
}

cmd_demo() {
    name="${1:-}"
    if [ -z "$name" ]; then
        echo "用法: dshgui demo <netsurf|geany|xterm|xcalc|xeyes|xclock>" >&2
        return 1
    fi
    command -v "$name" >/dev/null 2>&1 || {
        echo "dshgui: $name 未安装（apk add $name）" >&2
        return 3
    }
    # 确保 Xvfb 在跑
    DISPLAY="$DISPLAY_ID" xdpyinfo >/dev/null 2>&1 || cmd_start 1280x800x24 >/dev/null

    case "$name" in
        netsurf)
            # NetSurf 自带 HTML/CSS 引擎，喂一个本地页面最能体现渲染能力
            [ -f /tmp/site/index.html ] || {
                mkdir -p /tmp/site
                cat > /tmp/site/index.html <<'EOH'
<!DOCTYPE html><html><head><meta charset="utf-8"><title>DSH Demo</title>
<style>
body{font-family:sans-serif;background:#0b1220;color:#e2e8f0;padding:40px}
h1{color:#38bdf8;font-size:40px}
.box{background:#1e293b;border:2px solid #38bdf8;padding:20px;margin:16px 0;border-radius:10px}
.hi{color:#f472b6;font-weight:bold}
</style></head><body>
<h1>Real browser, real rendering</h1>
<div class="box">Rendered by <span class="hi">NetSurf</span> inside an Alpine container on Android.</div>
</body></html>
EOH
            }
            DISPLAY="$DISPLAY_ID" nohup netsurf file:///tmp/site/index.html >/tmp/dshgui_ns.log 2>&1 &
            ;;
        geany)
            [ -f /tmp/demo.c ] || cat > /tmp/demo.c <<'EOC'
#include <stdio.h>
int fib(int n) { return n < 2 ? n : fib(n-1) + fib(n-2); }
int main(void) { for (int i=0;i<12;i++) printf("fib(%d)=%d
",i,fib(i)); return 0; }
EOC
            DISPLAY="$DISPLAY_ID" nohup geany --no-session /tmp/demo.c >/tmp/dshgui_gy.log 2>&1 &
            ;;
        *)
            DISPLAY="$DISPLAY_ID" nohup "$name" >"/tmp/dshgui_$name.log" 2>&1 &
            ;;
    esac
    sleep 6
    cmd_windows
}

case "${1:-}" in
    start)   shift; cmd_start "$@" ;;
    stop)    shift; cmd_stop "$@" ;;
    run)     shift; cmd_run "$@" ;;
    capture) shift; cmd_capture "$@" ;;
    windows) shift; cmd_windows "$@" ;;
    focus)   shift; cmd_focus "$@" ;;
    click)   shift; cmd_click "$@" ;;
    type)    shift; cmd_type "$@" ;;
    key)     shift; cmd_key "$@" ;;
    demo-list)  shift; cmd_demo_list "$@" ;;
    demo)       shift; cmd_demo "$@" ;;
    vm-start)   shift; cmd_vm_start "$@" ;;
    vm-stop)    shift; cmd_vm_stop "$@" ;;
    vm-status)  shift; cmd_vm_status "$@" ;;
    vm-capture) shift; cmd_vm_capture "$@" ;;
    vm-key)     shift; cmd_vm_key "$@" ;;
    vm-type)    shift; cmd_vm_type "$@" ;;
    vm-click)   shift; cmd_vm_click "$@" ;;
    vm-log)     shift; cmd_vm_log "$@" ;;
    vm-exec)    shift; cmd_vm_exec "$@" ;;
    vm-console) shift; cmd_vm_console "$@" ;;
    *)
        sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'
        exit 1
        ;;
esac
