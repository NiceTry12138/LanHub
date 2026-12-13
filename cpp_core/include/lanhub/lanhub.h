#ifndef LANHUB_LANHUB_H
#define LANHUB_LANHUB_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LanhubHandle LanhubHandle;

typedef enum LanhubOsType {
    LANHUB_OS_UNKNOWN = 0,
    LANHUB_OS_MACOS = 1,
    LANHUB_OS_ANDROID = 2,
    LANHUB_OS_IOS = 3,
    LANHUB_OS_WINDOWS = 4,
    LANHUB_OS_LINUX = 5
} LanhubOsType;

typedef enum LanhubEventType {
    LANHUB_EVENT_PEERS_CHANGED = 1,
    LANHUB_EVENT_LOG = 2,
    LANHUB_EVENT_PAIR_PIN_DISPLAY = 3,
    LANHUB_EVENT_PAIR_RESULT = 4,
    LANHUB_EVENT_CLIPBOARD_RECEIVED = 5,
    LANHUB_EVENT_TRANSFER_PROGRESS = 6
} LanhubEventType;

typedef struct LanhubConfig {
    const char* device_id;      /* Optional; NULL or empty to auto-generate & persist */
    const char* device_name;    /* Display name, e.g. "MacBook Pro" */
    LanhubOsType os_type;       /* Local OS identifier */
    const char* data_dir;       /* Writable directory for identity & trusted peers */
    uint16_t service_port;      /* HTTPS/WSS port (0 -> default 53317) */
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

/* Lifecycle */
LanhubHandle* lanhub_create(const LanhubConfig* config);
void lanhub_destroy(LanhubHandle* handle);

int32_t lanhub_start(LanhubHandle* handle);
void lanhub_stop(LanhubHandle* handle);

void lanhub_set_event_callback(
    LanhubHandle* handle,
    LanhubEventCallback callback,
    void* user_data
);

/* Discovery & Status */
void lanhub_trigger_scan(LanhubHandle* handle);
void lanhub_update_local_status(LanhubHandle* handle, const LanhubLocalStatus* status);

/* Inspection */
const char* lanhub_get_device_id(const LanhubHandle* handle);
const char* lanhub_get_fingerprint_short(const LanhubHandle* handle);
char* lanhub_get_peers_json(LanhubHandle* handle);
void lanhub_free_string(char* str);

#ifdef __cplusplus
}
#endif

#endif /* LANHUB_LANHUB_H */
