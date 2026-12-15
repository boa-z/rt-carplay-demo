[English](aa-status.md) | [简体中文](zh-CN/aa-status.md)

# Linux Android Auto runtime status

With `PROJECTION_ANDROIDAUTO=ON`, `cmake --install` installs `bin/aa-status`, `include/aa_status.h` and `lib/libaa_status.a` alongside the demo. The client needs no protocol SDK, daemon or additional library.

On the board, `S95androidauto` starts a supervisor that exports `RTAA_STATUS_SOCKET=/var/run/androidauto/status.sock` for the receiver. From a separate shell, run `/etc/init.d/S95androidauto status` or `aa-status /var/run/androidauto/status.sock` as the receiver user.

## Manual startup

Status is off by default when you launch the receiver yourself. As the receiver user, create a private directory under a trusted runtime directory and export the path **before** starting Android Auto:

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

The same setting works with USB and wireless. Use an absolute path of at most 107 bytes. The parent must be owned by the effective UID with no group or other access (use `0700`). The socket is `0600`; both peers verify the effective UID.

The receiver never replaces an existing path. Setup errors disable only status and are logged to stderr. The endpoint exists from receiver start until the receive loop exits. After a crash, use a fresh directory or remove a stale socket only after confirming its owner has stopped.

## CLI and C API

`aa-status` without an argument uses `RTAA_STATUS_SOCKET`. It prints one JSON object on success (exit 0), diagnostics on stderr on failure (1), or usage (2).

The C API waits up to one second for a reply. It returns 0 on success or -1 on failure, setting `errno` and leaving output unchanged on failure. Retry later if busy or not yet running. Compile with `cc read.c -I"$prefix/include" -L"$prefix/lib" -laa_status -o read`:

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

## Wire version 1

Connect to `AF_UNIX/SOCK_SEQPACKET` and send nothing. The receiver thread services at most one connection per poll iteration, taking one `rtaa_receiver_snapshot` and closing after one nonblocking reply. There are no commands, subscriptions, credentials, identifiers or media payloads.

The packet is exactly 80 bytes, all integers big-endian. Header: ASCII `AAST`, 16-bit version `1`, 16-bit total length `80`. Next are six 32-bit fields: `state`, signed `error`, `protocol_minor`, `configured_roles`, `open_roles`, `streaming_roles`. Last are six unsigned 64-bit session counters: `messages`, `video_bytes`, `audio_bytes`, `microphone_bytes`, `acks`, `errors`. The client rejects incompatible framing with `EPROTO`.

States 0–7 are idle, version, TLS, discovery, connected, closing, closed and failed. The protocol minor is zero before negotiation. Role masks use bits 0–9 for video, media, system, speech, microphone, input, sensor, media info, navigation and phone. Terminal states may disappear before a query.

For host verification configure with `CARPLAY_BUILD_TESTS=ON` and Android Auto enabled, build the demo and CLI, then run `ctest -R '^androidauto_status$' --output-on-failure` in the build directory (Python 3 and OpenSSL CLI required).
