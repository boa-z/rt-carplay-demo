[English](../aa-status.md) | [简体中文](aa-status.md)

# Linux Android Auto 运行状态

启用 `PROJECTION_ANDROIDAUTO=ON` 后，`cmake --install` 会随示例应用安装 `bin/aa-status`、`include/aa_status.h` 和 `lib/libaa_status.a`。客户端无需协议 SDK、守护进程或额外的库。

在板端，`S95androidauto` 启动的监督进程会为接收端导出 `RTAA_STATUS_SOCKET=/var/run/androidauto/status.sock`。在另一个终端中，以接收端用户身份运行 `/etc/init.d/S95androidauto status` 或 `aa-status /var/run/androidauto/status.sock` 即可查询状态。

## 手动启动

手动启动接收端时，默认关闭状态查询。请以接收端用户身份在可信的运行时目录下创建私有目录，并在启动 Android Auto **之前**导出路径：

```sh
runtime=$(mktemp -d "${XDG_RUNTIME_DIR:-/tmp}/aa.XXXXXX") || exit 1
export RTAA_STATUS_SOCKET="$runtime/status.sock"
rt-carplay-demo androidauto-tcp 5277 client.pem client.key ca.pem localhost >video.h264 &
aa_pid=$!
# Once the phone transport is connected, query as often as needed:
aa-status "$RTAA_STATUS_SOCKET"
wait "$aa_pid"
rmdir "$runtime"
```

USB 和无线连接使用相同的设置。请使用不超过 107 字节的绝对路径。父目录的所有者必须是进程的有效 UID，且不得向同组用户或其他用户开放权限（建议使用 `0700`）。套接字权限为 `0600`，双方均校验对端的有效 UID。

接收端不会覆盖已有路径。初始化失败只会禁用状态查询，错误会写入标准错误流。套接字从接收端启动时起可用，直到接收循环退出。进程崩溃后，请改用新目录，或确认原进程已停止后再删除残留的套接字。

## 命令行和 C API

不带参数运行 `aa-status` 时，客户端使用 `RTAA_STATUS_SOCKET`。成功时输出一个 JSON 对象（退出码 0），失败时向标准错误流输出诊断信息（退出码 1），参数有误时显示用法（退出码 2）。

C API 最多等待一秒。成功时返回 0；失败时返回 -1，设置 `errno` 并保持输出参数不变。接收端繁忙或尚未启动时，请稍后重试。使用 `cc read.c -I"$prefix/include" -L"$prefix/lib" -laa_status -o read` 编译以下示例：

```c
#include <aa_status.h>
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    aa_status_v1 status;
    if (aa_status_read_v1(getenv("RTAA_STATUS_SOCKET"), &status)) {
        perror("AA status");
        return 1;
    }
    printf("state=%u\n", (unsigned)status.state);
    return 0;
}
```

## 通信协议版本 1

连接 `AF_UNIX/SOCK_SEQPACKET` 后无需发送数据。接收线程每轮轮询最多处理一个连接，调用一次 `rtaa_receiver_snapshot` 获取快照，以非阻塞方式回复一次后关闭连接。协议不支持命令或订阅，也不传输凭据、标识符或媒体数据。

报文固定为 80 字节，所有整数均采用大端序。报文头依次为 ASCII 标记 `AAST`、16 位版本号 `1` 和 16 位总长度 `80`。接下来是六个 32 位字段：`state`、有符号的 `error`、`protocol_minor`、`configured_roles`、`open_roles`、`streaming_roles`。最后是六个无符号 64 位会话计数器：`messages`、`video_bytes`、`audio_bytes`、`microphone_bytes`、`acks`、`errors`。客户端遇到不兼容的报文格式时返回 `EPROTO` 错误。

状态值 0–7 依次表示空闲、版本协商、TLS 握手、服务发现、已连接、正在关闭、已关闭和失败。协商前协议次版本号为零。角色掩码的第 0–9 位依次对应视频、媒体、系统、语音、麦克风、输入、传感器、媒体信息、导航和电话。查询时可能已无法读取终态。

在主机上验证时，请启用 `CARPLAY_BUILD_TESTS=ON` 和 Android Auto，构建示例应用和命令行工具，然后在构建目录中运行 `ctest -R '^androidauto_status$' --output-on-failure`（需要 Python 3 和 OpenSSL 命令行工具）。
