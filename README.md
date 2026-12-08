# 近传 · LanTransfer

**【试验性项目】本项目是一个用于学习和验证「Windows 电脑与 Android 手机之间直接共享文件」的技术试验，不是成熟产品，也不能替代手机厂商提供的官方互联工具。**

近传在 Windows 上运行一个本地 C++20 HTTP 服务，由 Win32 桌面窗口负责启停与选文件；Android 端提供原生连接界面与内嵌文件工作区，也可以使用手机浏览器直接访问服务。链路有两条：同一私人局域网内的 IPv4 连接，以及通过 ADB 反向端口建立的 USB 调试链路。整个过程不经过云中转，文件保存在本机目录。

如果你只是想在手机和电脑之间日常传文件，请优先使用手机厂商官方工具（例如 OPPO 互联、华为分享、小米互传、Samsung Quick Share、Apple AirDrop）或成熟开源工具。本项目的价值在于可复现地观察配对、局域网发现、HTTP 传输、跨端文件浏览与系统剪贴板对接等工程细节。

---

## 一、定位：这是什么，不是什么

**这是：**

- 一个跨端文件共享的原型：Windows 主机 + Android 客户端 + 浏览器页面三种入口。
- 一个可运行、可构建、可回环测试的 C++20 / Win32 / Android Java 小型工程。
- 一份记录设计取舍和实测数据的实验文档（见 `PLAN.md`、`DESIGN_GUIDE.md`、`IMPLEMENTATION_STATUS.md`）。

**这不是：**

- 手机厂商官方互联工具的替代品，不具备其设备认证、系统级权限、后台传输和跨机型适配能力。
- 云盘、同步盘或备份工具；没有云端存储、多端同步、版本历史或回收站。
- 安全的端到端加密通信工具。当前主链路是**明文 HTTP**，只应在可信的私人局域网或 USB 调试链路中使用。
- 有支持承诺的产品。没有 SLA、没有稳定版本保证、没有发布渠道，也没有对数据丢失负责的机制。

---

## 二、与手机厂商官方互联工具的差距

下表是客观差距说明，不是功能宣称。官方工具的能力以各厂商实际版本为准。

| 维度 | 厂商官方互联工具 | 本项目（近传） |
| --- | --- | --- |
| 设备身份与信任 | 厂商账号体系、系统级配对和设备认证，换网后仍能识别同一设备 | 六位临时码一次性或 5 分钟有效，加本机保存的设备授权；没有厂商身份体系，换访问地址可能需要重新配对 |
| 传输安全 | 厂商加密通道、系统权限隔离，通常有明确的隐私承诺 | 当前主链路为**明文 HTTP + 临时码**；TLS、二维码公钥指纹核对等仍在实施中（阶段 2） |
| 连接方式 | Wi-Fi Direct、蓝牙、附近发现、局域网与云端中继自动选择 | 同一可互访 IPv4 网络上的 HTTP，加组播/广播发现和 ADB 反向端口；访客网络、AP 隔离或未建立 IP 链路时不可用 |
| 后台与系统整合 | 系统分享入口、后台传输、通知、熄屏后继续、接收确认 | Android 目录访问与剪贴板读取依赖应用前台；上传中断需要重试，没有持久断点续传 |
| 传输可靠性 | 分块校验、断点续传、失败重试、接收方落盘回执 | 先写暂存文件再发布，失败清理，同名冲突保留原文件；但没有分块清单与续传，弱网中断需整份重传 |
| 功能完整度 | 传输历史、批量任务、存储管理、跨设备协同 | 无传输历史、无接收确认、无任务恢复；单目录列表最多显示 1000 个普通文件 |
| 兼容性与测试 | 覆盖大量机型、系统版本和网络环境，有专门的 QA 流程 | 仅在一台 Windows 11 x64 与一台 OPPO Android 16 真机上完成基线验证，其他组合未系统验证 |
| 用户体验 | 安装即用，界面与系统风格一致，错误在本机界面内闭环 | 需要手动启停服务、输入地址或临时码，部分场景仍需 ADB 命令；首次配置成本较高 |
| 维护与支持 | 持续更新、客服与问题跟踪 | 个人实验项目，按兴趣维护，不承诺修复时间或长期兼容 |

**结论：** 官方工具解决的是「用户如何稳定地把文件送到另一台设备」，本项目解决的是「我自己能否把这条链路从零搭起来并看清每一层发生了什么」。二者不在同一个成熟度层级。

---

## 三、当前能力与实测状态

### 3.1 已完成并实际验证（T0 基线，2026-12-08）

环境：Windows 11 x64（系统构建 26200）、OPPO PKR110（Android 16 / API 36，arm64）。

| 项目 | 实测结果 |
| --- | --- |
| Windows 构建与启动 | CMake 4.1.0 + MinGW-w64 GCC 16.2.0，生成同目录的 `lan-transfer.exe` 与 `lan-transfer-app.exe`；窗口可显示临时码并启动服务 |
| Android 构建与安装 | JDK 21、Platform 35、Build Tools 35.0.0；调试包与独立验收包通过签名校验，实际安装并启动，配对后浏览到测试共享目录中的文件 |
| 协议回环测试 | `ctest` 注册并通过 `transfer-loopback`，覆盖配对、设备隔离、文件与剪贴板逻辑 |
| USB 双向传输 | `adb reverse tcp:8765 tcp:8765` 链路上双向各传 32 MiB，SHA-256 一致；Android → Windows 约 36.7 MiB/s，Windows → Android 约 33.1 MiB/s |
| 界面联验 | Windows 原生窗口、Android 输码页、远程目录浏览均在真实界面操作完成 |

同一 Wi-Fi 下的无线双向 32 MiB 传输在早期阶段也有实测记录（Android → Windows 约 13.9 MiB/s，Windows → Android 约 17.6 MiB/s），详见 `PLAN.md`。这些数字只代表当时的设备、磁盘与信道条件，不是性能承诺。

### 3.2 已实现的功能

- Windows 桌面窗口：启动/停止服务、无线或 USB 模式切换、显示地址与临时码、选择接收设备、发送文件、设置共享目录与收件夹。
- Android 客户端：附近电脑发现、手动输入地址、最近连接、临时码输入、系统文件选择器上传、系统保存路径落盘、远程目录浏览与预览。
- 浏览器入口：不安装 APK 也可完成配对、上传、下载，以及简单的文本剪贴板。
- 设备记忆：授权最长 180 天，可关闭自动连接、按需一键连接或主动忘记设备。
- 远程文件浏览：子目录、搜索、列表/网格、缩略图、有限文本预览、音视频按 Range 读取。
- 剪贴板：按设备配对的文字同步；单文件 URI 的文件剪贴板（有大小上限，依赖目标应用支持粘贴文件）。
- 安全边界（当前实现）：临时码一次使用或 5 分钟更换，连续 5 次输错后暂停新设备配对 30 秒。

### 3.3 明确未完成或仅在设计中的能力

TLS 加密、二维码公钥指纹核对、传输 ID 与分块校验、断点续传、接收方确认落盘、持久任务恢复、mDNS/DNS-SD、Wi-Fi Direct、蓝牙、QUIC、Linux/macOS/iOS 原生端。相关规格写在 `DESIGN_GUIDE.md` 和 `PLAN.md`，**不要当作已实现功能**。实施状态以 `IMPLEMENTATION_STATUS.md` 为准。

---

## 四、工作原理

```text
Windows 桌面窗口 (lan-transfer-app.exe)
        |  启动 / 停止、选文件、设备列表
        v
本地 HTTP 服务 (lan-transfer.exe)  <---- 浏览器页面 (web/index.html)
        |  C++20 / Winsock / HTTP 1.1 / TCP                ^
        |  数据目录：inbox（收件）、outbox（发件）、staging（暂存）
        |
        +---- 同一私人局域网 IPv4 连接 ---- Android App (WebView 工作区)
        |
        +---- ADB 反向端口 tcp:8765 ---- Android App（USB 调试链路）
```

- 局域网模式下，Windows 在选定网卡上同时发送组播和本地广播，Android 据此发现附近电脑；发现失败时仍可手输窗口显示的地址。
- USB 模式下，手机通过 `adb reverse` 把本机端口映射到电脑端口，手机访问 `127.0.0.1:8765` 即连到电脑上的服务。这不是 USB 大容量存储或 MTP 协议，而是借调试通道承载 IP 流量。
- 上传先写入暂存目录，完整写入并校验后才发布到收件目录；下载支持 HTTP 单段字节范围，因此音视频可拖动播放。
- 六位临时码用于首次授权；之后的授权记录保存在浏览器或 Android App 本地，主机重启后仍有效。

---

## 五、快速开始

### 5.1 两个 App 通过 USB 互传

1. 把同版本的 `lan-transfer-app.exe` 与 `lan-transfer.exe` 放在同一目录。关闭旧服务后打开新版，点击「切换为 USB」。窗口显示六位临时码和连接地址。
2. 手机开启 USB 调试，用支持数据传输的线连接电脑，解锁并授权本机。首次使用时安装调试 APK：

   ```powershell
   adb devices -l
   adb install -r build/android/lan-transfer-debug.apk
   adb reverse tcp:8765 tcp:8765
   ```

   如 `adb` 不在 PATH，可写完整路径，例如 `& '你的目录\platform-tools\adb.exe'`。拔线、重启手机或 ADB 服务后，需要重新建立 reverse 映射。
3. 打开手机上的「近传」，在「切换电脑」中选择「USB」，首次连接输入 Windows 显示的六位临时码。保留「记住这台设备」可让下次自动连接。
4. Windows → Android：在桌面窗口选中已记住的手机，点「发送文件」；文件进入该手机的「发给我的」。Android → Windows：在手机端点「选择文件」和「开始发送」，在桌面窗口的「接收的文件」查看。
5. 结束后点桌面窗口的「停止」。需要清除端口映射时执行 `adb reverse --remove tcp:8765`。传输中停止服务会中断任务。

### 5.2 无线（同一私人局域网）

1. Windows 与 Android 连到同一个可互访的私人网络。Windows 点「启动无线」，程序优先选已启用的 Wi-Fi 网卡；多网卡环境可在「连接设置」指定主机 IPv4。
2. 若防火墙提示，允许该程序在当前私人网络接受连接。
3. Android 在连接页点「找附近电脑」选择电脑名，或手输窗口中的 `http://` 地址；输码完成配对。
4. 手机访问电脑：先在 Windows 停止服务，点「设置共享目录」授权文件夹，再启动服务；Android 打开「文件 → 电脑文件」浏览和下载。
5. 电脑访问手机：手机连接并记住电脑后点「共享手机文件夹」，用系统选择器授权目录；Windows 列表中即可浏览、预览和复制文件。手机端需保持近传在前台。
6. Windows 的收件位置通过「设置收件夹」单独配置，默认在两个 EXE 所在目录下的 `data`。

命令行方式也可以用浏览器直接验证最小链路：

```powershell
.\build\lan-transfer.exe --listen 192.168.10.103 --port 8765
```

把 `192.168.10.103` 换成实际 IPv4。手机浏览器打开终端显示的 `http://` 地址并输入同一终端显示的临时码，即可上传文件；Windows → 手机则把文件放入 `data\outbox` 后在手机页面点「刷新文件」。

### 5.3 浏览器入口的限制

默认监听 `127.0.0.1:8765`，仅允许本机测试；`--listen` 可限定网卡 IPv4，`--root` 可指定数据目录。单目录列表最多 1000 个普通文件，服务端单上传上限 64 GiB，收件同名文件会保留原文件并提示冲突。访客 Wi-Fi、AP 隔离或共享链路的系统配置可能阻止设备互访。

---

## 六、构建与测试

### 6.1 Windows

要求 CMake 3.20+、支持 C++20 的编译器。推荐 Ninja：

```powershell
cmake -S . -B build-ninja -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-ninja
ctest --test-dir build-ninja --output-on-failure
```

当前工作区路径含中文，本机 `mingw32-make` 找不到 CMake 生成的依赖文件；项目实际使用的命令是 CMake 配置生成内嵌页面后直接调用 MinGW-w64 编译器：

```powershell
cmake -S . -B build -G 'MinGW Makefiles' -DCMAKE_BUILD_TYPE=Release
g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -DWIN32_LEAN_AND_MEAN -DNOMINMAX -municode -Ibuild/generated src/main.cpp src/http.cpp src/pairing.cpp src/thumbnail.cpp src/bridge.cpp -o build/lan-transfer.exe -static -lws2_32 -lbcrypt -lole32 -lwindowscodecs -luuid
g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX -municode -mwindows src/windows_app.cpp -o build/lan-transfer-app.exe -static -lshell32 -lcomdlg32 -liphlpapi -lws2_32 -lwinhttp -lcomctl32 -lole32 -luuid -lbcrypt -luxtheme
ctest --test-dir build --output-on-failure
```

### 6.2 Android

需要 JDK 17+、Android SDK Platform 35、Build Tools 35.0.0（已用 JDK 21 验证）：

```powershell
.\android\build-apk.ps1 -JavaHome $env:JAVA_HOME -Sdk $env:ANDROID_HOME
```

调试签名与 APK 输出到 `build/android`。中文路径下构建器会报 aapt2 资源路径警告，基线验证中签名、安装与启动均通过。

### 6.3 测试

```powershell
ctest --test-dir build --output-on-failure
python tests/usb_smoke.py build/lan-transfer.exe adb
python tests/windows_android_baseline.py build/design-baseline adb
```

安装 Python 3.9+ 后 CTest 会注册真实 socket 回环测试，覆盖配对、双向 SHA-256、中文文件名、空文件、同名冲突与中断清理。真机脚本需要已授权的 ADB 设备、解锁的手机和 Windows 桌面会话，端口映射由脚本创建并在结束时释放。验收记录见 `IMPLEMENTATION_STATUS.md`。

---

## 七、已知限制与安全边界

- **明文传输。** 当前 HTTP 链路不加密。只应在可信私人局域网或 USB 调试链路使用，不要暴露到公网，不要在公共 Wi-Fi 上传敏感内容。
- **没有断点续传。** 上传中断需要整份重试；异常退出可能把未完成文件留在 `data\staging`，服务停止后可清理该目录。下载支持单段 Range，但不支持多段并发。
- **数量与大小限制。** 目录列表最多 1000 个普通文件；服务端上传上限 64 GiB；Windows 原生导入单文件小于 4 GiB，每批最多 16 个普通文件；剪贴板文本单次最多 32 KiB，文件剪贴板单文件最多 128 MiB。
- **前台依赖。** Android 的目录读取与系统剪贴板访问依赖近传处于前台；切到后台后能力可能中断。
- **兼容性有限。** 第三方来源 App 的分屏拖拽、不同品牌手机的文件选择器与目标 App 的文件粘贴行为未逐一验证；访客网络、AP 隔离、多网卡和热点组合也未全面实测。
- **设备记忆的边界。** 更换访问地址、清除浏览器数据、卸载应用或旧版升级后需要重新输码；取消「记住这台设备」时授权只在当前服务会话内有效。
- **调试依赖。** USB 模式依赖 ADB 调试授权，并需要手动建立 reverse 端口；这不是面向普通用户的即插即用方案。
- **无支持承诺。** 项目按实验目的维护，不保证向下兼容、数据完整性或长期可用。

---

## 八、目录结构

```text
CMakeLists.txt                  Windows 主机与内嵌页面的 CMake 配置
src/                            C++20 主机、HTTP、配对、缩略图、桥接与 Win32 窗口
web/index.html                  内嵌浏览器页面
android/                        Android Java 客户端、清单与 APK 构建脚本
tests/                          回环、USB、界面联验与配对探针脚本
PLAN.md                         分阶段目标、技术选型与历史实测记录
DESIGN_GUIDE.md                 产品与工程实施规格（含未完成项）
IMPLEMENTATION_STATUS.md        当前工单状态与验收结果
```

---

## 九、后续方向

当前完成 T0 基线，T1 正在进行：加密库验证、Android 构建与双端互通。后续规格包括 TLS、二维码核对设备公钥指纹、带 SHA-256 与分块范围的传输清单、接收方确认落盘、跨地址可信设备身份、持久任务恢复，以及 Wi-Fi Direct、蓝牙和 QUIC 的独立试验。这些条目是计划，不代表当前可用。

---

## 十、许可与免责

本项目尚未声明开源许可证。在未明确授权前，代码与文档仅供学习和参考，不授予复制、修改、分发或商用权利。项目与任何手机厂商或操作系统厂商无关，不使用其商标或官方服务，也不代表其立场。项目按「现状」提供，不附带任何明示或默示保证；使用本项目造成的任何数据丢失、设备异常或其他损失，由使用者自行承担。

日常文件传输请使用手机厂商官方工具或经过充分验证的成熟产品。
