#include "napi/native_api.h"
#include "lanhub/lanhub.h"

#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {

struct NapiEventPayload {
    int32_t event_type = 0;
    std::string json;
};

struct NapiVideoPayload {
    std::string peer_id;
    uint16_t width = 0;
    uint16_t height = 0;
    uint8_t codec = 0;
    std::vector<uint8_t> bytes;
};

std::mutex g_mutex;
LanhubHandle* g_handle = nullptr;
napi_threadsafe_function g_tsfn = nullptr;
napi_threadsafe_function g_video_tsfn = nullptr;

std::string get_string_arg(napi_env env, napi_value val) {
    size_t len = 0;
    if (napi_get_value_string_utf8(env, val, nullptr, 0, &len) != napi_ok) return {};
    std::string out(len, '\0');
    napi_get_value_string_utf8(env, val, out.data(), len + 1, &len);
    return out;
}

void call_js_event(napi_env env, napi_value js_cb, void*, void* data) {
    auto* ev = static_cast<NapiEventPayload*>(data);
    if (env == nullptr || js_cb == nullptr || ev == nullptr) {
        delete ev;
        return;
    }
    napi_value argv[2];
    napi_create_int32(env, ev->event_type, &argv[0]);
    napi_create_string_utf8(env, ev->json.c_str(), ev->json.size(), &argv[1]);
    napi_value undef = nullptr;
    napi_get_undefined(env, &undef);
    napi_call_function(env, undef, js_cb, 2, argv, nullptr);
    delete ev;
}

void on_core_event(LanhubEventType type, const char* json_payload, void*) {
    napi_threadsafe_function tsfn = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        tsfn = g_tsfn;
    }
    if (tsfn == nullptr) return;
    auto* ev = new NapiEventPayload{static_cast<int32_t>(type), json_payload ? json_payload : "{}"};
    if (napi_call_threadsafe_function(tsfn, ev, napi_tsfn_nonblocking) != napi_ok) {
        delete ev;
    }
}

void call_js_video(napi_env env, napi_value js_cb, void*, void* data) {
    auto* vf = static_cast<NapiVideoPayload*>(data);
    if (env == nullptr || js_cb == nullptr || vf == nullptr) {
        delete vf;
        return;
    }
    napi_value argv[5]{};
    napi_create_string_utf8(env, vf->peer_id.c_str(), vf->peer_id.size(), &argv[0]);
    napi_create_int32(env, static_cast<int32_t>(vf->width), &argv[1]);
    napi_create_int32(env, static_cast<int32_t>(vf->height), &argv[2]);
    napi_create_int32(env, static_cast<int32_t>(vf->codec), &argv[3]);
    void* ab_data = nullptr;
    napi_create_arraybuffer(env, vf->bytes.size(), &ab_data, &argv[4]);
    if (ab_data != nullptr && !vf->bytes.empty()) {
        std::memcpy(ab_data, vf->bytes.data(), vf->bytes.size());
    }
    napi_value undef = nullptr;
    napi_get_undefined(env, &undef);
    napi_call_function(env, undef, js_cb, 5, argv, nullptr);
    delete vf;
}

void on_core_video(
    const char* peer_device_id,
    uint16_t width,
    uint16_t height,
    uint8_t codec,
    uint8_t,
    const uint8_t* data,
    size_t len,
    void*
) {
    if (data == nullptr || len == 0) return;
    napi_threadsafe_function tsfn = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        tsfn = g_video_tsfn;
    }
    if (tsfn == nullptr) return;
    auto* vf = new NapiVideoPayload();
    vf->peer_id = peer_device_id ? peer_device_id : "";
    vf->width = width;
    vf->height = height;
    vf->codec = codec;
    vf->bytes.assign(data, data + len);
    if (napi_call_threadsafe_function(tsfn, vf, napi_tsfn_nonblocking) != napi_ok) {
        delete vf;
    }
}

napi_value js_init(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value args[3]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);

    std::string name = argc > 0 ? get_string_arg(env, args[0]) : "HarmonyOS Device";
    std::string data_dir = argc > 1 ? get_string_arg(env, args[1]) : "";

    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_handle != nullptr) {
        lanhub_set_video_callback(g_handle, nullptr, nullptr);
        lanhub_set_event_callback(g_handle, nullptr, nullptr);
        lanhub_stop(g_handle);
        lanhub_destroy(g_handle);
        g_handle = nullptr;
    }
    if (g_tsfn != nullptr) {
        napi_release_threadsafe_function(g_tsfn, napi_tsfn_abort);
        g_tsfn = nullptr;
    }
    if (g_video_tsfn != nullptr) {
        napi_release_threadsafe_function(g_video_tsfn, napi_tsfn_abort);
        g_video_tsfn = nullptr;
    }

    if (argc > 2) {
        napi_value res_name = nullptr;
        napi_create_string_utf8(env, "LanHubEvent", NAPI_AUTO_LENGTH, &res_name);
        napi_create_threadsafe_function(
            env, args[2], nullptr, res_name, 0, 1, nullptr, nullptr, nullptr, call_js_event, &g_tsfn
        );
    }

    LanhubConfig cfg{};
    cfg.device_id = nullptr;
    cfg.device_name = name.c_str();
    cfg.os_type = LANHUB_OS_HARMONYOS;
    cfg.data_dir = data_dir.c_str();
    cfg.service_port = 53317;
    cfg.discovery_port = 53318;

    g_handle = lanhub_create(&cfg);
    if (g_handle != nullptr) {
        lanhub_set_event_callback(g_handle, on_core_event, nullptr);
        lanhub_set_video_callback(g_handle, on_core_video, nullptr);
    }

    napi_value ret = nullptr;
    napi_get_boolean(env, g_handle != nullptr, &ret);
    return ret;
}

napi_value js_start(napi_env env, napi_callback_info) {
    std::lock_guard<std::mutex> lock(g_mutex);
    bool ok = (g_handle != nullptr && lanhub_start(g_handle) == 0);
    napi_value ret = nullptr;
    napi_get_boolean(env, ok, &ret);
    return ret;
}

napi_value js_stop(napi_env env, napi_callback_info) {
    LanhubHandle* h = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        h = g_handle;
    }
    if (h != nullptr) lanhub_stop(h);
    napi_value undef = nullptr;
    napi_get_undefined(env, &undef);
    return undef;
}

napi_value js_trigger_scan(napi_env env, napi_callback_info) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_handle != nullptr) lanhub_trigger_scan(g_handle);
    napi_value undef = nullptr;
    napi_get_undefined(env, &undef);
    return undef;
}

napi_value js_update_status(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value args[4]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);

    int32_t bat = -1;
    bool chg = false;
    int64_t rx = 0, tx = 0;
    if (argc > 0) napi_get_value_int32(env, args[0], &bat);
    if (argc > 1) napi_get_value_bool(env, args[1], &chg);
    if (argc > 2) napi_get_value_int64(env, args[2], &rx);
    if (argc > 3) napi_get_value_int64(env, args[3], &tx);

    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_handle != nullptr) {
        LanhubLocalStatus st{bat, chg ? 1 : 0, rx > 0 ? static_cast<uint64_t>(rx) : 0, tx > 0 ? static_cast<uint64_t>(tx) : 0, -1};
        lanhub_update_local_status(g_handle, &st);
    }
    napi_value undef = nullptr;
    napi_get_undefined(env, &undef);
    return undef;
}

napi_value js_start_pair(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::string pid = argc > 0 ? get_string_arg(env, args[0]) : "";
    std::lock_guard<std::mutex> lock(g_mutex);
    bool ok = (g_handle != nullptr && lanhub_start_pair(g_handle, pid.c_str()) == 0);
    napi_value ret = nullptr;
    napi_get_boolean(env, ok, &ret);
    return ret;
}

napi_value js_submit_pin(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::string sid = argc > 0 ? get_string_arg(env, args[0]) : "";
    std::string pin = argc > 1 ? get_string_arg(env, args[1]) : "";
    std::lock_guard<std::mutex> lock(g_mutex);
    bool ok = (g_handle != nullptr && lanhub_submit_pair_pin(g_handle, sid.c_str(), pin.c_str()) == 0);
    napi_value ret = nullptr;
    napi_get_boolean(env, ok, &ret);
    return ret;
}

napi_value js_cancel_pair(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::string sid = argc > 0 ? get_string_arg(env, args[0]) : "";
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_handle != nullptr) lanhub_cancel_pair(g_handle, sid.c_str());
    napi_value undef = nullptr;
    napi_get_undefined(env, &undef);
    return undef;
}

napi_value js_unpair(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::string pid = argc > 0 ? get_string_arg(env, args[0]) : "";
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_handle != nullptr) lanhub_unpair(g_handle, pid.c_str());
    napi_value undef = nullptr;
    napi_get_undefined(env, &undef);
    return undef;
}

napi_value js_send_clipboard_text(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::string text = argc > 0 ? get_string_arg(env, args[0]) : "";
    std::lock_guard<std::mutex> lock(g_mutex);
    bool ok = (g_handle != nullptr && lanhub_send_clipboard_text(g_handle, text.c_str()) == 0);
    napi_value ret = nullptr;
    napi_get_boolean(env, ok, &ret);
    return ret;
}

napi_value js_send_image_file(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value args[3]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::string pid = argc > 0 ? get_string_arg(env, args[0]) : "";
    std::string path = argc > 1 ? get_string_arg(env, args[1]) : "";
    std::string name = argc > 2 ? get_string_arg(env, args[2]) : "";
    std::lock_guard<std::mutex> lock(g_mutex);
    bool ok = (g_handle != nullptr && lanhub_send_image_file(g_handle, pid.empty() ? nullptr : pid.c_str(), path.c_str(), name.c_str()) == 0);
    napi_value ret = nullptr;
    napi_get_boolean(env, ok, &ret);
    return ret;
}

napi_value js_get_fp(napi_env env, napi_callback_info) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const char* fp = g_handle != nullptr ? lanhub_get_fingerprint_short(g_handle) : "";
    napi_value ret = nullptr;
    napi_create_string_utf8(env, fp, NAPI_AUTO_LENGTH, &ret);
    return ret;
}

napi_value js_set_video_callback(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);

    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_video_tsfn != nullptr) {
        napi_release_threadsafe_function(g_video_tsfn, napi_tsfn_abort);
        g_video_tsfn = nullptr;
    }
    if (argc > 0) {
        napi_value res_name = nullptr;
        napi_create_string_utf8(env, "LanHubVideo", NAPI_AUTO_LENGTH, &res_name);
        napi_create_threadsafe_function(
            env, args[0], nullptr, res_name, 4, 1, nullptr, nullptr, nullptr, call_js_video, &g_video_tsfn
        );
    }
    napi_value undef = nullptr;
    napi_get_undefined(env, &undef);
    return undef;
}

napi_value js_remote_start(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value args[4]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::string pid = argc > 0 ? get_string_arg(env, args[0]) : "";
    int32_t max_fps = 15, max_w = 960, prefer_codec = 2;
    if (argc > 1) napi_get_value_int32(env, args[1], &max_fps);
    if (argc > 2) napi_get_value_int32(env, args[2], &max_w);
    if (argc > 3) napi_get_value_int32(env, args[3], &prefer_codec);

    std::lock_guard<std::mutex> lock(g_mutex);
    bool ok = (g_handle != nullptr &&
               lanhub_remote_request_start_codec(g_handle, pid.c_str(), max_fps, max_w, 2500, static_cast<uint8_t>(prefer_codec)) == 0);
    napi_value ret = nullptr;
    napi_get_boolean(env, ok, &ret);
    return ret;
}

napi_value js_remote_stop(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::string pid = argc > 0 ? get_string_arg(env, args[0]) : "";
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_handle != nullptr) lanhub_remote_request_stop(g_handle, pid.c_str());
    napi_value undef = nullptr;
    napi_get_undefined(env, &undef);
    return undef;
}

napi_value js_remote_send_input(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::string pid = argc > 0 ? get_string_arg(env, args[0]) : "";
    std::string json = argc > 1 ? get_string_arg(env, args[1]) : "";
    std::lock_guard<std::mutex> lock(g_mutex);
    bool ok = (g_handle != nullptr && lanhub_remote_send_input(g_handle, pid.c_str(), json.c_str()) == 0);
    napi_value ret = nullptr;
    napi_get_boolean(env, ok, &ret);
    return ret;
}

napi_value js_set_relay_config(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value args[3]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    std::string host = argc > 0 ? get_string_arg(env, args[0]) : "";
    int32_t port = 0;
    if (argc > 1) napi_get_value_int32(env, args[1], &port);
    std::string token = argc > 2 ? get_string_arg(env, args[2]) : "";
    uint16_t p = (port > 0 && port <= 65535) ? static_cast<uint16_t>(port) : 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    bool ok = (g_handle != nullptr && lanhub_set_relay_config(g_handle, host.c_str(), p, token.c_str()) == 0);
    napi_value ret = nullptr;
    napi_get_boolean(env, ok, &ret);
    return ret;
}

napi_value js_get_relay_config_json(napi_env env, napi_callback_info) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const char* json = g_handle != nullptr ? lanhub_get_relay_config_json(g_handle) : "{}";
    napi_value ret = nullptr;
    napi_create_string_utf8(env, json, NAPI_AUTO_LENGTH, &ret);
    return ret;
}

extern "C" {
static napi_value Init(napi_env env, napi_value exports) {
    napi_property_descriptor desc[] = {
        {"init", nullptr, js_init, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"start", nullptr, js_start, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"stop", nullptr, js_stop, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"triggerScan", nullptr, js_trigger_scan, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"updateStatus", nullptr, js_update_status, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"startPair", nullptr, js_start_pair, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"submitPin", nullptr, js_submit_pin, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"cancelPair", nullptr, js_cancel_pair, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"unpair", nullptr, js_unpair, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendClipboardText", nullptr, js_send_clipboard_text, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendImageFile", nullptr, js_send_image_file, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"getFingerprintShort", nullptr, js_get_fp, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setVideoCallback", nullptr, js_set_video_callback, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"remoteStart", nullptr, js_remote_start, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"remoteStop", nullptr, js_remote_stop, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"remoteSendInput", nullptr, js_remote_send_input, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setRelayConfig", nullptr, js_set_relay_config, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"getRelayConfigJson", nullptr, js_get_relay_config_json, nullptr, nullptr, nullptr, napi_default, nullptr}
    };
    napi_define_properties(env, exports, sizeof(desc) / sizeof(desc[0]), desc);
    return exports;
}
}

static napi_module lanhubModule = {
    .nm_version = 1,
    .nm_flags = 0,
    .nm_filename = nullptr,
    .nm_register_func = Init,
    .nm_modname = "lanhub_napi",
    .nm_priv = nullptr,
    .reserved = {0}
};

extern "C" __attribute__((constructor)) void RegisterLanhubModule(void) {
    napi_module_register(&lanhubModule);
}

} // namespace
