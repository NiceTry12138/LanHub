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
    LanhubHandle* handle = nullptr;
    std::mutex mutex;
};

void on_core_event(LanhubEventType event_type, const char* json_payload, void* user_data) {
    auto* ctx = static_cast<JniBridgeContext*>(user_data);
    if (ctx == nullptr || ctx->jvm == nullptr) {
        return;
    }

    jobject cb_obj = nullptr;
    jmethodID cb_method = nullptr;
    {
        std::lock_guard<std::mutex> lock(ctx->mutex);
        cb_obj = ctx->callback_obj;
        cb_method = ctx->on_event_method;
    }
    if (cb_obj == nullptr || cb_method == nullptr) {
        return;
    }

    JNIEnv* env = nullptr;
    bool did_attach = false;
    jint status = ctx->jvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (status == JNI_EDETACHED) {
        if (ctx->jvm->AttachCurrentThread(&env, nullptr) != JNI_OK || env == nullptr) {
            return;
        }
        did_attach = true;
    } else if (status != JNI_OK || env == nullptr) {
        return;
    }

    jstring jpayload = env->NewStringUTF(json_payload ? json_payload : "{}");
    env->CallVoidMethod(cb_obj, cb_method, static_cast<jint>(event_type), jpayload);
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
    }
    if (jpayload != nullptr) {
        env->DeleteLocalRef(jpayload);
    }

    if (did_attach) {
        ctx->jvm->DetachCurrentThread();
    }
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
    env->DeleteLocalRef(cls);
    if (ctx->on_event_method == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, kLogTag, "Failed to find onNativeEvent method");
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
    if (ctx != nullptr && ctx->handle != nullptr) {
        lanhub_stop(ctx->handle);
    }
}

JNIEXPORT void JNICALL
Java_com_lanhub_app_LanHubBridge_nativeDestroy(JNIEnv* env, jobject, jlong ptr) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr) return;
    if (ctx->handle != nullptr) {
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
    }
    delete ctx;
}

JNIEXPORT void JNICALL
Java_com_lanhub_app_LanHubBridge_nativeTriggerScan(JNIEnv*, jobject, jlong ptr) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx != nullptr && ctx->handle != nullptr) {
        lanhub_trigger_scan(ctx->handle);
    }
}

JNIEXPORT void JNICALL
Java_com_lanhub_app_LanHubBridge_nativeUpdateLocalStatus(
    JNIEnv*,
    jobject,
    jlong ptr,
    jint batteryPct,
    jboolean isCharging,
    jlong netRxBps,
    jlong netTxBps,
    jint unreadNotifications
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
Java_com_lanhub_app_LanHubBridge_nativeUpdateLocalNotifications(
    JNIEnv* env,
    jobject,
    jlong ptr,
    jstring notificationsJson
) {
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
    JNIEnv* env,
    jobject,
    jlong ptr,
    jstring peerId,
    jstring filePath,
    jstring displayName
) {
    auto* ctx = reinterpret_cast<JniBridgeContext*>(ptr);
    if (ctx == nullptr || ctx->handle == nullptr) return JNI_FALSE;
    std::string pid = jstring_to_std(env, peerId);
    std::string path = jstring_to_std(env, filePath);
    std::string name = jstring_to_std(env, displayName);
    return lanhub_send_image_file(
               ctx->handle,
               pid.empty() ? nullptr : pid.c_str(),
               path.c_str(),
               name.c_str()
           ) == 0
               ? JNI_TRUE
               : JNI_FALSE;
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
