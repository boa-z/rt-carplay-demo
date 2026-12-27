[English](aa-status.md) | [简体中文](zh-CN/aa-status.md)

# Linux Android Auto runtime

`androidautod` owns the receiver, transport selection, pairing and audio. Use `androidautoctl` for shell control and `androidauto-launcher` for the optional local display. A custom HMI can consume the same events through the [public C API](../runtime/platform/linux/androidauto_client.h). Stop any competing receiver before starting the daemon. The [foreground demo](../README.md#foreground-diagnostics) runs a separate session.

## Build and install

For a full build enable `PROJECTION_ANDROIDAUTO=ON` and select the required backends with `CARPLAY_USB`, `ANDROID_AUTO_WIRELESS`, `CARPLAY_ALSA`, `CARPLAY_LVGL` and `CARPLAY_AIC_MPP`. See the [build prerequisites](../README.md#build-and-connect). To build the client separately without protocol SDKs, run these commands from the Demo root. The [example](../examples/androidauto-client/main.c) reads one snapshot from a running daemon.

```sh
prefix="$PWD/build/aa-prefix"
cmake -S . -B build/aa-client -DANDROID_AUTO_CLIENT_ONLY=ON -DCMAKE_INSTALL_PREFIX="$prefix"
cmake --build build/aa-client
cmake --install build/aa-client
cmake -S examples/androidauto-client -B build/aa-example -DCMAKE_PREFIX_PATH="$prefix"
cmake --build build/aa-example
build/aa-example/androidauto-client-example /var/run/androidauto/control.sock
```

## Start the daemon

Run the daemon and clients under the same effective UID. Use an absolute `--socket PATH` inside a private directory owned by that user (mode `0700`). The default is `/var/run/androidauto/control.sock`. Provision an authorized PEM certificate, its matching private key (mode `0600`) and the trusted CA. Only enable capture with permission.

```sh
install -d -m 0700 /var/run/androidauto
androidautod --socket /var/run/androidauto/control.sock --policy auto \
  --route auto --playback auto --capture auto --discovery-info \
  --keycode 4 --keycode 65536 \
  --cert /etc/androidauto/client.crt --key /etc/androidauto/client.key \
  --ca /etc/androidauto/gal-root.pem
```

`--route auto` selects a USB device automatically. Use a physical route if multiple candidates are present. `--playback auto` and `--capture auto` select audio devices automatically. Use `--capture off` to disable capture. `--discovery-info` adds development board metadata. `--no-hfp` disables the hands-free helper. Some phones require HFP before wireless projection. Wireless operation requires BlueZ and a dedicated AP-capable interface.

## Observe and control a session

In another shell, use `androidautoctl [--socket PATH] COMMAND`. `status` writes one JSON object. `watch` flushes one object per line for the initial snapshot and each change. Each object includes `version`, all `aa_state` fields, numeric `phase`, `policy`, `transport` and readable `phase_name`, `policy_name`, `transport_name`. Role masks use SDK role ordinals. Redact device, pairing, call and media information before sharing logs. Exit codes are 0 for success, 1 for runtime failure and 2 for usage errors. Diagnostics go to stderr.

```sh
androidautoctl status
androidautoctl watch
```

Use `connect [auto|usb|wireless|wireless-first]` to resume. The same four choices apply to `--policy`. With both transports ready, `auto` prefers USB and `wireless-first` prefers wireless. `usb` and `wireless` restrict selection to one transport. `disconnect` pauses retries until a new connect request. Check `generation` and the next snapshot to see when a command takes effect.

For wireless pairing, run `discover` to reopen discovery, select the receiver on the phone and wait for a nonzero `pairing` and a `prompt`. Run `pair`, verify the device and any comparison code, then type `yes` to accept or `no` to reject within the original 20-second window. Confirm subsequent service authorization separately. The CLI sends `AA_CONFIRM` with the displayed snapshot's generation, one-time pairing ID and `args[0]` set to 1 or 0. On `ESTALE`, inspect the new prompt and decide again. Never replay an earlier answer.

## Display, input and audio

For a custom HMI, issue `display WIDTH HEIGHT FPS CONTACTS` before negotiation. If the session is already active, disconnect, wait for `paused`, set the display and reconnect. The local launcher sends its own display profile. Choose `800x480`, `1280x720` or `1920x1080` at 30 or 60 fps. Contacts range from 0 to `RTAA_MAX_TOUCH_CONTACTS` (5). Zero disables the whole input channel.

```sh
androidautoctl display 1280 720 60 2
androidautoctl connect auto
```

| Command | Effect |
| --- | --- |
| `touch ACTION ID X Y` | Send down (0), up (1) or move (2) using a stable contact ID and frame coordinates. |
| `key CODE 1` / `key CODE 0` | Press and release an advertised key. |
| `rotary DELTA` | Send a nonzero signed displacement on axis `65536`. |
| `release` / `keyframe` | Release held input or request a new video keyframe. |
| `volume N` | Set playback volume from 0 to 100 percent. |
| `mute 1` / `mute 0` | Mute or unmute the microphone. |

For `AA_KEY` and `AA_ROTARY`, enable touch and repeat `--keycode N` for each hardware key, including `--keycode 65536` for the rotary axis. Wait for video focus and phone input binding before sending events. A changed `AA_DISPLAY` profile returns `EBUSY` while a transport is active. `AA_VOLUME` and `AA_MUTE` require the ALSA backend.

## Integrate a C client

Use `find_package(androidauto-client CONFIG REQUIRED)`, link `androidauto::client` and include `<androidauto_client.h>`. Serialize calls per handle. Open an event handle with `aa_client_open`, call `aa_client_subscribe` once and read with `aa_client_next`. A zero return means timeout and a negative return sets `errno`. `AA_STATUS` supplies a full snapshot. Multiple status readers can coexist with one video subscriber. A second video subscription fails with `EBUSY`.

IPC v3 encodes integers explicitly in little-endian order. Upgrade the daemon and clients together. Check `aa_state.capabilities` before requesting an optional feature. For `AA_VIDEO`, supply `AA_VIDEO_MAX` bytes for the Annex-B H.264 payload. Video events update only `generation` and `stream_generation`. Reset decoder and input state when either changes.

Keep a separate command connection for `aa_client_send`. Zero-initialize `aa_request`, copy both generations and the owning video subscription's `hmi` from its latest snapshot, then set the command arguments. Closing the owner releases input. When disconnected, close both handles with `aa_client_close`, reconnect and wait for a fresh snapshot. While the launcher owns video, other clients can monitor status but cannot inject input.

## Verify the runtime

**Host.** In a full native build with `CARPLAY_BUILD_TESTS=ON`, Python 3 and the OpenSSL CLI, run the Android Auto tests. Check the selected test list for IPC and daemon loopback coverage. Exercise snapshot updates, video delivery, stale requests, disconnect, pause and reconnect. Record the client-only build and target cross-build separately.

```sh
cmake -S . -B build/linux -DPROJECTION_CARPLAY=OFF -DPROJECTION_ANDROIDAUTO=ON \
  -DRTAA_MBEDTLS_SOURCE="$PWD/../mbedtls" -DCARPLAY_BUILD_TESTS=ON
cmake --build build/linux
ctest --test-dir build/linux -R '^androidauto' --output-on-failure
```

**Hardware.** Record board, firmware, phone and Android Auto versions. Check USB re-enumeration and unplug recovery, wireless pairing and rejection, bonded reconnect and transport preference. Verify the first visible frame, edge and multi-touch input, key release, rotary direction, audible playback and microphone mute on the phone. Repeat after reconnecting. Host loopback and successful compilation leave these physical checks open.
