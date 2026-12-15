#include <jni.h>
#include <android/log.h>
#include "lanhub/lanhub.h"

#include <mutex>
#include <string>

namespace {

constexpr const char* kLogTag = "LanHubJNI";

struct JniBridgeContext {
    JavaVM* jvm = nullptr;
    jobject callback_obj = nullptr;
    jmethodID on_event_method = nullptr;
    jmethodID on_video_method = nullptr;
    LanhubHandle* handle = nullptr;
    std::mutex mutex;
};

JNIEnv* attach_jni(JavaVM* jvm, bool& did_attach) {
    JNIEnv* env = nullptr;
    did_attach = false;
    jint status = jvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (status == JNI_EDETACHED) {
        if (jvm->AttachCurrentThread(&env, nullptr) != JNI_OK || env == nullptr) {
            return nullptr;
        }
        did_attach = true;
    } else if (status != JNI_OK || env == nullptr) {
        return nullptr;
    }
    return env;
}

void on_core_event(LanhubEventType event_type, const char* json_payload, void* user_data) {
    auto* ctx = static_cast<JniBridgeContext*>(user_data);
    if (ctx == nullptr || ctx->jvm == nullptr) return;

    jobject cb_obj = nullptr;
    jmethodID cb_method = nullptr;
    {
        std::lock_guard<std::mutex> lock(ctx->mutex);
        cb_obj = ctx->callback_obj;
        cb_method = ctx->on_event_method;
    }
    if (cb_obj == nullptr || cb_method == nullptr) return;

    bool did_attach = false;
    JNIEnv* env = attach_jni(ctx->jvm, did_attach);
    if (env == nullptr) return;

    jstring jpayload = env->NewStringUTF(json_payload ? json_payload : "{}");
    env->CallVoidMethod(cb_obj, cb_method, static_cast<jint>(event_type), jpayload);
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
    }
    if (jpayload != nullptr) env->DeleteLocalRef(jpayload);
    if (did_attach) ctx->jvm->DetachCurrentThread();
}

void on_core_video(
    const char* peer_device_id,
    uint16_t width,
    uint16_t height,
    uint8_t codec,
    uint8_t is_keyframe,
    const uint8_t* data,
    size_t len,
    void* user_data
) {
    auto* ctx = static_cast<JniBridgeContext*>(user_data);
    if (ctx == nullptr || ctx->jvm == nullptr || data == nullptr || len == 0) return;

    jobject cb_obj = nullptr;
    jmethodID video_method = nullptr;
    {
        std::lock_guard<std::mutex> lock(ctx->mutex);
        cb_obj = ctx->callback_obj;
        video_method = ctx->on_video_method;
    }
    if (cb_obj == nullptr || video_method == nullptr) return;

    bool did_attach = false;
    JNIEnv* env = attach_jni(ctx->jvm, did_attach);
    if (env == nullptr) return;

    jstring jpeer = env->NewStringUTF(peer_device_id ? peer_device_id : "");
    jbyteArray jbytes = env->NewByteArray(static_cast<jsize>(len));
    if (jbytes != nullptr) {
        env->SetByteArrayRegion(jbytes, 0, static_cast<jsize>(len), reinterpret_cast<const jbyte*>(data));
        env->CallVoidMethod(
            cb_obj,
            video_method,
            jpeer,
            static_cast<jint>(width),
            static_cast<jint>(height),
            static_cast<jint>(codec),
            is_keyframe != 0 ? JNI_TRUE : JNI_FALSE,
            jbytes
        );
        if (env->ExceptionCheck()) {
            env->ExceptionDescribe();
            env->ExceptionClear();
        }
        env->DeleteLocalRef(jbytes);
    }
    if (jpeer != nullptr) env->DeleteLocalRef(jpeer);
    if (did_attach) ctx->jvm->DetachCurrentThread();
}

std::string jstring_to_std(JNIEnv* env, jstring jstr) {
    if (jstr == nullptr) return {};
    const char* utf = env->GetStringUTFChars(jstr, nullptr);
    if (utf == nullptr) return {};
    std::string out(utf);
    env->ReleaseStringUTFChars(jstr, utf);
    return out;
}

} // namespace

extern "C" {

JNIEXPORT jlong JNICALL
Java_com_lanhub_app_LanHubBridge_nativeCreate(
    JNIEnv* env,
    jobject thiz,
    jstring deviceName,
    jstring dataDir,
    jint servicePort,
    jint discoveryPort
) {
    auto* ctx = new JniBridgeContext();
    env->GetJavaVM(&ctx->jvm);

    jclass cls = env->GetObjectClass(thiz);
    ctx->on_event_method = env->GetMethodID(cls, "onNativeEvent", "(ILjava/lang/String;)V");
    ctx->on_video_method = env->GetMethodID(cls, "onNativeVideoFrame", "(Ljava/lang/String;IIIZ[B)V");
    env->DeleteLocalRef(cls);
    if (ctx->on_event_method == nullptr || ctx->on_video_method == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, kLogTag, "Failed to find native callback methods");
        delete ctx;
        return 0;
    }
    ctx->callback_obj = env->NewGlobalRef(thiz);

    std::string name = jstring_to_std(env, deviceName);
    std::string dir = jstring_to_std(env, dataDir);

    LanhubConfig cfg{};
    cfg.device_id = nullptr;
    cfg.device_name = name.c_str();
    cfg.os_type = LANHUB_OS_ANDROID;
    cfg.data_dir = dir.c_str();
    cfg.service_port = static_cast<uint16_t>(servicePort);
    cfg.discovery_port = static_cast<uint16_t>(discoveryPort);

    ctx->handle = lanhub_create(&cfg);
    if (ctx->handle == nullptr) {
        env->DeleteGlobalRef(ctx->callback_obj);
        delete ctx;
        return 0;
    }

    lanhub_set_event_callback(ctx->handle, on_core_event, ctx);
    lanhub_set_video_callback(ctx->handle, on_core_video, ctx);
    return reinterpret_cast<jlong>(ctx);
}

JNIEXPORT jboolean JNICALL
Java_com_lanhub_app_LanHubBridge_nativeStart(JNIEnv*, jobject, jlong ptr) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return JNI_FALSE;
    return lanhub_start(ctx->handle) == 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_lanhub_app_LanHubBridge_nativeStop(JNIEnv*, jobject, jlong ptr) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx != nullptr && ctx->handle != nullptr) lanhub_stop(ctx->handle);
}

JNIEXPORT void JNICALL
Java_com_lanhub_app_LanHubBridge_nativeDestroy(JNIEnv* env, jobject, jlong ptr) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr) return;
    if (ctx->handle != nullptr) {
        lanhub_set_video_callback(ctx->handle, nullptr, nullptr);
        lanhub_set_event_callback(ctx->handle, nullptr, nullptr);
        lanhub_stop(ctx->handle);
        lanhub_destroy(ctx->handle);
        ctx->handle = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(ctx->mutex);
        if (ctx->callback_obj != nullptr) {
            env->DeleteGlobalRef(ctx->callback_obj);
            ctx->callback_obj = nullptr;
        }
        ctx->on_event_method = nullptr;
        ctx->on_video_method = nullptr;
    }
    delete ctx;
}

JNIEXPORT void JNICALL
Java_com_lanhub_app_LanHubBridge_nativeTriggerScan(JNIEnv*, jobject, jlong ptr) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx != nullptr && ctx->handle != nullptr) lanhub_trigger_scan(ctx->handle);
}

JNIEXPORT void JNICALL
Java_com_lanhub_app_LanHubBridge_nativeUpdateLocalStatus(
    JNIEnv*, jobject, jlong ptr, jint batteryPct, jboolean isCharging, jlong netRxBps, jlong netTxBps, jint unreadNotifications
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return;
    LanhubLocalStatus status{};
    status.battery_pct = batteryPct;
    status.is_charging = isCharging == JNI_TRUE ? 1 : 0;
    status.net_rx_bps = netRxBps > 0 ? static_cast<uint64_t>(netRxBps) : 0;
    status.net_tx_bps = netTxBps > 0 ? static_cast<uint64_t>(netTxBps) : 0;
    status.unread_notifications = unreadNotifications;
    lanhub_update_local_status(ctx->handle, &status);
}

JNIEXPORT void JNICALL
Java_com_lanhub_app_LanHubBridge_nativeUpdateLocalNotifications(JNIEnv* env, jobject, jlong ptr, jstring notificationsJson) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return;
    std::string json = jstring_to_std(env, notificationsJson);
    lanhub_update_local_notifications(ctx->handle, json.c_str());
}

JNIEXPORT jboolean JNICALL
Java_com_lanhub_app_LanHubBridge_nativeStartPair(JNIEnv* env, jobject, jlong ptr, jstring peerId) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return JNI_FALSE;
    std::string id = jstring_to_std(env, peerId);
    return lanhub_start_pair(ctx->handle, id.c_str()) == 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lanhub_app_LanHubBridge_nativeSubmitPairPin(JNIEnv* env, jobject, jlong ptr, jstring sessionId, jstring pin) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return JNI_FALSE;
    std::string sid = jstring_to_std(env, sessionId);
    std::string p = jstring_to_std(env, pin);
    return lanhub_submit_pair_pin(ctx->handle, sid.c_str(), p.c_str()) == 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_lanhub_app_LanHubBridge_nativeCancelPair(JNIEnv* env, jobject, jlong ptr, jstring sessionId) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return;
    std::string sid = jstring_to_std(env, sessionId);
    lanhub_cancel_pair(ctx->handle, sid.c_str());
}

JNIEXPORT void JNICALL
Java_com_lanhub_app_LanHubBridge_nativeUnpair(JNIEnv* env, jobject, jlong ptr, jstring peerId) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return;
    std::string id = jstring_to_std(env, peerId);
    lanhub_unpair(ctx->handle, id.c_str());
}

JNIEXPORT jboolean JNICALL
Java_com_lanhub_app_LanHubBridge_nativeSendClipboardText(JNIEnv* env, jobject, jlong ptr, jstring text) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return JNI_FALSE;
    std::string t = jstring_to_std(env, text);
    return lanhub_send_clipboard_text(ctx->handle, t.c_str()) == 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lanhub_app_LanHubBridge_nativeSendClipboardImage(JNIEnv* env, jobject, jlong ptr, jbyteArray pngBytes) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr || pngBytes == nullptr) return JNI_FALSE;
    jsize len = env->GetArrayLength(pngBytes);
    if (len <= 0) return JNI_FALSE;
    jbyte* elems = env->GetByteArrayElements(pngBytes, nullptr);
    if (elems == nullptr) return JNI_FALSE;
    int32_t rc = lanhub_send_clipboard_image(ctx->handle, reinterpret_cast<const uint8_t*>(elems), static_cast<size_t>(len));
    env->ReleaseByteArrayElements(pngBytes, elems, JNI_ABORT);
    return rc == 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lanhub_app_LanHubBridge_nativeSendImageFile(
    JNIEnv* env, jobject, jlong ptr, jstring peerId, jstring filePath, jstring displayName
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return JNI_FALSE;
    std::string pid = jstring_to_std(env, peerId);
    std::string path = jstring_to_std(env, filePath);
    std::string name = jstring_to_std(env, displayName);
    return lanhub_send_image_file(ctx->handle, pid.empty() ? nullptr : pid.c_str(), path.c_str(), name.c_str()) == 0
               ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lanhub_app_LanHubBridge_nativeRemoteRequestStart(
    JNIEnv* env, jobject, jlong ptr, jstring peerId, jint maxFps, jint maxWidth, jint bitrateKbps
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return JNI_FALSE;
    std::string pid = jstring_to_std(env, peerId);
    return lanhub_remote_request_start(ctx->handle, pid.c_str(), maxFps, maxWidth, bitrateKbps) == 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_lanhub_app_LanHubBridge_nativeRemoteRequestStop(JNIEnv* env, jobject, jlong ptr, jstring peerId) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return;
    std::string pid = jstring_to_std(env, peerId);
    lanhub_remote_request_stop(ctx->handle, pid.c_str());
}

JNIEXPORT void JNICALL
Java_com_lanhub_app_LanHubBridge_nativeRemoteRequestKeyframe(JNIEnv* env, jobject, jlong ptr, jstring peerId) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return;
    std::string pid = jstring_to_std(env, peerId);
    lanhub_remote_request_keyframe(ctx->handle, pid.c_str());
}

JNIEXPORT jboolean JNICALL
Java_com_lanhub_app_LanHubBridge_nativeRemoteSendVideoFrame(
    JNIEnv* env, jobject, jlong ptr, jstring peerId, jint width, jint height, jint codec, jboolean isKeyframe, jbyteArray data
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr || data == nullptr) return JNI_FALSE;
    jsize len = env->GetArrayLength(data);
    if (len <= 0) return JNI_FALSE;
    std::string pid = jstring_to_std(env, peerId);
    jbyte* elems = env->GetByteArrayElements(data, nullptr);
    if (elems == nullptr) return JNI_FALSE;
    int32_t rc = lanhub_remote_send_video_frame(
        ctx->handle,
        pid.c_str(),
        static_cast<uint16_t>(width),
        static_cast<uint16_t>(height),
        static_cast<uint8_t>(codec),
        isKeyframe == JNI_TRUE ? 1 : 0,
        reinterpret_cast<const uint8_t*>(elems),
        static_cast<size_t>(len)
    );
    env->ReleaseByteArrayElements(data, elems, JNI_ABORT);
    return rc == 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lanhub_app_LanHubBridge_nativeRemoteSendInput(JNIEnv* env, jobject, jlong ptr, jstring peerId, jstring inputJson) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return JNI_FALSE;
    std::string pid = jstring_to_std(env, peerId);
    std::string json = jstring_to_std(env, inputJson);
    return lanhub_remote_send_input(ctx->handle, pid.c_str(), json.c_str()) == 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_lanhub_app_LanHubBridge_nativeSetRelayConfig(JNIEnv* env, jobject, jlong ptr, jstring host, jint port, jstring token) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return JNI_FALSE;
    std::string h = jstring_to_std(env, host);
    std::string t = jstring_to_std(env, token);
    uint16_t p = (port > 0 && port <= 65535) ? static_cast<uint16_t>(port) : 0;
    return lanhub_set_relay_config(ctx->handle, h.c_str(), p, t.c_str()) == 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_lanhub_app_LanHubBridge_nativeGetRelayConfigJson(JNIEnv* env, jobject, jlong ptr) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return env->NewStringUTF("{}");
    return env->NewStringUTF(lanhub_get_relay_config_json(ctx->handle));
}

JNIEXPORT jstring JNICALL
Java_com_lanhub_app_LanHubBridge_nativeGetDeviceId(JNIEnv* env, jobject, jlong ptr) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return env->NewStringUTF("");
    return env->NewStringUTF(lanhub_get_device_id(ctx->handle));
}

JNIEXPORT jstring JNICALL
Java_com_lanhub_app_LanHubBridge_nativeGetFingerprintShort(JNIEnv* env, jobject, jlong ptr) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return env->NewStringUTF("");
    return env->NewStringUTF(lanhub_get_fingerprint_short(ctx->handle));
}

} // extern "C"
