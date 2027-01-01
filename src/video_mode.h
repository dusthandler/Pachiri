#pragma once

// Pachiri video mode: plays videos with libmpv (the mpv engine) inside Pachiri's window, with Pachiri-styled
// controls. libmpv-2.dll is loaded the first time a video is opened and the player is destroyed as soon
// as you go back to a photo, so the photo viewer keeps exactly the same speed and memory use.
//
// Audio files are played here too, with the same controls: mpv only gives the sound, and where the video would be there
// is a card with the cover, the title and the artist.
//
// Window layout while a video is open (all children of Pachiri's main window, bottom to top):
//   host    - receives the video (mpv creates its own child window inside it, on mpv's thread)
//   input   - invisible layered window (alpha 1/255) that catches mouse input over the video, so mpv's
//             window never takes the keyboard focus from Pachiri
//   bottom  - layered window with the controls (seek bar, play, volume, tracks...)
//   top     - layered window with the title, window buttons and messages

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <commdlg.h>
#include <d2d1.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <string>
#include <vector>
#include <functional>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <thread>

#include <mpv/client.h>
#include "../shared/audio_files.h"
#include "cloud_file.h"
#include "ui_draw.h"

constexpr UINT WM_APP_MPV_WAKEUP = WM_APP + 120;

namespace pachiri_video {

using Microsoft::WRL::ComPtr;

inline std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

inline std::wstring FromUtf8(const char* s) {
    if (!s || !*s) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w((size_t)(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
    return w;
}

inline std::wstring FormatTime(double sec) {
    if (!(sec >= 0.0) || !std::isfinite(sec)) sec = 0.0;
    long long t = (long long)std::floor(sec + 0.0001);
    long long h = t / 3600, m = (t / 60) % 60, s = t % 60;
    wchar_t buf[32];
    if (h > 0) swprintf(buf, 32, L"%lld:%02lld:%02lld", h, m, s);
    else swprintf(buf, 32, L"%lld:%02lld", m, s);
    return buf;
}

// ---------------------------------------------------------------------------------------------
// libmpv, loaded on demand from the folder of Pachiri.exe
// ---------------------------------------------------------------------------------------------
struct MpvApi {
    HMODULE dll = nullptr;
    decltype(&mpv_create) create = nullptr;
    decltype(&mpv_initialize) initialize = nullptr;
    decltype(&mpv_terminate_destroy) terminate_destroy = nullptr;
    decltype(&mpv_set_option_string) set_option_string = nullptr;
    decltype(&mpv_command) command = nullptr;
    decltype(&mpv_command_async) command_async = nullptr;
    decltype(&mpv_set_property) set_property = nullptr;
    decltype(&mpv_set_property_string) set_property_string = nullptr;
    decltype(&mpv_observe_property) observe_property = nullptr;
    decltype(&mpv_wait_event) wait_event = nullptr;
    decltype(&mpv_set_wakeup_callback) set_wakeup_callback = nullptr;
    decltype(&mpv_error_string) error_string = nullptr;

    bool Load(std::wstring& error) {
        if (dll) return true;
        wchar_t exe[MAX_PATH * 4]{};
        DWORD n = GetModuleFileNameW(nullptr, exe, (DWORD)(sizeof(exe) / sizeof(exe[0])));
        if (n == 0 || n >= sizeof(exe) / sizeof(exe[0])) { error = L"No se encontró la carpeta de Pachiri"; return false; }
        PathRemoveFileSpecW(exe);
        std::wstring path = std::wstring(exe) + L"\\libmpv-2.dll";
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            error = L"Falta el motor de vídeo y audio (libmpv-2.dll) junto a Pachiri.exe";
            return false;
        }
        // libmpv needs vulkan-1.dll (the Vulkan loader, installed with the graphics driver) just to load,
        // even though Pachiri plays through Direct3D 11. If Windows has none (no graphics driver installed,
        // some virtual machines), use the copy that ships with Pachiri. It lives in a subfolder so it never
        // replaces a newer one from the driver; once loaded, libmpv uses it.
        HMODULE vulkan = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!vulkan) {
            std::wstring bundled = std::wstring(exe) + L"\\vulkan\\vulkan-1.dll";
            vulkan = LoadLibraryExW(bundled.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        }
        // Full path + altered search path: never picks up a libmpv from somewhere else on the PC
        dll = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!dll) {
            DWORD code = GetLastError();
            if (!vulkan) {
                error = L"No se pueden reproducir vídeos ni audios: falta Vulkan (vulkan-1.dll). "
                        L"Instala o actualiza el controlador de la tarjeta gráfica, o reinstala Pachiri.";
            } else if (code == ERROR_BAD_EXE_FORMAT) {
                error = L"El motor de vídeo (libmpv-2.dll) no es para este Windows de 64 bits. Reinstala Pachiri.";
            } else {
                error = L"No se pudo cargar el motor de vídeo (error " + std::to_wstring(code) + L"). Reinstala Pachiri.";
            }
            return false;
        }
        bool ok = true;
        auto get = [&](auto& fn, const char* name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(reinterpret_cast<void*>(GetProcAddress(dll, name)));
            if (!fn) ok = false;
        };
        get(create, "mpv_create");
        get(initialize, "mpv_initialize");
        get(terminate_destroy, "mpv_terminate_destroy");
        get(set_option_string, "mpv_set_option_string");
        get(command, "mpv_command");
        get(command_async, "mpv_command_async");
        get(set_property, "mpv_set_property");
        get(set_property_string, "mpv_set_property_string");
        get(observe_property, "mpv_observe_property");
        get(wait_event, "mpv_wait_event");
        get(set_wakeup_callback, "mpv_set_wakeup_callback");
        get(error_string, "mpv_error_string");
        if (!ok) {
            FreeLibrary(dll);
            dll = nullptr;
            error = L"La versión de libmpv-2.dll no es compatible";
        }
        return ok;
    }
};

inline MpvApi& Api() {
    static MpvApi api; // the DLL stays mapped once loaded (unloading libmpv is not supported)
    return api;
}

// ---------------------------------------------------------------------------------------------
// A layered (per-pixel alpha) child window drawn with Direct2D into a DIB
// ---------------------------------------------------------------------------------------------
struct LayeredSurface {
    HWND hwnd = nullptr;
    HDC memDC = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ oldBmp = nullptr;
    void* bits = nullptr;
    int w = 0, h = 0;
    ComPtr<ID2D1DCRenderTarget> rt;
    ComPtr<ID2D1SolidColorBrush> brush;
    ComPtr<ID2D1LinearGradientBrush> scrim;
    bool scrimFromBottom = false;

    void ReleaseBitmap() {
        if (memDC) {
            if (oldBmp) SelectObject(memDC, oldBmp);
            DeleteDC(memDC);
        }
        if (bmp) DeleteObject(bmp);
        memDC = nullptr; bmp = nullptr; oldBmp = nullptr; bits = nullptr; w = h = 0;
    }
    void Release() {
        ReleaseBitmap();
        scrim.Reset();
        brush.Reset();
        rt.Reset();
    }

    bool Begin(ID2D1Factory* f, int width, int height, float dpi, float scrimDips) {
        if (width <= 0 || height <= 0) return false;
        if (width != w || height != h || !memDC) {
            ReleaseBitmap();
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = width;
            bi.bmiHeader.biHeight = -height;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            HDC screen = GetDC(nullptr);
            memDC = CreateCompatibleDC(screen);
            ReleaseDC(nullptr, screen);
            if (!memDC) return false;
            bmp = CreateDIBSection(memDC, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (!bmp) { ReleaseBitmap(); return false; }
            oldBmp = SelectObject(memDC, bmp);
            w = width; h = height;
        }
        if (!rt) {
            D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            if (FAILED(f->CreateDCRenderTarget(&props, &rt))) return false;
            rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE); // no ClearType on transparent pixels
            rt->CreateSolidColorBrush(Palette::TextPrimary(), &brush);
            D2D1_GRADIENT_STOP stops[2] = {
                { 0.0f, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.72f) },
                { 1.0f, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f) }
            };
            ComPtr<ID2D1GradientStopCollection> col;
            if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, &col))) {
                rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, 1)), col.Get(), &scrim);
            }
        }
        rt->SetDpi(dpi, dpi);
        RECT rc{ 0, 0, w, h };
        if (FAILED(rt->BindDC(memDC, &rc))) return false;
        if (scrim) {
            float hd = h * 96.0f / dpi;
            if (scrimFromBottom) {
                scrim->SetStartPoint(D2D1::Point2F(0, hd));
                scrim->SetEndPoint(D2D1::Point2F(0, (std::max)(0.0f, hd - scrimDips)));
            } else {
                scrim->SetStartPoint(D2D1::Point2F(0, 0));
                scrim->SetEndPoint(D2D1::Point2F(0, scrimDips));
            }
        }
        rt->BeginDraw();
        rt->SetTransform(D2D1::Matrix3x2F::Identity());
        rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        return true;
    }

    void EndAndPresent() {
        HRESULT hr = rt->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) { scrim.Reset(); brush.Reset(); rt.Reset(); return; }
        SIZE sz{ w, h };
        POINT src{ 0, 0 };
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(hwnd, nullptr, nullptr, &sz, memDC, &src, 0, &bf, ULW_ALPHA);
    }
};

struct TrackInfo {
    long long id = 0;
    std::string type;          // "video" / "audio" / "sub"
    std::wstring title;
    std::wstring lang;
    std::wstring codec;
    bool selected = false;
    bool external = false;
};

class VideoMode {
public:
    // What the video mode needs from the rest of Pachiri
    struct Host {
        std::function<void(int)> navigate;              // previous (-1) / next (+1) file of the folder
        std::function<int()> fileCount;
        std::function<std::wstring()> indexText;        // "3 / 10" (empty for a single file)
        std::function<void()> toggleFullscreen;
        std::function<bool()> isFullscreen;
        std::function<void()> minimize;
        std::function<void()> toggleMaximize;
        std::function<bool()> isMaximized;
        std::function<void()> close;
        std::function<int(POINT)> frameHitTest;         // main-window client px -> HTCAPTION / HTLEFT / ... / HTCLIENT
        std::function<void(double, bool)> volumeChanged;
        std::function<void()> revealInExplorer;
        std::function<int()> bottomInset;               // px kept free at the bottom (Pachiri's thumbnail strip)
        std::function<bool()> thumbnailsOn;
        std::function<void()> toggleThumbnails;
    };

    explicit VideoMode(Host host) : host_(std::move(host)) {}
    ~VideoMode() { Close(); }
    VideoMode(const VideoMode&) = delete;
    VideoMode& operator=(const VideoMode&) = delete;

    bool IsActive() const { return mpv_ != nullptr; }
    bool IsAudio() const { return audio_; }
    const std::wstring& Path() const { return path_; }

    // Opens (or switches to) a video or an audio file. The first call loads libmpv-2.dll.
    bool Open(HWND parent, const std::wstring& path, float dpi, double volume, bool muted, std::wstring& error,
              double startAt = 0.0) {
        if (!Api().Load(error)) return false;
        const bool audio = pachiri_audio::IsAudio(path);
        if (mpv_ && audio != audio_) Close(); // one is made to show video and the other is not
        audio_ = audio;
        parent_ = parent;
        dpi_ = dpi;
        if (!mpv_) {
            if (!CreateDeviceIndependent()) { error = L"No se pudo iniciar el dibujo de los controles"; return false; }
            if (!CreateWindows()) { DestroyWindows(); error = L"No se pudo crear la ventana de vídeo"; return false; }
            if (!StartMpv(volume, muted, error)) { DestroyWindows(); return false; }
        }
        ResetFileState();
        path_ = path;
        away_ = pachiri_cloud::IsAway(path) ? pachiri_cloud::Place(path) : std::wstring();
        pendingSeek_ = startAt > 0.5 ? startAt : 0.0;
        ResetZoom(); // zoom and pan are mpv options: they would carry over to the next file
        std::string u = ToUtf8(path);
        const char* cmd[] = { "loadfile", u.c_str(), "replace", nullptr };
        if (Api().command(mpv_, cmd) < 0) {
            error = audio_ ? L"No se pudo abrir el audio" : L"No se pudo abrir el vídeo";
            return false;
        }
        Api().set_property_string(mpv_, "pause", "no");
        Layout();
        Activity();
        RedrawAll();
        return true;
    }

    // Destroys the player and its windows: back to zero cost for photos.
    void Close() {
        if (mpv_) {
            mpv_handle* h = mpv_;
            mpv_ = nullptr;
            Api().set_wakeup_callback(h, nullptr, nullptr);
            if (hostWnd_) ShowWindow(hostWnd_, SW_HIDE);
            TerminatePlayer(h);
        }
        DestroyWindows();
        ResetFileState();
        path_.clear();
        away_.clear();
        toastText_.clear();
        toastAlpha_ = 0.0f;
        hudAlpha_ = 0.0f;
    }

    void Layout() {
        if (!parent_ || !hostWnd_) return;
        RECT rc{};
        GetClientRect(parent_, &rc);
        int cw = rc.right, ch = VideoAreaHeight();
        int topH = Px(kTopH), botH = (std::min)(ch, Px(kBotH));
        HDWP dwp = BeginDeferWindowPos(4);
        dwp = DeferWindowPos(dwp, hostWnd_, HWND_BOTTOM, 0, 0, cw, ch, SWP_NOACTIVATE);
        dwp = DeferWindowPos(dwp, inputWnd_, nullptr, 0, 0, cw, ch, SWP_NOACTIVATE | SWP_NOZORDER);
        dwp = DeferWindowPos(dwp, bottomWnd_, nullptr, 0, ch - botH, cw, botH, SWP_NOACTIVATE | SWP_NOZORDER);
        dwp = DeferWindowPos(dwp, topWnd_, nullptr, 0, 0, cw, topH, SWP_NOACTIVATE | SWP_NOZORDER);
        if (dwp) EndDeferWindowPos(dwp);
        ClampPan();
        PushZoom();
        UpdateSubtitleMargin(true);
        RedrawAll();
        RedrawCard();
    }

    // True when the click being handled is the one that closed one of our menus: Windows passes that
    // click on to the window under it, and it must not pause the video or press anything.
    bool ClickClosedMenu() const {
        return menuDismissTick_ != 0 && (LONG)((DWORD)GetMessageTime() - menuDismissTick_) <= 0;
    }

    void SetDpi(float dpi) {
        dpi_ = dpi;
        Layout();
    }

    void RefreshHeader() { RedrawAll(); }

    // Messages from Pachiri (e.g. "Enviado a la Papelera") shown over the video
    void Toast(const std::wstring& text) { if (IsActive()) ShowToast(text); }

    // Current position, to resume after something had to close the file (e.g. a cancelled delete)
    double Position() const { return loaded_ ? timePos_ : 0.0; }

    // Keyboard shortcuts while a video is open. Returns false for keys Pachiri itself should handle.
    bool HandleKey(WPARAM vk, bool ctrl, bool shift) {
        if (!mpv_) return false;
        switch (vk) {
            case VK_SPACE: case 'K': TogglePause(); return true;
            case VK_LEFT:  SeekRelative(ctrl ? -30.0 : shift ? -1.0 : -5.0, shift); return true;
            case VK_RIGHT: SeekRelative(ctrl ? 30.0 : shift ? 1.0 : 5.0, shift); return true;
            case VK_UP:    ChangeVolume(+5.0); return true;
            case VK_DOWN:  ChangeVolume(-5.0); return true;
            case 'M':      ToggleMute(); return true;
            case VK_PRIOR: if (host_.navigate) host_.navigate(-1); return true;
            case VK_NEXT:  if (host_.navigate) host_.navigate(+1); return true;
            case VK_OEM_COMMA:
                if (shift) SetSpeed(speed_ - 0.25); else if (!audio_) { Command({ "frame-back-step" }); Activity(); }
                return true;
            case VK_OEM_PERIOD:
                if (shift) SetSpeed(speed_ + 0.25); else if (!audio_) { Command({ "frame-step" }); Activity(); }
                return true;
            // Zoom, same keys as photos
            case VK_ADD: case VK_OEM_PLUS: ZoomBy(1.25, 0.0, 0.0); return true;
            case VK_SUBTRACT: case VK_OEM_MINUS: ZoomBy(1.0 / 1.25, 0.0, 0.0); return true;
            case '0': case VK_NUMPAD0: ZoomFit(); return true;
            case '1': case VK_NUMPAD1: Zoom100(); return true;
            case 'S': if (!ctrl && !audio_) { CycleTrack("sub", L"Subtítulos"); return true; } return false;
            case 'A': if (!ctrl) { CycleTrack("audio", L"Audio"); return true; } return false;
            default: return false;
        }
    }

    // Wheel over the picture zooms at the cursor (like photos); over the controls bar it changes the volume
    void OnWheel(int delta, POINT screenPt) {
        if (!mpv_) return;
        bool overBar = false;
        if (bottomWnd_ && IsWindowVisible(bottomWnd_) && hudAlpha_ > 0.01f) {
            RECT br{};
            GetWindowRect(bottomWnd_, &br);
            overBar = screenPt.x >= br.left && screenPt.x < br.right &&
                      screenPt.y >= br.bottom - Px(kControlsH + 6.0f) && screenPt.y < br.bottom;
        }
        if (overBar || !CanZoom()) {
            ChangeVolume(delta > 0 ? 5.0 : -5.0);
            return;
        }
        POINT pt = screenPt;
        ScreenToClient(hostWnd_, &pt);
        RECT rc{};
        GetClientRect(hostWnd_, &rc);
        ZoomBy(delta > 0 ? 1.18 : 1.0 / 1.18, pt.x - rc.right * 0.5, pt.y - rc.bottom * 0.5);
    }

private:
    // ---- sizes (DIPs) ----
    static constexpr float kTopH = 88.0f;      // title bar + room for messages
    static constexpr float kTopBarH = 36.0f;
    static constexpr float kBotH = 122.0f;     // controls + room above them for tooltips
    static constexpr float kControlsH = 80.0f;  // seek bar + buttons, measured from the bottom edge
    static constexpr float kWinBtnW = 44.0f;
    static constexpr float kWinBtnH = 34.0f;
    static constexpr UINT_PTR kTimerAnim = 1;

    enum Item { ItemNone, ItemPrev, ItemPlay, ItemNext, ItemVolume, ItemVolSlider, ItemSeek, ItemSubs,
                ItemAudio, ItemSpeed, ItemFullscreen, ItemThumbs, ItemWinMin, ItemWinMax, ItemWinClose };
    struct HudItem { Item id; D2D1_RECT_F r; const wchar_t* tip; };

    enum class Part { Input, Top, Bottom };

    int Px(float dips) const { return (int)std::lround(dips * dpi_ / 96.0f); }
    float Dip(int px) const { return px * 96.0f / dpi_; }

    // ---------------------------------------------------------------------------------------
    // mpv
    // ---------------------------------------------------------------------------------------
    static void LocaleLanguages(std::string& out) {
        wchar_t two[16]{}, three[16]{};
        GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SISO639LANGNAME, two, 16);
        GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SISO639LANGNAME2, three, 16);
        out.clear();
        if (*two) out += ToUtf8(two);
        if (*three) { if (!out.empty()) out += ","; out += ToUtf8(three); }
        if (out.find("en") == std::string::npos) { if (!out.empty()) out += ","; out += "en,eng"; }
    }

    bool StartMpv(double volume, bool muted, std::wstring& error) {
        auto& api = Api();
        mpv_ = api.create();
        if (!mpv_) { error = L"No se pudo crear el reproductor"; return false; }
        auto opt = [&](const char* k, const char* v) { api.set_option_string(mpv_, k, v); };
        char wid[32];
        snprintf(wid, sizeof(wid), "%lld", (long long)(intptr_t)hostWnd_);
        if (!audio_) opt("wid", wid);
        opt("config", "no");                 // never read an mpv.conf from the user's profile
        opt("terminal", "no");
        opt("idle", "yes");
        opt("keep-open", "yes");             // stop on the last frame instead of closing
        if (audio_) opt("vo", "null");       // the cover is asked for and drawn here: see AskForCover
        else opt("force-window", "yes");
        opt("input-default-bindings", "no"); // Pachiri handles keyboard and mouse
        opt("input-vo-keyboard", "no");
        opt("input-cursor", "no");
        opt("cursor-autohide", "no");
        opt("osc", "no");
        opt("load-scripts", "no");
        opt("ytdl", "no");
        opt("osd-level", "0");
        opt("audio-client-name", "Pachiri"); // name in the volume mixer: "video.mp4 - Pachiri"
        opt("title", "${?media-title:${media-title} - }Pachiri");
        opt("hwdec", "auto-safe");           // GPU decoding when it is reliable
        opt("background-color", "#141414");
        opt("volume-max", "100");
        opt("sub-auto", audio_ ? "no" : "fuzzy"); // also load "video.es.srt" next to the video
        std::string langs;
        LocaleLanguages(langs);
        opt("alang", langs.c_str());
        opt("slang", langs.c_str());
        char vol[32];
        snprintf(vol, sizeof(vol), "%d", (int)std::lround(std::clamp(volume, 0.0, 100.0)));
        opt("volume", vol);
        opt("mute", muted ? "yes" : "no");

        if (api.initialize(mpv_) < 0) {
            api.terminate_destroy(mpv_);
            mpv_ = nullptr;
            error = L"No se pudo iniciar el reproductor";
            return false;
        }
        api.observe_property(mpv_, 1, "time-pos", MPV_FORMAT_DOUBLE);
        api.observe_property(mpv_, 2, "duration", MPV_FORMAT_DOUBLE);
        api.observe_property(mpv_, 3, "pause", MPV_FORMAT_FLAG);
        api.observe_property(mpv_, 4, "eof-reached", MPV_FORMAT_FLAG);
        api.observe_property(mpv_, 5, "volume", MPV_FORMAT_DOUBLE);
        api.observe_property(mpv_, 6, "mute", MPV_FORMAT_FLAG);
        api.observe_property(mpv_, 7, "track-list", MPV_FORMAT_NODE);
        api.observe_property(mpv_, 8, "dwidth", MPV_FORMAT_INT64);
        api.observe_property(mpv_, 9, "dheight", MPV_FORMAT_INT64);
        api.observe_property(mpv_, 10, "speed", MPV_FORMAT_DOUBLE);
        if (audio_) api.observe_property(mpv_, 11, "metadata", MPV_FORMAT_NODE);
        if (audio_) api.observe_property(mpv_, 12, "current-ao", MPV_FORMAT_STRING);
        soundOpen_ = false;
        subMargin_ = 34;          // mpv's default sub-margin-y
        subsRaised_ = false;
        wakeupPending_ = false;
        api.set_wakeup_callback(mpv_, &VideoMode::WakeupThunk, this);
        return true;
    }

    // mpv destroys its video window on its own thread; that window is a child of ours, so Windows may need
    // this (UI) thread to answer messages meanwhile. Wait on another thread and keep answering them.
    static void TerminatePlayer(mpv_handle* h) {
        HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!done) { Api().terminate_destroy(h); return; }
        std::thread t([h, done] { Api().terminate_destroy(h); SetEvent(done); });
        for (;;) {
            DWORD r = MsgWaitForMultipleObjects(1, &done, FALSE, INFINITE, QS_SENDMESSAGE);
            if (r != WAIT_OBJECT_0 + 1) break;
            MSG m;
            PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE); // answers sent messages only
        }
        t.join();
        CloseHandle(done);
    }

    static void WakeupThunk(void* d) {
        // Runs on an mpv thread: only post a message (once until it is handled)
        auto* self = static_cast<VideoMode*>(d);
        bool expected = false;
        if (self->wakeupPending_.compare_exchange_strong(expected, true)) {
            HWND h = self->inputWnd_;
            if (h) PostMessageW(h, WM_APP_MPV_WAKEUP, 0, 0);
        }
    }

    void ProcessEvents() {
        wakeupPending_ = false;
        if (!mpv_) return;
        auto& api = Api();
        bool redrawBottom = false, redrawTop = false;
        for (int guard = 0; guard < 1000; ++guard) {
            mpv_event* e = api.wait_event(mpv_, 0);
            if (!e || e->event_id == MPV_EVENT_NONE) break;
            switch (e->event_id) {
            case MPV_EVENT_PROPERTY_CHANGE: {
                auto* p = static_cast<mpv_event_property*>(e->data);
                switch (e->reply_userdata) {
                case 1: {
                    double v = (p->format == MPV_FORMAT_DOUBLE) ? *static_cast<double*>(p->data) : 0.0;
                    double old = timePos_;
                    timePos_ = v;
                    // Redraw only when something visible changes (the second shown, or the bar by ~1 px)
                    if (hudAlpha_ > 0.01f && (std::floor(old) != std::floor(v) || ProgressPx(old) != ProgressPx(v))) redrawBottom = true;
                    break;
                }
                case 2: duration_ = (p->format == MPV_FORMAT_DOUBLE) ? *static_cast<double*>(p->data) : 0.0; redrawBottom = true; break;
                case 3: paused_ = (p->format == MPV_FORMAT_FLAG) && *static_cast<int*>(p->data); redrawBottom = true; Activity(); break;
                case 4: eof_ = (p->format == MPV_FORMAT_FLAG) && *static_cast<int*>(p->data); redrawBottom = true; if (eof_) Activity(); break;
                case 5: if (p->format == MPV_FORMAT_DOUBLE) volume_ = *static_cast<double*>(p->data); redrawBottom = true; break;
                case 6: muted_ = (p->format == MPV_FORMAT_FLAG) && *static_cast<int*>(p->data); redrawBottom = true; break;
                case 7: ParseTracks(p); AskForCover(); redrawBottom = true; break;
                case 8: width_ = (p->format == MPV_FORMAT_INT64) ? *static_cast<int64_t*>(p->data) : 0; redrawTop = true; ClampPan(); PushZoom(); break;
                case 9: height_ = (p->format == MPV_FORMAT_INT64) ? *static_cast<int64_t*>(p->data) : 0; redrawTop = true; ClampPan(); PushZoom(); break;
                case 10: if (p->format == MPV_FORMAT_DOUBLE) speed_ = *static_cast<double*>(p->data); redrawBottom = true; break;
                case 12: soundOpen_ = p->format == MPV_FORMAT_STRING; break;
                case 11: {
                    const auto tags = pachiri_audio::ReadTags(p->format == MPV_FORMAT_NODE ? static_cast<mpv_node*>(p->data) : nullptr);
                    title_ = FromUtf8(tags.title.c_str());
                    artist_ = FromUtf8(tags.artist.c_str());
                    album_ = FromUtf8(tags.album.c_str());
                    RedrawCard();
                    break;
                }
                }
                break;
            }
            case MPV_EVENT_FILE_LOADED:
                loaded_ = true;
                errorText_.clear();
                if (pendingSeek_ > 0.0) {
                    char buf[32];
                    snprintf(buf, sizeof(buf), "%.3f", pendingSeek_);
                    Command({ "seek", buf, "absolute" });
                    pendingSeek_ = 0.0;
                }
                redrawTop = redrawBottom = true;
                break;
            case MPV_EVENT_VIDEO_RECONFIG:
                KeepFocusOnPachiri();
                break;
            case MPV_EVENT_PLAYBACK_RESTART:
                started_ = true;
                AskForCover();
                break;
            case MPV_EVENT_COMMAND_REPLY:
                if (coverAsked_ != 0 && e->reply_userdata == coverAsked_ && e->error >= 0 && e->data) {
                    cover_ = pachiri_audio::ReadCover(&static_cast<mpv_event_command*>(e->data)->result, 1000);
                    coverBmp_.Reset();
                    RedrawCard();
                }
                break;
            case MPV_EVENT_END_FILE: {
                auto* ef = static_cast<mpv_event_end_file*>(e->data);
                if (ef && ef->reason == MPV_END_FILE_REASON_ERROR) {
                    errorText_ = audio_ ? L"No se pudo reproducir este audio" : L"No se pudo reproducir este vídeo";
                    if (!away_.empty() && pachiri_cloud::IsAway(path_)) { // it did not get here
                        errorText_ = L"No se ha podido traer de " + away_ + L". " + pachiri_cloud::Advice(away_);
                    } else if (audio_ && ef->error == MPV_ERROR_AO_INIT_FAILED) {
                        NoSound();
                    } else {
                        const char* why = api.error_string(ef->error);
                        if (why && *why) errorText_ += L" (" + FromUtf8(why) + L")";
                    }
                    loaded_ = false;
                    Activity();
                    redrawTop = redrawBottom = true;
                }
                break;
            }
            default: break;
            }
        }
        // A PC without speakers nor headphones: mpv goes to the end of the file without having played anything
        if (audio_ && loaded_ && eof_ && !soundOpen_ && !noSound_ && timePos_ + 1.0 < duration_) {
            NoSound();
            redrawTop = true;
        }
        if (redrawTop) DrawTop();
        if (redrawBottom) DrawBottom();
    }

    void NoSound() {
        noSound_ = true;
        errorText_ = L"No hay salida de sonido. Conecta altavoces o auriculares y dale al play";
    }

    // The cover of an audio file is, for mpv, a video of a single picture. It can be asked for once the file is playing
    // and it is known that there is one: the two things come in either order.
    void AskForCover() {
        if (!audio_ || !started_ || coverAsked_ != 0) return;
        if (std::none_of(tracks_.begin(), tracks_.end(), [](const TrackInfo& t) { return t.type == "video" && t.selected; })) return;
        coverAsked_ = ++coverCount_; // the answer may come when another file is already open
        const char* cmd[] = { "screenshot-raw", "video", nullptr };
        Api().command_async(mpv_, coverAsked_, cmd);
    }

    void ParseTracks(mpv_event_property* p) {
        tracks_.clear();
        if (p->format != MPV_FORMAT_NODE || !p->data) return;
        auto* root = static_cast<mpv_node*>(p->data);
        if (root->format != MPV_FORMAT_NODE_ARRAY || !root->u.list) return;
        for (int i = 0; i < root->u.list->num; ++i) {
            mpv_node& item = root->u.list->values[i];
            if (item.format != MPV_FORMAT_NODE_MAP || !item.u.list) continue;
            TrackInfo t;
            for (int k = 0; k < item.u.list->num; ++k) {
                const char* key = item.u.list->keys[k];
                mpv_node& v = item.u.list->values[k];
                if (!strcmp(key, "id") && v.format == MPV_FORMAT_INT64) t.id = v.u.int64;
                else if (!strcmp(key, "type") && v.format == MPV_FORMAT_STRING) t.type = v.u.string;
                else if (!strcmp(key, "title") && v.format == MPV_FORMAT_STRING) t.title = FromUtf8(v.u.string);
                else if (!strcmp(key, "lang") && v.format == MPV_FORMAT_STRING) t.lang = FromUtf8(v.u.string);
                else if (!strcmp(key, "codec") && v.format == MPV_FORMAT_STRING) t.codec = FromUtf8(v.u.string);
                else if (!strcmp(key, "selected") && v.format == MPV_FORMAT_FLAG) t.selected = v.u.flag != 0;
                else if (!strcmp(key, "external") && v.format == MPV_FORMAT_FLAG) t.external = v.u.flag != 0;
            }
            tracks_.push_back(std::move(t));
        }
    }

    void Command(std::initializer_list<const char*> args) {
        if (!mpv_) return;
        std::vector<const char*> v(args);
        v.push_back(nullptr);
        Api().command(mpv_, v.data());
    }

    void TogglePause() {
        if (mpv_ && noSound_) { // now there may be where to play it
            const std::wstring path = path_;
            std::wstring error;
            Open(parent_, path, dpi_, volume_, muted_, error);
            return;
        }
        if (!mpv_ || !loaded_) return;
        lastToggleRestarted_ = eof_;
        if (eof_) {
            Command({ "seek", "0", "absolute+exact" });
            Api().set_property_string(mpv_, "pause", "no");
        } else {
            Command({ "cycle", "pause" });
        }
        Activity();
    }

    void SeekRelative(double sec, bool exact) {
        if (!mpv_ || !loaded_) return;
        char buf[32];
        snprintf(buf, sizeof(buf), "%.3f", sec);
        Command({ "seek", buf, exact ? "relative+exact" : "relative" });
        Activity();
    }

    void SeekAbsolute(double sec, bool exact) {
        if (!mpv_ || !loaded_ || duration_ <= 0.0) return;
        sec = std::clamp(sec, 0.0, duration_);
        char buf[32];
        snprintf(buf, sizeof(buf), "%.3f", sec);
        Command({ "seek", buf, exact ? "absolute+exact" : "absolute+keyframes" });
        timePos_ = sec;
    }

    void SetVolume(double v, bool notify) {
        if (!mpv_) return;
        v = std::clamp(v, 0.0, 100.0);
        Api().set_property(mpv_, "volume", MPV_FORMAT_DOUBLE, &v);
        volume_ = v;
        if (muted_ && v > 0.0) { int f = 0; Api().set_property(mpv_, "mute", MPV_FORMAT_FLAG, &f); muted_ = false; }
        if (notify && host_.volumeChanged) host_.volumeChanged(volume_, muted_);
    }

    void ChangeVolume(double delta) {
        SetVolume(volume_ + delta, true);
        ShowToast(L"Volumen " + std::to_wstring((int)std::lround(volume_)) + L" %");
        Activity();
        DrawBottom();
    }

    void ToggleMute() {
        if (!mpv_) return;
        int f = muted_ ? 0 : 1;
        Api().set_property(mpv_, "mute", MPV_FORMAT_FLAG, &f);
        muted_ = f != 0;
        if (host_.volumeChanged) host_.volumeChanged(volume_, muted_);
        ShowToast(muted_ ? L"Silenciado" : L"Sonido activado");
        Activity();
        DrawBottom();
    }

    void SetSpeed(double s) {
        if (!mpv_) return;
        s = std::clamp(std::round(s * 4.0) / 4.0, 0.25, 4.0);
        Api().set_property(mpv_, "speed", MPV_FORMAT_DOUBLE, &s);
        speed_ = s;
        ShowToast(L"Velocidad " + SpeedLabel(s));
        Activity();
        DrawBottom();
    }

    // ---- Zoom and pan (mpv's video-zoom / video-pan-x / video-pan-y) ----
    // zoom_ is relative to "fit in the window" (1 = fit); pan is a fraction of the zoomed video size.
    bool CanZoom() const { return loaded_ && !audio_ && width_ > 0 && height_ > 0 && hostWnd_; }
    bool IsZoomed() const { return CanZoom() && std::fabs(zoom_ - 1.0) > 0.001; }

    double FitScale() const { // screen px per video px when the video fits the area
        if (width_ <= 0 || height_ <= 0 || !hostWnd_) return 1.0;
        RECT rc{};
        GetClientRect(hostWnd_, &rc);
        double f = (std::min)(rc.right / (double)width_, rc.bottom / (double)height_);
        return f > 0.0 ? f : 1.0;
    }
    double MinZoom() const { return (std::min)(1.0, 1.0 / FitScale()); }   // fit, or real size if smaller
    double MaxZoom() const { return (std::max)(4.0, 16.0 / FitScale()); }  // up to 16 video px per screen px

    void ClampPan() {
        if (!CanZoom()) { panX_ = panY_ = 0.0; return; }
        RECT rc{};
        GetClientRect(hostWnd_, &rc);
        double fit = FitScale();
        auto clampAxis = [](double& p, double size, double win) {
            if (size <= win + 0.5) { p = 0.0; return; }   // smaller than the window: centered
            double lim = (size - win) / (2.0 * size);    // never leave an empty border
            p = std::clamp(p, -lim, lim);
        };
        clampAxis(panX_, width_ * fit * zoom_, rc.right);
        clampAxis(panY_, height_ * fit * zoom_, rc.bottom);
    }

    void PushZoom() {
        if (!mpv_) return;
        double z = std::log2(zoom_ > 0.0 ? zoom_ : 1.0);
        if (z != pushedZoom_) { Api().set_property(mpv_, "video-zoom", MPV_FORMAT_DOUBLE, &z); pushedZoom_ = z; }
        if (panX_ != pushedPanX_) { double v = panX_; Api().set_property(mpv_, "video-pan-x", MPV_FORMAT_DOUBLE, &v); pushedPanX_ = v; }
        if (panY_ != pushedPanY_) { double v = panY_; Api().set_property(mpv_, "video-pan-y", MPV_FORMAT_DOUBLE, &v); pushedPanY_ = v; }
    }

    void ResetZoom() {
        zoom_ = zoomTarget_ = 1.0;
        panX_ = panY_ = 0.0;
        zoomAnim_ = false;
        pushedZoom_ = pushedPanX_ = pushedPanY_ = std::nan("");
        PushZoom();
    }

    // New zoom keeping the point at (ax, ay) px from the area's center under the cursor
    void ZoomAt(double newZoom, double ax, double ay) {
        if (!CanZoom()) return;
        double fit = FitScale();
        double w0 = width_ * fit * zoom_, h0 = height_ * fit * zoom_;
        double w1 = width_ * fit * newZoom, h1 = height_ * fit * newZoom;
        panX_ = ax / w1 - ax / w0 + panX_;
        panY_ = ay / h1 - ay / h0 + panY_;
        zoom_ = newZoom;
        ClampPan();
        PushZoom();
        if (hudAlpha_ > 0.01f) DrawTop(); // the header shows the zoom
    }

    void ZoomBy(double factor, double ax, double ay) {
        if (!CanZoom()) return;
        double base = zoomAnim_ ? zoomTarget_ : zoom_;
        double target = std::clamp(base * factor, MinZoom(), MaxZoom());
        if (std::fabs(target - zoom_) < 1e-4) return;
        AnimateZoomTo(target, ax, ay);
    }

    void AnimateZoomTo(double target, double ax, double ay) {
        zoomTarget_ = target;
        zoomAnchorX_ = ax;
        zoomAnchorY_ = ay;
        zoomAnim_ = true;
        SetAnimInterval(15);
        ShowZoomToast(target);
    }

    void ZoomFit() {
        if (!CanZoom()) return;
        zoomAnim_ = false;
        zoom_ = zoomTarget_ = 1.0;
        panX_ = panY_ = 0.0;
        PushZoom();
        ShowZoomToast(1.0);
    }

    void Zoom100() {
        if (!CanZoom()) return;
        AnimateZoomTo(std::clamp(1.0 / FitScale(), MinZoom(), MaxZoom()), 0.0, 0.0);
    }

    void PanBy(int dxPx, int dyPx) {
        double fit = FitScale();
        panX_ = panStartX_ + dxPx / (width_ * fit * zoom_);
        panY_ = panStartY_ + dyPx / (height_ * fit * zoom_);
        ClampPan();
        PushZoom();
    }

    int ZoomPercent(double z) const { return (int)std::lround(FitScale() * z * 100.0); } // vs. real video pixels

    void ShowZoomToast(double z) {
        std::wstring t = std::fabs(z - 1.0) < 0.001 ? L"Ajustado a la ventana" : L"Zoom " + std::to_wstring(ZoomPercent(z)) + L" %";
        ShowToast(t);
    }

    static std::wstring SpeedLabel(double s) {
        wchar_t buf[32];
        if (std::fabs(s - std::round(s)) < 0.001) swprintf(buf, 32, L"%d×", (int)std::lround(s));
        else {
            swprintf(buf, 32, L"%.2f", s);
            std::wstring t = buf;
            while (!t.empty() && t.back() == L'0') t.pop_back();
            for (auto& c : t) if (c == L'.') c = L','; // Spanish decimal comma
            return t + L"×";
        }
        return buf;
    }

    std::wstring TrackLabel(const TrackInfo& t, int ordinal) const {
        std::wstring s;
        if (!t.title.empty()) s = t.title;
        if (!t.lang.empty()) s += (s.empty() ? L"" : L" · ") + t.lang;
        if (s.empty()) s = L"Pista " + std::to_wstring(ordinal);
        if (!t.codec.empty()) s += L"  [" + t.codec + L"]";
        if (t.external) s += L"  (archivo)";
        return s;
    }

    int CountTracks(const char* type) const {
        int n = 0;
        for (auto& t : tracks_) if (t.type == type) ++n;
        return n;
    }

    void SelectTrack(const char* type, long long id) {
        if (!mpv_) return;
        const char* prop = !strcmp(type, "sub") ? "sid" : "aid";
        if (id <= 0) Api().set_property_string(mpv_, prop, "no");
        else { std::string v = std::to_string(id); Api().set_property_string(mpv_, prop, v.c_str()); }
    }

    void CycleTrack(const char* type, const wchar_t* what) {
        std::vector<const TrackInfo*> list;
        int sel = -1;
        for (auto& t : tracks_) if (t.type == type) { if (t.selected) sel = (int)list.size(); list.push_back(&t); }
        if (list.empty()) { ShowToast(std::wstring(what) + L": no hay pistas"); return; }
        bool isSub = !strcmp(type, "sub");
        int next = sel + 1;
        if (next >= (int)list.size()) next = isSub ? -1 : 0;   // subtitles cycle through "off" too
        if (next < 0) { SelectTrack(type, 0); ShowToast(std::wstring(what) + L": desactivados"); }
        else { SelectTrack(type, list[next]->id); ShowToast(std::wstring(what) + L": " + TrackLabel(*list[next], next + 1)); }
        Activity();
    }

    void ResetFileState() {
        loaded_ = false;
        timePos_ = 0.0;
        duration_ = 0.0;
        eof_ = false;
        paused_ = false;
        width_ = height_ = 0;
        tracks_.clear();
        errorText_.clear();
        noSound_ = false;
        draggingSeek_ = draggingVolume_ = false;
        title_.clear();
        artist_.clear();
        album_.clear();
        cover_ = {};
        coverBmp_.Reset();
        coverAsked_ = 0;
        started_ = false;
        RedrawCard();
    }

    void KeepFocusOnPachiri() {
        // mpv's own window (inside the host) must never take the keyboard from Pachiri
        if (!hostWnd_) return;
        HWND mpvWnd = FindWindowExW(hostWnd_, nullptr, L"mpv", nullptr);
        if (mpvWnd && IsWindowEnabled(mpvWnd)) EnableWindow(mpvWnd, FALSE);
        if (parent_ && GetForegroundWindow() == parent_ && GetFocus() != parent_) SetFocus(parent_);
    }

    // ---------------------------------------------------------------------------------------
    // Windows
    // ---------------------------------------------------------------------------------------
    static LRESULT CALLBACK HostProc(HWND h, UINT m, WPARAM w, LPARAM l) {
        if (m == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        }
        auto* self = reinterpret_cast<VideoMode*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (self && self->audio_) {
            if (m == WM_ERASEBKGND) return 1; // the card covers it all
            if (m == WM_PAINT) {
                PAINTSTRUCT ps;
                HDC dc = BeginPaint(h, &ps);
                self->DrawCard(dc);
                EndPaint(h, &ps);
                return 0;
            }
        }
        if (m == WM_ERASEBKGND) {
            RECT rc; GetClientRect(h, &rc);
            HBRUSH br = CreateSolidBrush(RGB(20, 20, 20));
            FillRect((HDC)w, &rc, br);
            DeleteObject(br);
            return 1;
        }
        if (m == WM_NCHITTEST) return HTTRANSPARENT;
        return DefWindowProcW(h, m, w, l);
    }

    static LRESULT CALLBACK OverlayProc(HWND h, UINT m, WPARAM w, LPARAM l) {
        if (m == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        }
        auto* self = reinterpret_cast<VideoMode*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (self) return self->OverlayMsg(h, m, w, l);
        return DefWindowProcW(h, m, w, l);
    }

    bool CreateWindows() {
        HINSTANCE inst = GetModuleHandleW(nullptr);
        static bool registered = false;
        if (!registered) {
            WNDCLASSEXW wc{ sizeof(wc) };
            wc.lpfnWndProc = HostProc;
            wc.hInstance = inst;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = L"PachiriVideoHost";
            RegisterClassExW(&wc);
            WNDCLASSEXW oc{ sizeof(oc) };
            oc.style = CS_DBLCLKS;
            oc.lpfnWndProc = OverlayProc;
            oc.hInstance = inst;
            oc.hCursor = nullptr; // set in WM_SETCURSOR (hidden while watching)
            oc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
            oc.lpszClassName = L"PachiriVideoOverlay";
            RegisterClassExW(&oc);
            registered = true;
        }
        RECT rc{};
        GetClientRect(parent_, &rc);
        hostWnd_ = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"PachiriVideoHost", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                   0, 0, rc.right, rc.bottom, parent_, nullptr, inst, this);
        inputWnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOPARENTNOTIFY, L"PachiriVideoOverlay", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                                    0, 0, rc.right, rc.bottom, parent_, nullptr, inst, this);
        bottomWnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOPARENTNOTIFY, L"PachiriVideoOverlay", L"", WS_CHILD | WS_CLIPSIBLINGS,
                                     0, 0, rc.right, 10, parent_, nullptr, inst, this);
        topWnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOPARENTNOTIFY, L"PachiriVideoOverlay", L"", WS_CHILD | WS_CLIPSIBLINGS,
                                  0, 0, rc.right, 10, parent_, nullptr, inst, this);
        if (!hostWnd_ || !inputWnd_ || !bottomWnd_ || !topWnd_) return false;
        // Nearly invisible (1/255) but it catches every click over the video
        SetLayeredWindowAttributes(inputWnd_, 0, 1, LWA_ALPHA);
        top_.hwnd = topWnd_;
        bottom_.hwnd = bottomWnd_;
        bottom_.scrimFromBottom = true;
        SetWindowPos(hostWnd_, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(inputWnd_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(bottomWnd_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(topWnd_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return true;
    }

    void DestroyWindows() {
        if (inputWnd_) KillTimer(inputWnd_, kTimerAnim);
        animTimer_ = false;
        top_.Release();
        bottom_.Release();
        coverBmp_.Reset();
        cardBrush_.Reset();
        cardRt_.Reset();
        HWND wnds[4] = { topWnd_, bottomWnd_, inputWnd_, hostWnd_ };
        topWnd_ = bottomWnd_ = inputWnd_ = hostWnd_ = nullptr;
        for (HWND w : wnds) if (w) DestroyWindow(w);
        top_.hwnd = bottom_.hwnd = nullptr;
        // New windows next time: forget the mouse state of these ones
        tracking_[0] = tracking_[1] = tracking_[2] = false;
        hoverPart_ = Part::Input;
        hoverItem_ = ItemNone;
        lastMouse_ = POINT{ -1, -1 };
        menuOpen_ = false;
    }

    // ---------------------------------------------------------------------------------------
    // Drawing
    // ---------------------------------------------------------------------------------------
    bool CreateDeviceIndependent() {
        if (factory_) return true;
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()))) return false;
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())))) return false;
        auto fmt = [&](DWRITE_FONT_WEIGHT wt, float sz, DWRITE_TEXT_ALIGNMENT ha, ComPtr<IDWriteTextFormat>& out) {
            dwrite_->CreateTextFormat(UiFontFamily(), nullptr, wt, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sz, L"", &out);
            if (out) {
                out->SetTextAlignment(ha);
                out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            }
        };
        fmt(DWRITE_FONT_WEIGHT_SEMI_BOLD, 12.5f, DWRITE_TEXT_ALIGNMENT_LEADING, tfTitle_);
        fmt(DWRITE_FONT_WEIGHT_NORMAL, 12.5f, DWRITE_TEXT_ALIGNMENT_CENTER, tfUi_);
        fmt(DWRITE_FONT_WEIGHT_SEMI_BOLD, 12.5f, DWRITE_TEXT_ALIGNMENT_CENTER, tfUiBold_);
        fmt(DWRITE_FONT_WEIGHT_NORMAL, 12.5f, DWRITE_TEXT_ALIGNMENT_LEADING, tfTime_);
        fmt(DWRITE_FONT_WEIGHT_SEMI_BOLD, 21.0f, DWRITE_TEXT_ALIGNMENT_CENTER, tfSong_);
        fmt(DWRITE_FONT_WEIGHT_NORMAL, 14.0f, DWRITE_TEXT_ALIGNMENT_CENTER, tfArtist_);
        if (!tfTitle_ || !tfUi_ || !tfTime_ || !tfUiBold_ || !tfSong_ || !tfArtist_) return false;
        for (IDWriteTextFormat* f : { tfTitle_.Get(), tfSong_.Get(), tfArtist_.Get() }) {
            ComPtr<IDWriteInlineObject> ell;
            if (SUCCEEDED(dwrite_->CreateEllipsisTrimmingSign(f, &ell))) {
                DWRITE_TRIMMING tr{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
                f->SetTrimming(&tr, ell.Get());
            }
        }
        // Play triangle and speaker shapes
        auto poly = [&](std::initializer_list<D2D1_POINT_2F> pts, ComPtr<ID2D1PathGeometry>& out) {
            if (FAILED(factory_->CreatePathGeometry(&out))) return;
            ComPtr<ID2D1GeometrySink> sink;
            if (FAILED(out->Open(&sink))) { out.Reset(); return; }
            auto it = pts.begin();
            sink->BeginFigure(*it, D2D1_FIGURE_BEGIN_FILLED);
            for (++it; it != pts.end(); ++it) sink->AddLine(*it);
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
        };
        poly({ D2D1::Point2F(-4.5f, -7.5f), D2D1::Point2F(7.5f, 0.0f), D2D1::Point2F(-4.5f, 7.5f) }, playGeo_);
        poly({ D2D1::Point2F(-8.0f, -2.6f), D2D1::Point2F(-4.4f, -2.6f), D2D1::Point2F(0.2f, -6.6f),
               D2D1::Point2F(0.2f, 6.6f), D2D1::Point2F(-4.4f, 2.6f), D2D1::Point2F(-8.0f, 2.6f) }, speakerGeo_);
        return true;
    }

    float HudW() const { RECT rc{}; if (parent_) GetClientRect(parent_, &rc); return Dip(rc.right); }

    // Bottom bar layout, in the bottom window's own DIP coordinates
    std::vector<HudItem> BottomItems() const {
        std::vector<HudItem> items;
        float W = HudW();
        float H = kBotH;
        float rowY = H - 28.0f;
        float seekY = H - 62.0f;
        bool multi = host_.fileCount && host_.fileCount() > 1;
        items.push_back({ ItemSeek, D2D1::RectF(16.0f, seekY - 9.0f, W - 16.0f, seekY + 9.0f), nullptr });
        float x = 14.0f;
        auto add = [&](Item id, float w, const wchar_t* tip) {
            items.push_back({ id, D2D1::RectF(x, rowY - 17.0f, x + w, rowY + 17.0f), tip });
            x += w + 2.0f;
        };
        if (multi) add(ItemPrev, 34.0f, L"Archivo anterior (Re Pág)");
        add(ItemPlay, 40.0f, L"Reproducir / Pausa (Espacio)");
        if (multi) add(ItemNext, 34.0f, L"Archivo siguiente (Av Pág)");
        x += 8.0f;
        add(ItemVolume, 34.0f, L"Silenciar (M)");
        items.push_back({ ItemVolSlider, D2D1::RectF(x, rowY - 12.0f, x + 86.0f, rowY + 12.0f), L"Volumen (↑ ↓, rueda)" });
        float r = W - 14.0f;
        auto addRight = [&](Item id, float w, const wchar_t* tip) {
            items.push_back({ id, D2D1::RectF(r - w, rowY - 17.0f, r, rowY + 17.0f), tip });
            r -= w + 2.0f;
        };
        addRight(ItemFullscreen, 34.0f, L"Pantalla completa (F)");
        addRight(ItemSpeed, 48.0f, L"Velocidad");
        if (CountTracks("audio") > 1) addRight(ItemAudio, 34.0f, L"Pista de audio (A)");
        if (!audio_) addRight(ItemSubs, 34.0f, L"Subtítulos (S)");
        if (multi && !audio_) addRight(ItemThumbs, 34.0f, L"Miniaturas (B)");
        return items;
    }

    std::vector<HudItem> TopItems() const {
        std::vector<HudItem> items;
        float W = HudW();
        float x = W - kWinBtnW * 3.0f;
        items.push_back({ ItemWinMin, D2D1::RectF(x, 0, x + kWinBtnW, kWinBtnH), nullptr }); x += kWinBtnW;
        items.push_back({ ItemWinMax, D2D1::RectF(x, 0, x + kWinBtnW, kWinBtnH), nullptr }); x += kWinBtnW;
        items.push_back({ ItemWinClose, D2D1::RectF(x, 0, x + kWinBtnW, kWinBtnH), nullptr });
        return items;
    }

    static bool InRect(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom; }

    int ProgressPx(double t) const {
        if (duration_ <= 0.0) return 0;
        float w = HudW() - 32.0f;
        return (int)std::lround(Px(w) * std::clamp(t / duration_, 0.0, 1.0));
    }

    void RedrawAll() { DrawTop(); DrawBottom(); }

    // ---- Audio: the card with the cover, where the video would be
    void RedrawCard() { if (audio_ && hostWnd_) InvalidateRect(hostWnd_, nullptr, FALSE); }

    void DrawCard(HDC dc) {
        RECT rc{};
        GetClientRect(hostWnd_, &rc);
        if (rc.right <= 0 || rc.bottom <= 0 || !factory_) return;
        if (!cardRt_) {
            const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
            if (FAILED(factory_->CreateDCRenderTarget(&props, &cardRt_)) ||
                FAILED(cardRt_->CreateSolidColorBrush(Palette::TextPrimary(), &cardBrush_))) { cardRt_.Reset(); return; }
        }
        cardRt_->SetDpi(dpi_, dpi_);
        if (FAILED(cardRt_->BindDC(dc, &rc))) return;
        if (!coverBmp_ && !cover_.empty()) {
            const D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
            cardRt_->CreateBitmap(D2D1::SizeU((UINT32)cover_.w, (UINT32)cover_.h), cover_.px.data(), (UINT32)cover_.w * 4, bp, &coverBmp_);
        }
        ID2D1RenderTarget* t = cardRt_.Get();
        ID2D1SolidColorBrush* b = cardBrush_.Get();
        t->BeginDraw();
        t->SetTransform(D2D1::Matrix3x2F::Identity());
        t->Clear(Palette::CanvasBg());

        const std::wstring title = title_.empty() ? std::filesystem::path(path_).stem().wstring() : title_;
        const float W = Dip(rc.right), H = Dip(rc.bottom);
        const float textH = 30.0f + (artist_.empty() ? 0.0f : 24.0f) + (album_.empty() ? 0.0f : 22.0f);
        const float top = kTopBarH + 16.0f, bottom = H - kControlsH - 12.0f; // between the title bar and the controls
        float side = std::floor((std::min)({ 400.0f, W - 64.0f, bottom - top - textH - 24.0f }));
        if (side < 72.0f) side = 0.0f; // a very small window: only the text
        float cw = side, ch = side;
        if (side > 0.0f && coverBmp_) { // whole, although it is not square
            const float k = side / (float)(std::max)(cover_.w, cover_.h);
            cw = (std::max)(1.0f, std::round(cover_.w * k));
            ch = (std::max)(1.0f, std::round(cover_.h * k));
        }
        float y = std::floor((std::max)(top, (top + bottom - ch - (side > 0.0f ? 24.0f : 0.0f) - textH) * 0.5f));
        if (side > 0.0f) {
            const D2D1_RECT_F r = D2D1::RectF(std::floor((W - cw) * 0.5f), y, std::floor((W - cw) * 0.5f) + cw, y + ch);
            if (coverBmp_) {
                ComPtr<ID2D1RoundedRectangleGeometry> corners;
                ComPtr<ID2D1Layer> layer;
                const bool rounded = SUCCEEDED(factory_->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r, 12.0f, 12.0f), &corners)) &&
                                     SUCCEEDED(t->CreateLayer(nullptr, &layer));
                if (rounded) t->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), corners.Get()), layer.Get());
                ComPtr<ID2D1DeviceContext> fine;
                if (SUCCEEDED(cardRt_.As(&fine))) fine->DrawBitmap(coverBmp_.Get(), &r, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
                else t->DrawBitmap(coverBmp_.Get(), r, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                if (rounded) t->PopLayer();
            } else {
                b->SetColor(Palette::SurfaceSolid());
                t->FillRoundedRectangle(D2D1::RoundedRect(r, 12.0f, 12.0f), b);
                b->SetColor(Palette::Border());
                UiIcons::Note(t, b, (r.left + r.right) * 0.5f, (r.top + r.bottom) * 0.5f, side * 0.42f);
            }
            y += ch + 24.0f;
        }
        auto line = [&](const std::wstring& text, IDWriteTextFormat* f, float h, D2D1_COLOR_F c) {
            if (text.empty()) return;
            b->SetColor(c);
            t->DrawTextW(text.c_str(), (UINT32)text.size(), f, D2D1::RectF(28.0f, y, (std::max)(29.0f, W - 28.0f), y + h), b);
            y += h;
        };
        line(title, tfSong_.Get(), 30.0f, Palette::TextPrimary());
        line(artist_, tfArtist_.Get(), 24.0f, Palette::IconNormal());
        line(album_, tfArtist_.Get(), 22.0f, Palette::TextMuted());
        if (t->EndDraw() == D2DERR_RECREATE_TARGET) {
            coverBmp_.Reset();
            cardBrush_.Reset();
            cardRt_.Reset();
            InvalidateRect(hostWnd_, nullptr, FALSE);
        }
    }

    void DrawTop() {
        if (!topWnd_ || IsIconic(parent_)) return;
        float a = hudAlpha_;
        float ta = toastAlpha_;
        if (a < 0.01f && ta < 0.01f) { ShowWindow(topWnd_, SW_HIDE); return; }
        RECT rc{}; GetClientRect(topWnd_, &rc);
        if (!top_.Begin(factory_.Get(), rc.right, rc.bottom, dpi_, 58.0f)) return;
        ID2D1RenderTarget* t = top_.rt.Get();
        ID2D1SolidColorBrush* b = top_.brush.Get();
        float W = Dip(rc.right);
        if (a >= 0.01f) {
            if (top_.scrim && !audio_) { top_.scrim->SetOpacity(a); t->FillRectangle(D2D1::RectF(0, 0, W, 58.0f), top_.scrim.Get()); }
            std::wstring header = std::filesystem::path(path_).filename().wstring();
            if (loaded_ && width_ > 0 && height_ > 0 && !audio_) header += L"   ·   " + std::to_wstring(width_) + L" × " + std::to_wstring(height_);
            if (IsZoomed()) header += L"   ·   " + std::to_wstring(ZoomPercent(zoom_)) + L" %";
            std::wstring idx = host_.indexText ? host_.indexText() : L"";
            if (!idx.empty()) header += L"   ·   " + idx;
            D2D1_COLOR_F tc = Palette::TextPrimary(); tc.a *= a;
            b->SetColor(tc);
            t->DrawTextW(header.c_str(), (UINT32)header.size(), tfTitle_.Get(),
                         D2D1::RectF(16.0f, 0.0f, (std::max)(16.0f, W - kWinBtnW * 3.0f - 16.0f), kTopBarH), b);
            bool fs = host_.isFullscreen && host_.isFullscreen();
            bool maxed = host_.isMaximized && host_.isMaximized();
            for (auto& it : TopItems()) {
                bool hov = hoverPart_ == Part::Top && hoverItem_ == it.id;
                if (hov) {
                    D2D1_COLOR_F f = it.id == ItemWinClose ? Palette::CloseHover() : Palette::Hover();
                    f.a *= a;
                    b->SetColor(f);
                    t->FillRectangle(it.r, b);
                }
                D2D1_COLOR_F ic = hov ? Palette::PrimaryHover() : Palette::IconNormal(); ic.a *= a;
                b->SetColor(ic);
                float cx = (it.r.left + it.r.right) * 0.5f, cy = (it.r.top + it.r.bottom) * 0.5f;
                if (it.id == ItemWinMin) UiIcons::WinMinimize(t, b, cx, cy);
                else if (it.id == ItemWinMax) UiIcons::WinMaximize(t, b, cx, cy, maxed || fs);
                else UiIcons::WinClose(t, b, cx, cy);
            }
        }
        // Messages (volume, speed, errors) show even while the rest of the bar is hidden
        std::wstring msg = !errorText_.empty() ? errorText_ : toastText_;
        float ma = !errorText_.empty() ? 1.0f : ta;
        if (msg.empty() && !loaded_ && !away_.empty()) { msg = L"Descargando de " + away_ + L"…"; ma = a; }
        if (!msg.empty() && ma > 0.01f) {
            float tw = (std::min)(W - 40.0f, (std::max)(150.0f, msg.size() * 7.2f + 32.0f));
            D2D1_RECT_F r = D2D1::RectF((W - tw) * 0.5f, 46.0f, (W + tw) * 0.5f, 78.0f);
            D2D1_COLOR_F bg = Palette::Surface(); bg.a *= ma;
            b->SetColor(bg);
            t->FillRoundedRectangle(D2D1::RoundedRect(r, 9.0f, 9.0f), b);
            D2D1_COLOR_F bd = Palette::Border(); bd.a *= ma;
            b->SetColor(bd);
            t->DrawRoundedRectangle(D2D1::RoundedRect(r, 9.0f, 9.0f), b, 1.0f);
            D2D1_COLOR_F tc = Palette::TextPrimary(); tc.a *= ma;
            b->SetColor(tc);
            t->DrawTextW(msg.c_str(), (UINT32)msg.size(), tfUi_.Get(), r, b);
        }
        top_.EndAndPresent();
        if (!IsWindowVisible(topWnd_)) ShowWindow(topWnd_, SW_SHOWNA);
    }

    void DrawBottom() {
        if (!bottomWnd_ || IsIconic(parent_)) return;
        float a = hudAlpha_;
        if (a < 0.01f) { ShowWindow(bottomWnd_, SW_HIDE); return; }
        RECT rc{}; GetClientRect(bottomWnd_, &rc);
        if (!bottom_.Begin(factory_.Get(), rc.right, rc.bottom, dpi_, kBotH)) return;
        ID2D1RenderTarget* t = bottom_.rt.Get();
        ID2D1SolidColorBrush* b = bottom_.brush.Get();
        float W = Dip(rc.right);
        float H = kBotH;
        if (bottom_.scrim && !audio_) { bottom_.scrim->SetOpacity(a); t->FillRectangle(D2D1::RectF(0, 0, W, H), bottom_.scrim.Get()); }

        auto items = BottomItems();
        const HudItem* hovered = nullptr;
        for (auto& it : items) if (hoverPart_ == Part::Bottom && hoverItem_ == it.id) hovered = &it;
        auto col = [&](D2D1_COLOR_F c) { c.a *= a; b->SetColor(c); };

        float rowY = H - 28.0f;
        float timeX = 14.0f;
        for (auto& it : items) {
            float cx = (it.r.left + it.r.right) * 0.5f, cy = (it.r.top + it.r.bottom) * 0.5f;
            bool hov = hovered == &it;
            switch (it.id) {
            case ItemSeek: {
                float x0 = it.r.left, x1 = it.r.right;
                bool active = hov || draggingSeek_;
                float th = active ? 6.0f : 4.0f;
                D2D1_RECT_F track = D2D1::RectF(x0, cy - th * 0.5f, x1, cy + th * 0.5f);
                col(D2D1::ColorF(1, 1, 1, 0.26f));
                t->FillRoundedRectangle(D2D1::RoundedRect(track, th * 0.5f, th * 0.5f), b);
                double frac = duration_ > 0.0 ? std::clamp(timePos_ / duration_, 0.0, 1.0) : 0.0;
                float fx = x0 + (float)((x1 - x0) * frac);
                if (fx > x0 + 0.5f) {
                    col(Palette::PrimaryFill());
                    t->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, track.top, fx, track.bottom), th * 0.5f, th * 0.5f), b);
                }
                if (active && duration_ > 0.0) {
                    col(Palette::PrimaryHover());
                    t->FillEllipse(D2D1::Ellipse(D2D1::Point2F(fx, cy), 7.0f, 7.0f), b);
                    // Time under the mouse
                    float hx = std::clamp(mouseDipX_, x0, x1);
                    double ht = duration_ * (hx - x0) / (std::max)(1.0f, x1 - x0);
                    std::wstring tt = FormatTime(draggingSeek_ ? timePos_ : ht);
                    float bw = 64.0f;
                    D2D1_RECT_F tip = D2D1::RectF(std::clamp(hx - bw * 0.5f, 4.0f, W - bw - 4.0f), cy - 40.0f, 0, cy - 14.0f);
                    tip.right = tip.left + bw;
                    col(Palette::SurfaceSolid());
                    t->FillRoundedRectangle(D2D1::RoundedRect(tip, 6.0f, 6.0f), b);
                    col(Palette::Border());
                    t->DrawRoundedRectangle(D2D1::RoundedRect(tip, 6.0f, 6.0f), b, 1.0f);
                    col(Palette::TextPrimary());
                    t->DrawTextW(tt.c_str(), (UINT32)tt.size(), tfUi_.Get(), tip, b);
                }
                break;
            }
            case ItemVolSlider: {
                float x0 = it.r.left + 4.0f, x1 = it.r.right - 4.0f;
                double v = muted_ ? 0.0 : volume_ / 100.0;
                col(D2D1::ColorF(1, 1, 1, 0.26f));
                t->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, cy - 1.5f, x1, cy + 1.5f), 1.5f, 1.5f), b);
                float fx = x0 + (float)((x1 - x0) * v);
                col(Palette::PrimaryFill());
                if (fx > x0) t->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, cy - 1.5f, fx, cy + 1.5f), 1.5f, 1.5f), b);
                if (hov || draggingVolume_) t->FillEllipse(D2D1::Ellipse(D2D1::Point2F(fx, cy), 6.0f, 6.0f), b);
                timeX = it.r.right + 14.0f;
                break;
            }
            default: {
                bool toggled = (it.id == ItemSubs && SubtitlesOn()) ||
                               (it.id == ItemThumbs && host_.thumbnailsOn && host_.thumbnailsOn());
                if (hov || toggled) {
                    col(toggled && !hov ? Palette::Active() : Palette::Hover());
                    t->FillRoundedRectangle(D2D1::RoundedRect(it.r, 8.0f, 8.0f), b);
                }
                col(hov ? Palette::PrimaryHover() : Palette::IconNormal());
                DrawItemIcon(t, b, it.id, cx, cy);
                break;
            }
            }
        }

        // Time "0:12 / 3:45"
        std::wstring tt = FormatTime(timePos_) + L" / " + FormatTime(duration_);
        col(Palette::TextPrimary());
        t->DrawTextW(tt.c_str(), (UINT32)tt.size(), tfTime_.Get(), D2D1::RectF(timeX, rowY - 14.0f, timeX + 160.0f, rowY + 14.0f), b);

        // Tooltip of the hovered button
        if (hovered && hovered->tip && hovered->id != ItemSeek && !draggingVolume_) {
            std::wstring tip = hovered->tip;
            float tw = (std::max)(80.0f, tip.size() * 6.8f + 18.0f);
            float cx = (hovered->r.left + hovered->r.right) * 0.5f;
            float tx = std::clamp(cx - tw * 0.5f, 6.0f, W - tw - 6.0f);
            D2D1_RECT_F r = D2D1::RectF(tx, hovered->r.top - 64.0f, tx + tw, hovered->r.top - 39.0f);
            col(Palette::SurfaceSolid());
            t->FillRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), b);
            col(Palette::Border());
            t->DrawRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), b, 1.0f);
            col(Palette::TextPrimary());
            t->DrawTextW(tip.c_str(), (UINT32)tip.size(), tfUi_.Get(), r, b);
        }

        bottom_.EndAndPresent();
        if (!IsWindowVisible(bottomWnd_)) ShowWindow(bottomWnd_, SW_SHOWNA);
    }

    bool SubtitlesOn() const {
        for (auto& t : tracks_) if (t.type == "sub" && t.selected) return true;
        return false;
    }

    void DrawItemIcon(ID2D1RenderTarget* t, ID2D1SolidColorBrush* b, Item id, float cx, float cy) {
        auto fillGeo = [&](ID2D1Geometry* g) {
            if (!g) return;
            t->SetTransform(D2D1::Matrix3x2F::Translation(cx, cy));
            t->FillGeometry(g, b);
            t->SetTransform(D2D1::Matrix3x2F::Identity());
        };
        switch (id) {
        case ItemPrev: UiIcons::Prev(t, b, cx, cy); break;
        case ItemNext: UiIcons::Next(t, b, cx, cy); break;
        case ItemPlay:
            if (paused_ || eof_ || !loaded_) {
                fillGeo(playGeo_.Get());
            } else {
                t->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 6.0f, cy - 7.5f, cx - 1.8f, cy + 7.5f), 1.2f, 1.2f), b);
                t->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx + 1.8f, cy - 7.5f, cx + 6.0f, cy + 7.5f), 1.2f, 1.2f), b);
            }
            break;
        case ItemVolume: {
            fillGeo(speakerGeo_.Get());
            if (muted_ || volume_ <= 0.0) {
                UiIcons::Line(t, b, cx + 3.0f, cy - 3.5f, cx + 9.0f, cy + 3.5f, 1.5f);
                UiIcons::Line(t, b, cx + 9.0f, cy - 3.5f, cx + 3.0f, cy + 3.5f, 1.5f);
            } else {
                // Sound waves: one or two short arcs
                auto arc = [&](float r) {
                    ComPtr<ID2D1PathGeometry> g;
                    if (FAILED(factory_->CreatePathGeometry(&g))) return;
                    ComPtr<ID2D1GeometrySink> s;
                    if (FAILED(g->Open(&s))) return;
                    float ang = 0.85f;
                    s->BeginFigure(D2D1::Point2F(cx + r * std::cos(-ang) - 1.0f, cy + r * std::sin(-ang)), D2D1_FIGURE_BEGIN_HOLLOW);
                    s->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + r * std::cos(ang) - 1.0f, cy + r * std::sin(ang)), D2D1::SizeF(r, r), 0.0f,
                                               D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                    s->EndFigure(D2D1_FIGURE_END_OPEN);
                    s->Close();
                    t->DrawGeometry(g.Get(), b, 1.5f);
                };
                arc(4.5f);
                if (volume_ > 50.0) arc(8.0f);
            }
            break;
        }
        case ItemSubs: {
            D2D1_RECT_F r = D2D1::RectF(cx - 8.0f, cy - 6.0f, cx + 8.0f, cy + 6.0f);
            t->DrawRoundedRectangle(D2D1::RoundedRect(r, 2.5f, 2.5f), b, 1.4f);
            UiIcons::Line(t, b, cx - 5.0f, cy + 1.0f, cx + 1.0f, cy + 1.0f, 1.4f);
            UiIcons::Line(t, b, cx + 3.0f, cy + 1.0f, cx + 5.0f, cy + 1.0f, 1.4f);
            UiIcons::Line(t, b, cx - 5.0f, cy + 3.8f, cx - 2.0f, cy + 3.8f, 1.4f);
            UiIcons::Line(t, b, cx, cy + 3.8f, cx + 5.0f, cy + 3.8f, 1.4f);
            break;
        }
        case ItemAudio: {
            // Equalizer bars
            const float hs[4] = { 5.0f, 11.0f, 8.0f, 13.0f };
            for (int i = 0; i < 4; ++i) {
                float x = cx - 6.0f + i * 4.0f;
                t->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x - 1.1f, cy + 6.5f - hs[i], x + 1.1f, cy + 6.5f), 1.0f, 1.0f), b);
            }
            break;
        }
        case ItemSpeed: {
            std::wstring s = SpeedLabel(speed_);
            t->DrawTextW(s.c_str(), (UINT32)s.size(), tfUiBold_.Get(), D2D1::RectF(cx - 24.0f, cy - 12.0f, cx + 24.0f, cy + 12.0f), b);
            break;
        }
        case ItemThumbs:
            UiIcons::Thumbs(t, b, cx, cy);
            break;
        case ItemFullscreen:
            UiIcons::Fullscreen(t, b, cx, cy, host_.isFullscreen && host_.isFullscreen());
            break;
        default: break;
        }
    }

    // ---------------------------------------------------------------------------------------
    // HUD visibility
    // ---------------------------------------------------------------------------------------
    void Activity() {
        lastActivity_ = GetTickCount64();
        StartAnim();
    }

    void ShowToast(const std::wstring& text) {
        toastText_ = text;
        toastAlpha_ = 1.0f;
        toastTick_ = GetTickCount64();
        StartAnim();
        DrawTop();
    }

    void StartAnim() { SetAnimInterval(30); }

    void SetAnimInterval(UINT ms) {
        if (!inputWnd_) return;
        if (!animTimer_ || animInterval_ != ms) {
            SetTimer(inputWnd_, kTimerAnim, ms, nullptr);
            animTimer_ = true;
            animInterval_ = ms;
        }
    }

    bool HudWanted() const {
        ULONGLONG now = GetTickCount64();
        return audio_ || !loaded_ || paused_ || eof_ || menuOpen_ || draggingSeek_ || draggingVolume_ || !errorText_.empty() ||
               hoverPart_ == Part::Top || hoverPart_ == Part::Bottom || (now - lastActivity_ < 2200);
    }

    // Text subtitles move up while the controls are shown, so the bar never covers them
    void UpdateSubtitleMargin(bool force = false) {
        if (!mpv_ || !parent_ || audio_) return;
        bool raise = HudWanted();
        if (!force && raise == subsRaised_) return;
        subsRaised_ = raise;
        int areaH = VideoAreaHeight();
        int64_t margin = 34; // mpv default (units: pixels at a window height of 720)
        if (raise && areaH > 0) {
            margin = (std::max)((int64_t)34, (int64_t)std::lround(720.0 * Px(kControlsH) / areaH) + 10);
            margin = (std::min)(margin, (int64_t)600);
        }
        if (margin == subMargin_) return;
        subMargin_ = margin;
        Api().set_property(mpv_, "sub-margin-y", MPV_FORMAT_INT64, &margin);
    }

    void OnAnimTimer() {
        UpdateSubtitleMargin();
        if (zoomAnim_) {
            double nz = zoom_ + (zoomTarget_ - zoom_) * 0.35;
            if (std::fabs(nz - zoomTarget_) <= zoomTarget_ * 0.003) {
                nz = zoomTarget_;
                zoomAnim_ = false;
            }
            ZoomAt(nz, zoomAnchorX_, zoomAnchorY_);
        }
        float target = HudWanted() ? 1.0f : 0.0f;
        bool changed = false;
        if (std::fabs(hudAlpha_ - target) > 0.01f) {
            hudAlpha_ = std::clamp(hudAlpha_ + (target > hudAlpha_ ? 0.25f : -0.12f), 0.0f, 1.0f);
            changed = true;
        }
        ULONGLONG now = GetTickCount64();
        if (toastAlpha_ > 0.0f && now - toastTick_ > 1300) {
            toastAlpha_ = (std::max)(0.0f, toastAlpha_ - 0.1f);
            changed = true;
            if (toastAlpha_ <= 0.0f) toastText_.clear();
        }
        if (changed) {
            DrawTop();
            DrawBottom();
            if (hudAlpha_ <= 0.0f) UpdateCursor();
        }
        bool settled = !zoomAnim_ && std::fabs(hudAlpha_ - target) <= 0.01f && (toastAlpha_ <= 0.0f || now - toastTick_ <= 1300);
        if (zoomAnim_) {
            SetAnimInterval(15);
        } else if (settled && (target == 0.0f || audio_) && toastAlpha_ <= 0.0f) {
            KillTimer(inputWnd_, kTimerAnim); // hidden, or never going to be: zero wakeups while watching or listening
            animTimer_ = false;
        } else if (settled) {
            // Visible and still: only check now and then whether it is time to hide
            SetAnimInterval(paused_ || eof_ || !loaded_ ? 500 : 100);
        }
    }

    void UpdateCursor() {
        POINT pt; GetCursorPos(&pt);
        HWND under = WindowFromPoint(pt);
        if (under == inputWnd_ || under == hostWnd_ || (hostWnd_ && IsChild(hostWnd_, under))) {
            SetCursor(hudAlpha_ <= 0.0f && !paused_ && loaded_ ? nullptr : LoadCursorW(nullptr, IDC_ARROW));
        }
    }

    // ---------------------------------------------------------------------------------------
    // Input
    // ---------------------------------------------------------------------------------------
    POINT ToParentClient(HWND from, LPARAM l) const {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        MapWindowPoints(from, parent_, &p, 1);
        return p;
    }

    Item HitItem(Part part, float x, float y) const {
        if (part == Part::Top) {
            for (auto& it : TopItems()) if (InRect(it.r, x, y)) return it.id;
        } else if (part == Part::Bottom) {
            for (auto& it : BottomItems()) if (InRect(it.r, x, y)) return it.id;
        }
        return ItemNone;
    }

    // Converts a parent-client point into the coordinates of a HUD part (DIPs)
    void PartCoords(Part part, POINT pc, float& x, float& y) const {
        x = Dip(pc.x);
        if (part == Part::Bottom) y = Dip(pc.y) - (Dip(VideoAreaHeight()) - kBotH);
        else y = Dip(pc.y);
    }

    // Height (px) of the area the video uses: the window minus Pachiri's thumbnail strip, if shown
    int VideoAreaHeight() const {
        RECT rc{};
        if (parent_) GetClientRect(parent_, &rc);
        int inset = host_.bottomInset ? host_.bottomInset() : 0;
        return (std::max)(1, (int)rc.bottom - inset);
    }

    bool StartFrameAction(POINT pc, bool dbl) {
        int ht = host_.frameHitTest ? host_.frameHitTest(pc) : HTCLIENT;
        if (ht == HTCLIENT) return false;
        if (dbl) {
            if (ht == HTCAPTION && host_.toggleMaximize) host_.toggleMaximize();
            return true;
        }
        POINT sp = pc;
        ClientToScreen(parent_, &sp);
        ReleaseCapture();
        SendMessageW(parent_, WM_NCLBUTTONDOWN, (WPARAM)ht, MAKELPARAM(sp.x, sp.y));
        return true;
    }

    void ApplySeekDrag(float x, bool exact) {
        auto items = BottomItems();
        for (auto& it : items) if (it.id == ItemSeek) {
            double frac = std::clamp((double)(x - it.r.left) / (std::max)(1.0f, it.r.right - it.r.left), 0.0, 1.0);
            ULONGLONG now = GetTickCount64();
            if (exact || now - lastSeekTick_ > 45) {
                SeekAbsolute(duration_ * frac, exact);
                lastSeekTick_ = now;
            } else {
                timePos_ = duration_ * frac;
            }
        }
        DrawBottom();
    }

    void ApplyVolumeDrag(float x) {
        for (auto& it : BottomItems()) if (it.id == ItemVolSlider) {
            float x0 = it.r.left + 4.0f, x1 = it.r.right - 4.0f;
            SetVolume(100.0 * std::clamp((x - x0) / (std::max)(1.0f, x1 - x0), 0.0f, 1.0f), false);
        }
        DrawBottom();
    }

    void ClickItem(Item id, float x) {
        switch (id) {
        case ItemPrev: if (host_.navigate) host_.navigate(-1); break;
        case ItemNext: if (host_.navigate) host_.navigate(+1); break;
        case ItemPlay: TogglePause(); break;
        case ItemVolume: ToggleMute(); break;
        case ItemVolSlider: draggingVolume_ = true; SetCapture(bottomWnd_); ApplyVolumeDrag(x); break;
        case ItemSeek: if (loaded_ && duration_ > 0.0) { draggingSeek_ = true; SetCapture(bottomWnd_); ApplySeekDrag(x, false); } break;
        case ItemSubs: ShowTrackMenu("sub"); break;
        case ItemAudio: ShowTrackMenu("audio"); break;
        case ItemSpeed: ShowSpeedMenu(); break;
        case ItemFullscreen: if (host_.toggleFullscreen) host_.toggleFullscreen(); break;
        case ItemThumbs: if (host_.toggleThumbnails) host_.toggleThumbnails(); break;
        case ItemWinMin: if (host_.minimize) host_.minimize(); break;
        case ItemWinMax:
            if (host_.isFullscreen && host_.isFullscreen()) { if (host_.toggleFullscreen) host_.toggleFullscreen(); }
            else if (host_.toggleMaximize) host_.toggleMaximize();
            break;
        case ItemWinClose: if (host_.close) host_.close(); break;
        default: break;
        }
    }

    UINT PopupMenu(HMENU m) {
        POINT pt; GetCursorPos(&pt);
        menuOpen_ = true;
        StartAnim();
        UINT cmd = (UINT)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, parent_, nullptr);
        menuOpen_ = false;
        menuDismissTick_ = GetTickCount();
        if (menuDismissTick_ == 0) menuDismissTick_ = 1;
        Activity();
        return cmd;
    }

    void ShowTrackMenu(const char* type) {
        bool isSub = !strcmp(type, "sub");
        HMENU m = CreatePopupMenu();
        std::vector<long long> ids;
        if (isSub) {
            AppendMenuW(m, MF_STRING | (SubtitlesOn() ? 0 : MF_CHECKED), 1, L"Desactivados");
            ids.push_back(0);
        }
        int ord = 0;
        for (auto& t : tracks_) {
            if (t.type != type) continue;
            ++ord;
            AppendMenuW(m, MF_STRING | (t.selected ? MF_CHECKED : 0), (UINT_PTR)(ids.size() + 1), TrackLabel(t, ord).c_str());
            ids.push_back(t.id);
        }
        if (!isSub && ids.empty()) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"Este vídeo no tiene audio");
        if (isSub) {
            AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(m, MF_STRING, 900, L"Cargar subtítulos desde un archivo…");
        }
        UINT cmd = PopupMenu(m);
        DestroyMenu(m);
        if (cmd == 900) LoadSubtitleFile();
        else if (cmd >= 1 && cmd <= ids.size()) SelectTrack(type, ids[cmd - 1]);
    }

    void ShowSpeedMenu() {
        static const double speeds[] = { 0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0, 3.0 };
        HMENU m = CreatePopupMenu();
        for (int i = 0; i < 9; ++i) {
            std::wstring label = speeds[i] == 1.0 ? L"Normal (1×)" : SpeedLabel(speeds[i]);
            AppendMenuW(m, MF_STRING | (std::fabs(speed_ - speeds[i]) < 0.01 ? MF_CHECKED : 0), (UINT_PTR)(i + 1), label.c_str());
        }
        UINT cmd = PopupMenu(m);
        DestroyMenu(m);
        if (cmd >= 1 && cmd <= 9) SetSpeed(speeds[cmd - 1]);
    }

    void ShowContextMenu() {
        HMENU m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING, 1, (paused_ || eof_) ? L"Reproducir\tEspacio" : L"Pausa\tEspacio");
        AppendMenuW(m, MF_STRING, 2, (host_.isFullscreen && host_.isFullscreen()) ? L"Salir de pantalla completa\tF" : L"Pantalla completa\tF");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        if (!audio_) AppendMenuW(m, MF_STRING, 3, L"Subtítulos…\tS");
        if (CountTracks("audio") > 1) AppendMenuW(m, MF_STRING, 4, L"Pista de audio…\tA");
        AppendMenuW(m, MF_STRING, 5, L"Velocidad…");
        if (CanZoom()) {
            AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(m, MF_STRING | (IsZoomed() ? 0 : MF_GRAYED), 7, L"Ajustar a la ventana\t0");
            AppendMenuW(m, MF_STRING, 8, L"Tamaño real (100 %)\t1");
        }
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, 6, L"Mostrar en el Explorador\tCtrl+E");
        UINT cmd = PopupMenu(m);
        DestroyMenu(m);
        switch (cmd) {
            case 1: TogglePause(); break;
            case 2: if (host_.toggleFullscreen) host_.toggleFullscreen(); break;
            case 3: ShowTrackMenu("sub"); break;
            case 4: ShowTrackMenu("audio"); break;
            case 5: ShowSpeedMenu(); break;
            case 6: if (host_.revealInExplorer) host_.revealInExplorer(); break;
            case 7: ZoomFit(); break;
            case 8: Zoom100(); break;
        }
    }

    void LoadSubtitleFile() {
        wchar_t buf[MAX_PATH * 4]{};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = parent_;
        ofn.lpstrFilter = L"Subtítulos\0*.srt;*.ass;*.ssa;*.vtt;*.sub;*.sup\0Todos los archivos\0*.*\0";
        ofn.lpstrFile = buf;
        ofn.nMaxFile = (DWORD)(sizeof(buf) / sizeof(buf[0]));
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        std::wstring dir = std::filesystem::path(path_).parent_path().wstring();
        ofn.lpstrInitialDir = dir.c_str();
        if (GetOpenFileNameW(&ofn)) {
            std::string u = ToUtf8(buf);
            Command({ "sub-add", u.c_str(), "select" });
            ShowToast(L"Subtítulos cargados");
        }
    }

    LRESULT OverlayMsg(HWND h, UINT m, WPARAM w, LPARAM l) {
        Part part = h == topWnd_ ? Part::Top : h == bottomWnd_ ? Part::Bottom : Part::Input;
        switch (m) {
        case WM_APP_MPV_WAKEUP:
            ProcessEvents();
            return 0;
        case WM_TIMER:
            if (w == kTimerAnim) OnAnimTimer();
            return 0;
        case WM_MOUSEACTIVATE:
            return MA_ACTIVATE; // activates Pachiri's main window; the keyboard focus stays there
        case WM_SETCURSOR: {
            POINT sp; GetCursorPos(&sp);
            POINT pc = sp; ScreenToClient(parent_, &pc);
            int ht = host_.frameHitTest ? host_.frameHitTest(pc) : HTCLIENT;
            LPCWSTR cur = IDC_ARROW;
            switch (ht) {
                case HTLEFT: case HTRIGHT: cur = IDC_SIZEWE; break;
                case HTTOP: case HTBOTTOM: cur = IDC_SIZENS; break;
                case HTTOPLEFT: case HTBOTTOMRIGHT: cur = IDC_SIZENWSE; break;
                case HTTOPRIGHT: case HTBOTTOMLEFT: cur = IDC_SIZENESW; break;
                default:
                    if (part == Part::Input && hudAlpha_ <= 0.0f && !paused_ && loaded_) { SetCursor(nullptr); return TRUE; }
                    break;
            }
            SetCursor(LoadCursorW(nullptr, cur));
            return TRUE;
        }
        case WM_MOUSEMOVE: {
            POINT pc = ToParentClient(h, l);
            float x, y;
            PartCoords(part, pc, x, y);
            mouseDipX_ = x;
            if (!tracking_[(int)part]) {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, h, 0 };
                TrackMouseEvent(&tme);
                tracking_[(int)part] = true;
            }
            if (draggingSeek_) { ApplySeekDrag(x, false); return 0; }
            if (draggingVolume_) { ApplyVolumeDrag(x); return 0; }
            if (videoPressed_) {
                // Dragging a zoomed video moves it, like a photo
                int dx = pc.x - pressPt_.x, dy = pc.y - pressPt_.y;
                if (!videoPanning_ && IsZoomed() && (std::abs(dx) > Px(4.0f) || std::abs(dy) > Px(4.0f))) {
                    videoPanning_ = true;
                    zoomAnim_ = false;
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                }
                if (videoPanning_) PanBy(dx, dy);
                return 0;
            }
            // Windows sends WM_MOUSEMOVE without real movement now and then: ignore those
            if (pc.x == lastMouse_.x && pc.y == lastMouse_.y && part == lastMousePart_) return 0;
            lastMouse_ = pc;
            lastMousePart_ = part;
            Item it = HitItem(part, x, y);
            Part hp = (part == Part::Input) ? Part::Input : part;
            bool hudPart = part != Part::Input && (it != ItemNone || part == Part::Bottom || y < kTopBarH);
            Part newHoverPart = hudPart ? hp : Part::Input;
            bool wasHidden = hudAlpha_ <= 0.0f;
            Activity();
            if (it != hoverItem_ || newHoverPart != hoverPart_ || part == Part::Bottom) {
                hoverItem_ = it;
                hoverPart_ = newHoverPart;
                if (part == Part::Top) DrawTop(); else DrawBottom();
            }
            if (wasHidden) UpdateCursor();
            return 0;
        }
        case WM_MOUSELEAVE:
            tracking_[(int)part] = false;
            if (hoverPart_ == part) {
                hoverPart_ = Part::Input;
                hoverItem_ = ItemNone;
                if (part == Part::Top) DrawTop(); else if (part == Part::Bottom) DrawBottom();
            }
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            if (ClickClosedMenu()) return 0; // this click only closed a menu
            bool dbl = m == WM_LBUTTONDBLCLK;
            POINT pc = ToParentClient(h, l);
            float x, y;
            PartCoords(part, pc, x, y);
            Activity();
            Item it = HitItem(part, x, y);
            if (it != ItemNone) {
                if (!dbl || it == ItemSeek || it == ItemVolSlider || it == ItemPlay || it == ItemVolume) ClickItem(it, x);
                return 0;
            }
            if (StartFrameAction(pc, dbl)) return 0;
            if (dbl) {
                // The first click already toggled pause: undo it and go fullscreen
                if (host_.toggleFullscreen) host_.toggleFullscreen();
                if (lastToggleRestarted_) {
                    // That click had restarted a finished video: put it back at the end
                    Command({ "seek", "100", "absolute-percent+exact" });
                    Api().set_property_string(mpv_, "pause", "yes");
                    lastToggleRestarted_ = false;
                } else {
                    TogglePause();
                }
            } else {
                // Pause on release: a drag over a zoomed video moves it instead
                videoPressed_ = true;
                videoPanning_ = false;
                pressPt_ = pc;
                panStartX_ = panX_;
                panStartY_ = panY_;
                SetCapture(h);
            }
            return 0;
        }
        case WM_LBUTTONUP:
            if (videoPressed_) {
                bool panned = videoPanning_;
                videoPressed_ = videoPanning_ = false;
                ReleaseCapture();
                if (!panned) TogglePause();
                return 0;
            }
            if (draggingSeek_) {
                POINT pc = ToParentClient(h, l);
                float x, y;
                PartCoords(Part::Bottom, pc, x, y);
                draggingSeek_ = false;
                ApplySeekDrag(x, true);
                ReleaseCapture();
            }
            if (draggingVolume_) {
                draggingVolume_ = false;
                ReleaseCapture();
                if (host_.volumeChanged) host_.volumeChanged(volume_, muted_);
                DrawBottom();
            }
            return 0;
        case WM_CAPTURECHANGED:
            videoPressed_ = videoPanning_ = false;
            if (draggingSeek_ || draggingVolume_) {
                draggingSeek_ = draggingVolume_ = false;
                DrawBottom();
            }
            return 0;
        case WM_RBUTTONDOWN:
            rightDownClosedMenu_ = ClickClosedMenu();
            return 0;
        case WM_RBUTTONUP:
            if (rightDownClosedMenu_ || ClickClosedMenu()) { rightDownClosedMenu_ = false; return 0; }
            ShowContextMenu();
            return 0;
        case WM_XBUTTONUP:
            if (host_.navigate) host_.navigate(GET_XBUTTON_WPARAM(w) == XBUTTON1 ? -1 : +1);
            return TRUE;
        case WM_MOUSEWHEEL:
            OnWheel(GET_WHEEL_DELTA_WPARAM(w), POINT{ GET_X_LPARAM(l), GET_Y_LPARAM(l) });
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(h, &ps);
            if (part == Part::Input) {
                HBRUSH br = (HBRUSH)GetStockObject(BLACK_BRUSH);
                FillRect(ps.hdc, &ps.rcPaint, br);
            }
            EndPaint(h, &ps);
            return 0;
        }
        }
        return DefWindowProcW(h, m, w, l);
    }

    Host host_;
    HWND parent_ = nullptr;
    HWND hostWnd_ = nullptr;
    HWND inputWnd_ = nullptr;
    HWND bottomWnd_ = nullptr;
    HWND topWnd_ = nullptr;
    float dpi_ = 96.0f;
    mpv_handle* mpv_ = nullptr;
    std::atomic<bool> wakeupPending_{ false };

    // File / playback state (mirrors of mpv properties)
    std::wstring path_;
    bool audio_ = false;                      // the player that is open is for audio files
    std::wstring away_;                       // where the file is, if it is not in this PC ("OneDrive")
    std::wstring title_, artist_, album_;     // audio
    pachiri_audio::Cover cover_;
    uint64_t coverAsked_ = 0, coverCount_ = 0; // the request of the file that is open (0: not yet), and how many so far
    bool started_ = false;
    bool loaded_ = false;
    double timePos_ = 0.0;
    double duration_ = 0.0;
    bool paused_ = false;
    bool eof_ = false;
    double volume_ = 100.0;
    bool muted_ = false;
    double speed_ = 1.0;
    long long width_ = 0, height_ = 0;
    std::vector<TrackInfo> tracks_;
    std::wstring errorText_;
    bool soundOpen_ = false, noSound_ = false;  // audio: there is a sound output open; there is none to open

    // UI state
    float hudAlpha_ = 0.0f;
    ULONGLONG lastActivity_ = 0;
    bool animTimer_ = false;
    UINT animInterval_ = 0;
    bool lastToggleRestarted_ = false;
    DWORD menuDismissTick_ = 0;
    bool rightDownClosedMenu_ = false;
    // zoom / pan
    double zoom_ = 1.0, zoomTarget_ = 1.0, zoomAnchorX_ = 0.0, zoomAnchorY_ = 0.0;
    bool zoomAnim_ = false;
    double panX_ = 0.0, panY_ = 0.0, panStartX_ = 0.0, panStartY_ = 0.0;
    double pushedZoom_ = 0.0, pushedPanX_ = 0.0, pushedPanY_ = 0.0;
    bool videoPressed_ = false, videoPanning_ = false;
    POINT pressPt_{ 0, 0 };
    bool subsRaised_ = false;
    int64_t subMargin_ = 34;
    double pendingSeek_ = 0.0;
    bool menuOpen_ = false;
    Part hoverPart_ = Part::Input;
    Item hoverItem_ = ItemNone;
    bool tracking_[3] = { false, false, false };
    POINT lastMouse_{ -1, -1 };
    Part lastMousePart_ = Part::Input;
    float mouseDipX_ = 0.0f;
    bool draggingSeek_ = false;
    bool draggingVolume_ = false;
    ULONGLONG lastSeekTick_ = 0;
    std::wstring toastText_;
    float toastAlpha_ = 0.0f;
    ULONGLONG toastTick_ = 0;

    // Drawing resources
    ComPtr<ID2D1Factory> factory_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<IDWriteTextFormat> tfTitle_, tfUi_, tfUiBold_, tfTime_, tfSong_, tfArtist_;
    ComPtr<ID2D1PathGeometry> playGeo_, speakerGeo_;
    LayeredSurface top_, bottom_;
    ComPtr<ID2D1DCRenderTarget> cardRt_;      // audio
    ComPtr<ID2D1SolidColorBrush> cardBrush_;
    ComPtr<ID2D1Bitmap> coverBmp_;
};

} // namespace pachiri_video
