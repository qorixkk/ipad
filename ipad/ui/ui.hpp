#pragma once

#include <windows.h>

namespace pb::ui {

// Runs the native Win32 GUI window + System Tray loop.
// If an instance is already running in tray, brings its window to foreground and returns 0.
int run_gui(HINSTANCE hInstance);

} // namespace pb::ui
