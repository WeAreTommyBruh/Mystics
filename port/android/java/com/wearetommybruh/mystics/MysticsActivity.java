package com.wearetommybruh.mystics;

import org.libsdl.app.SDLActivity;

// SDL's activity, with the libraries of this build: the NDK's C++ library (libmain.so is built with c++_shared), SDL2, and the game
public class MysticsActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        return new String[] {"c++_shared", "SDL2", "main"};
    }
}
