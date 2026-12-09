package io.github.tenchuzpc;

import android.os.Bundle;
import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.ViewGroup;

import org.libsdl.app.SDLActivity;

// SDL's activity runs libmain.so's SDL_main (app/main.cpp). The other libraries (DXVK,
// vkd3d-shader, FFmpeg) load as libmain.so's dependencies. The launcher's choices (disc, module,
// Vulkan driver) reach the game as environment variables set here, before SDL starts it.
// The on-screen touch controls (TouchControls) sit above SDL's surface. [input] touch_controls in
// TenchuZ.ini (launcher Controls page, in game Options > Recomp Settings > Controls, F1 > Controls):
// "auto" shows them until a controller is used and again when the screen is touched; "on"; "off".
// Changes in game arrive through TouchControls.configure.
public class TenchuActivity extends SDLActivity {
    static final int TOUCH_AUTO = 0, TOUCH_ON = 1, TOUCH_OFF = 2;
    private TouchControls touch;
    private int touchMode = TOUCH_AUTO;

    @Override
    protected void onCreate(Bundle state) {
        String problem = Launch.applyEnvironment(this);
        if (problem != null) Log.w("TenchuZ", problem);
        super.onCreate(state);
        if (mLayout == null) return;  // SDL could not load the libraries and shows its own message
        touch = new TouchControls(this);
        mLayout.addView(touch, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));
        TouchControls.owner = this;
        applyTouchSettings(Launch.touchMode(this), Launch.touchOpacity(this));
        touch.announce();
    }

    // From the launcher's choice at start, or the game's menus while playing (UI thread).
    void applyTouchSettings(int mode, int opacityPercent) {
        if (touch == null) return;
        touchMode = mode;
        touch.setOpacityPercent(opacityPercent);
        touch.setShown(mode == TOUCH_ON || (mode == TOUCH_AUTO && !controllerConnected()));
    }

    @Override
    protected void onDestroy() {
        if (TouchControls.owner == this) TouchControls.owner = null;
        super.onDestroy();
    }

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }

    private static boolean controllerConnected() {
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice device = InputDevice.getDevice(id);
            if (device != null && !device.isVirtual() && fromController(device.getSources())) return true;
        }
        return false;
    }

    private static boolean fromController(int sources) {
        return (sources & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (sources & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }

    // A controller in use hides the touch controls (auto).
    private void controllerUsed(int sources) {
        if (touch != null && touchMode == TOUCH_AUTO && fromController(sources)) touch.setShown(false);
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        controllerUsed(event.getSource());
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        controllerUsed(event.getSource());
        return super.dispatchGenericMotionEvent(event);
    }

    // Touching the screen brings hidden (auto) controls back; that first touch only shows them.
    @Override
    public boolean dispatchTouchEvent(MotionEvent event) {
        if (touch != null && touchMode == TOUCH_AUTO && touch.getVisibility() != android.view.View.VISIBLE) {
            if (event.getActionMasked() == MotionEvent.ACTION_DOWN) touch.setShown(true);
            return true;
        }
        return super.dispatchTouchEvent(event);
    }
}
