# 贡献指南

DSH Linux Runtime 以 GNU Affero General Public License version 3（AGPL-3.0）
发布。提交贡献前，请确认你有权提交相关内容，并愿意按照 AGPL-3.0 授权贡献。

## 代码来源

提交的代码必须由贡献者原创，或已经取得与 AGPL-3.0 兼容的再发布权限。提交
第三方代码时，请在提交说明或文件头中注明来源和原始许可证。

本仓库允许引入与 AGPL-3.0 兼容的自由软件代码。贡献者仍需保留第三方代码
要求的版权声明、许可证文本和 NOTICE 内容。

## 修改运行器

`src/dsh_alpine.c` 是免 root Linux 用户态运行器的核心实现。修改后请执行：

```text
./build/build.sh "$NDK"
$NDK/toolchains/llvm/prebuilt/*/bin/llvm-readelf -h build/libdsh_alpine.so
```

构建产物必须保持当前运行器所需的 `ET_EXEC` 类型和固定入口布局。

## 修改 BPF 表

`tools/bpf_tree.inc` 是 `tools/gen_bpf_tree.py` 的生成文件。新增或调整 syscall
规则时，请先修改生成脚本，再执行：

```text
python tools/gen_bpf_tree.py > tools/bpf_tree.inc
python tools/verify_bpf_semantics.py tools/bpf_tree.inc aarch64
```

提交前需要确认生成表与源码中的嵌入内容一致。

## 提交前检查

Android 应用修改至少运行：

```text
gradle -p android --offline :app:assembleDebug :app:testDebugUnitTest
pwsh -NoProfile -File android/app/src/test/ApkContentsTest.ps1 `
  android/app/build/outputs/apk/debug/app-debug.apk
```

运行器或过滤表修改还需要执行对应的 loader 构建、架构检查和语义检查。

## 许可

本仓库自有代码按 AGPL-3.0 授权。xterm.js、xterm-addon-fit、Apache Commons
Compress、Android NDK 以及其他第三方组件继续适用各自随附的许可证。请不要
删除版权声明、许可证文本或 NOTICE 内容。
