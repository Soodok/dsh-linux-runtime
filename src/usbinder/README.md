# usbinder —— 用户态 binder 代理（POC）

> 目标：在没有内核 binder 权限的普通 uid 下，让容器里的 Android 进程走通一次
> 真实的 binder 事务（BC_TRANSACTION → BR_REPLY）。这是「Android 服务跑在自有容器里」
> 的第一块砖。

## 为什么必须改协议

内核 binder 的 `binder_transaction_data` 里有裸指针（`data.ptr.buffer`），
同一地址空间内才成立。搬到用户态后进程地址空间不同，本 POC 的约定是：

- `data.ptr.buffer` **存的是相对本帧 write/read buffer 的偏移**，不是指针；
- 因此 `write_size` 必须包含 parcel 本身（否则对端读不到）。

这两点是内核 binder 迁到用户态时最容易踩的坑，已在代码注释里标出。

## 现状（2026-12-05 实测）

在 OnePlus PLZ110 / Android 16 / arm64 上，以 **uid 2000（非 root）** 运行：

```
$ su 2000 sh -c 'nohup ./broker & sleep 1; ./client hello-usbinder'
pong:hello-usbinder
```

- 传输：Unix domain socket（`/data/local/tmp/usbinder.sock`）
- 命令：`BC_TRANSACTION` / `BC_FREE_BUFFER` / looper 类命令；回复 `BR_REPLY`
- 当前服务端只做 echo，没有服务注册表

## 透明转发（2026-12-05 已跑通）

`LD_PRELOAD=libbinder_shim.so` 后，真实 Android 进程形状的调用被接住：

```
$ su 2000 sh -c 'cd /data/local/tmp/usbinder; LD_PRELOAD=./libbinder_shim.so ./client_ioctl hello-ioctl'
binder protocol version = 8
cmd=0x80407203 code=0 reply=pong:hello-ioctl
```

- `open("/dev/binder")` / `openat` → 连 broker，返回代理 fd
- `ioctl(BINDER_VERSION)` → 本地回 8
- `ioctl(BINDER_WRITE_READ)` → 整帧转发，回包写回 guest 的 read buffer
- `mmap(binder fd)` → 匿名映射（binder 只拿它当通知缓冲）

坑：shim 里**不能用 `dlsym(RTLD_NEXT)` 取真实现**——dlsym 自身可能触发 ioctl/mmap，
在 preload 里递归会死锁（实测整条命令无输出）。一律改用 `syscall()`。

## 服务注册表 + 双进程调用（2026-12-05 已跑通）

broker 现在扮演 Android 的 servicemanager（handle 0）：

| code | 语义 |
|---|---|
| 1 | GET_SERVICE（parcel: 名字）→ 回 handle |
| 2 | CHECK_SERVICE |
| 3 | ADD_SERVICE（注册者会拿到 handle，之后等 BR_TRANSACTION） |

实测（uid 2000，非 root）：

```
$ ./server demo.echo &          # 注册并等待
registered demo.echo as handle 1
$ ./client2 demo.echo hello-service
service=demo.echo handle=1 reply=echo:hello-service
--- server ---
got transaction code=1 len=13
```

这就是 Android 服务模型的最小闭环：**注册 → 查询 → 事务 → 回包**，全程走真实
`BC_TRANSACTION`/`BR_TRANSACTION`/`BC_REPLY`/`BR_REPLY` 命令字。


## 当前状态（2026-12-05 夜）

| 能力 | 状态 | 证据 |
|---|---|---|
| 自有两进程事务 | ✅ | `client2 demo.echo hi` → `reply=echo:hi` |
| AIDL 形态端到端（token+String16） | ✅ | `client_aidl demo.echo hello-aidl` → `status=0 reply=aidl-echo:hello-aidl` |
| 真实 `/system/bin/service list` | ✅ | `Found 1 services: 0 demo.echo: []` |
| 真实 `service check` | ✅ | `Service demo.echo: found` / `not found` |
| 真实 `getprop` 读我们的属性 | ✅ | `getprop demo.prop` → `usbinder-ok`；`getprop` 列出 `[demo.prop]: [usbinder-ok]` |
| AIDL 服务注册 + 线程池（libbinder_ndk） | ✅ 注册成功且常驻 | `ndk_server` 6 秒超时退出 rc=124（修复前 rc=134，`BAD COMMAND 0`） |
| fd 透传（SCM_RIGHTS） | ✅ | 真机 `dumpsys activity` 输出 `usbinder-dump-ok svc=activity` |
| 真实 AOSP 客户端 `service call` 结构化回复 | ✅ | `Result: Parcel(00000000 00000026 …)` → `aidl-server:android.os.IServiceManager` |
| 真实 AOSP 客户端 `cmd`（shellCommand + 反向回调） | ✅ | `cmd demo.aidl hello world` → `shell-ok svc=demo.aidl args=hello world`，`cmd-rc=0`；回调描述符须为 `com.android.internal.os.IResultReceiver` |
| 任务 D：ptrace 版 syscall 服务器（`syscall_server`，不设 LD_PRELOAD） | 🟡 原型 | 未修改的 `service check demo.aidl` → `found`；`service list` 列出 `demo.aidl`；`dumpsys activity` → `usbinder-dump-ok svc=activity`；`toybox echo` 原样输出。**未通**：`cmd` 的反向回调（纯读不阻塞，回调收不到，rc=124） |
| NDK 客户端事务 | ❌ `AIBinder_transact` = -22 | 真实 binder 上同样复现 ⇒ 客户端用法问题 |
| 完整 guest（init/zygote/system_server） | ❌ 未开始 | 需系统级 syscall 服务器 |

## 已知偶发（2026-12-06）

- shim 路径的 `cmd` 在**冷启动后第一次**约 1/10 概率 rc=124 且空输出；追踪器路径（`syscall_server cmd`）反而稳定。
  回归对这项做一次可见重试（打印 `(cmd retried once)`），两次都失败仍判 FAIL。
- 结论边界：`dumpsys`、`service list/check/call`、`getprop` 均无此现象。

## 一条命令验收（设备上）

```
adb push * /data/local/tmp/usbinder/
adb shell "su 2000 sh /data/local/tmp/usbinder/regression.sh"
# → PASS client2 echo / service list / service check / check missing / getprop ... ALL PASS
```

负对照：把 `libbinder_shim.so` 改名再跑，必须出现 FAIL（脚本判据是精确短语，
避免 `"found"` 被 `"not found"` 假绿——这个坑真实踩过）。

## 关键常量（本机实测，不要照抄头文件）

- `BR_SPAWN_LOOPER` = **0x720d**（`_IO('r',13)`）；旧文档写成 0x720c 是错的——**0x720c 是 `BR_NOOP`**（`_IO('r',12)`）
- 带数据的 BR_REPLY/BR_TRANSACTION：`read_consumed` 只报告 `4 + sizeof(tr)`，parcel 与 offsets 留在缓冲里（真实内核语义）
- 事务码：`addService`=**5**、`getService`=**4**、`checkService`=**2**、`listServices`=**6**
- `getService/checkService` 回复 = **52 字节 + 双偏移 `[20, 0]`**
- `bwr.write_consumed` 必须上报，否则 libbinder 会把同一批命令反复追加重发
- 属性接管必须独立成 `libprop_shim.so`，混进 binder shim 会让 `service` 启动卡死

## 下一步

1. 服务注册表：按 `handle`/`interface name` 路由到不同 handler，替代 echo；
2. 让 loader 把 `/dev/binder` 的 `ioctl(BINDER_WRITE_READ)` 转发到这个 socket
   （`dsh_alpine.c` 里加 ioctl 拦截），这样真实 Android 进程不用改代码；
3. 先支持 servicemanager 需要的最小命令子集，再扩到 addService/findService。

## 编译

```
sh build.sh arm64     # 或 x86_64
```

NDK 默认 `/e/Android/Sdk/ndk/28.2.13676358`，可用 `NDK=` 覆盖。
