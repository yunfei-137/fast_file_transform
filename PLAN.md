# 跨平台近距离文件传输实施规划

## 目标与首轮验收

在无需云中转的情况下，让 Windows 和 Android 互相发送文件，界面展示待发文件、上传进度、实时速率、失败原因和已收到的文件。首轮采用 Windows 上的 C++ 服务与两端浏览器界面，Android 无需安装 APK。上传落入 Windows 收件箱，Windows 发布的文件可由 Android 下载，源文件保留。对 Linux、macOS 和 Android 原生端保留构建与传输协议扩展空间，平台支持以实际验证为准。

## 阶段 1 · 局域网试用版

1. C++20 和 CMake 构建单个程序。Windows 使用 Winsock，其他桌面系统使用 POSIX socket。前端由程序内嵌提供，工作时无需互联网、运行时第三方服务或前端工具链。
2. 构建 IPv4 HTTP/1.1 TCP 服务。默认只监听 `127.0.0.1`，指定内网地址后开放给手机。浏览器输入服务启动时生成的随机配对密钥。会话结束时退出服务。首版使用明文 HTTP，限定受信任的私人链路。
3. Windows 启动时创建 `inbox`、`outbox` 和内部暂存目录。Android 上传进 `inbox`，复制到 `outbox` 的文件可从 Android 下载。两端页面均能查看并下载收发目录中的文件。默认单文件上限 64 GiB，受实际磁盘空间和文件系统限制。
4. 使用固定大小缓冲区流式收发，采用有界连接并发。先写临时文件，完整写入后发布，失败清理，同名返回冲突。文件名统一校验，拒绝路径分隔符、Windows 保留名称以及符号链接文件。下载强制以附件保存。上传可取消，界面显示速度和进度，下载由浏览器报告进度。
5. 在 Windows 编译并做自动回环验证，再测同一局域网、仅有热点以及有线组合。测试 0 字节、中文名、大文件、同名、中断、无效配对和双向 SHA‑256 一致性。最后用 Android Chrome 搭配 Windows 服务执行双向真机验收。

已完成 Windows 编译、自动回环测试、本机 WLAN 地址访问和 Android 真机 USB 调试链路互传。实测两向各 32 MiB，SHA‑256 均一致。单次 Android → Windows 为 37.4 MiB/s，Windows → Android 为 33.1 MiB/s，热点与以太网组合待实测。

### 阶段 1.1 · Windows 与 Android 应用

- Windows 提供 Win32 主机窗口，负责启停服务、显示地址和密钥、通过文件选择器发布文件，以及打开收发目录。
- Android 提供可安装客户端，复用共享传输页面，通过系统文件选择器上传文件，通过系统保存对话框落盘。支持填写局域网地址，并提供 USB 调试反向端口快捷入口。
- 已在 Windows 桌面 App 启动的主机与 Android 真机客户端之间验证配对、保存及回传，两个方向的测试文件均通过 SHA‑256 校验。OPPO 文件选择器在本次上传中将随机二进制测试数据的 `.txt` 名称后缀识别为 `.bin`。
- Android 端仍由 Windows 主机提供 C++ 网络服务。原生双端主机、加密配对和可恢复传输按阶段 2 实施。

### 阶段 1.2 · 临时码和常用设备

- 首次输入六位临时码，单次使用或五分钟后替换。主机限制失败次数，将临时码与长期设备凭证分离。
- 可选择记住设备，用于跨 Windows 服务重启的自动连接。可关闭自动连接，保留一键连接资格，也可撤销当前设备授权。
- 主界面围绕收发文件组织，地址与设备选项放入连接设置。当前链路仍以 USB 或私人局域网 HTTP 为基础。
- 已通过 Windows 与 Android 真机界面验证首次输码、Windows 服务和 Android App 重启后的自动连接、关闭自动连接后的一键连接，以及主动忘记设备。

### 阶段 1.3 · 共享文件工作区与无线发现

- 参考 LocalSend，将发现与传输分离。Windows 在选定局域网接口发布本地组播，Android 通过「找附近电脑」接收，保留手输地址和 USB 的回退，沿用六位码授权。[LocalSend 协议](https://github.com/localsend/protocol/blob/main/README.md)
- 实现共享目录实时浏览、搜索、列表／网格、图片缩略图、有限文本预览和音视频按需读取。HTTP 下载支持单段字节范围。配对后可共享文本剪贴板和查看常用设备。[HTTP Range 规范](https://www.rfc-editor.org/rfc/rfc9110.html#name-range)
- 后续参考 Syncthing 的设备身份与分块校验实现跨地址的可信记忆和上传持久续传，并在不同无线路由器、热点和非同网环境中实测。当前文件链路仍是 Windows 主机与 Android 客户端之间直接 HTTP 传输。[Syncthing Block Exchange Protocol](https://docs.syncthing.net/specs/bep-v1.html)
- Windows 与 Android 真机在同一 Wi-Fi 下通过组播发现并配对，子目录、文本预览、剪贴板和设备记录均已验证。两向各 32 MiB 的无线测试通过 SHA‑256 校验，Android → Windows 为 13.9 MiB/s，Windows → Android 为 17.6 MiB/s。USB 和缩略图等本机回归测试也通过。

### 阶段 1.4 · 以设备为中心的双端连接体验

- 加入局域网主机名和客户端设备名，Windows 桌面显示可选的历史设备，并按授权设备分发文件。私有收件路径由当前配对记录决定。
- Windows 将无线和 USB 启动区分开。无线模式默认选择活动网卡，在该网卡发布组播及广播，消息携带主机名。Android 在原生连接页选择设备，确认主机服务后再显示工作区。
- 已验证 Windows 原生窗口启动无线、出现实名接收设备，并使用原生选文件框发送定向文件。第二个授权会话无法读取该文件。Android 真机发现该 Windows 主机、连接失败时保留原生连接页，随后从本机局域网成功进入工作区。两向各 32 MiB 的无线传输再次通过 SHA‑256 校验。

### 阶段 1.5 · 双端目录访问与系统剪贴板

- Windows 桌面加入可调整大小的设备／文件面板、原生列表、预览区，以及独立的收件目录和共享目录设置。
- Windows 的电脑共享目录由 Android 实时读取。Android 通过系统文件夹选择器向当前配对主机授予一个只读目录；Windows 文件列表可刷新该目录、读取选定文件并保存到收件夹。[Android 存储访问框架](https://developer.android.com/training/data-storage/shared/documents-files)
- 系统剪贴板改为按设备配对并双端启用。Android 以前台可访问的系统剪贴板为边界，保留系统输入法的粘贴行为。[Android 剪贴板处理](https://developer.android.com/privacy-and-security/risks/secure-clipboard-handling)
- 已用测试手机响应验证 Windows 原生窗口缩放、远程目录列表、预览和副本保存，自动化验证了自定义收件路径、独立共享路径及剪贴板的设备隔离。新版 APK 已安装，USB 真机传输两向均通过 SHA‑256 校验；手机文件夹授权和系统剪贴板的界面联测待验证。

### 阶段 1.6 · 以当前目录为目标的拖拽和文件剪贴板

- Windows 主区增加当前目录搜索和列表／网格。资源管理器拖入文件按当前手机目录或列表选中的目标文件夹导入，近传内部也可在电脑收件区和手机文件入口之间拖动。
- Android 通过系统文件夹选择器区分只读和允许新增。Android 拖入近传的文件走 Windows 收件夹或用户明确允许导入的共享子目录。远程导入保留同名文件。
- 使用 Windows CF_HDROP 和 Android 内容 URI 作为系统文件剪贴板载体。单个文件与文本沿已配对的会话同步，文件暂存后可正常粘贴。[Win32 Shell 剪贴板格式](https://learn.microsoft.com/windows/win32/shell/clipboard) · [Android 复制粘贴](https://developer.android.com/develop/ui/views/touch-and-input/copy-paste)
- 已在 Windows 原生窗口注入 Shell 文件拖入事件，测试手机收到了预期目录请求和完整文件字节。回归测试通过了双向文件剪贴板、权限、同名保护及 USB 真机传输。实际 Android 来源 App 的分屏拖拽与粘贴兼容性仍需逐个验证。

## 阶段 2 · 原生双端与可信配对

- 以 Qt Quick 和 C++ 核心构建 Windows 桌面与 Android arm64 APK。Android 集成系统文件选择器与系统存储 URI，读写权限遵循目标 SDK 要求。先实测所选 Qt、NDK 和 JDK 的组合。补充前后台切换、熄屏、中断恢复、接收确认与历史。
- 通信升级为 TLS，配对通过二维码核对设备公钥指纹，信任可撤销。用接收端确认保存作为完成状态。引入传输 ID、文件长度、SHA‑256 和分块范围检查。恢复前核验对应清单与临时数据，应用确认哈希后再发布，处理重启与重复提交。
- 用 mDNS/DNS‑SD 发现同网设备并保留手输地址。真机覆盖 Android 本地网络权限、Windows 防火墙和多个网卡并存，覆盖不同 Android 目标 SDK 的权限行为。[Qt Android 部署](https://doc.qt.io/qt-6/deployment-android.html) · [Android 本地网络权限](https://developer.android.com/privacy-and-security/local-network-permission)

## 阶段 3 · 多链路与路径选择

| 链路 | 实施与验收 |
| --- | --- |
| 路由器／光猫、Wi‑Fi 和以太网 | 同一可达局域网复用 IP 数据通道。测有线、有线连路由器＋手机 Wi‑Fi、两端 Wi‑Fi，以及访客网络或 AP 隔离。数据直接流向接收端 IP，同子网的包可能经交换机或 AP 转发。端口协商速率、无线信道、设备磁盘都会限制速度。 |
| 不经家用路由器 | 首先手工建立 Windows 移动热点或可用的 Android 热点，验证两端 IPv4 实际可达。再做 Android `WifiP2pManager` 和 Windows WinRT Group Owner 原型，验证配对、组建和回退，按型号与驱动记录兼容性。离开原路由网络后仍需实测热点或直连链路的有效速率。 |
| USB 或直连网线 | 首轮复用系统建立的 IP 链路，例如支持时的 USB 网络共享或 USB‑C 以太网。用 `ipconfig` 核对正确接口，分别测试网络可达性和吞吐。普通 USB 充电／MTP 连接需要独立的传输集成。 |
| 蓝牙 | 原生端优先验证 BLE 发现与配对，批量传输切到 Wi‑Fi；无 IP 时再验证经典蓝牙 RFCOMM 小文件回退，记录权限、驱动与速度。 |

平台参考。[Android Wi‑Fi Direct](https://developer.android.com/develop/connectivity/wifi/wifip2p) · [Windows Wi‑Fi Direct 驱动](https://learn.microsoft.com/en-us/windows-hardware/drivers/partnerapps/wi-fi-direct) · [Android 蓝牙设备发现与配对](https://developer.android.com/develop/connectivity/bluetooth/find-bluetooth-devices)

## 阶段 4 · 性能测量与后续发布

- 用同一设备对、文件、磁盘及信道，依次测 TCP 基线、TLS、不同缓冲和有限并发。分别传 1 GiB 大文件、1000 个小文件和多文件批次，双向各重复三次，记录中位吞吐、用时、峰值内存、CPU，以及有无损坏。用内存或可控磁盘基线区分磁盘与链路瓶颈。
- 低丢包局域网先使用 TCP。对有丢包、多并发流或连接切换的场景，评估支持 Windows 与 Android 的 QUIC 库，和 TCP/TLS 对照。保留 TCP 回退，达到可量化收益后再启用 QUIC。根据路径可达性、测速和用户偏好选择链路，连接中断后用校验过的分块恢复。[IETF QUIC 规范](https://www.rfc-editor.org/rfc/rfc9000.html)
- 有线与 Wi‑Fi 无法靠软件突破硬件的物理上限。优先通过实际接口和拓扑选择减少中间转发，压缩只用于有收益的可压缩数据，默认跳过已经压缩的文件。
- 对 Windows 产物生成可分发包，对 Android 生成签名产物。Linux、macOS、iOS 的支持范围分别按构建、权限、发现、后台传输和真机互通结果确认。
