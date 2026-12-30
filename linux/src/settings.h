#pragma once
// Settings in $XDG_CONFIG_HOME/pachiri/settings.ini (usually ~/.config/pachiri), same keys as on Windows.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

struct AppSettings {
    bool showHud = true;
    bool showThumbnails = true;
    bool showCheckerboard = false;
    bool showInfo = false;
    bool joinPairs = false;  // the RAW and the JPG of a photo, as one
    int windowW = 1200;
    int windowH = 800;
    bool maximized = false;
    int videoVolume = 100;   // 0..100
    bool videoMuted = false;

    static std::string ConfigDir() {
        const char* x = getenv("XDG_CONFIG_HOME");
        std::string base = (x && *x) ? x : std::string(getenv("HOME") ? getenv("HOME") : ".") + "/.config";
        return base + "/pachiri";
    }

    void Load() {
        std::ifstream f(ConfigDir() + "/settings.ini");
        if (!f) return;
        std::map<std::string, int> v;
        std::string line;
        while (std::getline(f, line)) {
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            v[k] = atoi(line.c_str() + eq + 1);
        }
        auto get = [&](const char* k, int def) { auto it = v.find(k); return it == v.end() ? def : it->second; };
        showHud = get("ShowHud", 1) != 0;
        showThumbnails = get("ShowThumbnails", 1) != 0;
        showCheckerboard = get("ShowCheckerboard", 0) != 0;
        showInfo = get("ShowInfo", 0) != 0;
        joinPairs = get("JoinRawAndJpg", 0) != 0;
        windowW = std::max(400, get("Width", 1200));
        windowH = std::max(300, get("Height", 800));
        maximized = get("Maximized", 0) != 0;
        videoVolume = std::clamp(get("VideoVolume", 100), 0, 100);
        videoMuted = get("VideoMuted", 0) != 0;
    }

    void Save() const {
        std::error_code ec;
        std::filesystem::create_directories(ConfigDir(), ec);
        std::string path = ConfigDir() + "/settings.ini";
        std::string tmp = path + ".tmp";
        {
            std::ofstream f(tmp, std::ios::trunc);
            if (!f) return;
            f << "[Pachiri]\n"
              << "ShowHud=" << (showHud ? 1 : 0) << "\n"
              << "ShowThumbnails=" << (showThumbnails ? 1 : 0) << "\n"
              << "ShowCheckerboard=" << (showCheckerboard ? 1 : 0) << "\n"
              << "ShowInfo=" << (showInfo ? 1 : 0) << "\n"
              << "JoinRawAndJpg=" << (joinPairs ? 1 : 0) << "\n"
              << "Width=" << windowW << "\n"
              << "Height=" << windowH << "\n"
              << "Maximized=" << (maximized ? 1 : 0) << "\n"
              << "[Video]\n"
              << "VideoVolume=" << videoVolume << "\n"
              << "VideoMuted=" << (videoMuted ? 1 : 0) << "\n";
        }
        std::filesystem::rename(tmp, path, ec); // atomic: never leaves a half-written file
    }
};
