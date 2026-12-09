// JNI bridge for the on-screen touch controls (android/.../TouchControls.java): the Java view
// draws the pad and reports its whole state on every touch change; host/touch_pad.cpp keeps it
// for the input path (pad 1).
#if defined(__ANDROID__)
#include <jni.h>

#include <algorithm>

#include "host/touch_pad.h"

namespace {
int16_t axis(jint value) { return int16_t(std::clamp<jint>(value, -32768, 32767)); }
uint8_t trigger(jint value) { return uint8_t(std::clamp<jint>(value, 0, 255)); }
}  // namespace

// buttons: XINPUT_GAMEPAD_* bits; triggers 0-255; sticks -32768..32767 with Y up (Xbox convention).
extern "C" JNIEXPORT void JNICALL Java_io_github_tenchuzpc_TouchControls_nativeState(
    JNIEnv*, jclass, jboolean shown, jint buttons, jint leftTrigger, jint rightTrigger, jint lx, jint ly, jint rx,
    jint ry) {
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
