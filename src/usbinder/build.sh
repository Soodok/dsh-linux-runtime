#!/bin/sh
# build.sh <abi>   —— 用 NDK 交叉编译 broker/client
set -e
ABI="${1:-x86_64}"
NDK=${NDK:-/e/Android/Sdk/ndk/28.2.13676358}
case "$ABI" in
  x86_64)   TARGET=x86_64-linux-android30 ;;
  arm64)    TARGET=aarch64-linux-android30 ;;
  *) echo "usage: $0 x86_64|arm64"; exit 2 ;;
esac
CC="$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/${TARGET}-clang"
"$CC" -O2 -Wall -Wextra -o "broker-$ABI" broker.c
"$CC" -O2 -Wall -Wextra -o "client-$ABI" client.c
ls -l "broker-$ABI" "client-$ABI"
