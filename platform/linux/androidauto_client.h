/**
 * @file androidauto_client.h
 * @brief Local Linux interface to the Android Auto daemon.
 *
 * Serialize calls on each handle. Use one handle for events and another for
 * commands. After reconnecting, subscribe again and obtain a fresh snapshot
 * before issuing commands. Callers own all input and output buffers.
 * Version 3 uses fixed-width little-endian records. Rebuild both endpoints
 * together. Version 2 native-layout packets are incompatible.
 */
#ifndef ANDROIDAUTO_CLIENT_H
#define ANDROIDAUTO_CLIENT_H
#include <stdint.h>
#include <stddef.h>

/** Local IPC protocol version shared by client and daemon. */
#define AA_CLIENT_VERSION 3
/** Absolute control socket path used when no override is supplied. */
#define AA_SOCKET_DEFAULT "/var/run/androidauto/control.sock"
/** Maximum reassembled H.264 payload size in bytes. */
#define AA_VIDEO_MAX (512u * 1024u)
/** Display contact limit matching the SDK's RTAA_MAX_TOUCH_CONTACTS. */
#define AA_CLIENT_MAX_CONTACTS 5

#ifdef __cplusplus
extern "C"
{
#endif
/** Opaque connection owned by the caller until aa_client_close(). */
typedef struct aa_client aa_client;

/** Daemon lifecycle, independent of the SDK receiver state. */
typedef enum
{
    AA_WAITING,     /**< Waiting for an eligible transport. */
    AA_CONNECTING,  /**< Establishing a transport connection. */
    AA_NEGOTIATING, /**< Negotiating the projection session. */
    AA_PROJECTING,  /**< Session active. Check streaming roles for actual streams. */
    AA_CLOSING,     /**< Shutting down the current session. */
    AA_RECOVERING,  /**< Preparing to retry after a failure. */
    AA_PAUSED       /**< Automatic connection suspended until AA_CONNECT. */
} aa_phase;

/** Selection policy for the next transport. */
typedef enum
{
    AA_AUTO,           /**< Prefer USB when both transports are ready. */
    AA_USB,            /**< Allow only USB. */
    AA_WIRELESS,       /**< Allow only wireless. */
    AA_WIRELESS_FIRST, /**< Prefer wireless when both transports are ready. */
    AA_DISABLED        /**< Paused policy reported after AA_DISCONNECT. */
} aa_policy;

/** Positive results from aa_client_next(). */
typedef enum
{
    AA_STATUS = 1, /**< Initial or updated state snapshot. */
    AA_VIDEO       /**< Complete compressed video payload. */
} aa_event;

/**
 * Commands and positional arguments in aa_request::args, starting at index 0.
 * Key and rotary input require touch enabled and the corresponding code
 * advertised with the daemon's repeatable `--keycode N` option.
 */
typedef enum
{
    AA_CONNECT = 1, /**< Resume with a policy from AA_AUTO through AA_WIRELESS_FIRST. */
    AA_DISCONNECT,  /**< Close the session and pause automatic connections. */
    AA_DISCOVER,    /**< Request a new wireless discovery window. */
    AA_CONFIRM,     /**< Decide the identified prompt with 1 for yes or 0 for no. */
    AA_KEYFRAME,    /**< Request a fresh video keyframe. */
    AA_TOUCH,       /**< Action (0 down, 1 up, 2 move), contact ID, frame X, frame Y. */
    AA_KEY,         /**< Advertised keycode and pressed flag (1 down, 0 up). */
    AA_ROTARY,      /**< Nonzero signed rotary delta. Requires keycode 65536. */
    /** Before negotiation set width, height, fps and contacts. Choose 800x480,
     * 1280x720 or 1920x1080 at 30 or 60 fps and 0..AA_CLIENT_MAX_CONTACTS
     * contacts. Zero disables the input channel. */
    AA_DISPLAY,
    AA_VOLUME, /**< Set local playback volume in percent (0..100). */
    AA_MUTE,   /**< Mute (1) or unmute (0) microphone capture. */
    AA_RELEASE /**< Release held input. */
} aa_command;

/** Bit flags for capabilities exposed by the daemon. */
typedef enum
{
    AA_CAP_USB = 1,            /**< USB transport. */
    AA_CAP_WIRELESS = 2,       /**< Wireless transport. */
    AA_CAP_AUDIO = 4,          /**< Audio support. */
    AA_CAP_INPUT = 8,          /**< Projection input. */
    AA_CAP_VIDEO = 16,         /**< Video delivery. */
    AA_CAP_WATCH = 32,         /**< Status subscriptions. */
    AA_CAP_HMI = 64,           /**< Exclusive video and input ownership. */
    AA_CAP_STREAM_GUARD = 128, /**< Commands and frames carry stream_generation. */
    AA_CAP_RELEASE = 256,      /**< Release held input on owner loss or AA_RELEASE. */
    AA_CAP_PAIR = 512,         /**< Wireless discovery and pairing decisions. */
    AA_CAP_VOLUME = 1024,      /**< Local playback volume. */
    AA_CAP_MUTE = 2048,        /**< Microphone mute. */
    AA_CAP_KEYFRAME = 4096,    /**< Keyframe requests. */
    AA_CAP_KEY = 8192,         /**< One or more hardware keys configured. */
    AA_CAP_ROTARY = 16384,     /**< Rotary axis configured. */
    AA_CAP_LOOPBACK = 32768    /**< Local TCP test transport. */
} aa_capability;

/**
 * Copied daemon snapshot. Each role mask uses bit (1 << SDK role ordinal).
 * Text arrays hold inline strings. Treat device, pairing, media and phone
 * metadata as private and omit them from shared logs.
 */
typedef struct
{
    uint64_t generation;        /**< Session generation used to target commands and video. */
    uint64_t stream_generation; /**< Increments on each video Start within a session. Reset the decoder on change. */
    uint64_t hmi;               /**< Private ownership ID on video snapshots only. Never log or persist it. */
    uint64_t pairing;           /**< One-time prompt ID, or zero when none is pending. */
    uint64_t messages;          /**< Receiver message count. */
    uint64_t video_bytes;       /**< Received video payload bytes. */
    uint64_t audio_bytes;       /**< Received playback payload bytes. */
    uint64_t microphone_bytes;  /**< Transmitted microphone payload bytes. */
    uint64_t drops;             /**< Video delivery drops reported by the daemon. */
    uint32_t version;           /**< IPC version from the validated packet header. */
    uint32_t phase;             /**< Current aa_phase. */
    uint32_t policy;            /**< Current aa_policy. */
    uint32_t transport;         /**< 0 idle, 1 USB, 2 wireless, 3 loopback. */
    uint32_t capabilities;      /**< Bitwise combination of aa_capability flags. */
    uint32_t state;             /**< SDK receiver state code. */
    uint32_t protocol_minor;    /**< Negotiated Android Auto protocol minor version. */
    uint32_t configured_roles;  /**< Configured channel roles. */
    uint32_t open_roles;        /**< Open channel roles. */
    uint32_t streaming_roles;   /**< Currently streaming channel roles. */
    int32_t error;              /**< Runtime error code, zero for no error. */
    int32_t usb_error;          /**< Most recent USB worker error while retrying, otherwise zero. */
    int32_t wireless_error;     /**< Most recent wireless worker error while retrying, otherwise zero. */
    uint32_t width;             /**< Projection frame width in pixels. */
    uint32_t height;            /**< Projection frame height in pixels. */
    uint32_t fps;               /**< Requested video frames per second. */
    uint32_t contacts;          /**< Maximum simultaneous touch contacts, zero disables input. */
    uint32_t focused;           /**< Nonzero when video has focus. */
    uint32_t volume;            /**< Local playback volume in percent. */
    uint32_t muted;             /**< Nonzero when the microphone is muted. */
    uint32_t playing;           /**< Nonzero while media is playing. */
    uint32_t duration_ms;       /**< Track duration in milliseconds. */
    uint32_t elapsed_ms;        /**< Track playback position in milliseconds. */
    uint32_t call;              /**< First reported call state or UINT32_MAX when absent during projection. */
    uint32_t battery;           /**< Phone battery level or UINT32_MAX when absent during projection. */
    uint32_t signal;            /**< Signal level or UINT32_MAX when absent during projection. */
    char device[96];            /**< Transport device description. */
    char prompt[160];           /**< Current pairing or authorization prompt. */
    char title[129];            /**< Current track title. */
    char artist[129];           /**< Current track artist. */
    char album[129];            /**< Current album name. */
    char call_summary[96];      /**< Display text for the current call. */
} aa_state;

/** Zero-initialize each command and bind it to the snapshot used for the decision. */
typedef struct
{
    uint64_t generation;        /**< Copy aa_state::generation from the snapshot. */
    uint64_t stream_generation; /**< Required for touch, key, rotary, release and keyframe. */
    uint64_t hmi;               /**< Copy from the owning video subscription for display, input and keyframe. */
    uint64_t pairing;           /**< Copy aa_state::pairing for AA_CONFIRM only. */
    uint32_t command;           /**< One aa_command value. */
    int32_t args[4];            /**< Positional arguments defined by aa_command. Leave unused entries zero. */
} aa_request;

/**
 * @brief Open a local connection to the daemon under the same effective UID.
 * @param[in] path Absolute socket path in a private directory, or NULL for AA_SOCKET_DEFAULT.
 * @return A new handle, or NULL with errno set on failure.
 */
aa_client *aa_client_open(const char *path);

/**
 * @brief Release the connection, subscription and any video buffer.
 * @param[in] client Handle to destroy, or NULL. Do not reuse a closed handle.
 */
void aa_client_close(aa_client *client);

/**
 * @brief Subscribe once on a connection and receive an initial status event.
 * @param[in] client Open, unsubscribed connection reserved for reading events.
 * @param[in] video Zero for status only, nonzero to also claim the single video subscription.
 * @return Zero on success or -1 with errno set. EBUSY indicates another video subscriber.
 */
int aa_client_subscribe(aa_client *client, int video);

/**
 * @brief Read one event, reassembling video fragments internally.
 * @param[in] client Subscribed connection.
 * @param[out] state Required snapshot destination. AA_VIDEO updates only generation and stream_generation.
 * @param[out] bytes Caller buffer of AA_VIDEO_MAX bytes for video, or NULL for status only.
 * @param[in] capacity Available bytes in the buffer, zero for status only.
 * @param[out] length Optional video byte count, including the required size on EMSGSIZE.
 * @param[out] timestamp_us Optional video timestamp in microseconds.
 * @param[in] timeout_ms Maximum wait in milliseconds, zero to poll, negative to wait indefinitely.
 * @return AA_STATUS or AA_VIDEO on success, zero on timeout, or -1 with errno set.
 * @note An undersized buffer consumes the payload and returns EMSGSIZE.
 */
int aa_client_next(aa_client *client, aa_state *state, void *bytes, size_t capacity, size_t *length,
                   uint64_t *timestamp_us, int timeout_ms);

/**
 * @brief Send one command and wait for the daemon's acknowledgement.
 * @param[in] client Open connection separate from the event subscription.
 * @param[in] request Command with the observed generation and any required prompt ID.
 * @return Zero on acknowledgement or -1 with errno set. ESTALE indicates a stale
 * generation, stream, ownership ID or pairing ID. Obtain a fresh snapshot before retrying.
 * @note While video is subscribed, only its HMI may send display, input or
 * keyframe commands. Use one persistent command connection for held input.
 * Without video, one command connection may own input for diagnostics.
 * Competing owners receive EBUSY. Closing either owner connection releases
 * held input. After event loss, close both connections and resubscribe.
 */
int aa_client_send(aa_client *client, const aa_request *request);
#ifdef __cplusplus
}
#endif
#endif
