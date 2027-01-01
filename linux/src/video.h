#pragma once
// Video mode: libmpv draws the video into Pachiri's OpenGL window (render API) and the controls are drawn
// on top with the same renderer. Same controls, shortcuts and behavior as the Windows version.
//
// Audio files are played here too, with the same controls: mpv only gives the sound, and where the video would be there
// is a card with the cover, the title and the artist.

#include "menu.h"
#include "render.h"
#include "../../shared/audio_files.h"

#include <SDL3/SDL.h>
#include <mpv/client.h>
#include <mpv/render_gl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class VideoPlayer {
public:
    struct Host {
        std::function<void(int)> navigate;
        std::function<size_t()> fileCount;
        std::function<std::string()> indexText;
        std::function<void()> toggleFullscreen, minimize, toggleMaximize, close, revealInFileManager, toggleThumbnails;
        std::function<bool()> isFullscreen, isMaximized, thumbnailsOn;
        std::function<void(double volume, bool muted)> volumeChanged;
        std::function<float()> bottomInset;                 // DIPs kept free at the bottom (thumbnail strip)
        std::function<void(std::function<void(std::string)>)> pickSubtitleFile;
        std::function<void()> wake;                          // mpv has news: wake the main loop (any thread)
    };

    explicit VideoPlayer(Host h) : host_(std::move(h)) {}
    ~VideoPlayer() { Close(); }

    bool Open(SDL_Window* win, const std::string& path, double volume, bool muted, double startAt, std::string& error);
    void Close();
    bool IsOpen() const { return mpv_ != nullptr; }
    bool IsAudio() const { return audio_; }
    const std::string& Path() const { return path_; }
    double Position() const { return timePos_; }

    // Main loop hooks
    void ProcessEvents();                  // after host.wake: read mpv events
    bool Tick(uint64_t nowMs);             // animations; true if something changed
    bool Animating() const;                // wants regular ticks
    bool WantsFrame();                     // mpv has a new frame (or the HUD changed)
    void Render(Renderer& r, int pxW, int pxH, float scale);
    void AfterSwap();

    // Input in DIPs. Return true when used.
    bool MouseMove(float x, float y);
    bool MouseDown(float x, float y, int button, int clicks);
    bool MouseUp(float x, float y, int button);
    bool Wheel(float x, float y, float dy);
    bool Key(SDL_Keycode k, bool ctrl, bool shift);
    void MouseLeft();
    bool IsPanning() const { return panning_; }
    bool MenuOpen() const { return menu_.IsOpen(); }

    void Toast(const std::string& text);
    void Layout(float wDips, float hDips) { winW_ = wDips; winH_ = hDips; ClampPan(); PushZoom(); UpdateSubtitleMargin(true); }
    bool ShowCursor() const;

private:
    void CloseGpu();
    enum Item { ItemNone, ItemSeek, ItemPrev, ItemPlay, ItemNext, ItemVolume, ItemVolSlider, ItemSubs, ItemAudio,
                ItemSpeed, ItemThumbs, ItemFullscreen, ItemWinMin, ItemWinMax, ItemWinClose };
    struct HudItem { Item id; RectF r; const char* tip; };
    struct TrackInfo { long long id = 0; std::string type, title, lang, codec; bool selected = false, external = false; };

    static constexpr float kTopH = 88.0f, kTopBarH = 36.0f, kBotH = 122.0f, kControlsH = 80.0f;
    static constexpr float kWinBtnW = 44.0f, kWinBtnH = 34.0f;

    float AreaH() const { return std::max(100.0f, winH_ - (host_.bottomInset ? host_.bottomInset() : 0.0f)); }
    std::vector<HudItem> BottomItems() const;
    std::vector<HudItem> TopItems() const;
    void DrawCard(Renderer& r);
    void DrawTop(Renderer& r);
    void DrawBottom(Renderer& r);
    void DrawItemIcon(Renderer& r, Item id, float cx, float cy, Color c);
    void ClickItem(Item id, float x, float y);
    bool HudWanted(uint64_t now) const;
    void Activity();
    void Command(std::initializer_list<const char*> args);
    void TogglePause();
    void SeekRelative(double sec, bool exact);
    void SeekAbsolute(double sec, bool exact);
    void SetVolume(double v, bool notify);
    void ChangeVolume(double d);
    void ToggleMute();
    void SetSpeed(double s);
    int CountTracks(const char* type) const;
    bool SubtitlesOn() const;
    std::string TrackLabel(const TrackInfo& t, int ordinal) const;
    void SelectTrack(const char* type, long long id);
    void CycleTrack(const char* type, const char* what);
    void ShowTrackMenu(const char* type, float x, float y);
    void ShowSpeedMenu(float x, float y);
    void ShowContextMenu(float x, float y);
    void ParseTracks(mpv_node* n);
    bool StartDrawing(std::string& error);
    void AskForCover();
    void NoSound();
    void DropCover();
    int ProgressPx(double t) const { return duration_ > 0.0 ? (int)std::lround((winW_ - 32.0f) * scale_ * std::clamp(t / duration_, 0.0, 1.0)) : 0; }
    void UpdateSubtitleMargin(bool force = false);
    // zoom & pan (same model as Windows: video-zoom is log2 of the zoom relative to fit)
    bool CanZoom() const { return loaded_ && !audio_ && width_ > 0 && height_ > 0; }
    bool IsZoomed() const { return CanZoom() && std::fabs(zoom_ - 1.0) > 1e-3; }
    double FitScale() const;
    double MinZoom() const { return std::min(1.0, 1.0 / FitScale()); }
    double MaxZoom() const { return std::max(4.0, 16.0 / FitScale()); }
    void ClampPan();
    void PushZoom();
    void ResetZoom();
    void ZoomAt(double z, double ax, double ay);
    void ZoomBy(double factor, double ax, double ay);
    void AnimateZoomTo(double target, double ax, double ay);
    void ZoomFit();
    void Zoom100();
    void ShowZoomToast(double z);
    void ApplySeekDrag(float x, bool exact);
    void ApplyVolumeDrag(float x);

    Host host_;
    SDL_Window* win_ = nullptr;
    mpv_handle* mpv_ = nullptr;
    mpv_render_context* rctx_ = nullptr;
    mpv_opengl_drm_params_v2 gpu_{ -1, -1, -1, nullptr, -1 }; // the GPU mpv decodes on; used while rctx_ lives
    std::string path_;
    float winW_ = 800, winH_ = 600, scale_ = 1.0f;

    // audio
    bool audio_ = false;                       // the player that is open is for audio files
    std::string title_, artist_, album_;
    pachiri_audio::Cover cover_;
    Texture coverTex_;
    uint64_t coverAsked_ = 0, coverCount_ = 0; // the request of the file that is open (0: not yet), and how many so far
    bool started_ = false;

    // state from mpv
    bool loaded_ = false, paused_ = false, eof_ = false, muted_ = false;
    double timePos_ = 0, duration_ = 0, volume_ = 100, speed_ = 1.0;
    int64_t width_ = 0, height_ = 0;
    std::vector<TrackInfo> tracks_;
    std::string errorText_;
    bool soundOpen_ = false, noSound_ = false;  // audio: there is a sound output open; there is none to open
    double pendingSeek_ = 0;

    // HUD
    float hudAlpha_ = 1.0f, toastAlpha_ = 0.0f;
    std::string toastText_;
    uint64_t toastTick_ = 0, lastActivity_ = 0, lastTick_ = 0;
    float mouseX_ = -1, mouseY_ = -1;
    bool mouseInside_ = false;
    Item hoverItem_ = ItemNone;
    bool draggingSeek_ = false, draggingVolume_ = false;
    bool frameDown_ = false, panning_ = false, panDragged_ = false, lastToggleRestarted_ = false;
    float downX_ = 0, downY_ = 0;
    double panStartX_ = 0, panStartY_ = 0;
    PopupMenu menu_;
    int64_t subMargin_ = 34;
    bool subsRaised_ = false;
    bool hudDirty_ = true;
    double marginRatio_ = -1.0;  // video-margin-ratio-bottom sent to mpv

    // zoom
    double zoom_ = 1.0, zoomTarget_ = 1.0, panX_ = 0, panY_ = 0;
    double zoomAnchorX_ = 0, zoomAnchorY_ = 0;
    bool zoomAnim_ = false;
    double pushedZoom_ = NAN, pushedPanX_ = NAN, pushedPanY_ = NAN;
};
