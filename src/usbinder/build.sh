#!/bin/sh
# build.sh [x86_64|arm64] —— 编译 broker/client 与 preload shim
set -e
ABI="${1:-x86_64}"
NDK=${NDK:-/e/Android/Sdk/ndk/28.2.13676358}
case "$ABI" in
  x86_64) TARGET=x86_64-linux-android30; DEV=x86_64 ;;
  arm64)  TARGET=aarch64-linux-android30; DEV=arm64 ;;
  *) echo "usage: $0 x86_64|arm64"; exit 2 ;;
esac
CC="$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/${TARGET}-clang"

"$CC" -O2 -Wall -Wextra -o "broker-$ABI" broker.c
"$CC" -O2 -Wall -Wextra -o "client-$ABI" client.c
"$CC" -O2 -Wall -Wextra -o "client_ioctl-$ABI" client_ioctl.c
"$CC" -O2 -Wall -Wextra -o "server-$ABI" server.c
"$CC" -O2 -Wall -Wextra -o "client2-$ABI" client2.c
"$CC" -O2 -Wall -Wextra -o "client_aidl-$ABI" client_aidl.c
"$CC" -O2 -Wall -Wextra -o "server_aidl-$ABI" server_aidl.c
"$CC" -O2 -Wall -Wextra -o "syscall_server-$ABI" syscall_server.c
"$CC" -O2 -Wall -Wextra -shared -fPIC -o "libbinder_shim-$ABI.so" shim.c
"$CC" -O2 -Wall -Wextra -shared -fPIC -o "libprop_shim-$ABI.so" prop_shim.c -ldl
ls -l libprop_shim-$ABI.so broker-$ABI client-$ABI client_ioctl-$ABI server-$ABI client2-$ABI libbinder_shim-$ABI.so
