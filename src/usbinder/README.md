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
