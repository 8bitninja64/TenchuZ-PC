package io.github.tenchuzpc;

import android.os.Bundle;
import android.util.Log;

import org.libsdl.app.SDLActivity;

// SDL's activity runs libmain.so's SDL_main (app/main.cpp). The other libraries (DXVK,
// vkd3d-shader, FFmpeg) load as libmain.so's dependencies. The launcher's choices (disc, module,
// Vulkan driver) reach the game as environment variables set here, before SDL starts it.
public class TenchuActivity extends SDLActivity {
    @Override
    protected void onCreate(Bundle state) {
        String problem = Launch.applyEnvironment(this);
        if (problem != null) Log.w("TenchuZ", problem);
        super.onCreate(state);
    }

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }
}
