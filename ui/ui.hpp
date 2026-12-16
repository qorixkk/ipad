#pragma once

#include <windows.h>
#include <filesystem>

namespace pb::ui {

// Runs the unified GDI+ dark control panel + System Tray loop.
// If an instance is already running in tray, brings its window to foreground and returns 0.
int run_gui(HINSTANCE hInstance);

// RendersPadBridge-preview.png from runtime/state.json (optional 24s live sampling when sample_mode=true).
int run_preview(HINSTANCE hInstance, bool sample_mode, const std::filesystem::path& out_path);

// Exports the vector PadBridge logo to a 256x256 PNG-backed .ico file.
bool export_icon(const std::filesystem::path& out_path);

} // namespace pb::ui
