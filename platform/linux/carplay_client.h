/** @file carplay_client.h
 * @brief Local Linux client for carplayd. Serialize calls on each handle.
 * Use a dedicated watcher alongside the HMI connection. Reconnect and
 * reacquire ownership after daemon restart before issuing new commands.
 */
#ifndef CARPLAY_CLIENT_H
#define CARPLAY_CLIENT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/** Control protocol major version, independent of STATE and CPV1. */
#define CP_CLIENT_VERSION 2
/** Default private socket directory. */
#define CP_STATE_DIRECTORY "/var/lib/carplay"
/** Maximum Annex B packet length in bytes. */
#define CP_VIDEO_MAX (1024u * 1024u)
/** Touch slots per complete input report. */
#define CP_TOUCH_CONTACTS 2

/** Opaque connection released by cp_client_close(). */
typedef struct cp_client cp_client;

/** Control results. Reopen after transport, protocol or command timeout errors. */
enum
{
    CP_OK = 0,         /**< Success. */
    CP_EIO = -1,       /**< Disconnected or malformed reply. */
    CP_EINVAL = -2,    /**< Invalid argument. */
    CP_ENOTSUP = -3,   /**< Feature unavailable on this daemon. */
    CP_ETIMEDOUT = -4, /**< No reply within the command deadline. */
    CP_ENOMEM = -5,    /**< Insufficient buffer or memory. */
    CP_ENOENT = -6,    /**< No pending request. */
    CP_ESTATE = -7,    /**< Stale generation, missing ownership or unavailable session. */
};

/** Snapshot flags. Phone metadata is valid only with the corresponding flag. */
enum
{
    CP_RUNNING = 1 << 0,
    CP_TRANSPORT = 1 << 1,
    CP_AUTHENTICATED = 1 << 2,
    CP_SESSION = 1 << 3,
    CP_VIDEO = 1 << 4,
    CP_AUDIO = 1 << 5,
    CP_INPUT = 1 << 6,
    CP_WIRED = 1 << 7,
    CP_WIRELESS = 1 << 8,
    CP_PLAYING = 1 << 9,
    CP_BATTERY = 1 << 10,
    CP_CHARGING = 1 << 11,
    CP_SIGNAL = 1 << 12,
    CP_CALL = 1 << 13,
    CP_AIRPLANE = 1 << 14,
};

/** Optional server capabilities returned by cp_client_capabilities(). */
enum
{
    CP_CAP_WATCH = 1 << 0,        /**< Initial and changed state snapshots. */
    CP_CAP_HMI = 1 << 1,          /**< Exclusive display and projection controls. */
    CP_CAP_VIDEO = 1 << 2,        /**< CPV1 Annex B video for the HMI process. */
    CP_CAP_INPUT = 1 << 3,        /**< Dual-contact touch reports when CP_INPUT is set. */
    CP_CAP_PAIR = 1 << 4,         /**< Bluetooth discovery and prompt confirmation. */
    CP_CAP_VOLUME = 1 << 5,       /**< Local playback volume. */
    CP_CAP_MUTE = 1 << 6,         /**< Local microphone mute. */
    CP_CAP_STREAM_GUARD = 1 << 7, /**< Commands checked against session and stream. */
    CP_CAP_RELEASE = 1 << 8,      /**< Explicit release of held touch contacts. */
};

/** Caller-owned snapshot with inline UTF-8 strings. */
typedef struct
{
    uint32_t flags;        /**< Receiver readiness and metadata validity bits. */
    uint32_t owner;        /**< Projection owner reported by the receiver. */
    uint32_t stream;       /**< Stream generation within this session. */
    uint32_t width;        /**< Logical width in pixels. */
    uint32_t height;       /**< Logical height in pixels. */
    uint32_t fps;          /**< Negotiated display rate in frames per second. */
    uint64_t session;      /**< Session generation scoped to this connection. */
    uint64_t host_ui;      /**< Counter of phone requests to return to the host. */
    uint64_t pairing;      /**< Pending prompt identifier or zero. */
    int32_t passkey;       /**< Six-digit confirmation code or a negative sentinel. */
    uint32_t battery;      /**< Battery level. */
    uint32_t charging;     /**< Charging state. */
    uint32_t signal;       /**< Cellular signal level. */
    uint32_t call;         /**< Call state. */
    char title[129];       /**< Track title. */
    char artist[129];      /**< Track artist. */
    char carrier[65];      /**< Cellular operator. */
    char road[129];        /**< Current road. */
    char destination[129]; /**< Route destination. */
    char distance[65];     /**< Formatted route distance. */
} cp_state;

/** Decoded CPV1 header. Check both generations before submitting a frame. */
typedef struct
{
    uint64_t session;    /**< Session generation. */
    uint64_t sender_ns;  /**< Phone timestamp in nanoseconds. */
    uint64_t arrival_us; /**< Local monotonic arrival time in microseconds. */
    uint32_t stream;     /**< Stream generation. */
    uint32_t size;       /**< Payload length in bytes. */
    bool configuration;  /**< Decoder configuration packet. */
} cp_video_header;

/** Commands with arguments listed in array order. */
typedef enum
{
    CP_DISPLAY = 1, /**< Width, height, fps (30 or 60), touch slots (0..2). */
    CP_PROJECTION,  /**< Enabled (0 or 1). */
    CP_APPEARANCE,  /**< Mode (0 auto, 1 light, 2 dark), UI night, map night. */
    CP_TOUCH,       /**< Two complete x, y, down triples, in display pixels. */
    CP_RELEASE,     /**< Release all contacts, retaining HMI ownership. */
    CP_KEYFRAME,    /**< Request a fresh keyframe. */
    CP_PAIR,        /**< Start wireless discovery. */
    CP_CONFIRM,     /**< Accept (1) or reject (0) the specified pairing ID. */
    CP_VOLUME,      /**< Playback percent (0..100). */
    CP_MUTE,        /**< Microphone muted (0 or 1). */
} cp_command;

/** Zero-initialize before filling the command and applicable identifiers. */
typedef struct
{
    cp_command command; /**< Operation to request. */
    uint64_t session;   /**< Snapshot session identifier. */
    uint64_t pairing;   /**< Snapshot prompt identifier. */
    uint32_t stream;    /**< Snapshot stream generation. */
    uint32_t args[6];   /**< Command arguments. */
} cp_request;

/** Open and verify VERSION and CAPS. NULL directory selects CP_STATE_DIRECTORY.
 * Returns NULL with errno on failure. Serialize calls on each handle. */
cp_client *cp_client_open(const char *directory);
/** Release the HMI, video and connection. NULL is allowed. */
void cp_client_close(cp_client *client);
/** Return the negotiated CP_CAP_* bit mask, or zero for NULL. */
uint32_t cp_client_capabilities(const cp_client *client);
/** Copy the current STATE 1 snapshot. Returns CP_OK or a negative result. */
int cp_client_status(cp_client *client, cp_state *state);
/** Dedicate a separate handle to events until close. Returns CP_OK or a negative result. */
int cp_client_watch(cp_client *client);
/** Return 1 for a snapshot, 0 on timeout or a negative result. Use -1 to wait indefinitely. */
int cp_client_next(cp_client *client, cp_state *state, int timeout_ms);
/** Acquire or relinquish the exclusive HMI. Returns CP_OK or a negative result. */
int cp_client_claim(cp_client *client, bool claim);
/** HMI only. Set session and stream from the triggering snapshot for CP_PROJECTION
 * through CP_KEYFRAME, and pairing for CP_CONFIRM. Returns CP_OK or a negative result. */
int cp_client_send(cp_client *client, const cp_request *request);
/** Nonblocking HMI video after status. Returns 1 for a complete packet, 0 for
 * partial data or while waiting for configuration/IDR, or a negative error.
 * Payload is borrowed until the next video call, reset or close. On socket loss
 * poll again for configuration/IDR. Keep the latched frame only while display
 * ownership and session/stream generations remain valid. */
int cp_client_video(cp_client *client, cp_video_header *header, const uint8_t **payload);
/** Discard partial data and detach the video socket. Control stays connected. */
void cp_client_reset_video(cp_client *client);

#ifdef __cplusplus
}
#endif
#endif
