[English](validation.md) | [简体中文](zh-CN/validation.md)

# Hardware and validation

## Linux CarPlay video recovery

Run `ctest --test-dir build -R '^(linux_video|carplay_video_ipc)$' --output-on-failure` with `CARPLAY_BUILD_TESTS=ON`. The socket test exercises partial writes and reconnects. The display test uses the production queue and Fusion policy with modeled MPP and framebuffer calls. Neither proves hardware timing.

The daemon and decoder each queue at most three packets. Queue loss requires a fresh IDR, not a new session. Repeated configuration does not reset the decoder. Only a completed display fence permits recycling scanout. Compare `reason`, `session`, `stream` and `decoder` in transition logs. On D213, exercise wired and wireless at 30 and 60 FPS for 30 minutes each. Verify slow-reader recovery without Dashboard, OEM exit/resume, real disconnect, touch, audio and Android Auto handoff. Board validation is pending.

| Target | Implemented scope | Host | Cross-build | Physical |
| --- | --- | --- | --- | --- |
| D213, RTL8733BS, 128 MiB NAND | RT-Thread CarPlay, Launcher, Fusion and BSP services | Demo Actions suite | D213 firmware Actions | `NOT_RUN` for this migration |
| D213, AIC8800D40, 128 MiB NAND | Wired/wireless CarPlay, Ethernet sharing, SoftAP, Wi-Fi STA maintenance, Siri/Opus transport tuning | Demo Actions and sharing/NAPT host suites | Dedicated AIC8800D40 defconfig | Board keys and wireless CarPlay Ethernet sharing both passed (user report, J15 fitted). Full evidence pending. |
| Embedded Linux | LVGL Preview and modeled adapters. Production Receiver planned. | Launcher and Fusion renders | `NOT_RUN` | `NOT_RUN` |
| Linux Android Auto | [Daemon, CLI and client library](aa-status.md#verify-the-runtime) | IPC and daemon loopback tests | `NOT_RUN` | `NOT_RUN` for the daemon |

See the [CI guide](ci.md) for runnable checks. A green Host or cross-build result records software validation for that commit. Record board results with the source manifest, board revision, WLAN module, iPhone and iOS versions, and serial logs with identifiers removed.

## D213 board acceptance

- Cold and warm start. Check Launcher, Settings, theme and language changes.
- Begin with clean test pairing storage. Verify wired trust and MFi authentication, wireless BR/EDR pairing, persistence and automatic connection. Switch between wired and wireless, then disconnect and reconnect each transport.
- Exercise 30 FPS and 60 FPS video, first-frame handoff, VSync and queue backpressure, Fusion, fullscreen, local display recovery, and single and multi-touch across display modes.
- Verify music, calls, Siri, microphone and audio recovery during interruptions and after returning to the Launcher.
- Verify Now Playing and artwork, route guidance and supported vehicle/GNSS status in the intended bench setup.
- Verify network sharing, Wi-Fi STA and coexistence, and USB file synchronization. On both RTL8733BS and AIC8800D40, check DHCP router/DNS offers, a cellular-disabled iPhone request, WAN capture, unplug/reconnect recovery and both NAPT counters.
- On AIC8800D40, enable `carplay_perf on`, sustain Siri wireless interruption with smooth animation and confirm the raw serial log has no `[carplay-aud] gap lane=4` line with any positive delta, no growing `carplay_mic` `ring_drops`, no `[AIC_I]node is null`, `[AIC_I]Interrupt but no data` flood or `aicmac_rt_tx no enough desc`, no sustained `[screen-wait]` owner gaps or video queue pressure, and that a cabled Ethernet port logs one `Port 0 link UP!` that remains up. See the [firmware guide](https://github.com/boa-z/luban-lite-carplay/blob/carplay/doc/carplay-firmware.md#ethernet-sharing-and-siri-board-validation).
- Verify recovery IMG, then update the inactive OS/Rodata pair with A/B OTA and confirm `/data` retention, reboot and rollback behavior.

[Ethernet and Siri board verification in Chinese](https://github.com/boa-z/luban-lite-carplay/blob/carplay/doc/carplay-firmware.zh-CN.md#%E4%BB%A5%E5%A4%AA%E7%BD%91%E5%85%B1%E4%BA%AB%E4%B8%8E-siri-%E4%B8%8A%E6%9D%BF%E9%AA%8C%E8%AF%81)
