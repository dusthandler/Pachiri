// Pachiri for Linux: viewer of photos, videos and audio. Same interface, shortcuts and behavior as the Windows version.

#include "details.h"
#include "edit.h"
#include "folder.h"
#include "icons.h"
#include "image_decode.h"
#include "menu.h"
#include "platform.h"
#include "print.h"
#include "render.h"
#include "settings.h"
#include "thumbs.h"
#include "video.h"

#include <SDL3/SDL.h>
#include <png.h>

#include <algorithm>
#include <atomic>
#include <clocale>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <langinfo.h>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

namespace fs = std::filesystem;

#define PACHIRI_VERSION "1.2.0"

namespace {

constexpr float SCRIM_HEIGHT = 54.0f;
constexpr float TOPBAR_HEIGHT = 36.0f;
constexpr float WINBTN_W = 44.0f;
constexpr float WINBTN_H = 34.0f;
constexpr float STRIP_HEIGHT = 82.0f;
constexpr float THUMB_W = 86.0f;
constexpr float THUMB_H = 58.0f;
constexpr float THUMB_GAP = 8.0f;
constexpr float THUMB_STEP = THUMB_W + THUMB_GAP;
constexpr size_t MAX_THUMB_CACHE = 160;
constexpr float RESIZE_BORDER = 6.0f;
constexpr int64_t kWaitMs = 300; // what a photo can take to open before something is said

enum class ToolAction {
    None, WinMinimize, WinMaximize, WinClose, Prev, Next, ZoomOut, ZoomReset, ZoomIn, RotateLeft, RotateRight, FlipH,
    SaveEdit, CropToggle, ThumbsToggle, JoinToggle, CheckerToggle, InfoToggle, Print, Fullscreen, Delete, OpenFile,
    Retry, // a photo that could not be read
    SetupInstall, SetupDefaults, // welcome screen of a copy that is not installed, or has just been
    CropAspectFree, CropAspect1_1, CropAspect16_9, CropAspect4_3, CropSaveCopy, CropOverwrite, CropCancel
};

struct UiButton {
    ToolAction action = ToolAction::None;
    RectF rect;
    std::string label, tooltip;
    bool toggled = false, enabled = true, isText = false, primary = false, danger = false;
};

enum class CropHandle { None, Move, NewBox, N, S, E, W, NE, NW, SE, SW };
enum class StripContext { Photo, Opened, Video };

// What mpv opens: videos and audio files
bool IsPlayed(const std::string& path) { return IsVideoExtension(LowerExt(path)) || pachiri_audio::IsAudio(path); }

Uint32 g_wakeEvent = 0;
std::atomic<bool> g_wakePending{ false };

void Wake() {
    if (g_wakePending.exchange(true)) return; // one is already queued
    SDL_Event e{};
    e.type = g_wakeEvent;
    SDL_PushEvent(&e);
}

// Results of asynchronous dialogs, handed to the main thread
std::mutex g_dialogMu;
std::vector<std::pair<int, std::string>> g_dialogResults; // (kind, path)
enum { DialogOpen = 1, DialogSubtitle = 2, DialogUnavailable = 3 };

void SDLCALL DialogCallback(void* user, const char* const* files, int) {
    int kind = files ? (int)(intptr_t)user : (int)DialogUnavailable; // no list at all: it could not be shown
    std::string path = (files && files[0]) ? files[0] : "";
    {
        std::lock_guard<std::mutex> lk(g_dialogMu);
        g_dialogResults.push_back({ kind, path });
    }
    Wake();
}

// ---------------------------------------------------------------- background decoder
struct DecodeJob {
    std::string path;
    uint64_t token = 0;
    int maxW = 0, maxH = 0;
    bool prefetch = false;
    bool develop = false;     // a RAW, from the data of the sensor: it takes a while
    int jpegW = 0, jpegH = 0; // and before, the JPEG inside at this size, if it is better than what is on screen
};
struct DecodeDone {
    DecodeJob job;
    std::shared_ptr<DecodedImage> img;
};

class Decoder {
public:
    void Start() { thread_ = std::thread([this] { Loop(); }); }
    void Stop() {
        { std::lock_guard<std::mutex> lk(mu_); stop_ = true; q_.clear(); }
        cv_.notify_all();
        if (thread_.joinable()) thread_.join();
    }
    void Submit(const DecodeJob& j) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!j.prefetch) {
                // The image to show now goes first; older "show now" requests are no longer wanted
                q_.erase(std::remove_if(q_.begin(), q_.end(), [](const DecodeJob& x) { return !x.prefetch; }), q_.end());
                q_.push_front(j);
            } else {
                for (auto& x : q_) if (x.path == j.path && x.maxW == j.maxW) return;
                q_.push_back(j);
            }
        }
        cv_.notify_one();
    }
    // The image to show now has come another way
    void NotNeeded() {
        std::lock_guard<std::mutex> lk(mu_);
        q_.erase(std::remove_if(q_.begin(), q_.end(), [](const DecodeJob& x) { return !x.prefetch; }), q_.end());
    }
    // Nothing of what was asked for is wanted any more, not even what is being done
    void Cancel() {
        { std::lock_guard<std::mutex> lk(mu_); q_.clear(); cancel_ = true; }
        cv_.notify_all();
    }
    std::vector<DecodeDone> Take() {
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<DecodeDone> r;
        r.swap(done_);
        return r;
    }

private:
    void Loop() {
        for (;;) {
            DecodeJob j;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [&] { return stop_ || !q_.empty(); });
                if (stop_) return;
                j = q_.front();
                q_.pop_front();
                cancel_ = false;
            }
            if (j.develop) {
                // Meanwhile, the camera's JPEG whole. And whoever is only passing by does not put every core to work
                if (j.jpegW > 0) Deliver(j, std::make_shared<DecodedImage>(DecodeImage(j.path, j.jpegW, j.jpegH)));
                std::unique_lock<std::mutex> lk(mu_);
                if (cv_.wait_for(lk, std::chrono::milliseconds(250), [&] { return stop_ || cancel_; })) continue;
            }
            auto img = std::make_shared<DecodedImage>(DecodeImage(j.path, j.maxW, j.maxH, false, j.develop, &cancel_));
            Deliver(j, img);
        }
    }
    void Deliver(const DecodeJob& j, std::shared_ptr<DecodedImage> img) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (stop_ || cancel_) return;
            done_.push_back({ j, std::move(img) });
        }
        Wake();
    }
    std::thread thread_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<DecodeJob> q_;
    std::vector<DecodeDone> done_;
    bool stop_ = false;
    std::atomic<bool> cancel_{ false };
};

} // namespace

// ================================================================================================
class App {
public:
    bool Init(const std::string& initialFile, bool justInstalled, std::string& error);
    bool OpenInstalledNext() const { return openInstalled_; } // it has been installed: carry on in that copy
    int Run();
    void Shutdown();
    SDL_HitTestResult HitTest(int wx, int wy);

private:
    // ---- geometry helpers
    float W() const { return winWdip_; }
    float H() const { return winHdip_; }
    bool VideoActive() const { return video_ && video_->IsOpen(); }
    bool AudioActive() const { return VideoActive() && video_->IsAudio(); }
    bool StripOn() const { return AudioActive() ? false : VideoActive() ? videoStrip_ : settings_.showThumbnails; }
    bool StripVisible() const { return StripOn() && !cropMode_ && files_.size() > 1; }
    bool Hidden() const { return (SDL_GetWindowFlags(win_) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) != 0; }
    bool HasImage() const { return img_ && !img_->frames.empty() && tex_.id; }
    float PhysZoom() const { return zoom_ * scale_; }
    float OneToOneZoom() const { return 1.0f / scale_; }
    float ViewportBottomMargin() const { return StripVisible() ? STRIP_HEIGHT : 0.0f; }
    RectF ViewportRect() const {
        float top = cropMode_ ? 40.0f : 0.0f;
        float bottom = H() - ViewportBottomMargin();
        if (cropMode_) bottom -= 74.0f;
        return RectF(0.0f, top, W(), std::max(top + 100.0f, bottom));
    }
    void DisplayedImageSize(float& w, float& h) const {
        if (!img_ || img_->frames.empty()) { w = h = 0; return; }
        bool swap = (rotationSteps_ % 2) == 1;
        w = (float)(swap ? img_->fullHeight : img_->fullWidth);
        h = (float)(swap ? img_->fullWidth : img_->fullHeight);
    }
    RectF ImageScreenRect() const {
        float iw, ih;
        DisplayedImageSize(iw, ih);
        RectF vp = ViewportRect();
        float cx = vp.CX() + panX_, cy = vp.CY() + panY_;
        return RectF(cx - iw * zoom_ * 0.5f, cy - ih * zoom_ * 0.5f, cx + iw * zoom_ * 0.5f, cy + ih * zoom_ * 0.5f);
    }
    float ComputeFitZoom() const;
    void ResetViewFit();
    void ApplyZoomAt(float z, float ax, float ay);
    void ZoomBy(float factor, float ax, float ay);
    void SetZoom100();
    void ClampPan();

    // ---- files
    void OpenPath(const std::string& path);
    std::vector<std::string> ListFolder(const std::string& fileOrFolder, pachiri_raw::Twins<char>& twins) const;
    void RefreshFolderKeepingCurrent(const std::string& file);
    void LoadCurrentIndex();
    void Navigate(int delta);
    void ShowDecoded(const std::string& path, std::shared_ptr<DecodedImage> img);
    void UploadImage();
    void ReleaseImage();
    void HandleDecodes();
    void KeepView(float oldWidth);
    void PrefetchNeighbors();
    bool ShouldDevelop() const;
    void MaybeRequestFullRes();
    int ComputeHoverKey() const;
    void CopyDetails();
    void LoadVideoCurrent(const std::string& path, double startAt);
    void CloseVideo();
    std::unique_ptr<VideoPlayer> MakeVideo();

    // ---- actions
    void ExecuteAction(ToolAction a);
    void RotateBy(int d);
    void ToggleFlipH();
    bool DoSave(bool overwrite, bool withCrop);
    void EnterCropMode();
    void ExitCropMode();
    void SetCropAspect(float a);
    void ApplyCrop(bool overwrite);
    void ToggleThumbnails();
    void ToggleJoin();
    void ToggleCheckerboard();
    void ToggleInfo();
    void ToggleFullscreen();
    void ToggleMaximize();
    void CopyImageToClipboard();
    void DeleteCurrent();
    void OpenFileDialog();
    void RevealCurrent();
    void PrintCurrent();
    void ShowToast(const std::string& t);
    void SayWait(const std::string& t);
    void RequestClose();

    // ---- thumbnails
    void CenterThumbStripOnCurrent();
    void RequestVisibleThumbnails();
    void DrainThumbnails();
    void ClearThumbs();
    bool HitTestThumbStrip(float x, float y, size_t& idx) const;

    // ---- drawing
    void Render();
    void BuildButtons();
    void BuildWindowButtons();
    void DrawIcon(ToolAction a, const RectF& r, Color c);
    void DrawTopOverlay(float hudA, float winA);
    void DrawEmptyState();
    void PrepareWelcome(bool justInstalled);
    void StartSetup();
    void CheckSetupDone();
    void DrawErrorState();
    void DrawNotice(const std::string& title, const std::string& why);
    void DrawImageCanvas();
    void DrawCropOverlay();
    RectF ChevronRect(bool left) const;
    bool NearChevron(bool left) const;
    void DrawSideChevrons();
    void DrawToolbar();
    void DrawThumbnailStrip();
    void DrawInfoOverlay();
    void DrawToast();
    std::string TopHeaderText() const;
    std::vector<std::string> HiddenBehind(const std::string& path) const;
    void BuildInfo();

    // ---- crop
    RectF CropImgToScreen(const RectF& c) const;
    CropHandle HitTestCrop(float sx, float sy) const;
    void ApplyCropDrag(float sx, float sy);
    void UpdateCursor();

    // ---- events
    void HandleEvent(const SDL_Event& e);
    void OnMouseMove(float x, float y);
    void OnMouseDown(float x, float y, int button, int clicks);
    void OnMouseUp(float x, float y, int button);
    void OnWheel(float x, float y, float dy);
    void OnKey(const SDL_KeyboardEvent& k);
    bool Tick(uint64_t now);
    bool Animating() const;
    bool IsNearWindowButtons() const;
    void UpdateWindowMetrics();
    void SaveWindowState();

    SDL_Window* win_ = nullptr;
    SDL_GLContext gl_ = nullptr;
    Renderer r_;
    AppSettings settings_;
    bool running_ = true;

    // Welcome screen
    enum class Setup { None, Offer, Update, Working, Failed, Done };
    Setup setup_ = Setup::None;
    std::string setupNote_;
    bool offerDefaults_ = false, openInstalled_ = false;
    std::thread setupThread_;
    std::atomic<bool> setupDone_{ false }; // set by setupThread_ after the two below
    std::string setupError_;
    bool setupOk_ = false;

    bool dirty_ = true;
    float scale_ = 1.0f;
    int pxW_ = 1, pxH_ = 1;
    float winWdip_ = 800, winHdip_ = 600;
    float coordToDip_ = 1.0f; // window coordinates -> DIPs

    // files
    std::vector<std::string> files_;
    pachiri_raw::Twins<char> twins_; // photos that are twice in the folder: RAW and JPG
    size_t index_ = 0;
    int navDir_ = 1;
    StripContext stripContext_ = StripContext::Photo;
    bool videoStrip_ = false;

    // image
    std::string imgPath_;
    std::shared_ptr<DecodedImage> img_;
    Texture tex_;
    size_t frame_ = 0;
    uint64_t nextFrameAt_ = 0;
    bool loadFailed_ = false;
    bool canRetry_ = false;       // it failed because the file could not be read
    std::string loadError_;
    std::string pendingPath_;     // image being decoded to be shown
    uint64_t pendingSince_ = 0;
    bool waiting_ = false;        // it is taking long (it may come from a phone or from the network): imgPath_ is already that one
    uint64_t token_ = 0;
    bool jpegRequested_ = false, fullResRequested_ = false; // of the image on screen: the whole JPEG of a RAW, and full size
    std::list<std::pair<std::string, std::shared_ptr<DecodedImage>>> cache_; // prefetched images
    std::pair<std::string, std::shared_ptr<DecodedImage>> kept_; // the other half of a RAW + JPG, at full size
    bool keepView_ = false;                                      // the next image goes in the place of this one
    Decoder decoder_, fullDecoder_;                              // for the first view, and for full size

    // view
    float zoom_ = 1.0f, zoomTarget_ = 1.0f, zoomAnchorX_ = 0, zoomAnchorY_ = 0;
    bool zoomAnim_ = false, fitMode_ = true;
    float panX_ = 0, panY_ = 0;
    int rotationSteps_ = 0;
    bool flipH_ = false;

    // HUD
    float hudAlpha_ = 1.0f, winBtnsAlpha_ = 0.0f, toastAlpha_ = 0.0f;
    std::string toastText_;
    uint64_t toastTick_ = 0, lastTick_ = 0;
    float mouseX_ = -1000, mouseY_ = -1000;
    bool mouseInside_ = false;
    bool panning_ = false, panDragged_ = false, hudBeforeClick_ = true;
    float dragStartX_ = 0, dragStartY_ = 0, panStartX_ = 0, panStartY_ = 0;
    std::vector<UiButton> buttons_, winButtons_;
    RectF toolbarRect_;

    // crop
    bool cropMode_ = false;
    float cropAspect_ = 0.0f;
    RectF cropRect_, cropStartRect_;
    CropHandle cropDragging_ = CropHandle::None;
    SDL_Cursor* cursors_[12] = {};
    int cursorShown_ = -1;

    // info panel
    std::vector<PropSection> info_;
    bool infoBuilt_ = false;
    RectF infoPanelRect_, infoCloseRect_, infoCopyRect_;
    Uint8 upButton_ = 0;      // the last button released, and when: see SDL_EVENT_MOUSE_BUTTON_DOWN
    Uint64 upTime_ = 0;
    bool echoClick_ = false;
    float infoScrollY_ = 0, infoMaxScrollY_ = 0;

    // thumbnails
    ThumbWorker thumbs_;
    uint64_t thumbGen_ = 1;
    std::unordered_map<size_t, Texture> thumbTex_;
    std::list<size_t> thumbLru_;
    std::set<size_t> thumbFailed_, thumbRequested_;
    float thumbScrollX_ = 0;

    // video
    std::unique_ptr<VideoPlayer> video_;
    std::function<void(std::string)> subtitleCb_;
    int hoverKey_ = -1;
    bool nearWinPrev_ = false;
    struct InfoRow { std::string label, value; float h = 18; };
    struct InfoSec { std::string title; std::vector<InfoRow> rows; };
    std::vector<InfoSec> infoLay_;
    float infoContentH_ = 0;
};

// ================================================================================================
// Init / main loop
// ================================================================================================
bool App::Init(const std::string& initialFile, bool justInstalled, std::string& error) {
    settings_.Load();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);

    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "Pachiri");
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, settings_.windowW);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, settings_.windowH);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_OPENGL_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
    win_ = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (!win_) { error = std::string("No se pudo crear la ventana: ") + SDL_GetError(); return false; }
    SDL_SetWindowMinimumSize(win_, 420, 300);
    gl_ = SDL_GL_CreateContext(win_);
    if (!gl_) { error = std::string("Esta tarjeta gráfica no tiene OpenGL 3.3: ") + SDL_GetError(); return false; }
    SDL_GL_MakeCurrent(win_, gl_);
    const char* missing = nullptr;
    if (!gl::Load(&missing)) { error = std::string("Falta la función de OpenGL ") + (missing ? missing : "?"); return false; }
    SDL_GL_SetSwapInterval(1);
    if (!r_.Init(Platform::DataDir() + "/fonts", error)) return false;

    // Window icon
    {
        std::string iconPath;
        std::error_code iec;
        for (const char* rel : { "/../icons/hicolor/64x64/apps/pachiri.png", "/icons/hicolor/64x64/apps/pachiri.png", "/pachiri.png" })
            if (iconPath.empty() && fs::exists(Platform::DataDir() + rel, iec)) iconPath = Platform::DataDir() + rel;
        png_image img{};
        img.version = PNG_IMAGE_VERSION;
        if (png_image_begin_read_from_file(&img, iconPath.c_str())) {
            img.format = PNG_FORMAT_RGBA;
            std::vector<uint8_t> px(PNG_IMAGE_SIZE(img));
            if (png_image_finish_read(&img, nullptr, px.data(), 0, nullptr)) {
                SDL_Surface* s = SDL_CreateSurfaceFrom((int)img.width, (int)img.height, SDL_PIXELFORMAT_ABGR8888, px.data(), (int)img.width * 4);
                if (s) { SDL_SetWindowIcon(win_, s); SDL_DestroySurface(s); }
            }
        }
    }

    SDL_SetWindowHitTest(win_, [](SDL_Window*, const SDL_Point* p, void* d) { return static_cast<App*>(d)->HitTest(p->x, p->y); }, this);
    const SDL_SystemCursor ids[12] = { SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_CROSSHAIR, SDL_SYSTEM_CURSOR_NWSE_RESIZE,
        SDL_SYSTEM_CURSOR_NESW_RESIZE, SDL_SYSTEM_CURSOR_NS_RESIZE, SDL_SYSTEM_CURSOR_EW_RESIZE, SDL_SYSTEM_CURSOR_MOVE,
        SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_DEFAULT };
    for (int i = 0; i < 12; ++i) cursors_[i] = SDL_CreateSystemCursor(ids[i]);

    decoder_.Start();
    fullDecoder_.Start();
    thumbs_.Start([] { Wake(); });
    SDL_StartTextInput(win_);
    SDL_StopTextInput(win_);

    UpdateWindowMetrics();
    if (!initialFile.empty()) OpenPath(initialFile);
    else PrepareWelcome(justInstalled);
    if (settings_.maximized) SDL_MaximizeWindow(win_);
    SDL_ShowWindow(win_);
    UpdateWindowMetrics();
    return true;
}

void App::Shutdown() {
    if (setupThread_.joinable()) setupThread_.join(); // closed while installing: let it finish
    SaveWindowState();
    CloseVideo();
    if (Print::Busy()) SDL_HideWindow(win_); // closed while sending a photo to the printer: the same
    Print::Finish();
    fullDecoder_.Cancel();
    thumbs_.Stop();
    decoder_.Stop();
    fullDecoder_.Stop();
    ClearThumbs();
    ReleaseImage();
    for (auto* c : cursors_) if (c) SDL_DestroyCursor(c);
    r_.Shutdown();
    if (gl_) SDL_GL_DestroyContext(gl_);
    if (win_) SDL_DestroyWindow(win_);
}

void App::SaveWindowState() {
    if (!win_) return;
    SDL_WindowFlags f = SDL_GetWindowFlags(win_);
    if (!(f & SDL_WINDOW_FULLSCREEN)) {
        settings_.maximized = (f & SDL_WINDOW_MAXIMIZED) != 0;
        if (!settings_.maximized) {
            int w = 0, h = 0;
            SDL_GetWindowSize(win_, &w, &h);
            if (w > 200 && h > 150) { settings_.windowW = w; settings_.windowH = h; }
        }
    }
    settings_.Save();
}

void App::UpdateWindowMetrics() {
    int ww = 1, wh = 1;
    SDL_GetWindowSize(win_, &ww, &wh);
    SDL_GetWindowSizeInPixels(win_, &pxW_, &pxH_);
    float s = SDL_GetWindowDisplayScale(win_);
    if (const char* forced = getenv("PACHIRI_SCALE")) s = (float)atof(forced);
    scale_ = (s > 0.25f) ? s : 1.0f;
    winWdip_ = pxW_ / scale_;
    winHdip_ = pxH_ / scale_;
    coordToDip_ = (ww > 0) ? ((float)pxW_ / ww) / scale_ : 1.0f;
    if (video_) video_->Layout(winWdip_, winHdip_);
    dirty_ = true;
}

SDL_HitTestResult App::HitTest(int wx, int wy) {
    SDL_WindowFlags f = SDL_GetWindowFlags(win_);
    if (f & SDL_WINDOW_FULLSCREEN) return SDL_HITTEST_NORMAL;
    float x = wx * coordToDip_, y = wy * coordToDip_;
    if (!(f & SDL_WINDOW_MAXIMIZED)) {
        bool l = x < RESIZE_BORDER, r = x > W() - RESIZE_BORDER, t = y < RESIZE_BORDER, b = y > H() - RESIZE_BORDER;
        if (t && l) return SDL_HITTEST_RESIZE_TOPLEFT;
        if (t && r) return SDL_HITTEST_RESIZE_TOPRIGHT;
        if (b && l) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
        if (b && r) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
        if (l) return SDL_HITTEST_RESIZE_LEFT;
        if (r) return SDL_HITTEST_RESIZE_RIGHT;
        if (b) return SDL_HITTEST_RESIZE_BOTTOM;
        if (t && x < W() - WINBTN_W * 3.0f) return SDL_HITTEST_RESIZE_TOP;
    }
    // Title area: drag the window (except the window buttons and an open menu)
    if (y < TOPBAR_HEIGHT && x < W() - WINBTN_W * 3.0f && !(VideoActive() && video_->MenuOpen())) {
        bool infoHit = settings_.showInfo && infoPanelRect_.Contains(x, y);
        if (!infoHit) return SDL_HITTEST_DRAGGABLE;
    }
    return SDL_HITTEST_NORMAL;
}

int App::Run() {
    while (running_) {
        uint64_t now = SDL_GetTicks();
        bool anim = Animating() || (VideoActive() && video_->Animating());
        int timeout = -1;
        if (anim || dirty_) timeout = 0;
        else {
            if (nextFrameAt_ && !Hidden()) timeout = (int)std::max<int64_t>(1, (int64_t)nextFrameAt_ - (int64_t)now);
            auto wakeIn = [&](int64_t ms) { const int t = (int)std::max<int64_t>(1, ms); timeout = timeout < 0 ? t : std::min(timeout, t); };
            if (toastAlpha_ > 0.0f && !VideoActive()) wakeIn(2000 - (int64_t)(now - toastTick_));
            if (!pendingPath_.empty() && !waiting_) wakeIn(kWaitMs - (int64_t)(now - pendingSince_));
        }
        SDL_Event e;
        if (anim) {
            // Animating: wait for vsync in SwapWindow, handle whatever arrived meanwhile
            while (SDL_PollEvent(&e)) HandleEvent(e);
        } else if (SDL_WaitEventTimeout(&e, timeout)) {
            HandleEvent(e);
            while (SDL_PollEvent(&e)) HandleEvent(e);
        }
        now = SDL_GetTicks();
        CheckSetupDone();
        if (Tick(now)) dirty_ = true;
        bool videoFrame = VideoActive() && video_->WantsFrame();
        if (dirty_ || videoFrame) Render();
        else if (anim) SDL_Delay(4);
    }
    return 0;
}

// ================================================================================================
// View
// ================================================================================================
float App::ComputeFitZoom() const {
    float iw, ih;
    DisplayedImageSize(iw, ih);
    if (iw <= 0 || ih <= 0) return 1.0f;
    RectF vp = ViewportRect();
    float pad = cropMode_ ? 34.0f : 0.0f;
    float availW = std::max(64.0f, vp.W() - pad * 2.0f);
    float availH = std::max(64.0f, vp.H() - pad * 2.0f);
    float z = std::min(availW / iw, availH / ih);
    if (!cropMode_ && z > OneToOneZoom()) z = OneToOneZoom(); // never upscale small images beyond 1:1 pixels
    return std::clamp(z, 0.02f, 32.0f);
}

void App::ResetViewFit() {
    zoomAnim_ = false;
    fitMode_ = true;
    zoom_ = ComputeFitZoom();
    panX_ = panY_ = 0.0f;
    dirty_ = true;
}

void App::ClampPan() {
    if (!HasImage()) return;
    float iw, ih;
    DisplayedImageSize(iw, ih);
    RectF vp = ViewportRect();
    float sw = iw * zoom_, sh = ih * zoom_;
    float maxX = std::max(0.0f, (sw - vp.W()) * 0.5f + 40.0f);
    float maxY = std::max(0.0f, (sh - vp.H()) * 0.5f + 40.0f);
    // Half a pixel of margin: a fitted image can come out a hair bigger than the viewport, and it must not move
    panX_ = (sw <= vp.W() + 0.5f) ? 0.0f : std::clamp(panX_, -maxX, maxX);
    panY_ = (sh <= vp.H() + 0.5f) ? 0.0f : std::clamp(panY_, -maxY, maxY);
}

void App::ApplyZoomAt(float nz, float ax, float ay) {
    RectF vp = ViewportRect();
    float cx = vp.CX() + panX_, cy = vp.CY() + panY_;
    if (zoom_ <= 0.0f || std::fabs(nz - zoom_) < 1e-6f) return;
    float ratio = nz / zoom_;
    panX_ = (ax - cx) * (1.0f - ratio) + panX_;
    panY_ = (ay - cy) * (1.0f - ratio) + panY_;
    zoom_ = nz;
    ClampPan();
}

void App::ZoomBy(float factor, float ax, float ay) {
    if (!HasImage()) return;
    float base = zoomAnim_ ? zoomTarget_ : zoom_;
    float target = std::clamp(base * factor, 0.03f, 32.0f);
    if (!zoomAnim_ && std::fabs(target - zoom_) < 1e-5f) return;
    zoomTarget_ = target;
    zoomAnchorX_ = ax;
    zoomAnchorY_ = ay;
    zoomAnim_ = true;
    fitMode_ = false;
}

void App::SetZoom100() {
    if (!HasImage()) return;
    zoomAnim_ = false;
    if (std::fabs(zoom_ - OneToOneZoom()) < 0.01f * OneToOneZoom() && !fitMode_) {
        ResetViewFit();
    } else {
        fitMode_ = false;
        zoom_ = OneToOneZoom();
        panX_ = panY_ = 0.0f;
    }
    dirty_ = true;
}

// ================================================================================================
// Files and loading
// ================================================================================================
// The files of the folder where that file is, with each photo once if the user wants RAW and JPG together
std::vector<std::string> App::ListFolder(const std::string& fileOrFolder, pachiri_raw::Twins<char>& twins) const {
    std::vector<std::string> files = ListMedia(fileOrFolder);
    twins.Find(files, [](const std::string& f) { return IsImageExtension(LowerExt(f)); });
    if (settings_.joinPairs) twins.Join(files, fileOrFolder);
    return files;
}

// The files that are not in the list because the one shown stands for them
std::vector<std::string> App::HiddenBehind(const std::string& path) const {
    return settings_.joinPairs ? twins_.Others(path) : std::vector<std::string>();
}

void App::OpenPath(const std::string& pathIn) {
    std::error_code ec;
    std::string path = fs::absolute(pathIn, ec).lexically_normal().string();
    if (fs::is_directory(path, ec)) {
        // A folder: open its first file
        pachiri_raw::Twins<char> twins;
        std::vector<std::string> list = ListFolder(path, twins);
        if (list.empty()) { ShowToast("En esta carpeta no hay fotos, vídeos ni audios"); return; }
        path = list.front();
    }
    stripContext_ = StripContext::Opened;
    files_ = ListFolder(path, twins_);
    auto it = std::find(files_.begin(), files_.end(), path);
    if (it == files_.end()) { files_.insert(files_.begin(), path); index_ = 0; }
    else index_ = (size_t)(it - files_.begin());
    ++thumbGen_;
    thumbs_.Reset(thumbGen_);
    ClearThumbs();
    cache_.clear();
    LoadCurrentIndex();
    CenterThumbStripOnCurrent();
    RequestVisibleThumbnails();
}

void App::RefreshFolderKeepingCurrent(const std::string& file) {
    if (file.empty()) return;
    files_ = ListFolder(file, twins_);
    auto it = std::find(files_.begin(), files_.end(), file);
    if (it != files_.end()) index_ = (size_t)(it - files_.begin());
    else if (index_ >= files_.size() && !files_.empty()) index_ = files_.size() - 1;
    ++thumbGen_;
    thumbs_.Reset(thumbGen_);
    ClearThumbs();
    RequestVisibleThumbnails();
}

void App::Navigate(int delta) {
    if (files_.size() <= 1) return;
    navDir_ = delta > 0 ? 1 : -1;
    int n = (int)files_.size();
    int next = (((int)index_ + delta) % n + n) % n;
    index_ = (size_t)next;
    LoadCurrentIndex();
}

void App::LoadCurrentIndex() {
    if (files_.empty() || index_ >= files_.size()) return;
    const std::string& path = files_[index_];
    fullDecoder_.Cancel();
    if (cropMode_) { cropMode_ = false; cropDragging_ = CropHandle::None; UpdateCursor(); }
    CenterThumbStripOnCurrent();
    RequestVisibleThumbnails();
    // From a RAW to its JPG and back, to compare them: same place and zoom, and at full size at once
    const bool sameShot = HasImage() && path != imgPath_ && twins_.Same(path, imgPath_);
    keepView_ = sameShot && rotationSteps_ == 0 && !flipH_;
    const std::shared_ptr<DecodedImage> ready = kept_.first == path ? kept_.second : nullptr;
    kept_ = {};
    if (sameShot && !img_->scaled) kept_ = { imgPath_, img_ };
    if (IsPlayed(path)) { LoadVideoCurrent(path, 0.0); return; }
    if (VideoActive()) CloseVideo();
    stripContext_ = StripContext::Photo;
    rotationSteps_ = 0;
    flipH_ = false;
    infoBuilt_ = false;
    infoScrollY_ = 0;
    if (ready) { ShowDecoded(path, ready); return; }
    // Prefetched?
    for (auto it = cache_.begin(); it != cache_.end(); ++it) {
        if (it->first == path) {
            auto img = it->second;
            ShowDecoded(path, img);
            return;
        }
    }
    pendingPath_ = path;
    pendingSince_ = SDL_GetTicks();
    if (waiting_) imgPath_ = path; // still waiting, for another one
    ++token_;
    decoder_.Submit({ path, token_, pxW_, pxH_, false });
    SDL_SetWindowTitle(win_, (fs::path(path).filename().string() + " — Pachiri").c_str());
    dirty_ = true;
}

void App::ShowDecoded(const std::string& path, std::shared_ptr<DecodedImage> img) {
    pendingPath_.clear();
    const bool samePath = path == imgPath_ && !waiting_ && !loadFailed_; // another version of the one on screen
    waiting_ = false;
    float oldW = 0, oldH = 0;
    DisplayedImageSize(oldW, oldH);
    ReleaseImage();
    imgPath_ = path;
    img_ = img;
    frame_ = 0;
    nextFrameAt_ = 0;
    loadFailed_ = !img || !img->error.empty() || img->frames.empty();
    loadError_ = loadFailed_ ? (img && !img->error.empty() ? img->error : "Formato no compatible") : "";
    canRetry_ = loadFailed_ && img && img->unreadable;
    if (!loadFailed_) {
        UploadImage();
        if (img_->animated && img_->frames.size() > 1) nextFrameAt_ = SDL_GetTicks() + std::max(20, img_->frames[0].delayMs);
    }
    if (samePath) ClampPan();
    else if (keepView_ && !loadFailed_) KeepView(oldW);
    else ResetViewFit();
    keepView_ = false;
    jpegRequested_ = fullResRequested_ = false;
    infoBuilt_ = false;
    SDL_SetWindowTitle(win_, (fs::path(path).filename().string() + " — Pachiri").c_str());
    PrefetchNeighbors();
    dirty_ = true;
}

// The image has been changed for another version of the same photo: it stays where it was on screen, with its size
void App::KeepView(float oldWidth) {
    float w = 0, h = 0;
    DisplayedImageSize(w, h);
    const float k = oldWidth > 0 && w > 0 ? oldWidth / w : 1.0f;
    for (RectF* c : { &cropRect_, &cropStartRect_ }) *c = RectF(c->l / k, c->t / k, c->r / k, c->b / k);
    if (fitMode_ && !zoomAnim_) { ResetViewFit(); return; }
    zoom_ *= k;
    zoomTarget_ *= k;
    ClampPan();
}

void App::UploadImage() {
    if (!img_ || img_->frames.empty()) return;
    const ImageFrame& f = img_->frames[0];
    int w = img_->width, h = img_->height;
    int maxT = r_.MaxTextureSize();
    if (w > maxT || h > maxT) {
        // Bigger than the GPU allows: draw a downscaled copy (the layout keeps the real size)
        std::vector<uint8_t> small;
        int sw, sh;
        Downscale(f.rgba, w, h, maxT, maxT, small, sw, sh);
        tex_ = r_.CreateTexture(sw, sh, small.data(), true);
    } else {
        tex_ = r_.CreateTexture(w, h, f.rgba.data(), !img_->animated);
    }
}

void App::ReleaseImage() {
    r_.DestroyTexture(tex_);
    img_.reset();
    nextFrameAt_ = 0;
}

void App::PrefetchNeighbors() {
    if (files_.size() <= 1) return;
    int n = (int)files_.size();
    for (int k : { navDir_, -navDir_ }) {
        int i = (((int)index_ + k) % n + n) % n;
        const std::string& p = files_[i];
        if (IsPlayed(p)) continue;
        bool have = false;
        for (auto& c : cache_) if (c.first == p) have = true;
        if (!have) decoder_.Submit({ p, 0, pxW_, pxH_, true });
    }
}

void App::HandleDecodes() {
    for (auto& d : fullDecoder_.Take()) {
        // Full-size version of the image on screen: swap it in, keeping zoom and position
        if (d.job.token != token_ || d.job.path != imgPath_ || !HasImage() || !d.img || !d.img->error.empty()) continue;
        int frame = (int)frame_;
        float oldW = 0, oldH = 0;
        DisplayedImageSize(oldW, oldH);
        r_.DestroyTexture(tex_);
        img_ = d.img;
        UploadImage();
        frame_ = std::min<size_t>(frame, img_->frames.size() - 1);
        KeepView(oldW);
        infoBuilt_ = false;
        dirty_ = true;
    }
    for (auto& d : decoder_.Take()) {
        if (d.job.prefetch) {
            cache_.push_front({ d.job.path, d.img });
            while (cache_.size() > 3) cache_.pop_back();
            if (d.job.path == pendingPath_) { // it was being prepared when it was asked for
                decoder_.NotNeeded();
                ShowDecoded(d.job.path, d.img);
            }
            continue;
        }
        if (d.job.token != token_) continue;
        if (d.job.path == pendingPath_) {
            cache_.remove_if([&](const auto& c) { return c.first == d.job.path; });
            cache_.push_front({ d.job.path, d.img });
            while (cache_.size() > 3) cache_.pop_back();
            ShowDecoded(d.job.path, d.img);
        }
    }
}

std::unique_ptr<VideoPlayer> App::MakeVideo() {
    VideoPlayer::Host h;
    h.navigate = [this](int d) { Navigate(d); };
    h.fileCount = [this] { return files_.size(); };
    h.indexText = [this] { return files_.size() > 1 ? std::to_string(index_ + 1) + " / " + std::to_string(files_.size()) : std::string(); };
    h.toggleFullscreen = [this] { ToggleFullscreen(); };
    h.minimize = [this] { SDL_MinimizeWindow(win_); };
    h.toggleMaximize = [this] { ToggleMaximize(); };
    h.close = [this] { RequestClose(); };
    h.revealInFileManager = [this] { RevealCurrent(); };
    h.toggleThumbnails = [this] { ToggleThumbnails(); };
    h.isFullscreen = [this] { return (SDL_GetWindowFlags(win_) & SDL_WINDOW_FULLSCREEN) != 0; };
    h.isMaximized = [this] { return (SDL_GetWindowFlags(win_) & SDL_WINDOW_MAXIMIZED) != 0; };
    h.thumbnailsOn = [this] { return videoStrip_; };
    h.volumeChanged = [this](double v, bool m) { settings_.videoVolume = (int)std::lround(v); settings_.videoMuted = m; };
    h.bottomInset = [this] { return StripOn() && files_.size() > 1 ? STRIP_HEIGHT : 0.0f; };
    h.pickSubtitleFile = [this](std::function<void(std::string)> cb) {
        subtitleCb_ = std::move(cb);
        static const SDL_DialogFileFilter filters[] = { { "Subtítulos", "srt;ass;ssa;vtt;sub;sup" }, { "Todos los archivos", "*" } };
        std::string dir = fs::path(video_ ? video_->Path() : std::string()).parent_path().string();
        SDL_ShowOpenFileDialog(DialogCallback, (void*)(intptr_t)DialogSubtitle, win_, filters, 2, dir.empty() ? nullptr : dir.c_str(), false);
    };
    h.wake = [] { Wake(); };
    return std::make_unique<VideoPlayer>(std::move(h));
}

void App::LoadVideoCurrent(const std::string& path, double startAt) {
    // The strip follows the photo setting when coming from a photo, starts hidden when a video is opened directly
    if (stripContext_ == StripContext::Photo) videoStrip_ = settings_.showThumbnails;
    else if (stripContext_ == StripContext::Opened) videoStrip_ = false;
    stripContext_ = StripContext::Video;
    fullDecoder_.Cancel();
    ReleaseImage();
    imgPath_.clear();
    pendingPath_.clear();
    waiting_ = false;
    ++token_;
    loadFailed_ = canRetry_ = false;
    if (!video_) video_ = MakeVideo();
    std::string err;
    if (!video_->Open(win_, path, settings_.videoVolume, settings_.videoMuted, startAt, err)) {
        video_.reset();
        loadFailed_ = true;
        loadError_ = err;
        imgPath_ = path;
    }
    if (video_) video_->Layout(winWdip_, winHdip_);
    SDL_SetWindowTitle(win_, (fs::path(path).filename().string() + " — Pachiri").c_str());
    RequestVisibleThumbnails();
    dirty_ = true;
}

void App::CloseVideo() {
    if (!video_) return;
    video_->Close();
    video_.reset();
    SDL_ShowCursor();
    dirty_ = true;
}

// ================================================================================================
// Actions
// ================================================================================================
void App::ShowToast(const std::string& t) {
    if (VideoActive()) { video_->Toast(t); dirty_ = true; return; }
    toastText_ = t;
    toastAlpha_ = 1.0f;
    toastTick_ = SDL_GetTicks();
    dirty_ = true;
}

// For what makes the window wait: it says so before starting
void App::SayWait(const std::string& t) {
    ShowToast(t);
    Render();
}

void App::RotateBy(int d) {
    if (!HasImage()) return;
    if (cropMode_) ExitCropMode();
    rotationSteps_ = ((rotationSteps_ + d) % 4 + 4) % 4;
    ResetViewFit();
    infoBuilt_ = false;
    ShowToast(d > 0 ? "Rotado +90° (Ctrl+S para guardar)" : "Rotado -90° (Ctrl+S para guardar)");
}

void App::ToggleFlipH() {
    if (!HasImage()) return;
    if (cropMode_) ExitCropMode();
    flipH_ = !flipH_;
    ShowToast("Volteado horizontalmente (Ctrl+S para guardar)");
}

bool App::DoSave(bool overwrite, bool withCrop) {
    if (!HasImage() || imgPath_.empty()) return false;
    SaveRequest req;
    req.path = imgPath_;
    req.format = img_->format;
    req.rotationSteps = rotationSteps_;
    req.flipH = flipH_;
    req.pageCount = img_->pageCount;
    req.animated = img_->animated;
    if (img_->raw) {
        req.raw = img_->raw;
        if (!img_->scaled) req.pixels = img_; // what is on screen, without developing it again
    }
    if (withCrop) {
        float iw, ih;
        DisplayedImageSize(iw, ih);
        req.cropX = (int)std::lround(cropRect_.l);
        req.cropY = (int)std::lround(cropRect_.t);
        req.cropW = std::max(1, (int)std::lround(cropRect_.W()));
        req.cropH = std::max(1, (int)std::lround(cropRect_.H()));
        req.hasCrop = !(req.cropX <= 0 && req.cropY <= 0 && req.cropW >= (int)iw && req.cropH >= (int)ih);
    }
    if (!req.hasCrop && rotationSteps_ == 0 && !flipH_) { ShowToast("No hay cambios que guardar"); return false; }
    SaveAnalysis an = AnalyzeSave(req);
    if (overwrite && !an.onlyCopy && !an.lossText.empty()) {
        SDL_MessageBoxButtonData btns[] = {
            { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancelar" },
            { 0, 2, "Sobrescribir igualmente" },
            { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Guardar como copia" },
        };
        std::string text = an.lossText + "\n\nSi guardas una copia, el original se queda como está.";
        SDL_MessageBoxData mb{ SDL_MESSAGEBOX_WARNING, win_, "¿Sobrescribir el archivo original?", text.c_str(), 3, btns, nullptr };
        int pressed = 0;
        if (!SDL_ShowMessageBox(&mb, &pressed) || pressed == 0) return false;
        if (pressed == 1) overwrite = false;
    }
    req.overwrite = overwrite;
    if (img_->raw && !req.pixels && !img_->jpegIsFull) SayWait("Revelando el RAW…");
    SaveResult sr = SaveImageEdit(req);
    if (!sr.ok) { ShowToast(sr.error.empty() ? "No se pudo guardar" : sr.error); return false; }
    std::string name = fs::path(sr.savedPath).filename().string();
    if (overwrite && !an.onlyCopy) {
        rotationSteps_ = 0;
        flipH_ = false;
        // Forget every cached version of the file and reload it
        cache_.remove_if([&](const auto& c) { return c.first == imgPath_; });
        auto it = thumbTex_.find(index_);
        if (it != thumbTex_.end()) { r_.DestroyTexture(it->second); thumbTex_.erase(it); thumbRequested_.erase(index_); }
        std::string p = imgPath_;
        imgPath_.clear();
        LoadCurrentIndex();
        RequestVisibleThumbnails();
        ShowToast(sr.lossless ? "Guardado sin perder calidad" : "Cambios guardados en el archivo original");
    } else {
        std::string cur = imgPath_;
        RefreshFolderKeepingCurrent(cur);
        ShowToast((req.raw ? "El RAW no se toca: guardado como " : an.onlyCopy ? "Este formato no se puede reescribir: guardado como " : "Copia guardada: ") + name);
    }
    dirty_ = true;
    return true;
}

void App::EnterCropMode() {
    if (!HasImage()) return;
    cropMode_ = true;
    cropAspect_ = 0.0f;
    cropDragging_ = CropHandle::None;
    ResetViewFit();
    float iw, ih;
    DisplayedImageSize(iw, ih);
    cropRect_ = RectF(iw * 0.08f, ih * 0.08f, iw - iw * 0.08f, ih - ih * 0.08f);
    dirty_ = true;
}

void App::ExitCropMode() {
    if (!cropMode_) return;
    cropMode_ = false;
    cropDragging_ = CropHandle::None;
    ResetViewFit();
    UpdateCursor();
}

void App::SetCropAspect(float aspect) {
    cropAspect_ = aspect;
    dirty_ = true;
    if (aspect <= 0.0f) return;
    float iw, ih;
    DisplayedImageSize(iw, ih);
    float cx = cropRect_.CX(), cy = cropRect_.CY();
    float w = cropRect_.W(), h = w / aspect;
    if (h > ih) { h = ih; w = h * aspect; }
    if (w > iw) { w = iw; h = w / aspect; }
    float l = std::clamp(cx - w * 0.5f, 0.0f, iw - w), t = std::clamp(cy - h * 0.5f, 0.0f, ih - h);
    cropRect_ = RectF(l, t, l + w, t + h);
}

void App::ApplyCrop(bool overwrite) {
    if (!cropMode_ || !HasImage()) return;
    cropDragging_ = CropHandle::None;
    if (DoSave(overwrite, true)) { cropMode_ = false; ResetViewFit(); UpdateCursor(); }
    dirty_ = true;
}

void App::ToggleThumbnails() {
    if (AudioActive()) return; // there is nothing to see of them
    if (VideoActive()) {
        // With a video open, B only shows/hides the strip for videos: the photo preference stays as it was
        videoStrip_ = !videoStrip_;
        if (videoStrip_) { CenterThumbStripOnCurrent(); RequestVisibleThumbnails(); }
        video_->Layout(winWdip_, winHdip_);
        ShowToast(videoStrip_ ? "Miniaturas visibles" : "Miniaturas ocultas");
        return;
    }
    settings_.showThumbnails = !settings_.showThumbnails;
    settings_.Save();
    if (settings_.showThumbnails) { CenterThumbStripOnCurrent(); RequestVisibleThumbnails(); }
    if (fitMode_) ResetViewFit();
    ShowToast(settings_.showThumbnails ? "Miniaturas activadas" : "Miniaturas ocultas");
}

void App::ToggleJoin() {
    if (!twins_.Any() || files_.empty()) return;
    settings_.joinPairs = !settings_.joinPairs;
    settings_.Save();
    const std::string current = files_[index_];
    RefreshFolderKeepingCurrent(current);
    CenterThumbStripOnCurrent();
    RequestVisibleThumbnails();
    ShowToast(settings_.joinPairs ? "RAW y JPG juntos: cada foto sale una vez" : "RAW y JPG por separado");
}

void App::ToggleCheckerboard() {
    settings_.showCheckerboard = !settings_.showCheckerboard;
    settings_.Save();
    ShowToast(settings_.showCheckerboard ? "Fondo de transparencia activado" : "Fondo de transparencia oculto");
}

void App::ToggleInfo() {
    settings_.showInfo = !settings_.showInfo;
    settings_.Save();
    infoBuilt_ = false;
    dirty_ = true;
}

void App::ToggleFullscreen() {
    bool fs = (SDL_GetWindowFlags(win_) & SDL_WINDOW_FULLSCREEN) != 0;
    SDL_SetWindowFullscreen(win_, !fs);
    SDL_SyncWindow(win_);
    UpdateWindowMetrics();
    if (fitMode_) ResetViewFit();
    dirty_ = true;
}

void App::ToggleMaximize() {
    SDL_WindowFlags f = SDL_GetWindowFlags(win_);
    if (f & SDL_WINDOW_FULLSCREEN) { ToggleFullscreen(); return; }
    if (f & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(win_);
    else SDL_MaximizeWindow(win_);
}

void App::RequestClose() {
    SDL_Event e{};
    e.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&e);
}

void App::CopyImageToClipboard() {
    if (!HasImage()) return;
    // Full-size pixels of the current frame, as shown (rotation and flip applied)
    std::shared_ptr<DecodedImage> src = img_;
    if (img_->scaled && img_->raw && !img_->jpegIsFull) SayWait("Revelando el RAW…");
    if (img_->scaled) src = std::make_shared<DecodedImage>(DecodeImage(imgPath_, 0, 0, true));
    if (!src || src->frames.empty()) { ShowToast("No se pudo copiar la imagen"); return; }
    const auto& f = src->frames[std::min(frame_, src->frames.size() - 1)].rgba;
    int w = src->width, h = src->height;
    std::vector<uint8_t> px = f;
    int r = rotationSteps_;
    if (r || flipH_) {
        int nw = (r % 2) ? h : w, nh = (r % 2) ? w : h;
        std::vector<uint8_t> o((size_t)nw * nh * 4);
        const uint32_t* s = reinterpret_cast<const uint32_t*>(px.data());
        uint32_t* t = reinterpret_cast<uint32_t*>(o.data());
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            int dx = x, dy = y;
            if (r == 1) { dx = h - 1 - y; dy = x; } else if (r == 2) { dx = w - 1 - x; dy = h - 1 - y; } else if (r == 3) { dx = y; dy = w - 1 - x; }
            if (flipH_) dx = nw - 1 - dx;
            t[(size_t)dy * nw + dx] = s[(size_t)y * w + x];
        }
        px.swap(o); w = nw; h = nh;
    }
    ShowToast(Platform::CopyImageToClipboard(px, w, h) ? "Imagen copiada al portapapeles" : "No se pudo copiar la imagen");
}

void App::DeleteCurrent() {
    if (files_.empty() || index_ >= files_.size()) return;
    if (!pendingPath_.empty()) { ShowToast("Espera a que se abra antes de borrarla"); return; } // what is on screen may be another one
    std::string path = files_[index_];
    bool wasVideo = VideoActive();
    double resumeAt = wasVideo ? video_->Position() : 0.0;
    if (wasVideo) CloseVideo();
    std::string err;
    const std::vector<std::string> behind = HiddenBehind(path);
    if (!Platform::MoveToTrash(path, err)) {
        if (wasVideo) LoadVideoCurrent(path, resumeAt);
        ShowToast(err.empty() ? "No se pudo borrar el archivo" : err);
        return;
    }
    // RAW and JPG together are one photo: they go together
    std::string left; // what is still there
    for (const std::string& f : behind) {
        if (Platform::MoveToTrash(f, err)) twins_.Remove(f);
        else left = f;
    }
    twins_.Remove(path);
    kept_ = {};
    cache_.remove_if([&](const auto& c) { return c.first == path; });
    if (!left.empty()) {
        files_ = ListFolder(left, twins_);
        index_ = (size_t)(std::find(files_.begin(), files_.end(), left) - files_.begin());
    } else {
        files_.erase(files_.begin() + index_);
    }
    if (index_ >= files_.size() && !files_.empty()) index_ = files_.size() - 1;
    ++thumbGen_;
    thumbs_.Reset(thumbGen_);
    ClearThumbs();
    if (files_.empty()) {
        fullDecoder_.Cancel();
        ReleaseImage();
        imgPath_.clear();
        loadFailed_ = false;
        SDL_SetWindowTitle(win_, "Pachiri");
    } else {
        stripContext_ = wasVideo ? StripContext::Video : StripContext::Photo;
        LoadCurrentIndex();
        RequestVisibleThumbnails();
    }
    ShowToast(!left.empty() ? "No se pudo borrar " + fs::path(left).filename().string() : behind.empty() ? "Enviado a la Papelera" : "RAW y JPG enviados a la Papelera");
}

void App::OpenFileDialog() {
    static const std::string known = [] {
        std::string s = "jpg;jpeg;jfif;jpe;png;webp;gif;bmp;dib;tif;tiff;ico;heic;heif;avif;mp4;m4v;mov;mkv;webm;avi;wmv;asf;flv;f4v;mpg;mpeg;m2v;ts;m2ts;mts;3gp;3g2;ogv;vob;divx";
        for (const char* raw : pachiri_raw::kExtensions) s += std::string(";") + (raw + 1);
        for (const char* audio : pachiri_audio::kExtensions) s += std::string(";") + (audio + 1);
        return s;
    }();
    static const SDL_DialogFileFilter filters[] = { { "Fotos, vídeos y audios", known.c_str() }, { "Todos los archivos", "*" } };
    std::string dir = !imgPath_.empty() ? fs::path(imgPath_).parent_path().string()
                    : (VideoActive() ? fs::path(video_->Path()).parent_path().string() : std::string());
    SDL_ShowOpenFileDialog(DialogCallback, (void*)(intptr_t)DialogOpen, win_, filters, 2, dir.empty() ? nullptr : dir.c_str(), false);
}

void App::RevealCurrent() {
    if (files_.empty() || index_ >= files_.size()) return;
    Platform::RevealInFileManager(files_[index_]);
}

// The dialog to print is the one of the desktop (print.h)
void App::PrintCurrent() {
    if (!HasImage() || imgPath_.empty() || cropMode_ || !pendingPath_.empty()) return;
    Print::Job job;
    job.window = win_;
    job.path = imgPath_;
    job.rotationSteps = rotationSteps_;
    job.flipH = flipH_;
    job.frame = (int)frame_;
    if (!img_->scaled) job.pixels = img_; // what is on screen; if not, it is read again whole
    DisplayedImageSize(job.width, job.height);
    job.wake = [] { Wake(); };
    ShowToast(Print::Start(job) ? "Abriendo la ventana de imprimir…" : "Ya hay una ventana de imprimir abierta");
}

void App::ExecuteAction(ToolAction a) {
    RectF vp = ViewportRect();
    switch (a) {
    case ToolAction::WinMinimize: SDL_MinimizeWindow(win_); break;
    case ToolAction::WinMaximize: ToggleMaximize(); break;
    case ToolAction::WinClose: RequestClose(); break;
    case ToolAction::Prev: Navigate(-1); break;
    case ToolAction::Next: Navigate(1); break;
    case ToolAction::ZoomOut: ZoomBy(1.0f / 1.25f, vp.CX(), vp.CY()); break;
    case ToolAction::ZoomIn: ZoomBy(1.25f, vp.CX(), vp.CY()); break;
    case ToolAction::ZoomReset: SetZoom100(); break;
    case ToolAction::RotateLeft: RotateBy(-1); break;
    case ToolAction::RotateRight: RotateBy(1); break;
    case ToolAction::FlipH: ToggleFlipH(); break;
    case ToolAction::SaveEdit: if (!cropMode_) DoSave(true, false); break;
    case ToolAction::CropToggle: if (cropMode_) ExitCropMode(); else EnterCropMode(); break;
    case ToolAction::ThumbsToggle: ToggleThumbnails(); break;
    case ToolAction::JoinToggle: ToggleJoin(); break;
    case ToolAction::CheckerToggle: ToggleCheckerboard(); break;
    case ToolAction::InfoToggle: ToggleInfo(); break;
    case ToolAction::Fullscreen: ToggleFullscreen(); break;
    case ToolAction::Delete: DeleteCurrent(); break;
    case ToolAction::Print: PrintCurrent(); break;
    case ToolAction::OpenFile: OpenFileDialog(); break;
    case ToolAction::Retry:
        cache_.remove_if([&](const auto& c) { return c.first == imgPath_; }); // they remember that it failed
        thumbFailed_.erase(index_);
        LoadCurrentIndex();
        break;
    case ToolAction::SetupInstall: StartSetup(); break;
    case ToolAction::SetupDefaults:
        if (Platform::MakeDefault()) { offerDefaults_ = false; ShowToast("Tus fotos y vídeos se abrirán con Pachiri"); }
        else ShowToast("No se ha podido: falta xdg-utils en tu sistema");
        break;
    case ToolAction::CropAspectFree: SetCropAspect(0.0f); break;
    case ToolAction::CropAspect1_1: SetCropAspect(1.0f); break;
    case ToolAction::CropAspect16_9: SetCropAspect(16.0f / 9.0f); break;
    case ToolAction::CropAspect4_3: SetCropAspect(4.0f / 3.0f); break;
    case ToolAction::CropSaveCopy: ApplyCrop(false); break;
    case ToolAction::CropOverwrite: ApplyCrop(true); break;
    case ToolAction::CropCancel: ExitCropMode(); break;
    default: break;
    }
    dirty_ = true;
}

// ================================================================================================
// Thumbnails
// ================================================================================================
void App::ClearThumbs() {
    for (auto& kv : thumbTex_) r_.DestroyTexture(kv.second);
    thumbTex_.clear();
    thumbLru_.clear();
    thumbFailed_.clear();
    thumbRequested_.clear();
}

void App::CenterThumbStripOnCurrent() {
    if (files_.empty()) return;
    float totalW = files_.size() * THUMB_STEP + 24.0f;
    if (totalW <= W()) { thumbScrollX_ = 0; return; }
    float c = 12.0f + index_ * THUMB_STEP + THUMB_W * 0.5f;
    thumbScrollX_ = std::clamp(c - W() * 0.5f, 0.0f, std::max(0.0f, totalW - W()));
}

void App::RequestVisibleThumbnails() {
    if (!StripOn() || files_.size() <= 1) return;
    size_t firstVis = (size_t)std::max(0.0f, std::floor((thumbScrollX_ - 12.0f) / THUMB_STEP));
    size_t visCount = (size_t)std::ceil(W() / THUMB_STEP) + 4;
    size_t start = firstVis > 6 ? firstVis - 6 : 0;
    size_t end = std::min(files_.size(), firstVis + visCount + 6);
    size_t center = std::min(index_, end ? end - 1 : 0);
    std::vector<std::pair<size_t, std::string>> want;
    // Nearest to the current file first
    std::vector<size_t> order;
    for (size_t i = start; i < end; ++i) order.push_back(i);
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return std::labs((long)a - (long)center) < std::labs((long)b - (long)center);
    });
    for (size_t i : order) {
        if (thumbTex_.count(i) || thumbFailed_.count(i)) continue;
        want.push_back({ i, files_[i] });
        thumbRequested_.insert(i);
    }
    int pw = (int)std::ceil((THUMB_W - 4) * scale_), ph = (int)std::ceil((THUMB_H - 4) * scale_);
    thumbs_.Request(thumbGen_, want, std::max(pw, 120), std::max(ph, 80));
}

void App::DrainThumbnails() {
    for (auto& t : thumbs_.TakeResults()) {
        if (t.generation != thumbGen_) continue;
        if (t.rgba.empty()) { thumbFailed_.insert(t.index); continue; }
        auto it = thumbTex_.find(t.index);
        if (it != thumbTex_.end()) r_.DestroyTexture(it->second);
        thumbTex_[t.index] = r_.CreateTexture(t.w, t.h, t.rgba.data(), true);
        thumbLru_.remove(t.index);
        thumbLru_.push_front(t.index);
        while (thumbLru_.size() > MAX_THUMB_CACHE) {
            size_t old = thumbLru_.back();
            thumbLru_.pop_back();
            auto o = thumbTex_.find(old);
            if (o != thumbTex_.end()) { r_.DestroyTexture(o->second); thumbTex_.erase(o); }
            thumbRequested_.erase(old);
        }
        dirty_ = true;
    }
}

bool App::HitTestThumbStrip(float x, float y, size_t& idx) const {
    if (!StripVisible() || y < H() - STRIP_HEIGHT) return false;
    float totalW = files_.size() * THUMB_STEP + 24.0f;
    float start = (totalW < W()) ? (W() - totalW) * 0.5f + 12.0f : (12.0f - thumbScrollX_);
    float ty = H() - STRIP_HEIGHT + (STRIP_HEIGHT - THUMB_H) * 0.5f;
    if (y < ty || y > ty + THUMB_H) return false;
    float rel = x - start;
    if (rel < 0) return false;
    size_t i = (size_t)(rel / THUMB_STEP);
    if (i >= files_.size() || rel - i * THUMB_STEP > THUMB_W) return false;
    idx = i;
    return true;
}

// ================================================================================================
// Drawing
// ================================================================================================
// "NEF", to be shown
static std::string UpperExt(const std::string& path) {
    std::string e = LowerExt(path);
    if (!e.empty()) e.erase(0, 1);
    for (char& c : e) c = (char)toupper((unsigned char)c);
    return e == "JPEG" ? "JPG" : e;
}

std::string App::TopHeaderText() const {
    if (imgPath_.empty()) return pendingPath_.empty() ? "Pachiri" : fs::path(pendingPath_).filename().string();
    std::string t = fs::path(imgPath_).filename().string();
    for (const std::string& f : HiddenBehind(imgPath_)) t += " + " + UpperExt(f);
    if (!HasImage()) {
        if (files_.size() > 1) t += "   ·   " + std::to_string(index_ + 1) + " / " + std::to_string(files_.size());
        return t;
    }
    float iw, ih;
    DisplayedImageSize(iw, ih);
    t += "   ·   " + std::to_string((int)iw) + " × " + std::to_string((int)ih);
    t += "   ·   " + std::to_string((int)std::lround(PhysZoom() * 100.0f)) + "%";
    if (files_.size() > 1) t += "   ·   " + std::to_string(index_ + 1) + " / " + std::to_string(files_.size());
    if (rotationSteps_ != 0 || flipH_) t += "   *";
    return t;
}

void App::BuildWindowButtons() {
    winButtons_.clear();
    float x = W() - WINBTN_W * 3.0f;
    bool maxed = (SDL_GetWindowFlags(win_) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN)) != 0;
    UiButton b;
    b.action = ToolAction::WinMinimize; b.rect = RectF(x, 0, x + WINBTN_W, WINBTN_H); b.tooltip = "Minimizar";
    winButtons_.push_back(b); x += WINBTN_W;
    b.action = ToolAction::WinMaximize; b.rect = RectF(x, 0, x + WINBTN_W, WINBTN_H); b.tooltip = maxed ? "Restaurar" : "Maximizar";
    winButtons_.push_back(b); x += WINBTN_W;
    b.action = ToolAction::WinClose; b.rect = RectF(x, 0, x + WINBTN_W, WINBTN_H); b.tooltip = "Cerrar"; b.danger = true;
    winButtons_.push_back(b);
}

void App::BuildButtons() {
    buttons_.clear();
    BuildWindowButtons();
    const float barH = 44.0f, btnS = 32.0f, gap = 3.0f, padX = 10.0f;
    auto layout = [&](std::vector<UiButton>& items, std::vector<float>& widths, float yCenter, float bh, float g, float px) {
        float totalW = px * 2.0f;
        for (size_t i = 0; i < widths.size(); ++i) totalW += widths[i] + (i + 1 < widths.size() ? g : 0.0f);
        float x = (W() - totalW) * 0.5f;
        toolbarRect_ = RectF(x, yCenter - bh * 0.5f, x + totalW, yCenter + bh * 0.5f);
        float cx = x + px;
        for (size_t i = 0; i < items.size(); ++i) {
            if (items[i].action != ToolAction::None) {
                float hgt = items[i].isText && cropMode_ ? 30.0f : btnS;
                items[i].rect = RectF(cx, yCenter - hgt * 0.5f, cx + widths[i], yCenter + hgt * 0.5f);
                buttons_.push_back(items[i]);
            }
            cx += widths[i] + g;
        }
    };
    auto item = [](ToolAction a, const std::string& label, const std::string& tip, bool toggled = false) {
        UiButton b; b.action = a; b.label = label; b.tooltip = tip; b.toggled = toggled; b.isText = !label.empty() && label != "|";
        return b;
    };
    bool multi = files_.size() > 1;
    if (!HasImage() && (loadFailed_ || waiting_)) {
        float yC = H() - (ViewportBottomMargin() + 18.0f) - barH * 0.5f;
        std::vector<UiButton> its;
        std::vector<float> ws;
        if (multi) {
            its.push_back(item(ToolAction::Prev, "", "Anterior (←)")); ws.push_back(btnS);
            its.push_back(item(ToolAction::Next, "", "Siguiente (→)")); ws.push_back(btnS);
            its.push_back(item(ToolAction::None, "|", "")); ws.push_back(9.0f);
        }
        its.push_back(item(ToolAction::OpenFile, "", "Abrir otro archivo (Ctrl+O)")); ws.push_back(btnS);
        if (loadFailed_) {
            UiButton del = item(ToolAction::Delete, "", "Enviar este archivo a la Papelera (Supr)"); del.danger = true;
            its.push_back(del); ws.push_back(btnS);
        }
        layout(its, ws, yC, barH, gap, padX);
        if (loadFailed_ && canRetry_) { // under the explanation
            UiButton again = item(ToolAction::Retry, "Reintentar", "");
            const float y = ViewportRect().CY() + 62.0f;
            again.rect = RectF(W() * 0.5f - 66.0f, y, W() * 0.5f + 66.0f, y + 36.0f);
            again.primary = true;
            buttons_.push_back(again);
        }
        return;
    }
    if (!HasImage() && !pendingPath_.empty()) { toolbarRect_ = RectF(); return; } // the first photo is about to appear
    if (!HasImage()) {
        struct Def { ToolAction act; const char* label; float w; bool enabled; };
        std::vector<Def> defs;
        switch (setup_) {
            case Setup::Offer:   defs.push_back({ ToolAction::SetupInstall, "Instalar Pachiri", 164.0f, true }); break;
            case Setup::Update:  defs.push_back({ ToolAction::SetupInstall, "Actualizar a la " PACHIRI_VERSION, 176.0f, true }); break;
            case Setup::Working: defs.push_back({ ToolAction::SetupInstall, "Instalando…", 164.0f, false }); break;
            case Setup::Failed:  defs.push_back({ ToolAction::SetupInstall, "Reintentar", 164.0f, true }); break;
            case Setup::Done:    if (offerDefaults_) defs.push_back({ ToolAction::SetupDefaults, "Usarlo por defecto", 164.0f, true }); break;
            case Setup::None: break;
        }
        defs.push_back({ ToolAction::OpenFile, "Abrir archivo", defs.empty() ? 152.0f : 132.0f, true });
        const float bh = 38.0f, space = 10.0f, y = H() * 0.5f + 34.0f;
        float total = space * (float)(defs.size() - 1);
        for (const Def& d : defs) total += d.w;
        float x = (W() - total) * 0.5f;
        for (size_t i = 0; i < defs.size(); ++i) {
            UiButton b;
            b.action = defs[i].act;
            b.rect = RectF(x, y, x + defs[i].w, y + bh);
            b.label = defs[i].label;
            b.primary = (i == 0); // the first one is what most people come for
            b.enabled = defs[i].enabled;
            b.isText = true;
            buttons_.push_back(b);
            x += defs[i].w + space;
        }
        toolbarRect_ = RectF();
        return;
    }
    if (cropMode_) {
        std::vector<UiButton> its;
        std::vector<float> ws;
        auto add = [&](ToolAction a, const char* l, float w, bool tog, bool prim) {
            UiButton b = item(a, l, ""); b.toggled = tog; b.primary = prim; b.isText = a != ToolAction::None;
            its.push_back(b); ws.push_back(w);
        };
        add(ToolAction::CropAspectFree, "Libre", 54.0f, cropAspect_ == 0.0f, false);
        add(ToolAction::CropAspect1_1, "1:1", 40.0f, std::fabs(cropAspect_ - 1.0f) < 0.01f, false);
        add(ToolAction::CropAspect16_9, "16:9", 46.0f, std::fabs(cropAspect_ - 16.0f / 9.0f) < 0.01f, false);
        add(ToolAction::CropAspect4_3, "4:3", 42.0f, std::fabs(cropAspect_ - 4.0f / 3.0f) < 0.01f, false);
        add(ToolAction::None, "|", 10.0f, false, false);
        add(ToolAction::CropSaveCopy, "Guardar copia", 114.0f, false, true);
        if (!img_->raw) add(ToolAction::CropOverwrite, "Sobrescribir", 104.0f, false, false);
        add(ToolAction::CropCancel, "Cancelar", 78.0f, false, false);
        layout(its, ws, H() - 36.0f, 46.0f, 6.0f, 12.0f);
        return;
    }
    float yC = H() - (ViewportBottomMargin() + 18.0f) - barH * 0.5f;
    bool hasEdit = rotationSteps_ != 0 || flipH_;
    std::vector<UiButton> its;
    std::vector<float> ws;
    auto add = [&](UiButton b, float w) { its.push_back(b); ws.push_back(w); };
    if (multi) {
        add(item(ToolAction::Prev, "", "Anterior (←)"), btnS);
        add(item(ToolAction::Next, "", "Siguiente (→)"), btnS);
        add(item(ToolAction::None, "|", ""), 9.0f);
    }
    add(item(ToolAction::ZoomOut, "", "Alejar (-)"), btnS);
    add(item(ToolAction::ZoomReset, std::to_string((int)std::lround(PhysZoom() * 100.0f)) + "%", "Ajustar / 100% (0 / 1)"), 50.0f);
    add(item(ToolAction::ZoomIn, "", "Acercar (+)"), btnS);
    add(item(ToolAction::None, "|", ""), 9.0f);
    add(item(ToolAction::RotateLeft, "", "Rotar izquierda 90° (L)"), btnS);
    add(item(ToolAction::RotateRight, "", "Rotar derecha 90° (R)"), btnS);
    add(item(ToolAction::FlipH, "", "Voltear horizontal (H)", flipH_), btnS);
    if (hasEdit) { UiButton s = item(ToolAction::SaveEdit, "Guardar", img_->raw ? "Guardar una copia en JPG (Ctrl+S)" : "Guardar rotación en archivo (Ctrl+S)"); s.primary = true; add(s, 68.0f); }
    add(item(ToolAction::None, "|", ""), 9.0f);
    add(item(ToolAction::CropToggle, "", "Recorte rápido (C)", cropMode_), btnS);
    if (multi) add(item(ToolAction::ThumbsToggle, "", "Barra de miniaturas (B)", settings_.showThumbnails), btnS);
    if (twins_.Any()) add(item(ToolAction::JoinToggle, "", settings_.joinPairs ? "Separar los RAW de sus JPG (J)" : "Juntar cada RAW con su JPG (J)", settings_.joinPairs), btnS);
    add(item(ToolAction::CheckerToggle, "", "Fondo transparencia (T)", settings_.showCheckerboard), btnS);
    add(item(ToolAction::InfoToggle, "", "Información (I)", settings_.showInfo), btnS);
    add(item(ToolAction::Print, "", "Imprimir (Ctrl+P)"), btnS);
    add(item(ToolAction::Fullscreen, "", "Pantalla completa (F)", (SDL_GetWindowFlags(win_) & SDL_WINDOW_FULLSCREEN) != 0), btnS);
    add(item(ToolAction::None, "|", ""), 9.0f);
    UiButton del = item(ToolAction::Delete, "", HiddenBehind(imgPath_).empty() ? "Enviar a la Papelera (Supr)" : "Enviar el RAW y el JPG a la Papelera (Supr)");
    del.danger = true;
    add(del, btnS);
    // In a narrow window, without the ones that can best be missed (their keys go on working)
    for (const ToolAction spare : { ToolAction::Print, ToolAction::CheckerToggle, ToolAction::FlipH, ToolAction::InfoToggle, ToolAction::ThumbsToggle, ToolAction::RotateLeft,
                                    ToolAction::JoinToggle, ToolAction::CropToggle, ToolAction::Fullscreen, ToolAction::RotateRight, ToolAction::ZoomOut, ToolAction::ZoomIn }) {
        float total = padX * 2.0f - gap;
        for (float w : ws) total += w + gap;
        if (total <= W() - 12.0f) break;
        for (size_t i = its.size(); i-- > 0;) if (its[i].action == spare) { its.erase(its.begin() + i); ws.erase(ws.begin() + i); }
    }
    for (size_t i = its.size(); i-- > 0;) { // nor lines with nothing to separate
        if (its[i].action == ToolAction::None && (i == 0 || i + 1 == its.size() || its[i - 1].action == ToolAction::None)) { its.erase(its.begin() + i); ws.erase(ws.begin() + i); }
    }
    layout(its, ws, yC, barH, gap, padX);
}

void App::DrawIcon(ToolAction a, const RectF& rc, Color c) {
    float cx = rc.CX(), cy = rc.CY();
    switch (a) {
    case ToolAction::WinMinimize: Icons::WinMinimize(r_, cx, cy, c); break;
    case ToolAction::WinMaximize: Icons::WinMaximize(r_, cx, cy, (SDL_GetWindowFlags(win_) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN)) != 0, c); break;
    case ToolAction::WinClose: Icons::WinClose(r_, cx, cy, c); break;
    case ToolAction::Prev: Icons::Prev(r_, cx, cy, c); break;
    case ToolAction::Next: Icons::Next(r_, cx, cy, c); break;
    case ToolAction::ZoomOut: Icons::ZoomOut(r_, cx, cy, c); break;
    case ToolAction::ZoomIn: Icons::ZoomIn(r_, cx, cy, c); break;
    case ToolAction::RotateLeft: Icons::Rotate(r_, cx, cy, false, c); break;
    case ToolAction::RotateRight: Icons::Rotate(r_, cx, cy, true, c); break;
    case ToolAction::FlipH: Icons::FlipH(r_, cx, cy, c); break;
    case ToolAction::CropToggle: Icons::Crop(r_, cx, cy, c); break;
    case ToolAction::ThumbsToggle: Icons::Thumbs(r_, cx, cy, c); break;
    case ToolAction::JoinToggle: Icons::Stack(r_, cx, cy, c); break;
    case ToolAction::CheckerToggle: Icons::Checker(r_, cx, cy, c); break;
    case ToolAction::InfoToggle: Icons::Info(r_, cx, cy, c); break;
    case ToolAction::Print: Icons::Print(r_, cx, cy, c); break;
    case ToolAction::Fullscreen: Icons::Fullscreen(r_, cx, cy, false, c); break;
    case ToolAction::OpenFile: Icons::OpenFile(r_, cx, cy, c); break;
    case ToolAction::Delete: Icons::Delete(r_, cx, cy, c); break;
    default: break;
    }
}

void App::Render() {
    dirty_ = false;
    SDL_GL_MakeCurrent(win_, gl_);
    UpdateWindowMetrics();
    dirty_ = false;
    if (VideoActive()) {
        video_->Render(r_, pxW_, pxH_, scale_);
        if (StripVisible()) DrawThumbnailStrip();
        r_.EndFrame();
        SDL_GL_SwapWindow(win_);
        video_->AfterSwap();
        bool show = video_->ShowCursor();
        if (show != SDL_CursorVisible()) { if (show) SDL_ShowCursor(); else SDL_HideCursor(); }
        return;
    }
    BuildButtons();
    r_.BeginFrame(pxW_, pxH_, scale_);
    r_.Clear(Palette::CanvasBg());
    bool strip = StripVisible();
    if (!HasImage() && (loadFailed_ || waiting_)) {
        if (loadFailed_) DrawErrorState();
        else DrawNotice("Abriendo…", "");
        if (strip) DrawThumbnailStrip();
        DrawSideChevrons();
        DrawTopOverlay(1.0f, 1.0f);
        DrawToolbar();
    } else if (!HasImage()) {
        if (pendingPath_.empty()) DrawEmptyState();
        DrawTopOverlay(1.0f, 1.0f);
    } else {
        DrawImageCanvas();
        if (cropMode_) {
            DrawCropOverlay();
            DrawTopOverlay(1.0f, 1.0f);
        } else {
            if (settings_.showInfo) DrawInfoOverlay();
            if (strip) DrawThumbnailStrip();
            DrawSideChevrons();
            DrawTopOverlay(hudAlpha_, winBtnsAlpha_);
        }
        DrawToolbar();
    }
    DrawToast();
    r_.EndFrame();
    SDL_GL_SwapWindow(win_);
    hoverKey_ = ComputeHoverKey(); // hover state in sync with what was just drawn
    MaybeRequestFullRes();
}

// A RAW is developed when the JPEG inside does not have all its pixels, and also when its JPG is in the folder: the two
// are there to be compared, and that JPEG is the same picture again
bool App::ShouldDevelop() const {
    return img_ && img_->raw && (!img_->jpegIsFull || !twins_.Others(imgPath_).empty());
}

void App::MaybeRequestFullRes() {
    if (!img_ || fullResRequested_ || imgPath_.empty() || img_->width <= 0) return;
    const bool develop = ShouldDevelop();
    if (develop ? img_->developed && !img_->scaled : !img_->scaled) return; // there is nothing better
    const float needed = PhysZoom() * (float)img_->fullWidth; // pixels of the screen that the whole width takes
    DecodeJob job{ imgPath_, token_, 0, 0, false, develop };
    if (develop && !img_->developed && !jpegRequested_ && img_->width < img_->jpegWidth) {
        job.jpegW = img_->jpegWidth;
        job.jpegH = img_->jpegHeight;
    }
    if (develop ? needed > 1.1f * (float)std::max(img_->width, img_->jpegWidth) || (img_->jpegIsFull && PhysZoom() > 0.6f)
                : needed > 1.02f * (float)img_->width) {
        fullResRequested_ = true;
        fullDecoder_.Submit(job);
    } else if (job.jpegW > 0 && needed > 1.02f * (float)img_->width) {
        // A RAW that does not have to be developed yet: its JPEG has more than what was needed for the first view
        fullDecoder_.Submit({ imgPath_, token_, job.jpegW, job.jpegH });
        jpegRequested_ = true;
    }
}

// Which element is under the cursor: repaint only when it changes
// Side arrows. With the details open, the left one goes next to the panel instead of over its text (always, so that it
// stays under the mouse from one photo to the next), and if the window is too narrow for that it is not there
RectF App::ChevronRect(bool left) const {
    const float cy = ViewportRect().CY();
    float x = left ? 12.0f : W() - 52.0f;
    if (left && settings_.showInfo && !cropMode_ && HasImage() && infoPanelRect_.r > 0.0f) {
        x = infoPanelRect_.r + 12.0f;
        if (x + 40.0f > W() - 64.0f) return RectF(-100.0f, -100.0f, -100.0f, -100.0f);
    }
    return RectF(x, cy - 28.0f, x + 40.0f, cy + 28.0f);
}

bool App::NearChevron(bool left) const {
    return mouseInside_ && std::fabs(mouseX_ - ChevronRect(left).CX()) < 78.0f;
}

int App::ComputeHoverKey() const {
    if (!mouseInside_) return -1;
    int key = IsNearWindowButtons() ? 1 : 0;
    for (size_t i = 0; i < winButtons_.size(); ++i) if (winButtons_[i].rect.Contains(mouseX_, mouseY_)) return 10 + (int)i + key * 100000;
    for (size_t i = 0; i < buttons_.size(); ++i) if (buttons_[i].rect.Contains(mouseX_, mouseY_)) return 20 + (int)i + key * 100000;
    if (settings_.showInfo) {
        if (infoCopyRect_.Contains(mouseX_, mouseY_)) return 60 + key * 100000;
        if (infoCloseRect_.Contains(mouseX_, mouseY_)) return 61 + key * 100000;
    }
    size_t t = 0;
    if (HitTestThumbStrip(mouseX_, mouseY_, t)) return 1000 + (int)t + key * 100000;
    if (files_.size() > 1) {
        if (ChevronRect(true).Contains(mouseX_, mouseY_)) return 70 + key * 100000;
        if (ChevronRect(false).Contains(mouseX_, mouseY_)) return 71 + key * 100000;
        if (NearChevron(true)) return 72 + key * 100000;
        if (NearChevron(false)) return 73 + key * 100000;
    }
    return key * 100000;
}

bool App::IsNearWindowButtons() const {
    if (!mouseInside_) return false;
    float zoneLeft = W() - (WINBTN_W * 3.0f + 36.0f);
    float zoneBottom = WINBTN_H + 28.0f;
    return mouseX_ >= zoneLeft && mouseX_ <= W() && mouseY_ >= 0.0f && mouseY_ <= zoneBottom;
}

void App::DrawTopOverlay(float hudA, float winA) {
    if (hudA >= 0.02f) {
        r_.FillRectGradientV(RectF(0, 0, W(), SCRIM_HEIGHT), Color(0.063f, 0.063f, 0.063f, 0.80f * hudA),
                             Color(0.063f, 0.063f, 0.063f, 0.0f));
        float rightReserve = WINBTN_W * 3.0f + 16.0f;
        RectF titleRc(16.0f, 0.0f, std::max(16.0f, W() - rightReserve), TOPBAR_HEIGHT);
        r_.Text(Font::TopTitle, TopHeaderText(), titleRc, Palette::TextPrimary().A(hudA), HAlign::Left, VAlign::Center, true);
    }
    float btnA = std::max(hudA, winA);
    if (btnA < 0.02f) return;
    // Buttons peeking out on their own over a bright photo get a dark backdrop
    float standaloneA = std::max(0.0f, winA - hudA);
    if (standaloneA > 0.02f && !winButtons_.empty()) {
        RectF group(winButtons_.front().rect.l, 0.0f, W(), WINBTN_H);
        r_.FillRect(group, Palette::Surface().A(0.90f * standaloneA));
        Color bd = Palette::Border().A(0.85f * standaloneA);
        r_.Line(group.l, 0.0f, group.l, group.b, 1.0f, bd);
        r_.Line(group.l, group.b, group.r, group.b, 1.0f, bd);
    }
    for (const auto& b : winButtons_) {
        bool hov = b.rect.Contains(mouseX_, mouseY_);
        if (hov) r_.FillRect(b.rect, (b.danger ? Palette::CloseHover() : Palette::Hover()).A(btnA));
        DrawIcon(b.action, b.rect, (hov ? Palette::PrimaryHover() : Palette::IconNormal()).A(btnA));
    }
}

void App::DrawEmptyState() {
    const bool done = setup_ == Setup::Done;
    r_.Text(Font::Title, done ? "Pachiri " PACHIRI_VERSION " está instalado" : "Pachiri",
            RectF(0, H() * 0.5f - 64.0f, W(), H() * 0.5f - 14.0f), Palette::TextPrimary());
    r_.Text(Font::Ui, done ? "Lo tienes en el menú de aplicaciones. Ya puedes borrar la carpeta que descargaste."
                           : "Arrastra aquí una foto, un vídeo o un audio, o pulsa Ctrl+O para abrir",
            RectF(0, H() * 0.5f - 8.0f, W(), H() * 0.5f + 22.0f), Palette::TextMuted());
    std::vector<std::string> note;
    if (setup_ == Setup::Offer) note = { "Lo añade al menú de aplicaciones y a «Abrir con».", "Es solo para tu usuario y no pide contraseña." };
    else if (!setupNote_.empty()) note = { setupNote_ };
    for (size_t i = 0; i < note.size(); ++i) {
        const float y = H() * 0.5f + 82.0f + 17.0f * (float)i;
        r_.Text(Font::Ui, note[i], RectF(16.0f, y, W() - 16.0f, y + 20.0f), Palette::TextMuted(), HAlign::Center, VAlign::Center, true);
    }
    for (const auto& b : buttons_) {
        const bool hov = b.enabled && b.rect.Contains(mouseX_, mouseY_), bright = b.primary && b.enabled;
        r_.FillRoundRect(b.rect, 8.0f, bright ? (hov ? Palette::PrimaryHover() : Palette::PrimaryFill())
                                              : (hov ? Palette::Active() : Palette::Hover()));
        r_.Text(b.primary ? Font::UiBold : Font::Ui, b.label, b.rect,
                bright ? Palette::PrimaryText() : (b.enabled ? Palette::TextPrimary() : Palette::TextMuted()));
    }
}

// ---- Welcome screen: the copy you download offers to install itself (Platform::Install)
void App::PrepareWelcome(bool justInstalled) {
    if (justInstalled) {
        setup_ = Setup::Done;
        offerDefaults_ = !Platform::IsDefault();
        return;
    }
    const Platform::SetupState s = Platform::CheckSetup(PACHIRI_VERSION);
    if (s.what == Platform::SetupState::CanInstall) setup_ = Setup::Offer;
    if (s.what == Platform::SetupState::CanUpdate) {
        setup_ = Setup::Update;
        setupNote_ = "Ahora tienes la " + s.installedVersion + ". Se conservan tus ajustes.";
    }
}

void App::StartSetup() {
    if (setup_ != Setup::Offer && setup_ != Setup::Update && setup_ != Setup::Failed) return;
    if (setupThread_.joinable()) setupThread_.join();
    setup_ = Setup::Working;
    setupNote_.clear();
    setupDone_ = false;
    dirty_ = true;
    setupThread_ = std::thread([this] {
        setupError_.clear();
        setupOk_ = Platform::Install(setupError_);
        setupDone_ = true;
        Wake();
    });
}

void App::CheckSetupDone() {
    if (setup_ != Setup::Working || !setupDone_) return;
    setupThread_.join();
    dirty_ = true;
    if (!setupOk_) {
        setup_ = Setup::Failed;
        setupNote_ = setupError_;
    } else if (HasImage() || VideoActive()) { // something was opened meanwhile: do not take it away
        setup_ = Setup::None;
        ShowToast("Pachiri está instalado");
    } else {
        openInstalled_ = true;
        running_ = false;
    }
}

// What there is instead of the photo: what happens, the name of the file and why
void App::DrawNotice(const std::string& title, const std::string& why) {
    const float cy = ViewportRect().CY();
    r_.Text(Font::UiBold, title, RectF(24.0f, cy - 52.0f, W() - 24.0f, cy - 16.0f), Palette::TextPrimary(), HAlign::Center, VAlign::Center, true);
    r_.Text(Font::Ui, fs::path(imgPath_).filename().string(), RectF(24.0f, cy - 14.0f, W() - 24.0f, cy + 10.0f),
            Palette::TextMuted(), HAlign::Center, VAlign::Center, true);
    r_.Text(Font::Ui, why, RectF(24.0f, cy + 12.0f, W() - 24.0f, cy + 36.0f), Palette::TextMuted(), HAlign::Center, VAlign::Center, true);
}

void App::DrawErrorState() {
    DrawNotice(pachiri_audio::IsAudio(imgPath_) ? "No se puede reproducir este audio"
             : IsVideoExtension(LowerExt(imgPath_)) ? "No se puede reproducir este vídeo" : "No se puede mostrar esta imagen", loadError_);
}

void App::DrawImageCanvas() {
    if (!tex_.id) return;
    RectF vp = ViewportRect();
    r_.PushClip(vp);
    RectF dst = ImageScreenRect();
    if (settings_.showCheckerboard) r_.Checkerboard(dst, 8.0f);
    PointF c[4];
    PlaceCorners(dst, ((rotationSteps_ % 4) + 4) % 4, flipH_, c);
    r_.DrawTexture(tex_, c, 1.0f, PhysZoom() >= 3.5f ? Renderer::Filter::Nearest : Renderer::Filter::Smooth);
    r_.PopClip();
}

RectF App::CropImgToScreen(const RectF& c) const {
    RectF img = ImageScreenRect();
    return RectF(img.l + c.l * zoom_, img.t + c.t * zoom_, img.l + c.r * zoom_, img.t + c.b * zoom_);
}

void App::DrawCropOverlay() {
    RectF sel = CropImgToScreen(cropRect_);
    Color mask = Palette::CropMask();
    r_.FillRect(RectF(0, 0, W(), sel.t), mask);
    r_.FillRect(RectF(0, sel.b, W(), H()), mask);
    r_.FillRect(RectF(0, sel.t, sel.l, sel.b), mask);
    r_.FillRect(RectF(sel.r, sel.t, W(), sel.b), mask);
    float sw = sel.W(), sh = sel.H();
    if (sw > 36.0f && sh > 36.0f) {
        Color g = Palette::CropGrid();
        r_.Line(sel.l + sw / 3, sel.t, sel.l + sw / 3, sel.b, 1.0f, g);
        r_.Line(sel.l + 2 * sw / 3, sel.t, sel.l + 2 * sw / 3, sel.b, 1.0f, g);
        r_.Line(sel.l, sel.t + sh / 3, sel.r, sel.t + sh / 3, 1.0f, g);
        r_.Line(sel.l, sel.t + 2 * sh / 3, sel.r, sel.t + 2 * sh / 3, 1.0f, g);
    }
    Color st = Palette::CropStroke();
    r_.StrokeRect(sel, 1.4f, st);
    const float L = std::min(16.0f, std::min(sw, sh) * 0.35f), th = 3.0f;
    r_.Line(sel.l - 1, sel.t, sel.l + L, sel.t, th, st);
    r_.Line(sel.l, sel.t - 1, sel.l, sel.t + L, th, st);
    r_.Line(sel.r + 1, sel.t, sel.r - L, sel.t, th, st);
    r_.Line(sel.r, sel.t - 1, sel.r, sel.t + L, th, st);
    r_.Line(sel.l - 1, sel.b, sel.l + L, sel.b, th, st);
    r_.Line(sel.l, sel.b + 1, sel.l, sel.b - L, th, st);
    r_.Line(sel.r + 1, sel.b, sel.r - L, sel.b, th, st);
    r_.Line(sel.r, sel.b + 1, sel.r, sel.b - L, th, st);
    float mx = sel.CX(), my = sel.CY();
    if (sw > 50.0f) { r_.Line(mx - 8, sel.t, mx + 8, sel.t, th, st); r_.Line(mx - 8, sel.b, mx + 8, sel.b, th, st); }
    if (sh > 50.0f) { r_.Line(sel.l, my - 8, sel.l, my + 8, th, st); r_.Line(sel.r, my - 8, sel.r, my + 8, th, st); }
    int cw = std::max(1, (int)std::lround(cropRect_.W())), ch = std::max(1, (int)std::lround(cropRect_.H()));
    std::string dim = std::to_string(cw) + " × " + std::to_string(ch) + " px";
    float bw = std::max(112.0f, r_.TextWidth(Font::Ui, dim) + 20.0f), bh = 25.0f;
    float by = (sel.t > 70.0f) ? (sel.t - bh - 8.0f) : (sel.t + 8.0f);
    RectF badge(sel.l, by, sel.l + bw, by + bh);
    r_.FillRoundRect(badge, 6.0f, Palette::Surface());
    r_.StrokeRoundRect(badge, 6.0f, 1.0f, Palette::Border());
    r_.Text(Font::Ui, dim, badge, Palette::TextPrimary());
}

void App::DrawSideChevrons() {
    if (files_.size() <= 1 || hudAlpha_ < 0.02f) return;
    auto chevron = [&](bool left) {
        const RectF rc = ChevronRect(left);
        if (rc.r <= rc.l) return;
        bool hov = rc.Contains(mouseX_, mouseY_);
        float a = hudAlpha_ * (hov ? 1.0f : (NearChevron(left) ? 0.85f : 0.35f));
        if (a < 0.02f) return;
        r_.FillRoundRect(rc, 10.0f, (hov ? Palette::Hover() : Palette::Surface()).A(a));
        r_.StrokeRoundRect(rc, 10.0f, 1.0f, Palette::Border().A(a));
        DrawIcon(left ? ToolAction::Prev : ToolAction::Next, rc, Palette::IconNormal().A(a));
    };
    chevron(true);
    chevron(false);
}

void App::DrawToolbar() {
    float a = cropMode_ ? 1.0f : hudAlpha_;
    if (a < 0.02f || toolbarRect_.Empty()) return;
    RectF sh = toolbarRect_;
    sh.t += 3.0f; sh.b += 5.0f; sh.l -= 1.0f; sh.r += 1.0f;
    r_.FillRoundRect(sh, 12.0f, Palette::Shadow().A(a));
    r_.FillRoundRect(toolbarRect_, 11.0f, Palette::Surface().A(a));
    r_.StrokeRoundRect(toolbarRect_, 11.0f, 1.0f, Palette::Border().A(a));
    const UiButton* hovered = nullptr;
    for (const auto& b : buttons_) {
        bool hov = b.rect.Contains(mouseX_, mouseY_);
        if (hov) hovered = &b;
        if (b.primary) r_.FillRoundRect(b.rect, 7.0f, (hov ? Palette::PrimaryHover() : Palette::PrimaryFill()).A(a));
        else if (hov || b.toggled)
            r_.FillRoundRect(b.rect, 7.0f, (b.danger && hov ? Palette::DangerHover() : (b.toggled ? Palette::Active() : Palette::Hover())).A(a));
        if (b.isText) {
            r_.Text(b.primary ? Font::UiBold : Font::Ui, b.label, b.rect, (b.primary ? Palette::PrimaryText() : Palette::TextPrimary()).A(a));
        } else {
            Color ic = b.enabled ? (b.toggled ? Palette::TextPrimary() : Palette::IconNormal()) : Palette::IconDisabled();
            DrawIcon(b.action, b.rect, ic.A(a));
        }
    }
    for (size_t i = 0; i + 1 < buttons_.size(); ++i) {
        float gap = buttons_[i + 1].rect.l - buttons_[i].rect.r;
        if (gap > 8.0f) {
            float sx = (buttons_[i].rect.r + buttons_[i + 1].rect.l) * 0.5f;
            r_.Line(sx, toolbarRect_.t + 11.0f, sx, toolbarRect_.b - 11.0f, 1.0f, Palette::Border().A(a * 0.75f));
        }
    }
    if (hovered && !hovered->tooltip.empty() && a > 0.7f) {
        float tw = std::max(80.0f, r_.TextWidth(Font::Ui, hovered->tooltip) + 18.0f), th = 25.0f;
        float tx = std::clamp(hovered->rect.CX() - tw * 0.5f, 8.0f, W() - tw - 8.0f);
        float ty = toolbarRect_.t - th - 8.0f;
        RectF tr(tx, ty, tx + tw, ty + th);
        r_.FillRoundRect(tr, 6.0f, Palette::SurfaceSolid());
        r_.StrokeRoundRect(tr, 6.0f, 1.0f, Palette::Border());
        r_.Text(Font::Ui, hovered->tooltip, tr, Palette::TextPrimary());
    }
}

void App::DrawThumbnailStrip() {
    RectF strip(0.0f, H() - STRIP_HEIGHT, W(), H());
    r_.FillRect(strip, Palette::StripBg());
    r_.Line(0.0f, strip.t, W(), strip.t, 1.0f, Palette::BorderSubtle());
    r_.PushClip(strip);
    float totalW = files_.size() * THUMB_STEP + 24.0f;
    float start = (totalW < W()) ? (W() - totalW) * 0.5f + 12.0f : (12.0f - thumbScrollX_);
    float ty = strip.t + (STRIP_HEIGHT - THUMB_H) * 0.5f;
    size_t first = (size_t)std::max(0.0f, std::floor(-start / THUMB_STEP));
    size_t last = std::min(files_.size(), (size_t)std::max(0.0f, std::ceil((W() - start) / THUMB_STEP)) + 1);
    for (size_t i = first; i < last; ++i) {
        float tx = start + i * THUMB_STEP;
        RectF slot(tx, ty, tx + THUMB_W, ty + THUMB_H);
        bool sel = (i == index_), hov = slot.Contains(mouseX_, mouseY_);
        r_.FillRoundRect(slot, 5.0f, Color(0.145f, 0.145f, 0.145f, 1.0f));
        auto it = thumbTex_.find(i);
        if (it != thumbTex_.end() && it->second.id) {
            const Texture& t = it->second;
            int rot = (sel && !VideoActive()) ? ((rotationSteps_ % 4) + 4) % 4 : 0;
            bool fl = (sel && !VideoActive()) ? flipH_ : false;
            float effW = (rot % 2) ? (float)t.h : (float)t.w, effH = (rot % 2) ? (float)t.w : (float)t.h;
            float sc = std::min((THUMB_W - 4.0f) / effW, (THUMB_H - 4.0f) / effH);
            float dw = effW * sc, dh = effH * sc;
            RectF dst(tx + (THUMB_W - dw) * 0.5f, ty + (THUMB_H - dh) * 0.5f, tx + (THUMB_W + dw) * 0.5f, ty + (THUMB_H + dh) * 0.5f);
            PointF c[4];
            PlaceCorners(dst, rot, fl, c);
            r_.DrawTexture(t, c, sel ? 1.0f : (hov ? 0.92f : 0.72f), Renderer::Filter::Smooth);
        }
        const bool raw = pachiri_raw::IsRaw(files_[i]);
        const std::vector<std::string> behind = HiddenBehind(files_[i]);
        if (raw || !behind.empty()) {
            const std::string tag = behind.empty() ? "RAW" : "RAW+" + UpperExt(raw ? behind.front() : files_[i]);
            const float w = r_.TextWidth(Font::Badge, tag) + 8.0f;
            const RectF rc(slot.r - w - 3.0f, slot.b - 16.0f, slot.r - 3.0f, slot.b - 3.0f);
            r_.FillRoundRect(rc, 3.0f, Color(0.0f, 0.0f, 0.0f, 0.72f));
            r_.Text(Font::Badge, tag, rc, Palette::TextPrimary());
        }
        if (sel) r_.StrokeRoundRect(slot, 5.0f, 2.0f, Palette::PrimaryFill());
        else if (hov) r_.StrokeRoundRect(slot, 5.0f, 1.2f, Palette::TextMuted());
        else r_.StrokeRoundRect(slot, 5.0f, 1.0f, Palette::BorderSubtle());
    }
    r_.PopClip();
}

void App::BuildInfo() {
    infoBuilt_ = true;
    infoLay_.clear();
    info_.clear();
    if (!HasImage() || imgPath_.empty()) return;
    float iw, ih;
    DisplayedImageSize(iw, ih);
    info_ = LoadImageDetails(imgPath_, *img_, (int)iw, (int)ih);
    const float valW = 368.0f - 14.0f * 2.0f - 132.0f - 14.0f;
    float contentH = 8.0f;
    for (size_t s = 0; s < info_.size(); ++s) {
        InfoSec sec;
        sec.title = info_[s].title;
        if (s > 0) contentH += 10.0f;
        contentH += 22.0f;
        for (auto& row : info_[s].rows) {
            InfoRow ir;
            ir.label = row.first;
            ir.value = row.second;
            float th = r_.TextWrapped(Font::Small, ir.value, 0, 0, valW, Palette::TextPrimary(), false);
            ir.h = std::max(18.0f, std::ceil(th) + 4.0f);
            contentH += ir.h + 2.0f;
            sec.rows.push_back(std::move(ir));
        }
        infoLay_.push_back(std::move(sec));
    }
    infoContentH_ = contentH + 10.0f;
}

void App::DrawInfoOverlay() {
    if (imgPath_.empty()) return;
    if (!infoBuilt_) BuildInfo();
    const float panelW = 368.0f, padX = 14.0f, headerH = 38.0f, labelW = 132.0f;
    const float valW = panelW - padX * 2.0f - labelW - 14.0f;
    float topY = TOPBAR_HEIGHT + 12.0f;
    float bottomLimit = H() - ViewportBottomMargin() - 78.0f;
    float panelH = std::min(std::max(160.0f, bottomLimit - topY), headerH + infoContentH_);
    infoPanelRect_ = RectF(16.0f, topY, 16.0f + panelW, topY + panelH);
    float bodyH = panelH - headerH;
    infoMaxScrollY_ = std::max(0.0f, infoContentH_ - bodyH);
    infoScrollY_ = std::clamp(infoScrollY_, 0.0f, infoMaxScrollY_);

    RectF sh = infoPanelRect_;
    sh.t += 3.0f; sh.b += 5.0f; sh.l -= 1.0f; sh.r += 1.0f;
    r_.FillRoundRect(sh, 12.0f, Palette::Shadow());
    r_.FillRoundRect(infoPanelRect_, 11.0f, Palette::Surface());
    r_.StrokeRoundRect(infoPanelRect_, 11.0f, 1.0f, Palette::Border());

    const RectF& P = infoPanelRect_;
    r_.Text(Font::TopTitle, "Detalles", RectF(P.l + padX, P.t, P.r - 104.0f, P.t + headerH), Palette::TextPrimary(), HAlign::Left);
    infoCloseRect_ = RectF(P.r - 32.0f, P.t + 6.0f, P.r - 8.0f, P.t + headerH - 6.0f);
    infoCopyRect_ = RectF(infoCloseRect_.l - 62.0f, P.t + 6.0f, infoCloseRect_.l - 6.0f, P.t + headerH - 6.0f);
    bool copyHov = infoCopyRect_.Contains(mouseX_, mouseY_);
    r_.FillRoundRect(infoCopyRect_, 6.0f, copyHov ? Palette::Active() : Palette::Hover());
    r_.Text(Font::Ui, "Copiar", infoCopyRect_, Palette::TextPrimary());
    bool closeHov = infoCloseRect_.Contains(mouseX_, mouseY_);
    if (closeHov) r_.FillRoundRect(infoCloseRect_, 6.0f, Palette::Hover());
    DrawIcon(ToolAction::WinClose, infoCloseRect_, closeHov ? Palette::PrimaryHover() : Palette::IconNormal());
    r_.Line(P.l + 1.0f, P.t + headerH, P.r - 1.0f, P.t + headerH, 1.0f, Palette::BorderSubtle());

    RectF body(P.l + 1.0f, P.t + headerH + 1.0f, P.r - 1.0f, P.b - 1.0f);
    r_.PushClip(body);
    float y = body.t + 8.0f - infoScrollY_;
    for (size_t s = 0; s < infoLay_.size(); ++s) {
        if (s > 0) {
            y += 4.0f;
            if (y >= body.t - 2.0f && y <= body.b + 2.0f) r_.Line(P.l + padX, y, P.r - padX - 6.0f, y, 1.0f, Palette::BorderSubtle());
            y += 6.0f;
        }
        if (y + 22.0f >= body.t && y <= body.b)
            r_.Text(Font::Section, infoLay_[s].title, RectF(P.l + padX, y, P.r - padX, y + 20.0f), Palette::TextMuted(), HAlign::Left);
        y += 22.0f;
        for (const auto& row : infoLay_[s].rows) {
            if (y + row.h >= body.t && y <= body.b) {
                r_.TextWrapped(Font::Small, row.label, P.l + padX, y + 1.0f, labelW - 6.0f, Palette::TextMuted(), true);
                r_.TextWrapped(Font::Small, row.value, P.l + padX + labelW, y + 1.0f, valW, Palette::TextPrimary(), true);
            }
            y += row.h + 2.0f;
        }
    }
    if (infoMaxScrollY_ > 1.0f) {
        float trackTop = body.t + 6.0f, trackH = bodyH - 12.0f;
        float thumbH = std::max(26.0f, trackH * (bodyH / infoContentH_));
        float thumbY = trackTop + (trackH - thumbH) * (infoScrollY_ / infoMaxScrollY_);
        r_.FillRoundRect(RectF(P.r - 7.0f, thumbY, P.r - 3.5f, thumbY + thumbH), 2.0f, Palette::Active());
    }
    r_.PopClip();
}

void App::DrawToast() {
    if (toastAlpha_ <= 0.01f || toastText_.empty()) return;
    float tw = std::max(150.0f, std::min(W() - 40.0f, r_.TextWidth(Font::Ui, toastText_) + 32.0f)), th = 32.0f;
    float topY = TOPBAR_HEIGHT + 10.0f;
    RectF rc((W() - tw) * 0.5f, topY, (W() + tw) * 0.5f, topY + th);
    r_.FillRoundRect(rc, 9.0f, Palette::Surface().A(toastAlpha_));
    r_.StrokeRoundRect(rc, 9.0f, 1.0f, Palette::Border().A(toastAlpha_));
    r_.Text(Font::Ui, toastText_, RectF(rc.l + 12, rc.t, rc.r - 12, rc.b), Palette::TextPrimary().A(toastAlpha_), HAlign::Center, VAlign::Center, true);
}

void App::CopyDetails() {
    if (info_.empty()) return;
    Platform::CopyTextToClipboard(SerializeDetails(info_));
    ShowToast("Detalles copiados al portapapeles");
}

// ================================================================================================
// Crop
// ================================================================================================
CropHandle App::HitTestCrop(float sx, float sy) const {
    RectF sel = CropImgToScreen(cropRect_);
    const float tol = 10.0f;
    bool nearL = std::fabs(sx - sel.l) <= tol, nearR = std::fabs(sx - sel.r) <= tol;
    bool nearT = std::fabs(sy - sel.t) <= tol, nearB = std::fabs(sy - sel.b) <= tol;
    bool inX = sx >= sel.l - tol && sx <= sel.r + tol, inY = sy >= sel.t - tol && sy <= sel.b + tol;
    if (nearL && nearT) return CropHandle::NW;
    if (nearR && nearT) return CropHandle::NE;
    if (nearL && nearB) return CropHandle::SW;
    if (nearR && nearB) return CropHandle::SE;
    if (nearT && inX) return CropHandle::N;
    if (nearB && inX) return CropHandle::S;
    if (nearL && inY) return CropHandle::W;
    if (nearR && inY) return CropHandle::E;
    if (sel.Contains(sx, sy)) return CropHandle::Move;
    return CropHandle::NewBox;
}

void App::UpdateCursor() {
    int c = 0;
    if (cropMode_ && !(toolbarRect_.Contains(mouseX_, mouseY_) || mouseY_ < TOPBAR_HEIGHT)) {
        CropHandle h = (cropDragging_ != CropHandle::None) ? cropDragging_ : HitTestCrop(mouseX_, mouseY_);
        switch (h) {
        case CropHandle::NW: case CropHandle::SE: c = 2; break;
        case CropHandle::NE: case CropHandle::SW: c = 3; break;
        case CropHandle::N: case CropHandle::S: c = 4; break;
        case CropHandle::W: case CropHandle::E: c = 5; break;
        case CropHandle::Move: c = 6; break;
        default: c = 1; break;
        }
    }
    if (c != cursorShown_ && cursors_[c]) { SDL_SetCursor(cursors_[c]); cursorShown_ = c; }
}

void App::ApplyCropDrag(float sx, float sy) {
    RectF img = ImageScreenRect();
    float iw, ih;
    DisplayedImageSize(iw, ih);
    if (iw <= 0 || ih <= 0) return;
    float ix = std::clamp((sx - img.l) / zoom_, 0.0f, iw);
    float iy = std::clamp((sy - img.t) / zoom_, 0.0f, ih);
    const float minSz = std::min(16.0f, std::min(iw, ih));
    if (cropDragging_ == CropHandle::Move) {
        float dx = (sx - dragStartX_) / zoom_, dy = (sy - dragStartY_) / zoom_;
        float w = cropStartRect_.W(), h = cropStartRect_.H();
        float nl = std::clamp(cropStartRect_.l + dx, 0.0f, iw - w), nt = std::clamp(cropStartRect_.t + dy, 0.0f, ih - h);
        cropRect_ = RectF(nl, nt, nl + w, nt + h);
        return;
    }
    if (cropDragging_ == CropHandle::NewBox) {
        float ax = std::clamp((dragStartX_ - img.l) / zoom_, 0.0f, iw), ay = std::clamp((dragStartY_ - img.t) / zoom_, 0.0f, ih);
        float l = std::min(ax, ix), r = std::max(ax, ix), t = std::min(ay, iy), b = std::max(ay, iy);
        if (cropAspect_ > 0.0f) {
            float w = r - l, h = w / cropAspect_;
            if (iy < ay) t = std::max(0.0f, ay - h); else b = std::min(ih, ay + h);
            w = (b - t) * cropAspect_;
            if (ix < ax) l = std::max(0.0f, ax - w); else r = std::min(iw, ax + w);
        }
        if (r - l >= minSz && b - t >= minSz) cropRect_ = RectF(l, t, r, b);
        return;
    }
    RectF nr = cropStartRect_;
    CropHandle d = cropDragging_;
    if (d == CropHandle::NW || d == CropHandle::W || d == CropHandle::SW) nr.l = std::clamp(ix, 0.0f, nr.r - minSz);
    if (d == CropHandle::NE || d == CropHandle::E || d == CropHandle::SE) nr.r = std::clamp(ix, nr.l + minSz, iw);
    if (d == CropHandle::NW || d == CropHandle::N || d == CropHandle::NE) nr.t = std::clamp(iy, 0.0f, nr.b - minSz);
    if (d == CropHandle::SW || d == CropHandle::S || d == CropHandle::SE) nr.b = std::clamp(iy, nr.t + minSz, ih);
    if (cropAspect_ > 0.0f) {
        float w = nr.W(), h = nr.H();
        if (d == CropHandle::N || d == CropHandle::S) {
            float targetW = h * cropAspect_, cx = nr.CX();
            nr.l = std::clamp(cx - targetW * 0.5f, 0.0f, iw - targetW);
            nr.r = nr.l + targetW;
        } else {
            float targetH = w / cropAspect_;
            if (d == CropHandle::NW || d == CropHandle::NE) {
                nr.t = std::max(0.0f, nr.b - targetH);
                float aw = nr.H() * cropAspect_;
                if (d == CropHandle::NW) nr.l = nr.r - aw; else nr.r = nr.l + aw;
            } else {
                nr.b = std::min(ih, nr.t + targetH);
                float aw = nr.H() * cropAspect_;
                if (d == CropHandle::SW || d == CropHandle::W) nr.l = nr.r - aw; else nr.r = nr.l + aw;
            }
        }
    }
    cropRect_ = nr;
}

// ================================================================================================
// Events
// ================================================================================================
bool App::Animating() const {
    if (zoomAnim_) return true;
    float targetHud = (cropMode_ || !HasImage() || (settings_.showHud && mouseInside_)) ? 1.0f : 0.0f;
    float targetWin = (targetHud > 0.5f || IsNearWindowButtons()) ? 1.0f : 0.0f;
    if (std::fabs(hudAlpha_ - targetHud) > 0.01f || std::fabs(winBtnsAlpha_ - targetWin) > 0.01f) return true;
    if (toastAlpha_ > 0.0f && SDL_GetTicks() - toastTick_ > 2000) return true;
    return false;
}

bool App::Tick(uint64_t now) {
    bool changed = false;
    float dt = lastTick_ ? std::min(100.0f, (float)(now - lastTick_)) : 16.0f;
    lastTick_ = now;
    float k = dt / 15.0f; // Windows steps every 15 ms

    if (VideoActive()) {
        if (video_->Tick(now)) changed = true;
        return changed;
    }
    if (!pendingPath_.empty() && !waiting_ && now - pendingSince_ >= (uint64_t)kWaitMs) {
        // It is taking long: the name of the one that is coming, and not the previous photo
        ReleaseImage();
        imgPath_ = pendingPath_;
        waiting_ = true;
        loadFailed_ = canRetry_ = keepView_ = false;
        infoBuilt_ = false;
        changed = true;
    }
    float targetHud = (cropMode_ || !HasImage() || (settings_.showHud && mouseInside_)) ? 1.0f : 0.0f;
    float targetWin = (targetHud > 0.5f || IsNearWindowButtons()) ? 1.0f : 0.0f;
    auto approach = [&](float& v, float target) {
        if (std::fabs(v - target) <= 0.01f) return;
        float step = 0.25f * k;
        v = (target > v) ? std::min(target, v + step) : std::max(target, v - step);
        changed = true;
    };
    approach(hudAlpha_, targetHud);
    approach(winBtnsAlpha_, targetWin);
    if (zoomAnim_) {
        float f = 1.0f - std::pow(1.0f - 0.35f, k);
        float nz = zoom_ + (zoomTarget_ - zoom_) * f;
        if (std::fabs(nz - zoomTarget_) <= zoomTarget_ * 0.003f) { nz = zoomTarget_; zoomAnim_ = false; }
        ApplyZoomAt(nz, zoomAnchorX_, zoomAnchorY_);
        changed = true;
    }
    if (toastAlpha_ > 0.0f && now - toastTick_ > 2000) {
        toastAlpha_ = std::max(0.0f, toastAlpha_ - 0.08f * k);
        changed = true;
    }
    // Animated GIF / WebP (paused while the window is minimized)
    if (nextFrameAt_ && now >= nextFrameAt_ && !Hidden() && img_ && img_->frames.size() > 1) {
        frame_ = (frame_ + 1) % img_->frames.size();
        if (tex_.w == img_->width && tex_.h == img_->height) r_.UpdateTexture(tex_, img_->frames[frame_].rgba.data());
        int delay = std::max(20, img_->frames[frame_].delayMs);
        nextFrameAt_ += delay;
        if (nextFrameAt_ < now) nextFrameAt_ = now + delay; // fell behind (window was hidden): don't race
        changed = true;
    }
    return changed;
}

void App::OnMouseMove(float x, float y) {
    bool wasOutside = !mouseInside_;
    mouseX_ = x; mouseY_ = y;
    mouseInside_ = true;
    if (VideoActive()) {
        bool overStrip = StripVisible() && y >= H() - STRIP_HEIGHT && !video_->IsPanning();
        if (!overStrip || video_->IsPanning()) { video_->MouseMove(x, y); }
        else video_->MouseLeft();
        int hk = ComputeHoverKey();
        if (hk != hoverKey_) { hoverKey_ = hk; dirty_ = true; }
        return;
    }
    if (cropMode_ && cropDragging_ != CropHandle::None) {
        ApplyCropDrag(x, y);
        UpdateCursor();
        dirty_ = true;
        return;
    }
    if (panning_) {
        if (std::hypot(x - dragStartX_, y - dragStartY_) > 4.0f) panDragged_ = true;
        panX_ = panStartX_ + (x - dragStartX_);
        panY_ = panStartY_ + (y - dragStartY_);
        ClampPan();
        dirty_ = true;
        return;
    }
    if (cropMode_) UpdateCursor();
    bool nearWin = IsNearWindowButtons();
    if (wasOutside || nearWin != nearWinPrev_) dirty_ = true;
    nearWinPrev_ = nearWin;
    int hk = ComputeHoverKey();
    if (hk != hoverKey_ || wasOutside) { hoverKey_ = hk; dirty_ = true; }
}

void App::OnMouseDown(float x, float y, int button, int clicks) {
    mouseX_ = x; mouseY_ = y;
    mouseInside_ = true;
    if (VideoActive()) {
        size_t t = 0;
        if (StripVisible() && y >= H() - STRIP_HEIGHT && !video_->MenuOpen()) {
            if (button == SDL_BUTTON_LEFT && HitTestThumbStrip(x, y, t) && t != index_) {
                navDir_ = t > index_ ? 1 : -1;
                index_ = t;
                LoadCurrentIndex();
            }
            return;
        }
        video_->MouseDown(x, y, button, clicks);
        dirty_ = true;
        return;
    }
    if (button != SDL_BUTTON_LEFT) return;

    // Double click on the photo: fullscreen, and undo the HUD change of the first click
    if (clicks >= 2) {
        bool inInfo = settings_.showInfo && infoPanelRect_.Contains(x, y);
        bool onUi = toolbarRect_.Contains(x, y) || y < TOPBAR_HEIGHT || y >= ViewportRect().b || inInfo;
        size_t t;
        bool onChevron = files_.size() > 1 && hudAlpha_ > 0.25f &&
                         (ChevronRect(true).Contains(x, y) || ChevronRect(false).Contains(x, y));
        if (!cropMode_ && !onUi && !onChevron && !HitTestThumbStrip(x, y, t) && HasImage()) {
            settings_.showHud = hudBeforeClick_;
            settings_.Save();
            ToggleFullscreen();
            return;
        }
        // Anywhere else a second click is just another click (twice on "Siguiente" moves twice)
    }

    // 1. Window buttons
    if (std::max(hudAlpha_, winBtnsAlpha_) > 0.25f || cropMode_ || !HasImage()) {
        for (const auto& b : winButtons_) if (b.rect.Contains(x, y)) { ExecuteAction(b.action); return; }
    }
    // 1b. Details panel
    if (settings_.showInfo && !cropMode_ && HasImage() && infoPanelRect_.Contains(x, y)) {
        if (infoCloseRect_.Contains(x, y)) ToggleInfo();
        else if (infoCopyRect_.Contains(x, y)) CopyDetails();
        return;
    }
    // 2. Toolbar / empty-state button
    if (hudAlpha_ > 0.25f || cropMode_ || !HasImage()) {
        for (const auto& b : buttons_) if (b.enabled && b.rect.Contains(x, y)) { ExecuteAction(b.action); return; }
    }
    // 3. Thumbnail strip
    size_t t = 0;
    if (HitTestThumbStrip(x, y, t)) {
        if (t != index_) { navDir_ = t > index_ ? 1 : -1; index_ = t; LoadCurrentIndex(); }
        return;
    }
    // 4. Side chevrons
    if (!cropMode_ && hudAlpha_ > 0.25f && files_.size() > 1) {
        if (ChevronRect(true).Contains(x, y)) { Navigate(-1); return; }
        if (ChevronRect(false).Contains(x, y)) { Navigate(1); return; }
    }
    // 5. Crop
    if (cropMode_) {
        cropDragging_ = HitTestCrop(x, y);
        dragStartX_ = x; dragStartY_ = y;
        cropStartRect_ = cropRect_;
        SDL_CaptureMouse(true);
        UpdateCursor();
        return;
    }
    // 6. Pan, or a clean click that shows/hides the controls
    if (HasImage()) {
        hudBeforeClick_ = settings_.showHud;
        panning_ = true;
        panDragged_ = false;
        dragStartX_ = x; dragStartY_ = y;
        panStartX_ = panX_; panStartY_ = panY_;
        SDL_CaptureMouse(true);
    }
}

void App::OnMouseUp(float x, float y, int button) {
    if (VideoActive()) { video_->MouseUp(x, y, button); dirty_ = true; return; }
    if (button != SDL_BUTTON_LEFT) return;
    if (panning_) {
        panning_ = false;
        SDL_CaptureMouse(false);
        if (!panDragged_ && !cropMode_ && HasImage()) {
            settings_.showHud = !settings_.showHud;
            settings_.Save();
        }
        dirty_ = true;
    }
    if (cropDragging_ != CropHandle::None) {
        cropDragging_ = CropHandle::None;
        SDL_CaptureMouse(false);
        UpdateCursor();
        dirty_ = true;
    }
}

void App::OnWheel(float x, float y, float dy) {
    if (VideoActive() && !(StripVisible() && y >= H() - STRIP_HEIGHT)) {
        video_->Wheel(x, y, dy);
        dirty_ = true;
        return;
    }
    if (settings_.showInfo && !cropMode_ && HasImage() && infoPanelRect_.Contains(x, y)) {
        if (infoMaxScrollY_ > 0.0f) { infoScrollY_ = std::clamp(infoScrollY_ - dy * 44.0f, 0.0f, infoMaxScrollY_); dirty_ = true; }
        return;
    }
    if (StripOn() && !cropMode_ && files_.size() > 1 && y >= H() - STRIP_HEIGHT) {
        float totalW = files_.size() * THUMB_STEP + 24.0f;
        if (totalW > W()) {
            thumbScrollX_ = std::clamp(thumbScrollX_ - dy * THUMB_STEP * 2.2f, 0.0f, totalW - W());
            RequestVisibleThumbnails();
            dirty_ = true;
        }
        return;
    }
    if (!cropMode_ && dy != 0.0f) ZoomBy(std::pow(1.18f, std::clamp(dy, -3.0f, 3.0f)), x, y);
}

void App::OnKey(const SDL_KeyboardEvent& k) {
    bool ctrl = (k.mod & SDL_KMOD_CTRL) != 0, shift = (k.mod & SDL_KMOD_SHIFT) != 0;
    SDL_Keycode key = k.key;
    bool isFs = (SDL_GetWindowFlags(win_) & SDL_WINDOW_FULLSCREEN) != 0;
    if (VideoActive()) {
        if (video_->Key(key, ctrl, shift)) { dirty_ = true; return; }
        switch (key) {
        case SDLK_BACKSPACE: Navigate(-1); break;
        case SDLK_HOME: if (!files_.empty()) { index_ = 0; LoadCurrentIndex(); } break;
        case SDLK_END: if (!files_.empty()) { index_ = files_.size() - 1; LoadCurrentIndex(); } break;
        case SDLK_F: case SDLK_F11: case SDLK_RETURN: case SDLK_KP_ENTER: ToggleFullscreen(); break;
        case SDLK_B: ToggleThumbnails(); break;
        case SDLK_O: if (ctrl) OpenFileDialog(); break;
        case SDLK_E: if (ctrl) RevealCurrent(); break;
        case SDLK_DELETE: DeleteCurrent(); break;
        case SDLK_ESCAPE: if (isFs) ToggleFullscreen(); else RequestClose(); break;
        default: break;
        }
        dirty_ = true;
        return;
    }
    if (cropMode_) {
        if (key == SDLK_ESCAPE) ExitCropMode();
        else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) ApplyCrop(false);
        return;
    }
    RectF vp = ViewportRect();
    switch (key) {
    case SDLK_LEFT: if (ctrl) RotateBy(-1); else Navigate(-1); break;
    case SDLK_RIGHT: if (ctrl) RotateBy(1); else Navigate(1); break;
    case SDLK_SPACE: case SDLK_PAGEDOWN: Navigate(1); break;
    case SDLK_BACKSPACE: case SDLK_PAGEUP: Navigate(-1); break;
    case SDLK_HOME: if (!files_.empty()) { index_ = 0; LoadCurrentIndex(); } break;
    case SDLK_END: if (!files_.empty()) { index_ = files_.size() - 1; LoadCurrentIndex(); } break;
    case SDLK_PLUS: case SDLK_EQUALS: case SDLK_KP_PLUS: ZoomBy(1.25f, vp.CX(), vp.CY()); break;
    case SDLK_MINUS: case SDLK_KP_MINUS: ZoomBy(1.0f / 1.25f, vp.CX(), vp.CY()); break;
    case SDLK_0: case SDLK_KP_0: ResetViewFit(); break;
    case SDLK_1: case SDLK_KP_1: SetZoom100(); break;
    case SDLK_R: RotateBy(1); break;
    case SDLK_L: RotateBy(-1); break;
    case SDLK_H: ToggleFlipH(); break;
    case SDLK_C: if (ctrl) CopyImageToClipboard(); else EnterCropMode(); break;
    case SDLK_B: ToggleThumbnails(); break;
    case SDLK_J: ToggleJoin(); break;
    case SDLK_T: ToggleCheckerboard(); break;
    case SDLK_I: ToggleInfo(); break;
    case SDLK_F: case SDLK_F11: ToggleFullscreen(); break;
    case SDLK_O: if (ctrl) OpenFileDialog(); break;
    case SDLK_E: if (ctrl) RevealCurrent(); break;
    case SDLK_P: if (ctrl) PrintCurrent(); break;
    case SDLK_S: if (ctrl) DoSave(!shift, false); break;
    case SDLK_DELETE: DeleteCurrent(); break;
    case SDLK_RETURN: case SDLK_KP_ENTER: // the bright button, in the welcome screen and when a photo does not open
        for (const UiButton& b : buttons_) if (!HasImage() && b.primary && b.enabled) { ExecuteAction(b.action); break; }
        break;
    case SDLK_ESCAPE: if (isFs) ToggleFullscreen(); else RequestClose(); break;
    default: break;
    }
    dirty_ = true;
}

void App::HandleEvent(const SDL_Event& e) {
    if (e.type == g_wakeEvent) {
        g_wakePending = false;
        if (video_) video_->ProcessEvents();
        HandleDecodes();
        DrainThumbnails();
        if (const std::string said = Print::TakeMessage(); !said.empty()) ShowToast(said);
        std::vector<std::pair<int, std::string>> results;
        {
            std::lock_guard<std::mutex> lk(g_dialogMu);
            results.swap(g_dialogResults);
        }
        for (auto& r : results) {
            if (r.first == DialogUnavailable) ShowToast("Tu escritorio no tiene selector de archivos: arrastra el archivo a la ventana");
            if (r.second.empty()) continue;
            if (r.first == DialogOpen) OpenPath(r.second);
            else if (r.first == DialogSubtitle && subtitleCb_ && VideoActive()) subtitleCb_(r.second);
        }
        if (video_ && !video_->IsOpen()) { /* closed itself */ }
        return;
    }
    auto toDip = [this](float v) { return v * coordToDip_; };
    switch (e.type) {
    case SDL_EVENT_QUIT:
        running_ = false;
        break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        RequestClose();
        break;
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
    case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: {
        UpdateWindowMetrics();
        if (fitMode_ && !zoomAnim_) ResetViewFit(); else ClampPan();
        if (cropMode_) ResetViewFit();
        CenterThumbStripOnCurrent();
        RequestVisibleThumbnails();
        dirty_ = true;
        break;
    }
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_SHOWN:
        dirty_ = true;
        break;
    case SDL_EVENT_WINDOW_MOUSE_ENTER:
        mouseInside_ = true;
        dirty_ = true;
        break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        if (!panning_ && cropDragging_ == CropHandle::None) {
            mouseInside_ = false;
            mouseX_ = mouseY_ = -1000.0f;
            if (video_) video_->MouseLeft();
            hoverKey_ = -1;
            dirty_ = true;
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        OnMouseMove(toDip(e.motion.x), toDip(e.motion.y));
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        // With some window managers (openbox) an instantaneous click, like the tap on a touchpad can be, comes twice: the
        // second one, at most a frame later. Nobody releases and presses again that fast
        echoClick_ = e.button.button == upButton_ && e.button.timestamp - upTime_ < 25000000;
        if (echoClick_) break;
        OnMouseDown(toDip(e.button.x), toDip(e.button.y), e.button.button, e.button.clicks);
        dirty_ = true;
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (echoClick_) break;
        upButton_ = e.button.button;
        upTime_ = e.button.timestamp;
        OnMouseUp(toDip(e.button.x), toDip(e.button.y), e.button.button);
        break;
    case SDL_EVENT_MOUSE_WHEEL: {
        float dy = e.wheel.y;
        if (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) dy = -dy;
        OnWheel(toDip(e.wheel.mouse_x), toDip(e.wheel.mouse_y), dy);
        break;
    }
    case SDL_EVENT_KEY_DOWN:
        OnKey(e.key);
        break;
    case SDL_EVENT_DROP_FILE:
        if (e.drop.data) OpenPath(e.drop.data);
        break;
    default:
        break;
    }
}

// ================================================================================================
static void PrintHelp() {
    printf("Pachiri " PACHIRI_VERSION " — visor ligero de fotos, vídeos y audios\n\n"
           "Uso: pachiri [archivo o carpeta]\n\n"
           "  --instalar             Instala Pachiri para tu usuario y lo añade al menú de aplicaciones\n"
           "  --predeterminado       Lo mismo, y tus fotos y vídeos se abrirán con él\n"
           "  --desinstalar          Quita Pachiri y sus ajustes\n"
           "  --version              Muestra la versión\n");
}

static int InstallFromTerminal(bool makeDefault) {
    std::string error;
    if (!Platform::Install(error)) { fprintf(stderr, "%s\n", error.c_str()); return 1; }
    printf("Pachiri " PACHIRI_VERSION " está instalado. Lo tienes en el menú de aplicaciones.\n");
    if (!makeDefault) return 0;
    if (!Platform::MakeDefault()) { fprintf(stderr, "No se ha podido poner por defecto: falta xdg-utils en tu sistema.\n"); return 1; }
    printf("Tus fotos y vídeos se abrirán con Pachiri.\n");
    return 0;
}

int main(int argc, char** argv) {
    std::string file;
    bool justInstalled = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--help" || a == "-h" || a == "--ayuda") { PrintHelp(); return 0; }
        if (a == "--version" || a == "-v") { printf("Pachiri " PACHIRI_VERSION "\n"); return 0; }
        if (a == "--install" || a == "--instalar") return InstallFromTerminal(false);
        if (a == "--set-default" || a == "--predeterminado") return InstallFromTerminal(true);
        if (a == "--uninstall" || a == "--desinstalar") { Platform::Uninstall(); printf("Pachiri se ha quitado.\n"); return 0; }
        // Only right after installing: a shortcut made from that window must not show the message forever
        if (a == "--recien-instalado" && i + 1 < argc) { justInstalled = std::llabs(time(nullptr) - atoll(argv[++i])) < 120; continue; }
        if (a.rfind("file://", 0) == 0) {
            // A file manager may pass a URI: decode it
            std::string p;
            for (size_t j = 7; j < a.size(); ++j) {
                if (a[j] == '%' && j + 2 < a.size()) { p += (char)strtol(a.substr(j + 1, 2).c_str(), nullptr, 16); j += 2; }
                else p += a[j];
            }
            if (p.rfind("localhost/", 0) == 0) p = p.substr(9);
            a = p;
        }
        if (!a.empty() && a[0] != '-' && file.empty()) file = a;
    }

    Platform::UseBundledPlugins();
    // The letters of the user's language: without this, X11 refuses a window title with an accent or a dash
    if (!setlocale(LC_CTYPE, "") || strcmp(nl_langinfo(CODESET), "UTF-8") != 0) setlocale(LC_CTYPE, "C.UTF-8");
    setenv("PULSE_PROP_application.icon_name", "pachiri", 0); // its icon in the volume mixer
    SDL_SetAppMetadata("Pachiri", PACHIRI_VERSION, "pachiri");
    SDL_SetHint(SDL_HINT_APP_ID, "pachiri");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
    // EGL also on X11 (Wayland always uses it): mpv's hardware video decoding (VA-API) hands frames to OpenGL
    // through EGL, so with GLX videos would be decoded by the processor
    SDL_SetHint(SDL_HINT_VIDEO_FORCE_EGL, "1");
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "Pachiri: no se pudo iniciar la pantalla: %s\n", SDL_GetError());
        return 1;
    }
    g_wakeEvent = SDL_RegisterEvents(1);
    int rc = 0;
    bool openInstalled = false;
    {
        App app;
        std::string err;
        if (!app.Init(file, justInstalled, err)) {
            fprintf(stderr, "Pachiri: %s\n", err.c_str());
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Pachiri", err.c_str(), nullptr);
            rc = 1;
        } else {
            rc = app.Run();
        }
        app.Shutdown();
        openInstalled = app.OpenInstalledNext();
    }
    SDL_Quit();
    if (openInstalled) Platform::OpenInstalled();
    return rc;
}
