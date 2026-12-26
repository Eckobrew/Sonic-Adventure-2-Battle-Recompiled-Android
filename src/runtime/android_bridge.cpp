#include "runtime/android_bridge.h"

#if defined(__ANDROID__)
#include <SDL3/SDL.h>
#include <jni.h>
#include <atomic>
#include <mutex>

namespace rt {
namespace {
std::mutex g_touchLock;
AndroidTouchPad g_touchPad;

std::mutex g_progressLock;
AndroidDiscProgress g_progress{-1, "Preparing game data"};

std::atomic<bool> g_backPressed{false};
std::atomic<bool> g_menuToggle{false};

std::string callStringMethod(const char* methodName) {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) return {};
    jclass cls = env->GetObjectClass(activity);
    if (!cls) {
        env->DeleteLocalRef(activity);
        return {};
    }
    jmethodID mid = env->GetMethodID(cls, methodName, "()Ljava/lang/String;");
    std::string out;
    if (mid) {
        auto jstr = static_cast<jstring>(env->CallObjectMethod(activity, mid));
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        } else if (jstr) {
            const char* utf = env->GetStringUTFChars(jstr, nullptr);
            if (utf) {
                out.assign(utf);
                env->ReleaseStringUTFChars(jstr, utf);
            }
            env->DeleteLocalRef(jstr);
        }
    }
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    return out;
}
}  // namespace

std::string androidGetExternalFilesPath() {
    return callStringMethod("getExternalFilesPath");
}

std::string androidPrepareBundledDisc() {
    return callStringMethod("prepareBundledDisc");
}

void androidSetBundledDiscProgress(int percent, const char* msg) {
    std::lock_guard<std::mutex> lock(g_progressLock);
    g_progress.percent = percent;
    if (msg) g_progress.message = msg;
}

AndroidDiscProgress androidReadDiscProgress() {
    std::lock_guard<std::mutex> lock(g_progressLock);
    return g_progress;
}

void androidSetTouchOverlayState(bool gameplayActive, int touchMode) {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) return;
    jclass cls = env->GetObjectClass(activity);
    if (cls) {
        jmethodID mid = env->GetMethodID(cls, "setTouchOverlayState", "(ZI)V");
        if (mid) {
            env->CallVoidMethod(activity, mid, jboolean(gameplayActive ? JNI_TRUE : JNI_FALSE), jint(touchMode));
            if (env->ExceptionCheck()) env->ExceptionClear();
        }
        env->DeleteLocalRef(cls);
    }
    env->DeleteLocalRef(activity);
}

AndroidTouchPad androidReadTouchPad() {
    std::lock_guard<std::mutex> lock(g_touchLock);
    return g_touchPad;
}

bool androidConsumeBackPressed() {
    return g_backPressed.exchange(false);
}

bool androidConsumeMenuToggle() {
    return g_menuToggle.exchange(false);
}

}  // namespace rt

extern "C" JNIEXPORT void JNICALL Java_com_sa2b_recomp_TouchOverlayView_nativeSetTouchState(
    JNIEnv*, jclass, jint buttons, jint stickX, jint stickY, jint cStickX, jint cStickY, jint triggerL, jint triggerR) {
    std::lock_guard<std::mutex> lock(rt::g_touchLock);
    rt::g_touchPad.buttons = rt::u16(buttons & 0xFFFF);
    rt::g_touchPad.stickX = rt::s8(stickX);
    rt::g_touchPad.stickY = rt::s8(stickY);
    rt::g_touchPad.substickX = rt::s8(cStickX);
    rt::g_touchPad.substickY = rt::s8(cStickY);
    rt::g_touchPad.triggerL = rt::u8(triggerL);
    rt::g_touchPad.triggerR = rt::u8(triggerR);
}

extern "C" JNIEXPORT void JNICALL Java_com_sa2b_recomp_TouchOverlayView_nativeToggleMenu(JNIEnv*, jclass) {
    rt::g_menuToggle.store(true);
}

extern "C" JNIEXPORT void JNICALL Java_com_sa2b_recomp_Sa2bActivity_nativeSetDiscProgress(
    JNIEnv* env, jclass, jint percent, jstring msg) {
    std::string text;
    if (msg) {
        const char* utf = env->GetStringUTFChars(msg, nullptr);
        if (utf) {
            text.assign(utf);
            env->ReleaseStringUTFChars(msg, utf);
        }
    }
    rt::androidSetBundledDiscProgress(int(percent), msg ? text.c_str() : nullptr);
}

extern "C" JNIEXPORT void JNICALL Java_com_sa2b_recomp_Sa2bActivity_nativeBackPressed(JNIEnv*, jclass) {
    rt::g_backPressed.store(true);
}
#endif
