#include "lanhub/lanhub.h"
#include "engine.hpp"

#include <cstdlib>
#include <cstring>
#include <new>

struct LanhubHandle {
    lanhub::LanhubEngine engine;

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
    if (handle == nullptr) {
        return -1;
    }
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

const char* lanhub_get_device_id(const LanhubHandle* handle) {
    if (handle == nullptr) {
        return "";
    }
    return handle->engine.device_id().c_str();
}

const char* lanhub_get_fingerprint_short(const LanhubHandle* handle) {
    if (handle == nullptr) {
        return "";
    }
    return handle->engine.fp_short().c_str();
}

char* lanhub_get_peers_json(LanhubHandle* handle) {
    if (handle == nullptr) {
        return nullptr;
    }
    std::string json = handle->engine.get_peers_json();
    char* copy = static_cast<char*>(std::malloc(json.size() + 1));
    if (copy == nullptr) {
        return nullptr;
    }
    std::memcpy(copy, json.data(), json.size() + 1);
    return copy;
}

void lanhub_free_string(char* str) {
    std::free(str);
}

} // extern "C"
