#include "config.hpp"
#include "wallpaper_engine.hpp"

int main() {
    using namespace pb;
    config::AppSettings settings;
    settings.sync_wallpaper = false;
    settings.video.fps = 45;
    settings.video.bitrate_mbps = 12;
    auto saved = config::AppSettings::from_json(settings.to_json());
    if (saved.sync_wallpaper || saved.video.fps != 45 || saved.video.bitrate_mbps != 12 ||
        !config::AppSettings::from_json(json::Value::object()).sync_wallpaper) return 1;

    const wallpaper::Monitors monitors{L"primary", L"tablet", {}};
    auto general = json::parse_or_null(R"({
        "user":{"monitordetection":"managed","monitormap":{
            "primary":{"location":2},"tablet":{"location":0}}},
        "wallpaperconfig":{"layout":0,"selectedwallpapers":{
            "Monitor2":{"file":"C:/images/primary.jpg"},
            "Monitor0":{"file":"C:/images/tablet.jpg"}}}
    })");
    auto selection = wallpaper::engine::select(general, monitors);
    if (!selection || selection->slot != 0 || selection->source.filename() != "primary.jpg" ||
        selection->current.filename() != "tablet.jpg") return 2;
    if (wallpaper::engine::select(general, {L"primary", L"tablet", {L"unknown"}})) return 3;
    if (wallpaper::engine::uses_clone(general)) return 5;
    general["wallpaperconfig"]["layout"] = 2;
    if (!wallpaper::engine::uses_clone(general) || wallpaper::engine::select(general, monitors)) return 6;
    general["wallpaperconfig"]["layout"] = 1;
    if (wallpaper::engine::uses_clone(general)) return 7;
    general["wallpaperconfig"]["layout"] = "2";
    if (wallpaper::engine::uses_clone(general)) return 8;
    general["wallpaperconfig"]["layout"] = 0;
    general["user"]["monitormap"]["tablet"]["location"] = 2;
    if (wallpaper::engine::select(general, monitors)) return 4;
    return 0;
}
