#include "lanhub/lanhub.h"
#include "engine.hpp"

#include <cstdlib>
#include <cstring>
#include <new>

struct LanhubHandle {
    lanhub::LanhubEngine engine;
    std::mutex cache_mutex;
    std::string relay_config_cache;

    explicit LanhubHandle(const LanhubConfig& cfg) : engine(cfg) {}
};

extern "C" {

LanhubHandle* lanhub_create(const LanhubConfig* config) {
    if (config == nullptr) {
        return nullptr;
    }
    try {
        return new LanhubHandle(*config);
    } catch (...) {
        return nullptr;
    }
}

void lanhub_destroy(LanhubHandle* handle) {
    delete handle;
}

int32_t lanhub_start(LanhubHandle* handle) {
    if (handle == nullptr) return -1;
    return handle->engine.start() ? 0 : -1;
}

void lanhub_stop(LanhubHandle* handle) {
    if (handle != nullptr) {
        handle->engine.stop();
    }
}

void lanhub_set_event_callback(
    LanhubHandle* handle,
    LanhubEventCallback callback,
    void* user_data
) {
    if (handle != nullptr) {
        handle->engine.set_event_callback(callback, user_data);
    }
}

void lanhub_set_video_callback(
    LanhubHandle* handle,
    LanhubVideoCallback callback,
    void* user_data
) {
    if (handle != nullptr) {
        handle->engine.set_video_callback(callback, user_data);
    }
}

void lanhub_trigger_scan(LanhubHandle* handle) {
    if (handle != nullptr) {
        handle->engine.trigger_scan();
    }
}

void lanhub_update_local_status(LanhubHandle* handle, const LanhubLocalStatus* status) {
    if (handle != nullptr && status != nullptr) {
        handle->engine.update_local_status(*status);
    }
}

void lanhub_update_local_notifications(LanhubHandle* handle, const char* notifications_json) {
    if (handle != nullptr) {
        handle->engine.update_local_notifications(notifications_json ? notifications_json : "[]");
    }
}

int32_t lanhub_start_pair(LanhubHandle* handle, const char* peer_device_id) {
    if (handle == nullptr || peer_device_id == nullptr) return -1;
    return handle->engine.start_pair(peer_device_id) ? 0 : -1;
}

int32_t lanhub_submit_pair_pin(LanhubHandle* handle, const char* session_id, const char* pin) {
    if (handle == nullptr || session_id == nullptr || pin == nullptr) return -1;
    return handle->engine.submit_pair_pin(session_id, pin) ? 0 : -1;
}

int32_t lanhub_cancel_pair(LanhubHandle* handle, const char* session_id) {
    if (handle == nullptr || session_id == nullptr) return -1;
    return handle->engine.cancel_pair(session_id) ? 0 : -1;
}

int32_t lanhub_unpair(LanhubHandle* handle, const char* peer_device_id) {
    if (handle == nullptr || peer_device_id == nullptr) return -1;
    return handle->engine.unpair(peer_device_id) ? 0 : -1;
}

int32_t lanhub_send_clipboard_text(LanhubHandle* handle, const char* text) {
    if (handle == nullptr || text == nullptr) return -1;
    return handle->engine.send_clipboard_text(text) ? 0 : -1;
}

int32_t lanhub_send_clipboard_image(
    LanhubHandle* handle,
    const uint8_t* png_bytes,
    size_t png_len
) {
    if (handle == nullptr || png_bytes == nullptr || png_len == 0) return -1;
    return handle->engine.send_clipboard_image(png_bytes, png_len) ? 0 : -1;
}

int32_t lanhub_send_image_file(
    LanhubHandle* handle,
    const char* peer_device_id,
    const char* file_path,
    const char* display_name
) {
    if (handle == nullptr || file_path == nullptr) return -1;
    return handle->engine.send_image_file(
               peer_device_id ? peer_device_id : "",
               file_path,
               display_name ? display_name : ""
           )
               ? 0
               : -1;
}

int32_t lanhub_remote_request_start(
    LanhubHandle* handle,
    const char* peer_device_id,
    int32_t max_fps,
    int32_t max_width,
    int32_t bitrate_kbps
) {
    if (handle == nullptr || peer_device_id == nullptr) return -1;
    return handle->engine.remote_request_start(peer_device_id, max_fps, max_width, bitrate_kbps, LANHUB_CODEC_H264_ANNEXB) ? 0 : -1;
}

int32_t lanhub_remote_request_start_codec(
    LanhubHandle* handle,
    const char* peer_device_id,
    int32_t max_fps,
    int32_t max_width,
    int32_t bitrate_kbps,
    uint8_t prefer_codec
) {
    if (handle == nullptr || peer_device_id == nullptr) return -1;
    return handle->engine.remote_request_start(peer_device_id, max_fps, max_width, bitrate_kbps, prefer_codec) ? 0 : -1;
}

int32_t lanhub_remote_request_stop(LanhubHandle* handle, const char* peer_device_id) {
    if (handle == nullptr || peer_device_id == nullptr) return -1;
    return handle->engine.remote_request_stop(peer_device_id) ? 0 : -1;
}

int32_t lanhub_remote_request_keyframe(LanhubHandle* handle, const char* peer_device_id) {
    if (handle == nullptr || peer_device_id == nullptr) return -1;
    return handle->engine.remote_request_keyframe(peer_device_id) ? 0 : -1;
}

int32_t lanhub_remote_send_video_frame(
    LanhubHandle* handle,
    const char* peer_device_id,
    uint16_t width,
    uint16_t height,
    uint8_t codec,
    uint8_t is_keyframe,
    const uint8_t* data,
    size_t len
) {
    if (handle == nullptr || peer_device_id == nullptr || data == nullptr || len == 0) return -1;
    return handle->engine.remote_send_video_frame(peer_device_id, width, height, codec, is_keyframe, data, len) ? 0 : -1;
}

int32_t lanhub_remote_send_input(
    LanhubHandle* handle,
    const char* peer_device_id,
    const char* input_json
) {
    if (handle == nullptr || peer_device_id == nullptr || input_json == nullptr) return -1;
    return handle->engine.remote_send_input(peer_device_id, input_json) ? 0 : -1;
}

int32_t lanhub_set_relay_config(
    LanhubHandle* handle,
    const char* host,
    uint16_t port,
    const char* token
) {
    if (handle == nullptr) return -1;
    return handle->engine.set_relay_config(host ? host : "", port, token ? token : "") ? 0 : -1;
}

const char* lanhub_get_relay_config_json(LanhubHandle* handle) {
    if (handle == nullptr) return "{}";
    std::lock_guard<std::mutex> lock(handle->cache_mutex);
    handle->relay_config_cache = handle->engine.get_relay_config_json();
    return handle->relay_config_cache.c_str();
}

const char* lanhub_get_device_id(const LanhubHandle* handle) {
    if (handle == nullptr) return "";
    return handle->engine.device_id().c_str();
}

const char* lanhub_get_fingerprint_short(const LanhubHandle* handle) {
    if (handle == nullptr) return "";
    return handle->engine.fp_short().c_str();
}

uint16_t lanhub_get_service_port(const LanhubHandle* handle) {
    if (handle == nullptr) return 0;
    return handle->engine.service_port();
}

char* lanhub_get_peers_json(LanhubHandle* handle) {
    if (handle == nullptr) return nullptr;
    std::string json = handle->engine.get_peers_json();
    char* copy = static_cast<char*>(std::malloc(json.size() + 1));
    if (copy == nullptr) return nullptr;
    std::memcpy(copy, json.data(), json.size() + 1);
    return copy;
}

void lanhub_free_string(char* str) {
    std::free(str);
}

} // extern "C"
