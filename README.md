[English](README.md) | [简体中文](README.zh-CN.md)

# rt-carplay-demo

This C and LVGL reference application integrates and validates the rt-carplay SDK. The D213 targets support RT-Thread and Linux, with USB and wireless CarPlay and a 1024×600 launcher. The Linux Receiver can also be built and exercised on a PC. [SDK](https://github.com/boa-z/rt-carplay)

Use [rt-projection-runtime](https://github.com/boa-z/rt-projection-runtime) directly for Linux services, client libraries or a headless RT-Thread application. Before building this reference HMI, run `git submodule update --init --recursive`.

The D213 RT-Thread demo owns firmware updates through its Kconfig, SConscript and [update module](platform/ota_lubanlite.c). Hosts using the runtime directly choose their own update policy.

## Linux HMI

| Dashboard | Phone Hub and route guidance |
| --- | --- |
| ![Dashboard](docs/screenshots/en/dashboard.png) | ![Phone Hub and route guidance](docs/screenshots/en/phone-hub.png) |

| Board key assignments | GNSS simulation |
| --- | --- |
| ![Board key assignments](docs/screenshots/en/board-keys.png) | ![GNSS simulation](docs/screenshots/en/gnss.png) |

These 1024×600 framebuffer captures show the D213 Linux Launcher running under RISC-V QEMU with simulated vehicle, phone, media, navigation and location data. See the [Linux HMI guide](https://github.com/boa-z/luban-carplay-external/blob/main/docs/HMI.md) for settings and board checks.

## Build and connect

Linux receiver builds accept `PROJECTION_CARPLAY` (default ON) and `PROJECTION_ANDROIDAUTO` (default OFF). Enable either or both. Android Auto includes a [Linux runtime and client SDK](docs/aa-status.md) alongside the foreground `rt-carplay-demo` receiver. Set `ANDROID_AUTO_CLIENT_ONLY=ON` to build just the client library and CLI. For receiver builds, set `PROJECTION_INSTALLED_SDK=ON` to link protocol libraries from `CMAKE_PREFIX_PATH`. CarPlay builds need a matching `RTCP_ROOT` checkout. For a source build with Android Auto alone, set `RTAA_MBEDTLS_SOURCE` to the mbedTLS 2.28 checkout.

From the [Luban-Lite integration checkout](https://github.com/boa-z/luban-lite-carplay), initialize the pinned submodules and build the bootloader, IMG and OTA CPIO. The [build and CI guide](docs/ci.md#firmware-builds) lists prerequisites and artifacts.

```sh
git submodule update --init --recursive
bash .ci/build-firmware.sh
```

The two D213 `demo128-nand-carplay` profiles use 128 MiB SPI NAND. In the integration repository run `bash .ci/build-firmware.sh d213-demo128-nand-carplay-rtl8733bs` or use target `d213-demo128-nand-carplay-aic8800d40`. Each produces a target-specific IMG and A/B OTA CPIO. For incremental builds after selecting a defconfig, run `scons -j8`. After flashing, connect by USB or pair over Bluetooth. The [connection manager](docs/connection-manager.md) owns the single active projection session and can keep the other transport available. For standalone bring-up with automatic connection disabled, use the [wired startup guide](docs/wired-startup.md).

```text
carplay_connection status
carplay_status
carplay_video status
carplay_bt status
carplay_iap2 status
```

## How the pieces fit

| Layer | Starting point | Owns |
| --- | --- | --- |
| Portable SDK | [rt-carplay](https://github.com/boa-z/rt-carplay) | RTSP, pairing, encrypted media, iAP2, HID and the Receiver lifecycle |
| Application | [`runtime/app/carplay_app.c`](runtime/app/carplay_app.c), [`runtime/app/connection_manager.c`](runtime/app/connection_manager.c) | Single Receiver owner, transport arbitration, pairing storage, session snapshots and command queues |
| Board adapters | [`runtime/platform/`](runtime/platform/) | Bluetooth, Wi-Fi, USB, MFi, MPP/DE, speaker, microphone and touch |
| User interface | [`ui/lvgl_launcher.c`](ui/lvgl_launcher.c) | LVGL settings and dashboard, projection view and user requests |

The connection manager chooses a transport. The application poll worker owns Receiver calls. Media callbacks hand off to board workers, and the UI reads copied snapshots and queues user commands. USB networking is provided by the independently maintained `cherryusb-ipheth` or native NCM adapter. See [session snapshots](docs/session-snapshots.md) for ownership during teardown.

The local `Kconfig` and `SConscript` select board features. SDK protocol switches belong to the SDK's `Kconfig`. See the [platform guide](docs/platform.md) for ownership, internal dependencies and the Linux and wireless roadmap.

## Use and diagnose

| Task | Guide |
| --- | --- |
| Now Playing, artwork, navigation, iPhone status, and RTC | [Phone Hub](docs/mobility-cockpit-v4.md#phone-hub) |
| System Shell, layouts, themes and fonts | [Cockpit design system](docs/design-system.md) |
| Fullscreen, Fusion, touch mapping and 30/60 FPS | [Display guide](docs/single-screen-fusion.md) |
| USB enumeration, trust or network bring-up | [Wired startup](docs/wired-startup.md) and [native NCM](docs/wired-native-ncm.md) |
| Wireless pairing, reconnect and wired/wireless handoff | [Connection manager](docs/connection-manager.md) and [Bluetooth checks](docs/mobility-cockpit-v4.md#bluetooth-name) |
| MFi coprocessor, provisioned software identity and external devices | [Authentication setup](docs/platform.md#classic-accessory-authentication) |
| Audio routing, Siri, and microphone recovery | [Audio recovery](docs/audio-recovery.md) |
| AIC8800D40 and RTL8733BS SoftAP and Wi-Fi maintenance | [Platform guide](docs/platform.md) |
| Network, USB files and firmware | [Network manager](docs/network-manager.md), [Internet sharing](docs/internet-sharing.md), [USB files](docs/usb-files.md), [A/B OTA](docs/ota.md) and [update mirrors](docs/ota-mirror.md) |

## Verify changes

```sh
export SDK_ROOT=/path/to/luban-lite-carplay
bash "$SDK_ROOT/packages/third-party/rt-carplay/scripts/fetch-mbedtls.sh"
make -j8 check
make check-docs
```

See the [validation guide](docs/validation.md) for the hardware matrix and physical acceptance checklist. The [CI guide](docs/ci.md#standalone-host-validation) describes pinned dependencies and Preview.

Demo releases have their own version and Git tags. Use the integration and dependency commits in the firmware manifest to identify a build. Update both languages when public APIs, configuration or user-visible behavior changes. See [NOTICE](NOTICE) and [COPYING](COPYING) for licensing and attribution.

## Investigations

[Media transport repair](docs/media-transport-repair.md) records historical board experiments. [Ultra development](docs/ultra-development.md) and the [Vehicle State bench](docs/vehicle-protocol-demo.md) are experimental. The default Classic integration uses the native LVGL dashboard.

## RT-Thread Android Auto video receiver

The shared Phone Details view displays the phone's reported battery percentage, raw signal value and call states. Closing the phone-status channel clears its call and signal entries. The separate battery notification remains valid until session teardown.

For the RT-Thread D213 bench, enable `LPKG_USING_RT_ANDROIDAUTO`, `RTAA_PORT_LWIP_SOCKET` and `PROJECTION_RTTHREAD_AA_TCP` in the shared application defconfig. Provision the board with a PEM client identity in `/data/androidauto/client.pem` and `/data/androidauto/client.key`, and the trusted peer certificate's binary SHA-256 digest (32 bytes) in `/data/androidauto/peer.sha256`. From MSH use `aa_video start IPV4 PORT` with an already reachable head-unit server. The worker acquires the connection manager, negotiates AAP/TLS and feeds Annex-B H.264 to the shared MPP/DE sink. With the Launcher enabled, the Dashboard and Phone Hub display the connected Android Auto transport and track updates received on the media information channel. Use `aa_video stop` to request teardown. The worker retires the decoder and returns ownership to the connection manager. This experimental mode requires separate network setup. Physical presentation, phone interoperability and touch remain pending.

On the D213 Fusion profiles Android Auto accepts the running panel reader's contact count, up to five. The panel thread queues mapped events for the AAP worker. A full queue discards the backlog and releases all transmitted contacts before processing fresh input. On hardware, pinch with two fingers, add further contacts and lift a middle finger while dragging the others. Repeat across the local dashboard boundary and after reconnecting.

With `RTCARPLAY_AUDIO` enabled, use `aa_video start IPV4 PORT audio` for media, system and speech playback through the shared `sound0` output. The worker opens the device under the connection manager's exclusive ownership. A full lane can delay admission for up to 500 ms. Run `carplay_audio_path` during music and navigation, then use `aa_video stop` and check the reported audio byte count. Verify that CarPlay can reopen the same audio device after teardown.

With `RTCARPLAY_MICROPHONE`, append `mic` or `mic-status-first` to enable uplink. Both work with and without `audio`. Choose `mic-status-first` for peers expecting status/session replies and a separate start indication. On a peer open request, the session acquires `dmic0` at 48 kHz stereo, downmixes and decimates to 16 kHz mono. The 31-tap low-pass filter uses a Hamming window, a cutoff of 0.14 times the capture rate and Q15 coefficients with unity DC gain. A single 10 ms block waits for ACK window space. DMA timestamps mark its end. EC/ANC requests are unsupported. On the board, invoke the assistant twice during music playback, test `carplay_mic mute` and `carplay_mic unmute`, stop the session, check `mic bytes` and verify that CarPlay can reclaim the microphone.

For wired testing, enable `PROJECTION_RTTHREAD_AA_USB`. Read the bus, hub and port numbers from the CherryUSB enumeration log. Unplug the phone and run `aa_video usb BUS HUB PORT audio mic-status-first` with those numbers. After `attach phone`, connect it to the selected port within 30 seconds. Record both USB identities and check that the Launcher shows USB after TLS negotiation. During playback, pinch and lift one finger while dragging the other. Unplug during playback, check the audio and microphone byte counts, repeat on the same port and verify that CarPlay can reacquire it. The USB command uses the same credentials as TCP. Physical phone acceptance is pending.

For a bench without provisioned credentials, explicitly run `aa_video usb BUS HUB PORT lab`. The receiver generates a session-only P-256 identity with hardware entropy and accepts the connected phone's certificate without authenticating its identity. If the phone rejects the self-signed receiver certificate, record the TLS error and handset model. The TLS client flow follows the source comparison below. The receiver identity is generated on the board. [OpenAuto TLS source comparison](https://github.com/JanRi3D/OpenAuto/blob/3ee859f773ce59125101debb77f4e8df5429eae1/docs/protocol-reference.md#9-tls--observedimplemented-in-aasdk-and-headunit)

For wired troubleshooting, use the iPhone enumeration line to identify the USB Host port's Bus, Hub and Port. Unplug the iPhone, run the `lab` command, wait for `attach phone`, then connect Android to the same port. `New device found` reports the VID/PID. `probing AOA` and `AOA bulk interface ready` mark the start and completion of the accessory switch. If there is no attach event, capture `usb_ehci_status` with the port empty, with Android attached and with the iPhone attached. Run `lsusb -t` with the Android phone attached. The low bit of the EHCI `PORT` value reports the current connection state. If `Switch port 1 to OHCI` is followed by descriptor failure `errorcode:-5`, the current CherryUSB OHCI driver rejects transfer submissions. To compare the EHCI path, try a USB 2.0 hub that enumerates at High-Speed and use the phone's route below that hub when starting AOA.

### D213 wireless development mode

With `PROJECTION_RTTHREAD_AA_WIRELESS`, Phone Hub offers **CarPlay**, **Android Auto USB**, and **Android Auto Wi-Fi**. Select a mode, then select **Connect phone**. For Wi-Fi, enable Bluetooth and Wi-Fi on the phone, pair with the board using the displayed comparison code, and watch the connection state. **Disconnect** stops the Android Auto attempt and returns the shared radio and media resources to CarPlay. The USB button targets the D213 USB-HOST1 root connector. Use the shell command for an external hub or a different route.

From MSH, `aa_video wireless 36 bootstrap` tests Bluetooth Classic pairing and RFCOMM, password exchange for a session WPA2 AP, DHCP, and the incoming TCP connection on port 5288. `wpp6` selects the version-first WPP 6.0 exchange. Test on a permitted channel from 36, 40, 44 or 48. Phone Hub uses channel 36. Verify `AP ready`, `Bluetooth RFCOMM connected`, `Wi-Fi credentials sent`, then `wireless bootstrap passed through TCP`. The AP password is generated on the board for each session and does not appear in the log.

With the three receiver TLS files already provisioned, `aa_video wireless 36` continues through AAP/TLS and uses the same receiver, display and input as USB. Phone Hub chooses bootstrap-only mode if any of the three files is unavailable. Record whether the phone opens RFCOMM and TCP, then separately confirm the TLS session and projected video. Hands-free calling and automatic wireless reconnect are pending. Some phones may require an active HFP connection before they open Android Auto RFCOMM.

## Linux HMI clients

On dual D213 firmware, open Phone Hub and choose **CarPlay** or **Android Auto**. Switching ends the current projection. The launcher invokes `/usr/libexec/projection-switch` and highlights the running protocol. The selected service starts on reboot. The selector requires both protocols and the board helper. Verify both directions, repeated taps, reboot, audio, touch and pairing with real phones.

Build one or both client libraries without either receiver SDK. The [CarPlay example](examples/carplay-client/main.c) uses `find_package(carplay-client CONFIG REQUIRED)` and `carplay::client`. The [public API](runtime/platform/linux/carplay_client.h) checks the daemon version and capabilities on open. Use `cp_client_watch` on a separate connection. Claim the HMI with `cp_client_claim` before controlling display or input. Drop pending input and video when session or stream changes. Reopen both handles after daemon restart.

```sh
cmake -S . -B build/clients -DCARPLAY_CLIENT_ONLY=ON -DANDROID_AUTO_CLIENT_ONLY=ON \
  -DCMAKE_INSTALL_PREFIX="$PWD/build/prefix" -DCMAKE_INSTALL_LIBDIR=lib
cmake --build build/clients --target install
export PKG_CONFIG_PATH="$PWD/build/prefix/lib/pkgconfig"
cc examples/carplay-client/main.c $(pkg-config --cflags --libs carplay-client) -o build/status
build/prefix/bin/carplayctl status
```

## Linux Android Auto runtime

Start `androidautod` with an authorized TLS identity and trust anchor. Use `androidautoctl status` for one JSON snapshot or `androidautoctl watch` for updates. The optional `androidauto-launcher` provides local display and touch. See the [runtime guide](docs/aa-status.md) for transport policy, display negotiation, audio, the independent C client and host and hardware checks.

For wireless setup use `androidautoctl discover`. When prompted, run `androidautoctl pair`, check the device and matching code, then enter `yes` within the original 20-second window. Confirm subsequent service authorization separately.

### Foreground diagnostics

All Android Auto transports share the CarPlay receiver lock. Stop the active service before a foreground session. Use the same private absolute `--state-dir DIR` for both protocols (default `/var/lib/carplay`). Put it after the TLS peer name or `--bootstrap-only`.

On an LVGL board build, append `--dashboard` after the TLS peer name to show the Android Auto connection, title, artist, album, playback state and elapsed time in Dashboard and Phone Hub. The dashboard opens `/dev/fb0` and evdev. Video goes to stdout. Dashboard mode adds media information and phone status. Closing the phone-status channel clears call and signal information. Battery notifications arrive separately on the control channel.

Configure the Linux application with `-DPROJECTION_ANDROIDAUTO=ON -DRTAA_ROOT=/path/to/rt-androidauto` alongside its usual CarPlay build options. Both SDKs use the product's pinned mbedTLS library. The normal launcher and service command line continue to start CarPlay. The `androidauto-tcp` subcommand selects a separate, foreground Android Auto session for developer-mode or protocol testing.

With `-DCARPLAY_USB=ON`, `androidauto-usb` runs the same receiver and sink on the selected physical USB route. Locate the phone's bus and port chain with `lsusb -t`. For bus 3, port 4, downstream port 2, use `rt-carplay-demo androidauto-usb 3-4.2 client.pem client.key ca.pem peer.example > session.h264`. The app uses AOA requests 51/52/53, waits for accessory re-enumeration on that route, then claims the accessory interface from the active configuration. An already switched accessory goes straight to binding. Run with USB device permissions, and retry the command after an unplug. Selection and retries are manual. Host tests use a simulated libusb device for route matching, re-enumeration, busy interfaces and partial bulk timeouts. Real USB and video presentation require phone and board acceptance.

Use `androidauto-usb auto` to select a single accessory or phone candidate. Discovery accepts MTP/PTP without ADB, checks the accessory protocol before switching and follows the same physical route across re-enumeration. Specify a route when several devices match or the phone exposes no recognized interface. The foreground command exits on disconnect. `androidautod` resumes discovery automatically.

With a phone head-unit server forwarded to localhost port 5277, a provisioned PEM client certificate and matching private key, a trusted CA, and the expected peer DNS name, run:

```sh
rt-carplay-demo androidauto-tcp 5277 client.pem client.key ca.pem peer.example > session.h264
ffplay -f h264 session.h264
```

For live playback, pipe stdout to `ffplay -f h264 -i -`. The receiver acknowledges each complete payload after the output accepts it. The private key must belong to the effective user with no group or other permissions. Diagnostics go to stderr. A stalled pipe or failed session returns nonzero.

### Experimental Linux wireless mode

Enable `-DPROJECTION_ANDROIDAUTO=ON -DANDROID_AUTO_WIRELESS=ON` with `gio-unix-2.0` development files. On D213, use a dedicated, idle AP-capable interface and an unused `192.168.75.0/24` subnet. Run as root with system D-Bus, BlueZ, `hostapd`, `hostapd_cli`, `ip` and `udhcpd`. Stop `S20carplay` on dual builds. Exit `bluetoothctl` and run in the foreground with stdin connected to the serial terminal.

```sh
rt-carplay-demo androidauto-wireless wlan0 --bootstrap-only --channel 36 --pair
```

`--pair` powers up `hci0`, temporarily sets its alias to `Luban-AA` and registers a default confirmation agent. After `AA hci0 UUID verified`, select `Luban-AA` on the phone. Check the device and matching code, then type lowercase `yes` and press Enter within 20 seconds of each prompt. Any other input or timeout rejects the request. A paired phone may only need service authorization. Normal exit and Ctrl+C attempt to restore adapter settings and preserve bonds. Omit `--pair` when using an external BlueZ agent.

Allow up to 120 seconds for an authorized RFCOMM 9 connection, then 60 seconds for WPP 6.0 and incoming TCP. Channel 36 (5180 MHz) is the default. Only use permitted channels. Channel 6 (2437 MHz) is a diagnostic alternative with limited phone support. Each run creates a temporary WPA2 AP. `credentials transmitted` does not prove association or a DHCP lease. `AA wireless TCP accepted` ends bootstrap and closes the AP. This mode takes no TLS files and cannot project.

For a **new connection** with an authorized client identity and trusted CA, run:

```sh
rt-carplay-demo androidauto-wireless wlan0 /etc/androidauto/client.crt \
  /etc/androidauto/client.key /etc/androidauto/gal-root.pem - --trust android-auto-ca --display --pair
```

The phone connects to `192.168.75.1:5288` directly. On headless builds replace `--display` with `> session.h264`. With `--pair` or `--pair-display`, add `--listen` to keep listening for bonded phones after the 120-second pairing window. Add `--hfp` to run `/usr/bin/bluealsa -i hci0 -p hfp-hf` and confirm Hands-Free authorization separately. SCO call routing and WPP setup-info (11) remain unsupported. On foreground exit, check AP and child cleanup and restore the stopped service.

### Compare transports

Linux USB, forwarded TCP and wireless request AAP 1.7, H.264 800×480 at 30 fps and a common sensor profile. Local pings start only after the first channel opens and two seconds of inbound silence. Keep display, touch and audio availability identical when comparing `AA SDP hex=`. Display mode probes ALSA `default` and omits audio sinks if unavailable. Explicit `--playback` must open. Capture requires `--capture`. The bench demo reports daytime and fixed driving restrictions (0x1B), not live vehicle data.

The D213 Linux test with Android Auto 18.1 used `--discovery-info --capture default` on USB and wireless. This combination adds lab metadata and a real microphone channel. Only enable capture with permission. Wireless display and touch were confirmed. USB logs show video and media channels opening.

`Connected` means the receiver sent its discovery response. Check video ChannelOpen, H.264 start and actual display separately. For diagnostics, set `AA_TRACE=1` before starting the receiver. This enables timestamped AAP frames, `AA SDP hex=`, channel details, successful certificate details and sampled USB transfers. OUT logs describe attempted writes. Continuous tracing affects timing.

For failures before ChannelOpen, synchronize both clocks and save one `AA_TRACE=1` session as `board.log`. On a PC with authorized ADB, run `adb logcat -d -v epoch | python3 runtime/tools/aa_logcat.py --board board.log` immediately after failure. Review matching lines locally.

On D213 Linux with the MPP and LVGL backends, append `--display` to either Android Auto command and omit stdout redirection. The launcher opens the framebuffer, the shared decoder accepts Annex-B parameter sets and frames, and the UI exposes the video layer after a successful frame latch. If an evdev device opens during setup, the receiver advertises a touchscreen and forwards up to five type-B slot contacts after input binding. Single-touch devices forward one. Mapping uses the latched video rectangle in Fullscreen and Fusion. Compare the first-frame log with the physical display, test both fingers near each edge, check focus release and reacquisition, then disconnect and verify a second session.

On ALSA builds add `--playback default` to any projection command, with or without `--display`. A successful device open enables 48 kHz stereo media and 16 kHz mono system and speech channels. They share the CarPlay mixer and output worker. An ACK means the application queued the full PCM payload. If the queue stays full for 500 ms the session fails. The `androidauto_playback` test records all three channels through the ALSA file plugin.

Add `--capture default` to advertise a 16 kHz mono microphone. Capture starts on the peer's open request. The receiver sends 20 ms PCM blocks within the peer's ACK window. For peers using status/session replies and a separate start indication, add `--mic-status-first`. Echo cancellation and noise reduction requests are unsupported. The `androidauto_duplex` test delays microphone ACKs while exercising playback. Board routing, latency and wireless phone interoperability await device testing.
