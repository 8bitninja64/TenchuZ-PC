#pragma once
// On-screen touch controls (Android: android/.../TouchControls.java draws them and reports their
// state through app/android_touch.cpp). The touch pad counts as part of controller 1: its state is
// merged into gamepadState / gamepadRawState for user 0, so the game, the Back + Start combo and the
// F1 menu all see it. No remapping: the on-screen buttons are the Xbox buttons themselves.
#include "host/input.h"

namespace tz::host {

// Called from the UI thread whenever a touch changes. shown = the controls are on screen.
void setTouchPad(bool shown, const VirtualPad& state);
// The current touch state; false while the controls are hidden or nothing was ever touched.
bool touchPadState(VirtualPad& out);

// [input] touch_controls / touch_opacity changed (Options > Recomp Settings > Controls, F1 > Controls):
// tells the on-screen controls. The Android app registers the listener; elsewhere this does nothing.
using TouchSettingsListener = void (*)(int mode, int opacityPercent);  // mode: 0 auto, 1 on, 2 off
void setTouchSettingsListener(TouchSettingsListener listener);
void applyTouchSettings();

}  // namespace tz::host
