[English](README.md) | [简体中文](README.zh-CN.md)

# rt-carplay-demo

本项目是 rt-carplay SDK 的 C 与 LVGL 参考应用，用于 Receiver 集成和验证。D213 支持 RT-Thread 和 Linux，提供 USB 与无线 CarPlay 及 1024×600 启动器。也可在 Linux PC 上构建和测试 Receiver。[SDK](https://github.com/boa-z/rt-carplay)

## 构建和连接

Linux 支持 `PROJECTION_CARPLAY`（默认开启）和 `PROJECTION_ANDROIDAUTO`（默认关闭），至少选择一个。仅选择 Android Auto 时，`rt-carplay-demo` 提供前台 USB 和 TCP 接收，可选本地显示和 ALSA。应用仍从 `RTCP_ROOT` 复用头文件、时钟、布局和 PCM 辅助代码。设置 `PROJECTION_INSTALLED_SDK=ON` 可从 `CMAKE_PREFIX_PATH` 链接已安装的协议库，参考应用的内部适配需要匹配版本的 `RTCP_ROOT`。仅用源码构建 Android Auto 时，将 `RTAA_MBEDTLS_SOURCE` 指向 Mbed TLS 2.28 源码。

在 [Luban-Lite 集成仓库](https://github.com/boa-z/luban-lite-carplay) 中初始化固定版本的子模块，再构建 Bootloader、IMG 和 OTA CPIO。依赖和产物见[构建与 CI 指南](docs/zh-CN/ci.md#固件构建)。

```sh
git submodule update --init --recursive
bash .ci/build-firmware.sh
```

两种配置均适用于带 128 MiB SPI NAND 的 D213 `demo128-nand-carplay` 板。在集成仓库运行 `bash .ci/build-firmware.sh d213-demo128-nand-carplay-rtl8733bs` 或选用 `d213-demo128-nand-carplay-aic8800d40` 目标。每种目标生成对应的 IMG 和 A/B OTA CPIO。选定 defconfig 后可用 `scons -j8` 增量构建。刷机后可插入 USB 或通过蓝牙配对。[连接管理器](docs/zh-CN/connection-manager.md)管理唯一活动投屏会话，同时可保持另一种传输可用。关闭自动连接后需要单独调试时，参见[有线启动](docs/zh-CN/wired-startup.md)。

```text
carplay_connection status
carplay_status
carplay_video status
carplay_bt status
carplay_iap2 status
```

## 模块如何协作

| 层 | 代码入口 | 职责 |
| --- | --- | --- |
| 可移植 SDK | [rt-carplay](https://github.com/boa-z/rt-carplay) | RTSP、配对、加密媒体、iAP2、HID 和 Receiver 生命周期 |
| 应用层 | [`app/carplay_app.c`](app/carplay_app.c)、[`app/connection_manager.c`](app/connection_manager.c) | Receiver 单线程归属、传输仲裁、配对存储、会话快照和命令队列 |
| 板级适配 | [`platform/`](platform/) | 蓝牙、Wi-Fi、USB、MFi、MPP/DE、扬声器、麦克风和触摸 |
| 用户界面 | [`ui/lvgl_launcher.c`](ui/lvgl_launcher.c) | LVGL 设置和仪表、投屏显示及用户请求 |

连接管理器选择传输方式。应用的轮询线程拥有 Receiver 的调用权。媒体回调把数据交给板级线程，UI 读取复制后的快照并提交命令。USB 网络由独立维护的 `cherryusb-ipheth` 或原生 NCM 适配器提供。停止过程中的数据和资源归属见[会话快照](docs/zh-CN/session-snapshots.md)。

本地 `Kconfig` 和 `SConscript` 选择板级功能，SDK 协议开关由 SDK 的 `Kconfig` 管理。职责、内部依赖、Linux 和无线演进见[平台指南](docs/zh-CN/platform.md)。

## 使用和排查

| 任务 | 文档 |
| --- | --- |
| 正在播放、封面、导航、iPhone 状态与 RTC | [手机互联](docs/zh-CN/mobility-cockpit-v4.md#手机互联) |
| 系统导航、布局、主题及字体 | [Cockpit 设计系统](docs/zh-CN/design-system.md) |
| 全屏、融合、触摸映射和 30/60 FPS | [显示指南](docs/zh-CN/single-screen-fusion.md) |
| USB 枚举、信任或网络启动 | [有线启动](docs/zh-CN/wired-startup.md)和[原生 NCM](docs/zh-CN/wired-native-ncm.md) |
| 无线配对、重连和有线／无线交接 | [连接管理器](docs/zh-CN/connection-manager.md)和[蓝牙检查](docs/zh-CN/mobility-cockpit-v4.md#蓝牙名称) |
| MFi 芯片、软件认证身份与外部认证设备 | [认证配置](docs/zh-CN/platform.md#classic-配件认证) |
| 音频路由、Siri 和麦克风恢复 | [音频恢复](docs/zh-CN/audio-recovery.md) |
| AIC8800D40 和 RTL8733BS 热点及 Wi-Fi 维护 | [平台指南](docs/zh-CN/platform.md) |
| 网络、USB 文件及固件 | [网络管理器](docs/zh-CN/network-manager.md)、[网络共享](docs/zh-CN/internet-sharing.md)、[USB 文件](docs/zh-CN/usb-files.md)、[A/B OTA](docs/zh-CN/ota.md)和 [更新镜像](docs/zh-CN/ota-mirror.md) |

## 验证改动

```sh
export SDK_ROOT=/path/to/luban-lite-carplay
bash "$SDK_ROOT/packages/third-party/rt-carplay/scripts/fetch-mbedtls.sh"
make -j8 check
make check-docs
```

硬件矩阵和上板验收项见[验证指南](docs/zh-CN/validation.md)。依赖锁定与 Preview 见 [CI 指南](docs/zh-CN/ci.md#独立-host-验证)。

Demo 独立管理版本与 Git 标签。通过固件清单中的集成及依赖提交识别构建。公共 API、配置或用户可见行为变化时同步更新中英说明。授权和署名见 [NOTICE](NOTICE) 与 [COPYING](COPYING)。

## 调查记录

[媒体传输修复](docs/zh-CN/media-transport-repair.md)保留历次板端实验。[Ultra 开发](docs/zh-CN/ultra-development.md)和 [Vehicle State 测试台](docs/zh-CN/vehicle-protocol-demo.md)属于实验。默认 Classic 集成使用本地 LVGL 仪表。

## RT-Thread Android Auto 视频接收器

共享的手机详情页显示手机上报的电量百分比、信号原始值和通话状态。关闭电话状态通道后，通话与信号信息随即清除。电量通过独立通知更新，保留至会话结束。

RT-Thread D213 验证可在共享应用的 defconfig 中启用 `LPKG_USING_RT_ANDROIDAUTO`、`RTAA_PORT_LWIP_SOCKET` 和 `PROJECTION_RTTHREAD_AA_TCP`。在板端 `/data/androidauto/client.pem` 和 `/data/androidauto/client.key` 配置 PEM 客户端身份，在 `/data/androidauto/peer.sha256` 存放受信对端证书的二进制 SHA-256 摘要（32 字节）。在 MSH 执行 `aa_video start IPV4 PORT` 连接已可达的车机服务。工作线程取得连接管理器所有权、协商 AAP/TLS，把 Annex-B H.264 送入共享 MPP/DE 后端。启用 Launcher 后，Dashboard 和 Phone Hub 会显示已连接的 Android Auto 传输方式，以及媒体信息通道提供的曲目信息。执行 `aa_video stop` 请求关闭；解码器释放后交还所有权。该实验模式需要单独配置网络，实际画面、手机兼容性和触摸仍待验收。

D213 Fusion 配置按正在运行的面板驱动报告的点数转发 Android Auto 触点，上限为五个。面板线程将映射后的事件入队，由 AAP 工作线程发送。队列满时先释放已发送的所有触点。上板时在地图上双指捏合，再逐个增加触点，抬起中间一指，确认其余手指可以继续拖动。在本地仪表边界和断线重连后复测。

启用 `RTCARPLAY_AUDIO` 后，使用 `aa_video start IPV4 PORT audio` 将媒体、系统和语音送入共享 `sound0` 后端。工作线程取得连接管理器独占权后打开设备。队列空间不足时最多等待 500 毫秒。播放音乐和导航时查看 `carplay_audio_path`，执行 `aa_video stop` 后核对音频字节数，并验证 CarPlay 可以重新打开同一音频设备。

启用 `RTCARPLAY_MICROPHONE` 后，加 `mic` 或 `mic-status-first` 开启上行，可与 `audio` 合用。对端要求状态在前的响应及独立启动消息时，选 `mic-status-first`。收到对端打开请求后，会话独占 `dmic0`，将 48 kHz 立体声混为单声道，经 31 阶系数抽头的低通滤波后降采样为 16 kHz。滤波器使用汉明窗，截止频率为输入采样率的 0.14 倍，Q15 系数的直流增益为 1。最多保留一个 10 毫秒待发块，时间戳来自 DMA 采集结束时间。目前不支持 EC/ANC 请求。上板时在播放音乐期间连续唤起两次助手，测试 `carplay_mic mute` 和 `carplay_mic unmute`，结束会话后核对 `mic bytes` 并验证 CarPlay 能重新取得麦克风。

有线测试需启用 `PROJECTION_RTTHREAD_AA_USB`。从 CherryUSB 枚举日志取得总线、Hub 和端口编号，拔下手机，按实际编号运行 `aa_video usb BUS HUB PORT audio mic-status-first`。看到 `attach phone` 后，在 30 秒内将手机接回所选端口。记录切换前后的 USB 标识，确认 TLS 协商成功后 Launcher 显示 USB。播放期间双指缩放，抬起一指并继续拖动另一指。拔线后检查音频与麦克风字节数，在同一端口重连，再检查 CarPlay 能否接管。有线会话使用与 TCP 相同的凭据，仍待真机验收。

没有预置凭据时，可显式运行 `aa_video usb BUS HUB PORT lab`。接收器用板上硬件随机数生成本次会话的自签名 P-256 身份，同时跳过手机证书身份校验。该选项只接受在 USB 命令上，生成的私钥只保留在内存中。若手机拒绝接收器自签名身份，记录串口里 TLS 阶段的错误和手机型号，方便区分枚举和握手问题。此路径参考 AASDK、OpenAuto 的车机 TLS 客户端流程，以本地生成的身份代替参考项目中附带的身份。[OpenAuto TLS 源码对照](https://github.com/JanRi3D/OpenAuto/blob/3ee859f773ce59125101debb77f4e8df5429eae1/docs/protocol-reference.md#9-tls--observedimplemented-in-aasdk-and-headunit)

排查有线接入时，先用 iPhone 的枚举日志确定 USB Host 口对应的 Bus、Hub、Port。拔下 iPhone，执行上述 `lab` 命令并等到 `attach phone`，再把 Android 手机插入同一个口。`New device found` 显示读到的 VID/PID，`probing AOA` 和 `AOA bulk interface ready` 分别表示开始切换和切换完成。若没有连接事件，请记录同一口拔线、插 Android、插 iPhone 三次的 `usb_ehci_status`，并在手机插着时运行 `lsusb -t`。EHCI `PORT` 值的最低位是当前连接状态。若在读取设备描述符前出现 `Switch port 1 to OHCI` 和 `errorcode:-5`，当前 CherryUSB OHCI 驱动会拒绝传输请求。可以接一个按 High-Speed 枚举的 USB 2.0 Hub 做对照测试，并用手机在 Hub 下的实际路由启动 AOA。

### D213 无线开发模式

启用 `PROJECTION_RTTHREAD_AA_WIRELESS` 后，在手机互联页面选择 **CarPlay**、**Android Auto USB** 或 **Android Auto Wi-Fi**，再点**连接手机**。测试无线时，在手机上打开蓝牙和 Wi-Fi，连接车机并核对屏幕上的配对数字。点**断开**会结束 Android Auto 尝试，将共用的无线和媒体资源交还给 CarPlay。USB 按钮使用 D213 USB-HOST1 根端口。经外接 Hub 测试时，串口命令可指定实际路由。

在串口运行 `aa_video wireless 36 bootstrap`，可测试经典蓝牙配对和 RFCOMM、临时 WPA2 热点参数交换、DHCP 和手机连入 TCP 5288。可加 `wpp6` 测试先协商 WPP 6.0 的方式。按所在地允许的频段选择 36、40、44 或 48 信道。Phone Hub 默认使用 36。串口依次检查 `AP ready`、`Bluetooth RFCOMM connected`、`Wi-Fi credentials sent` 和 `wireless bootstrap passed through TCP`。热点密码在板端按会话生成，串口不会打印。

已配置三个接收器 TLS 文件时，可执行 `aa_video wireless 36` 继续进行 AAP/TLS，并复用 USB 模式的视频、触摸和音频路径。任一文件不可用时，Phone Hub 仅测试至 TCP。请分别记录手机是否连接 RFCOMM、是否连入 TCP、是否通过 TLS 和是否出画。通话免提和无线自动重连仍待开发，部分手机可能在启动 Android Auto 的 RFCOMM 之前要求 HFP 已连接。

## Linux Android Auto 视频接收器

Android Auto 两种传输均在打开 USB、TCP 或显示设备前获取与 CarPlay 共用的接收器锁。板上启动前台会话前先停止当前服务。普通用户在 Linux 上运行时，两个后端均可使用 `--state-dir DIR` 指向同一个私有目录的绝对路径。Android Auto 命令将此选项放在 TLS 对端名之后。默认目录为 `/var/lib/carplay`。

在启用 LVGL 的板级构建中，在 TLS 对端名后追加 `--dashboard`，可在现有 Dashboard 和 Phone Hub 中显示 Android Auto 连接状态、曲名、艺术家、专辑、播放状态和已播放时间。手机详情页显示手机上报的电量百分比、原始信号值和各路通话状态。电话状态通道关闭时清除通话和信号信息，电量由独立的控制通道更新。仪表打开 `/dev/fb0` 和 evdev，视频输出到标准输出。仪表模式声明媒体信息和电话状态服务，无界面模式仅声明视频服务。D213 的显示、触摸及手机实际发送的元数据仍待上板验证。

在原有 CarPlay 构建选项中加入 `-DPROJECTION_ANDROIDAUTO=ON -DRTAA_ROOT=/path/to/rt-androidauto`，两个 SDK 共用产品固定版本的 mbedTLS。默认启动器和服务启动 CarPlay。子命令 `androidauto-tcp` 在前台启动 Android Auto 会话，用于开发者模式或协议测试。

启用 `-DCARPLAY_USB=ON` 后，`androidauto-usb` 可从指定物理 USB 端口接收视频。用 `lsusb -t` 查看手机的总线及端口链。例如总线 3、端口 4、下游端口 2 对应 `rt-carplay-demo androidauto-usb 3-4.2 client.pem client.key ca.pem peer.example > session.h264`。应用发送 AOA 请求 51/52/53，等待手机在同一路径重新枚举，再占用活动配置中的附件接口。已进入附件模式的手机可直接绑定。运行进程需要 USB 设备权限，拔出后需手动重新执行命令。Host 测试使用模拟 libusb 设备覆盖路径匹配、重新枚举、接口占用及部分传输超时。实际 USB 连接与视频呈现仍需手机和板卡验收。

使用 `androidauto-usb auto` 可选择唯一已进入 Android Open Accessory 模式或声明 Android Debug Bridge USB 接口的设备。自动发现先检查描述符，再发送附件模式请求，并在重新枚举期间跟踪同一物理端口。如果接入多个候选设备，或手机没有声明这两种特征，可显式指定物理端口。拔插后需重新执行命令。

将手机的车机服务转发到本机端口 5277，准备 PEM 格式的客户端证书、匹配的私钥、受信 CA 和预期的对端 DNS 名后，执行以下命令：

```sh
rt-carplay-demo androidauto-tcp 5277 client.pem client.key ca.pem peer.example > session.h264
ffplay -f h264 session.h264
```

实时播放可将标准输出直接通过管道送入 `ffplay -f h264 -i -`。接收器声明一路 1280×720 视频通道，写出整条消息的载荷后发送 ACK。私钥须归当前有效用户所有，组和其他用户均无权限。诊断写入标准错误，会话失败返回非零状态。解码器长时间未从管道读取时，会话会超时退出。Host 集成测试使用合成身份，通过真实应用进程验证版本协商、双向 TLS、服务发现、视频通道打开与启动、样本传输、ACK 和关闭。TCP 模式需要已建立的本机端口转发。

D213 Linux 同时启用 MPP 和 LVGL 后，可在任一 Android Auto 命令末尾加上 `--display`，省略标准输出重定向。Launcher 打开帧缓冲，共享解码器接收 Annex-B 参数集和视频帧，首帧成功锁存后 UI 显示视频层。初始化时成功打开 evdev 触控设备才声明触摸屏。输入绑定后，type-B 设备最多转发五个触点，单点设备转发一个。Fullscreen 和 Fusion 均按已锁存画面的矩形映射坐标。上板时对照首帧日志与屏幕画面，测试双指在各边缘的按下、拖动与释放，检查焦点切换，再断开并启动第二次会话。

启用 ALSA 的 Linux 构建可在两个命令后加 `--playback default`，也可与 `--display` 合用。成功打开设备后，接收器声明 48 kHz 立体声媒体、16 kHz 单声道系统和语音通道，共用 CarPlay 混音器和播放线程。整条 PCM 消息入队后才发送 ACK。队列持续 500 毫秒无法接收时，会话报错退出。`androidauto_playback` 测试通过 ALSA 文件插件录制三个通道。

加 `--capture default` 可声明 16 kHz 单声道麦克风。对端请求打开后开始采集，在对端 ACK 窗口内发送 20 毫秒 PCM 包。对端若使用状态在前、会话号在后的响应并要求单独发送启动消息，加 `--mic-status-first`。目前不支持请求回声消除或降噪。`androidauto_duplex` 在延迟麦克风 ACK 期间验证下行播放。板端路由、延迟和真机兼容性仍待实测，通话路由和无线启动仍需接入。
