package io.github.tenchuzpc;

import org.libsdl.app.SDLActivity;

// SDL's activity runs libmain.so's SDL_main (app/main.cpp). The other libraries (DXVK,
// vkd3d-shader, FFmpeg) load as libmain.so's dependencies.
public class TenchuActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }
}
