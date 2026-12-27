[English](../aa-status.md) | [简体中文](aa-status.md)

# Linux Android Auto 运行指南

`androidautod` 管理接收器、传输选择、配对和音频。通过 `androidautoctl` 在终端控制会话，需要本地显示时可运行 `androidauto-launcher`。自定义人机界面可通过[公开 C 接口](../../runtime/platform/linux/androidauto_client.h)接收同样的事件。启动守护进程前先停止占用相同资源的接收器。[前台示例](../../README.zh-CN.md#前台诊断)会单独启动会话。

## 构建与安装

完整构建需启用 `PROJECTION_ANDROIDAUTO=ON`，按需选择 `CARPLAY_USB`、`ANDROID_AUTO_WIRELESS`、`CARPLAY_ALSA`、`CARPLAY_LVGL` 和 `CARPLAY_AIC_MPP`。依赖见[构建和连接](../../README.zh-CN.md#构建和连接)。如需脱离协议 SDK 单独构建客户端，在 Demo 根目录执行以下命令。[示例程序](../../examples/androidauto-client/main.c)从正在运行的守护进程读取一次状态快照。

```sh
prefix="$PWD/build/aa-prefix"
cmake -S . -B build/aa-client -DANDROID_AUTO_CLIENT_ONLY=ON -DCMAKE_INSTALL_PREFIX="$prefix"
cmake --build build/aa-client
cmake --install build/aa-client
cmake -S examples/androidauto-client -B build/aa-example -DCMAKE_PREFIX_PATH="$prefix"
cmake --build build/aa-example
build/aa-example/androidauto-client-example /var/run/androidauto/control.sock
```

## 启动守护进程

守护进程与客户端应使用相同的有效 UID。`--socket PATH` 需指定绝对路径，所在目录归该用户所有且权限为 `0700`。默认路径为 `/var/run/androidauto/control.sock`。预先部署获授权的 PEM 证书、配套私钥（权限 `0600`）及可信 CA。仅在获得许可后启用录音。

```sh
install -d -m 0700 /var/run/androidauto
androidautod --socket /var/run/androidauto/control.sock --policy auto \
  --route auto --playback auto --capture auto --discovery-info \
  --keycode 4 --keycode 65536 \
  --cert /etc/androidauto/client.crt --key /etc/androidauto/client.key \
  --ca /etc/androidauto/gal-root.pem
```

`--route auto` 自动选择 USB 设备。存在多个候选设备时请指定物理端口路径。`--playback auto` 和 `--capture auto` 自动选择播放与采集设备。`--capture off` 关闭采集。`--discovery-info` 增加开发板描述信息。`--no-hfp` 关闭免提辅助程序。部分手机需要先建立 HFP 连接才能无线投屏。无线模式需要 BlueZ 和支持 AP 模式的专用网卡。

## 查看与控制会话

在另一终端执行 `androidautoctl [--socket PATH] COMMAND`。`status` 输出一个 JSON 对象。`watch` 在收到初始快照和每次更新时各输出一行并立即刷新。每个对象包含 `version` 和 `aa_state` 的全部字段，除数字字段 `phase`、`policy`、`transport` 外还提供可读名称 `phase_name`、`policy_name`、`transport_name`。角色掩码的位序与 SDK 角色编号一致。分享日志前请隐去设备、配对、通话和媒体信息。退出码 0 表示成功，1 表示运行失败，2 表示用法错误。诊断信息写入标准错误流。

```sh
androidautoctl status
androidautoctl watch
```

使用 `connect [auto|usb|wireless|wireless-first]` 恢复连接。启动选项 `--policy` 支持相同的四种策略。两种传输同时就绪时，`auto` 优先 USB，`wireless-first` 优先无线。`usb` 和 `wireless` 只允许对应传输。`disconnect` 暂停自动重试，直到再次请求连接。查看 `generation` 和后续快照，确认命令何时生效。

无线配对时执行 `discover` 重新开放发现窗口，在手机上选择接收器，等待 `pairing` 非零且出现 `prompt`。执行 `pair`，核对设备和配对码，在原有 20 秒内输入 `yes` 接受或 `no` 拒绝。后续服务授权需单独确认。命令行工具发送 `AA_CONFIRM`，携带所显示快照的会话代数和一次性配对 ID，`args[0]` 为 1 或 0。收到 `ESTALE` 时请重新核对当前提示并作答，切勿复用上一次答复。

## 显示、输入与音频

使用自定义界面时，在协商前执行 `display WIDTH HEIGHT FPS CONTACTS`。已有会话时先断开，等待 `paused`，设置显示参数后再连接。本地启动器会自行发送显示参数。可选分辨率为 `800x480`、`1280x720` 或 `1920x1080`，帧率为 30 或 60 fps。触点数为 0 至 `RTAA_MAX_TOUCH_CONTACTS`（5）。设为 0 会关闭整个输入通道。

```sh
androidautoctl display 1280 720 60 2
androidautoctl connect auto
```

| 命令 | 作用 |
| --- | --- |
| `touch ACTION ID X Y` | 使用固定触点 ID 和视频帧坐标发送按下（0）、抬起（1）或移动（2）。 |
| `key CODE 1` / `key CODE 0` | 按下或释放已声明的按键。 |
| `rotary DELTA` | 在轴 `65536` 上发送非零有符号位移。 |
| `release` / `keyframe` | 释放按住的输入，或请求新的视频关键帧。 |
| `volume N` | 设置播放音量，范围为 0 至 100%。 |
| `mute 1` / `mute 0` | 将麦克风静音或解除静音。 |

使用 `AA_KEY` 和 `AA_ROTARY` 时应启用触摸，并为每个硬件按键重复指定 `--keycode N`。旋钮需指定 `--keycode 65536`。等待视频获得焦点且手机完成输入绑定后再发送事件。传输已建立时，尝试通过 `AA_DISPLAY` 更改显示参数会返回 `EBUSY`。`AA_VOLUME` 和 `AA_MUTE` 需要 ALSA 后端。

## 集成 C 客户端

使用 `find_package(androidauto-client CONFIG REQUIRED)`，链接 `androidauto::client` 并包含 `<androidauto_client.h>`。同一句柄上的操作需串行执行。调用 `aa_client_open` 打开事件连接，调用一次 `aa_client_subscribe`，再用 `aa_client_next` 读取。返回 0 表示超时，负值表示失败并设置 `errno`。`AA_STATUS` 提供完整快照。允许多个状态订阅者和一个视频订阅者同时在线，第二个视频订阅会收到 `EBUSY`。

IPC v3 以小端序显式编码整数。守护进程和客户端需一起升级。请求可选功能前检查 `aa_state.capabilities`。接收 `AA_VIDEO` 时，为 Annex-B H.264 数据提供 `AA_VIDEO_MAX` 字节的缓冲区。视频事件只更新 `generation` 和 `stream_generation`。任一编号变化时重置解码器和输入状态。

保留单独的命令连接调用 `aa_client_send`。将 `aa_request` 清零，从视频订阅者的最新快照复制两个编号和 `hmi`，再填写命令参数。所有者退出时服务释放输入。掉线后通过 `aa_client_close` 关闭两个句柄，重新连接并等待新快照。启动器持有视频时，其他客户端可以观察状态，不能注入输入。

## 运行验证

**主机。** 完整的本机构建需启用 `CARPLAY_BUILD_TESTS=ON`，并准备 Python 3 和 OpenSSL 命令行工具。运行 Android Auto 测试，核对测试列表是否包含 IPC 和守护进程回环测试。检查快照更新、视频传送、过期请求、断开、暂停及重连。单独记录客户端独立构建和目标平台交叉构建结果。

```sh
cmake -S . -B build/linux -DPROJECTION_CARPLAY=OFF -DPROJECTION_ANDROIDAUTO=ON \
  -DRTAA_MBEDTLS_SOURCE="$PWD/../mbedtls" -DCARPLAY_BUILD_TESTS=ON
cmake --build build/linux
ctest --test-dir build/linux -R '^androidauto' --output-on-failure
```

**实机。** 记录板卡、固件、手机及 Android Auto 版本。检查 USB 重新枚举和插拔恢复、无线配对与拒绝、已配对设备重连及传输优先级。观察屏幕首帧，测试边缘触摸、多点触摸、按键释放、旋钮方向及实际播放声音，并在手机端核实麦克风静音效果。重连后复测。主机回环测试和编译通过后仍需完成这些实机检查。
