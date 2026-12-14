#pragma once

#include <functional>

bool open_window(bool fullscreen);
int run_window(const std::function<int()> &emulate);
// Called first in main, before anything changes the arguments, the environment or the working folder: what "Return to title screen"
// starts the program again with (window.cpp relaunch). On Windows, also waits for the run that started this one to end (PS2_WAIT_PID).
void remember_start(int argc, char **argv);
// reads SDL's events, the keyboard and the game controllers into the console's two controller ports (once a frame in a window
// run); host/pad_test.cpp calls it without a window
void poll_input();
