# 近传实施与验收记录

实现规格见 [DESIGN_GUIDE.md](DESIGN_GUIDE.md)。本页更新工单完成状态与实际验收结果。

## T0 · 基线通过

2026-12-08 在 Windows 11 x64（系统构建 26200）及 OPPO PKR110（Android 16 / API 36，arm64）验证了 0.7.0。

| 验收 | 实测结果 |
| --- | --- |
| Windows 构建与启动 | 用 CMake 4.1.0 配置、MinGW-w64 GCC 16.2.0 编译，生成同目录的原生窗口与主机。启动本次构建的 GUI，触发「切换为 USB」，窗口显示临时码，主机响应。 |
| Android 构建与启动 | JDK 21、Platform 35、Build Tools 35，正常安装包与独立验收包均通过 APK 签名校验。实际打开 Android 的连接页和输入临时码的工作区，配对后在「电脑文件」打开测试共享根的「旅行」，显示「行程.txt」。 |
| 协议回归 | `ctest --test-dir build/design-baseline -N` 注册一个 `transfer-loopback`。`ctest --test-dir build/design-baseline --output-on-failure` 通过，包含合成设备、配对、隔离、文件和旧版剪贴板用例。 |
| USB 命令行 | 实际 USB 连接下双向各 32 MiB，SHA-256 一致。Android → Windows 为 36.7 MiB/s，Windows → Android 为 33.1 MiB/s。脚本通过手机 shell 的 curl 检查链路。 |
| App 联验 | 独立 Windows 测试目录有单独收件夹与中文共享根。OPPO 系统已确认安装独立的「近传验收」。Windows 真实窗口、Android 临时码输入和文件浏览均经过实际界面操作。 |

产物位于 `build/design-baseline`。Windows 用 `lan-transfer-app.exe` 配合同目录的 `lan-transfer.exe`。Android 调试产物为 `android/lan-transfer-debug.apk`，独立验收产物为 `android/lan-transfer-test.apk`。本次构建器在中文路径报出 aapt2 资源路径警告，签名校验、安装与实际启动通过。

### 复测

使用 [指南中的构建命令](DESIGN_GUIDE.md#acceptance) 创建 Windows 测试产物。提供 `-TestApplicationId` 可以给 Android APK 分配独立的系统安装身份，便于使用自己的测试历史和共享授权。用已授权的 ADB 手机运行以下命令，首次安装按手机提示确认。

```powershell
.\android\build-apk.ps1 -JavaHome $env:JAVA_HOME -Sdk $env:ANDROID_HOME -OutputDirectory build/design-baseline/android -TestApplicationId local.lantransfer.test
adb install -r build/design-baseline/android/lan-transfer-test.apk
python tests/windows_android_baseline.py build/design-baseline adb
python tests/usb_smoke.py build/design-baseline/lan-transfer.exe adb
```

界面脚本从 CMake 产物复制两个 EXE 到临时目录，创建共享根与收件夹，使用 8765 端口的 ADB 反向映射。使用时保证该手机新建这条映射，测试结束由脚本释放。测试脚本需在 Windows 桌面会话运行，手机需要解锁。

## T1 · 进行中

T0 已满足。当前先验证加密库、Android 构建与双端互通，完成后再给出 A01～A04 的实测结果。
