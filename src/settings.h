#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "app_id.h"

struct AppSettings {
    bool showHud = true;
    bool showThumbnails = true;
    bool showCheckerboard = false;
    bool showInfo = false;
    bool joinPairs = false;  // the RAW and the JPG of a photo, as one
    int windowX = CW_USEDEFAULT;
    int windowY = CW_USEDEFAULT;
    int windowW = 1200;
    int windowH = 800;
    bool maximized = false;
    int videoVolume = 100;   // 0..100
    bool videoMuted = false;

    // Pachiri's own folder: settings.ini and, once installed, the program itself (see installer.h)
    static std::wstring DataDir() {
        wchar_t buf[MAX_PATH]{};
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
        return (n > 0 && n < MAX_PATH) ? (std::wstring(buf, n) + L"\\" PACHIRI_APP_ID) : L".";
    }

    static std::wstring GetIniPath(bool ensureDir = false) {
        std::wstring dir = DataDir();
        if (ensureDir) {
            CreateDirectoryW(dir.c_str(), nullptr);
        }
        return dir + L"\\settings.ini";
    }

    // Fast single-syscall read (replaces 9 separate GetPrivateProfileIntW file opens on cold start)
    void Load() {
        std::wstring path = GetIniPath(false);
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;

        char raw[2048]{};
        DWORD rd = 0;
        BOOL ok = ReadFile(h, raw, sizeof(raw) - 2, &rd, nullptr);
        CloseHandle(h);
        if (!ok || rd == 0) return;

        // Support both UTF-8/ASCII and UTF-16LE INI files seamlessly
        std::string content;
        if (rd >= 2 && (unsigned char)raw[0] == 0xFF && (unsigned char)raw[1] == 0xFE) {
            const wchar_t* wptr = reinterpret_cast<const wchar_t*>(raw + 2);
            size_t wlen = (rd - 2) / 2;
            content.reserve(wlen);
            for (size_t i = 0; i < wlen; ++i) content.push_back((char)(wptr[i] & 0x7F));
        } else {
            content.assign(raw, rd);
        }

        bool hasPos = false;
        int tmpX = CW_USEDEFAULT, tmpY = CW_USEDEFAULT, tmpW = 1200, tmpH = 800;
        bool tmpMax = false;

        size_t pos = 0;
        while (pos < content.size()) {
            size_t end = content.find_first_of("\r\n", pos);
            if (end == std::string::npos) end = content.size();
            std::string line = content.substr(pos, end - pos);
            pos = end + 1;

            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            std::string v = line.substr(eq + 1);
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
            int iv = std::atoi(v.c_str());

            if (k == "ShowHud")               showHud = (iv != 0);
            else if (k == "ShowThumbnails")   showThumbnails = (iv != 0);
            else if (k == "ShowCheckerboard") showCheckerboard = (iv != 0);
            else if (k == "ShowInfo")         showInfo = (iv != 0);
            else if (k == "JoinRawAndJpg")    joinPairs = (iv != 0);
            else if (k == "HasPos")           hasPos = (iv != 0);
            else if (k == "X")                tmpX = iv;
            else if (k == "Y")                tmpY = iv;
            else if (k == "W")                tmpW = iv;
            else if (k == "H")                tmpH = iv;
            else if (k == "Maximized")        tmpMax = (iv != 0);
            else if (k == "VideoVolume")      videoVolume = (iv < 0) ? 0 : (iv > 100 ? 100 : iv);
            else if (k == "VideoMuted")       videoMuted = (iv != 0);
        }

        if (hasPos) {
            windowX = tmpX;
            windowY = tmpY;
            windowW = (tmpW < 420) ? 1200 : tmpW;
            windowH = (tmpH < 320) ? 800 : tmpH;
            maximized = tmpMax;
        }
    }

    // Fast single-syscall write (replaces 10 separate WritePrivateProfileStringW disk flushes)
    void Save() const {
        std::wstring path = GetIniPath(true);
        char buf[640]{};
        int n = std::snprintf(buf, sizeof(buf),
            "[UI]\r\nShowHud=%d\r\nShowThumbnails=%d\r\nShowCheckerboard=%d\r\nShowInfo=%d\r\nJoinRawAndJpg=%d\r\n"
            "[Video]\r\nVideoVolume=%d\r\nVideoMuted=%d\r\n",
            showHud ? 1 : 0, showThumbnails ? 1 : 0, showCheckerboard ? 1 : 0, showInfo ? 1 : 0, joinPairs ? 1 : 0,
            videoVolume, videoMuted ? 1 : 0);
        if (n <= 0 || n >= (int)sizeof(buf)) return;
        if (windowX != CW_USEDEFAULT && windowY != CW_USEDEFAULT) {
            int m = std::snprintf(buf + n, sizeof(buf) - (size_t)n,
                "[Window]\r\nHasPos=1\r\nX=%d\r\nY=%d\r\nW=%d\r\nH=%d\r\nMaximized=%d\r\n",
                windowX, windowY, windowW, windowH, maximized ? 1 : 0);
            if (m > 0 && n + m < (int)sizeof(buf)) n += m;
        }

        HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                               nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD wr = 0;
            WriteFile(h, buf, (DWORD)n, &wr, nullptr);
            CloseHandle(h);
        }
    }
};
