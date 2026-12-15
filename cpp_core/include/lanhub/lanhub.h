#ifndef LANHUB_LANHUB_H
#define LANHUB_LANHUB_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(LANHUB_SHARED)
#  if defined(LANHUB_EXPORTS)
#    define LANHUB_API __declspec(dllexport)
#  else
#    define LANHUB_API __declspec(dllimport)
#  endif
#else
#  define LANHUB_API
#endif

typedef struct LanhubHandle LanhubHandle;

typedef enum LanhubOsType {
    LANHUB_OS_UNKNOWN = 0,
    LANHUB_OS_MACOS = 1,
    LANHUB_OS_ANDROID = 2,
    LANHUB_OS_IOS = 3,
    LANHUB_OS_WINDOWS = 4,
    LANHUB_OS_LINUX = 5,
    LANHUB_OS_HARMONYOS = 6
} LanhubOsType;

typedef enum LanhubEventType {
    LANHUB_EVENT_PEERS_CHANGED = 1,
    LANHUB_EVENT_LOG = 2,
    LANHUB_EVENT_PAIR_PIN_DISPLAY = 3,
    LANHUB_EVENT_PAIR_RESULT = 4,
    LANHUB_EVENT_CLIPBOARD_RECEIVED = 5,
    LANHUB_EVENT_TRANSFER_PROGRESS = 6,
    LANHUB_EVENT_PAIR_INPUT_REQUIRED = 7,
    LANHUB_EVENT_NOTIFICATIONS_RECEIVED = 8,
    LANHUB_EVENT_REMOTE_SESSION = 9,
    LANHUB_EVENT_REMOTE_INPUT = 10,
    LANHUB_EVENT_RELAY_STATUS = 11
} LanhubEventType;

typedef enum LanhubVideoCodec {
    LANHUB_CODEC_H264_ANNEXB = 1,
    LANHUB_CODEC_JPEG = 2
} LanhubVideoCodec;

typedef struct LanhubConfig {
    const char* device_id;      /* Optional; NULL or empty to auto-generate & persist */
    const char* device_name;    /* Display name, e.g. "MacBook Pro" */
    LanhubOsType os_type;       /* Local OS identifier */
    const char* data_dir;       /* Writable directory for identity, trusted peers & received files */
    uint16_t service_port;      /* Encrypted TCP port (0 -> default 53317) */
    uint16_t discovery_port;    /* UDP discovery port (0 -> default 53318) */
} LanhubConfig;

typedef struct LanhubLocalStatus {
    int32_t battery_pct;           /* 0..100, or -1 if unavailable */
    int32_t is_charging;           /* 0 = false, 1 = true */
    uint64_t net_rx_bps;           /* Download bytes per second */
    uint64_t net_tx_bps;           /* Upload bytes per second */
    int32_t unread_notifications;  /* >= 0, or -1 if unsupported/ungranted */
} LanhubLocalStatus;

typedef void (*LanhubEventCallback)(
    LanhubEventType event_type,
    const char* json_payload,
    void* user_data
);

typedef void (*LanhubVideoCallback)(
    const char* peer_device_id,
    uint16_t width,
    uint16_t height,
    uint8_t codec,
    uint8_t is_keyframe,
    const uint8_t* data,
    size_t len,
    void* user_data
);

/* Lifecycle */
LANHUB_API LanhubHandle* lanhub_create(const LanhubConfig* config);
LANHUB_API void lanhub_destroy(LanhubHandle* handle);

LANHUB_API int32_t lanhub_start(LanhubHandle* handle);
LANHUB_API void lanhub_stop(LanhubHandle* handle);

LANHUB_API void lanhub_set_event_callback(
    LanhubHandle* handle,
    LanhubEventCallback callback,
    void* user_data
);

LANHUB_API void lanhub_set_video_callback(
    LanhubHandle* handle,
    LanhubVideoCallback callback,
    void* user_data
);

/* Discovery & Status */
LANHUB_API void lanhub_trigger_scan(LanhubHandle* handle);
LANHUB_API void lanhub_update_local_status(LanhubHandle* handle, const LanhubLocalStatus* status);
LANHUB_API void lanhub_update_local_notifications(LanhubHandle* handle, const char* notifications_json);

/* 6-digit PIN Pairing & Trust */
LANHUB_API int32_t lanhub_start_pair(LanhubHandle* handle, const char* peer_device_id);
LANHUB_API int32_t lanhub_submit_pair_pin(LanhubHandle* handle, const char* session_id, const char* pin);
LANHUB_API int32_t lanhub_cancel_pair(LanhubHandle* handle, const char* session_id);
LANHUB_API int32_t lanhub_unpair(LanhubHandle* handle, const char* peer_device_id);

/* Clipboard Sharing (Text & PNG Image) */
LANHUB_API int32_t lanhub_send_clipboard_text(LanhubHandle* handle, const char* text);
LANHUB_API int32_t lanhub_send_clipboard_image(
    LanhubHandle* handle,
    const uint8_t* png_bytes,
    size_t png_len
);

/* Original Image File Transfer (peer_device_id == NULL/empty broadcasts to all paired peers) */
LANHUB_API int32_t lanhub_send_image_file(
    LanhubHandle* handle,
    const char* peer_device_id,
    const char* file_path,
    const char* display_name
);

/* Remote Control (Screen Video Stream + Input Injection) */
LANHUB_API int32_t lanhub_remote_request_start(
    LanhubHandle* handle,
    const char* peer_device_id,
    int32_t max_fps,
    int32_t max_width,
    int32_t bitrate_kbps
);
LANHUB_API int32_t lanhub_remote_request_start_codec(
    LanhubHandle* handle,
    const char* peer_device_id,
    int32_t max_fps,
    int32_t max_width,
    int32_t bitrate_kbps,
    uint8_t prefer_codec
);
LANHUB_API int32_t lanhub_remote_request_stop(LanhubHandle* handle, const char* peer_device_id);
LANHUB_API int32_t lanhub_remote_request_keyframe(LanhubHandle* handle, const char* peer_device_id);
LANHUB_API int32_t lanhub_remote_send_video_frame(
    LanhubHandle* handle,
    const char* peer_device_id,
    uint16_t width,
    uint16_t height,
    uint8_t codec,
    uint8_t is_keyframe,
    const uint8_t* data,
    size_t len
);
LANHUB_API int32_t lanhub_remote_send_input(
    LanhubHandle* handle,
    const char* peer_device_id,
    const char* input_json
);

/* Optional additive relay server (LAN discovery/direct always remains active alongside relay).
 * Pass empty host or port == 0 to disable relay and use LAN only.
 */
LANHUB_API int32_t lanhub_set_relay_config(
    LanhubHandle* handle,
    const char* host,
    uint16_t port,
    const char* token
);
LANHUB_API const char* lanhub_get_relay_config_json(LanhubHandle* handle);

/* Inspection */
LANHUB_API const char* lanhub_get_device_id(const LanhubHandle* handle);
LANHUB_API const char* lanhub_get_fingerprint_short(const LanhubHandle* handle);
LANHUB_API uint16_t lanhub_get_service_port(const LanhubHandle* handle);
LANHUB_API char* lanhub_get_peers_json(LanhubHandle* handle);
LANHUB_API void lanhub_free_string(char* str);

#ifdef __cplusplus
}
#endif

#endif /* LANHUB_LANHUB_H */
