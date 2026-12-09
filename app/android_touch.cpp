// JNI bridge for the on-screen touch controls (android/.../TouchControls.java): the Java view
// draws the pad and reports its whole state on every touch change; host/touch_pad.cpp keeps it
// for the input path (pad 1).
#if defined(__ANDROID__)
#include <jni.h>

#include <SDL3/SDL_system.h>

#include <algorithm>
#include <atomic>

#include "host/touch_pad.h"

namespace {
int16_t axis(jint value) { return int16_t(std::clamp<jint>(value, -32768, 32767)); }
uint8_t trigger(jint value) { return uint8_t(std::clamp<jint>(value, 0, 255)); }

// TouchControls, cached from the first nativeState call (a Java thread): FindClass on the game's
// threads would search the system class loader and miss the app's classes.
std::atomic<jclass> touchClass{nullptr};

// Settings changed in game: TouchControls.configure(mode, opacity) applies them on the UI thread.
void notifyJava(int mode, int opacity) {
    jclass clazz = touchClass.load();
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (!clazz || !env) return;
    static jmethodID configure = env->GetStaticMethodID(clazz, "configure", "(II)V");
    if (!configure) {
        env->ExceptionClear();
        return;
    }
    env->CallStaticVoidMethod(clazz, configure, jint(mode), jint(opacity));
    if (env->ExceptionCheck()) env->ExceptionClear();
}

[[maybe_unused]] const bool registered = (tz::host::setTouchSettingsListener(&notifyJava), true);
}  // namespace

// buttons: XINPUT_GAMEPAD_* bits; triggers 0-255; sticks -32768..32767 with Y up (Xbox convention).
extern "C" JNIEXPORT void JNICALL Java_io_github_tenchuzpc_TouchControls_nativeState(
    JNIEnv* env, jclass clazz, jboolean shown, jint buttons, jint leftTrigger, jint rightTrigger, jint lx, jint ly, jint rx,
    jint ry) {
    if (!touchClass.load()) touchClass.store(static_cast<jclass>(env->NewGlobalRef(clazz)));
    tz::host::VirtualPad pad;
    pad.buttons = uint16_t(buttons);
    pad.leftTrigger = trigger(leftTrigger);
    pad.rightTrigger = trigger(rightTrigger);
    pad.thumbs[0] = axis(lx);
    pad.thumbs[1] = axis(ly);
    pad.thumbs[2] = axis(rx);
    pad.thumbs[3] = axis(ry);
    tz::host::setTouchPad(shown, pad);
}
#endif
