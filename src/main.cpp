#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <d2d1.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <commctrl.h>
#include <wrl/client.h>

#include <atomic>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <list>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <sstream>
#include <iomanip>
#include <thread>
#include <mutex>

#include "settings.h"
#include "installer.h"
#include "ui_draw.h"
#include "video_mode.h"
#include "image_loader.h"
#include "raw_image.h"
#include "heif_image.h"
#include "image_props.h"
#include "thumb_worker.h"
#include "prefetcher.h"
#include "print.h"

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif

constexpr UINT WM_APP_FOLDER_READY = WM_APP + 102;
constexpr UINT WM_APP_FULLRES_READY = WM_APP + 103;
constexpr UINT WM_APP_VIDEO_NAV = WM_APP + 104;     // wParam: +1 / -1 (posted by the video controls)
constexpr UINT WM_APP_SETUP_DONE = WM_APP + 105;    // wParam: 1 = installed, 0 = failed (see StartSetup)
constexpr UINT WM_APP_SETUP_LAUNCHED = WM_APP + 106; // wParam: 1 = the installed copy is already opening
constexpr UINT WM_APP_AWAY_READY = WM_APP + 107;    // a photo that was not in this PC is here, or is not coming

using Microsoft::WRL::ComPtr;

// Watches a Shell delete operation to know whether the file really went to the Recycle Bin
// (USB sticks, SD cards and network drives have no Recycle Bin: there the delete is permanent).
class DeleteProgressSink : public IFileOperationProgressSink {
public:
    bool deleted = false;
    bool recycled = false;

    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IFileOperationProgressSink)) {
            *ppv = static_cast<IFileOperationProgressSink*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    IFACEMETHODIMP_(ULONG) Release() override { return (ULONG)InterlockedDecrement(&ref_); } // lives on the stack

    IFACEMETHODIMP StartOperations() override { return S_OK; }
    IFACEMETHODIMP FinishOperations(HRESULT) override { return S_OK; }
    IFACEMETHODIMP PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreDeleteItem(DWORD, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PostDeleteItem(DWORD, IShellItem*, HRESULT hr, IShellItem* newlyCreated) override {
        if (SUCCEEDED(hr)) {
            deleted = true;
            recycled = (newlyCreated != nullptr); // the item now living in the Recycle Bin
        }
        return S_OK;
    }
    IFACEMETHODIMP PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP UpdateProgress(UINT, UINT) override { return S_OK; }
    IFACEMETHODIMP ResetTimer() override { return S_OK; }
    IFACEMETHODIMP PauseTimer() override { return S_OK; }
    IFACEMETHODIMP ResumeTimer() override { return S_OK; }

private:
    LONG ref_ = 1;
};

// Largest monitor (physical pixels): photos are decoded at most at this size until you zoom in
static void GetLargestMonitorSize(UINT& w, UINT& h) {
    struct Acc { UINT w = 0, h = 0; } acc;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR mon, HDC, LPRECT, LPARAM lp) -> BOOL {
        auto* a = reinterpret_cast<Acc*>(lp);
        MONITORINFO mi{ sizeof(mi) };
        if (GetMonitorInfoW(mon, &mi)) {
            a->w = (std::max)(a->w, (UINT)(mi.rcMonitor.right - mi.rcMonitor.left));
            a->h = (std::max)(a->h, (UINT)(mi.rcMonitor.bottom - mi.rcMonitor.top));
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&acc));
    w = acc.w ? acc.w : 3840;
    h = acc.h ? acc.h : 2160;
}

// Cached DirectWrite layouts for the Details panel (built once per image, not every frame)
struct InfoRowLayout {
    std::wstring label;
    ComPtr<IDWriteTextLayout> valLayout;
    float height = 18.0f;
};
struct InfoSecLayout {
    std::wstring title;
    std::vector<InfoRowLayout> rows;
};
constexpr float INFO_VAL_W = 368.0f - 14.0f * 2.0f - 132.0f - 14.0f;
constexpr float SCRIM_HEIGHT = 54.0f;

enum class ToolAction {
    None,
    WinMinimize,
    WinMaximize,
    WinClose,
    Prev,
    Next,
    ZoomOut,
    ZoomReset,
    ZoomIn,
    RotateLeft,
    RotateRight,
    FlipH,
    SaveEdit,
    CropToggle,
    ThumbsToggle,
    JoinToggle,
    CheckerToggle,
    InfoToggle,
    Fullscreen,
    Delete,
    Print,
    OpenFile,
    // What can be done about a photo that did not open
    Retry,
    GetExtension,
    // Welcome screen of a copy that is not installed, or has just been
    SetupInstall,
    SetupDefaults,
    // Crop bar actions
    CropAspectFree,
    CropAspect1_1,
    CropAspect16_9,
    CropAspect4_3,
    CropSaveCopy,
    CropOverwrite,
    CropCancel
};

struct UiButton {
    ToolAction action = ToolAction::None;
    D2D1_RECT_F rect{};
    std::wstring label;
    std::wstring tooltip;
    bool toggled = false;
    bool primary = false;
    bool danger = false;
    bool enabled = true;
    bool isText = false;
};

enum class CropHandle {
    None,
    Move,
    NW, N, NE,
    W,     E,
    SW, S, SE,
    NewBox
};

constexpr UINT_PTR TIMER_ANIM_GIF = 1;
constexpr UINT_PTR TIMER_HUD_FADE = 2;
constexpr UINT_PTR TIMER_AWAY = 3;

constexpr float TOPBAR_HEIGHT = 36.0f;
constexpr float WINBTN_W      = 44.0f;
constexpr float WINBTN_H      = 34.0f;
constexpr float STRIP_HEIGHT  = 82.0f;
constexpr float THUMB_W       = 86.0f;
constexpr float THUMB_H       = 58.0f;
constexpr float THUMB_GAP     = 8.0f;
constexpr float THUMB_STEP    = THUMB_W + THUMB_GAP;
constexpr size_t MAX_THUMB_CACHE = 72;

class PachiriApp {
public:
    bool Init(HINSTANCE hInst, const std::wstring& initialFile, bool justInstalled = false) {
        hInst_ = hInst;

        // Clean initial file path & kick off parallel image decode on a second core IMMEDIATELY,
        // overlapping disk/WIC decode with Win32 + D2D + DWM window creation!
        std::wstring cleanInit = initialFile;
        if (cleanInit.size() >= 2 && cleanInit.front() == L'"' && cleanInit.back() == L'"') {
            cleanInit = cleanInit.substr(1, cleanInit.size() - 2);
        }
        bool isInitDir = false, isInitAway = false;
        if (!cleanInit.empty()) {
            DWORD attr = GetFileAttributesW(cleanInit.c_str());
            isInitDir = (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
            isInitAway = pachiri_cloud::IsAway(attr); // the window opens first: see AwayLoader
        }

        GetLargestMonitorSize(previewMaxW_, previewMaxH_);
        const LoadOptions displayOpts = DisplayLoadOptions();

        LoadedImage parallelDecoded;
        bool parallelOk = false;
        std::thread parallelDecodeThread;
        if (!cleanInit.empty() && !isInitDir && !isInitAway && !IsPlayedFile(cleanInit)) {
            parallelDecodeThread = std::thread([&]() {
                HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                ComPtr<IWICImagingFactory> wic;
                if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
                    parallelOk = LoadImageFile(wic.Get(), cleanInit, parallelDecoded, displayOpts);
                }
                wic.Reset();
                if (SUCCEEDED(co)) CoUninitialize();
            });
        }

        settings_.Load();

        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
            if (parallelDecodeThread.joinable()) parallelDecodeThread.join();
            return false;
        }
        comInitialized_ = true;
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory_.GetAddressOf()))) {
            if (parallelDecodeThread.joinable()) parallelDecodeThread.join();
            return false;
        }

        CreateIconGeometries();

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = StaticWndProc;
        wc.hInstance = hInst_;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(hInst_, MAKEINTRESOURCEW(101));
        wc.hIconSm = wc.hIcon;
        wc.hbrBackground = CreateSolidBrush(RGB(20, 20, 20)); // Prevents white flash on window creation
        wc.lpszClassName = L"PachiriWindow";
        if (!RegisterClassExW(&wc)) {
            if (parallelDecodeThread.joinable()) parallelDecodeThread.join();
            return false;
        }

        DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
        int x = settings_.windowX;
        int y = settings_.windowY;
        int w = settings_.windowW;
        int h = settings_.windowH;

        if (x != CW_USEDEFAULT && y != CW_USEDEFAULT) {
            int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
            int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
            int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
            int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
            if (x < vx - 100 || x > vx + vw - 100 || y < vy - 50 || y > vy + vh - 100) {
                x = CW_USEDEFAULT;
                y = CW_USEDEFAULT;
            }
        }

        hwnd_ = CreateWindowExW(
            WS_EX_ACCEPTFILES,
            wc.lpszClassName,
            L"Pachiri",
            style,
            x, y, w, h,
            nullptr, nullptr, hInst_, this
        );
        if (!hwnd_) {
            if (parallelDecodeThread.joinable()) parallelDecodeThread.join();
            return false;
        }

        dpi_ = (float)GetDpiForWindow(hwnd_);
        UpdateThumbDecodeSize();
        ApplyFramelessDwm();

        // Force WM_NCCALCSIZE before initial render so viewport dimensions are exact
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
            SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

        if (parallelDecodeThread.joinable()) parallelDecodeThread.join();

        if (!cleanInit.empty()) {
            if (!isInitDir && parallelOk) {
                folderFiles_.push_back(cleanInit);
                currentIndex_ = 0;
                image_ = std::move(parallelDecoded);
                ResetViewFit();
                UpdateWindowTitle();
                if (image_.isAnimated && !image_.frames.empty()) {
                    SetTimer(hwnd_, TIMER_ANIM_GIF, image_.frames[0].delayMs, nullptr);
                }
            } else {
                EnsureWicFactory();
                OpenPathFast(cleanInit, true);
            }
        } else {
            hudAlpha_ = 1.0f;
            winBtnsAlpha_ = 1.0f;
            PrepareWelcome(justInstalled);
        }

        // Check cursor-inside state BEFORE first paint so HUD shows cleanly on frame 1 if enabled
        POINT pt{};
        RECT wr{};
        if (GetCursorPos(&pt) && GetWindowRect(hwnd_, &wr) && PtInRect(&wr, pt)) {
            mouseInsideWindow_ = true;
            POINT cpt = pt;
            ScreenToClient(hwnd_, &cpt);
            mouseX_ = cpt.x * 96.0f / dpi_;
            mouseY_ = cpt.y * 96.0f / dpi_;
            if (!image_.frames.empty() && settings_.showHud) {
                hudAlpha_ = 1.0f;
                winBtnsAlpha_ = 1.0f;
            }
        }

        // Paint Frame 1 onto the screen IMMEDIATELY (before spawning background threads or scanning folder!)
        ShowWindow(hwnd_, settings_.maximized ? SW_SHOWMAXIMIZED : SW_SHOW);
        UpdateWindow(hwnd_);

        if (mouseInsideWindow_) {
            ArmMouseLeaveTracking(false);
        }

        // Now that Frame 1 is already visible on screen, spin up WIC, background workers, and async folder scan
        EnsureWicFactory();
        thumbWorker_.Start(hwnd_);
        SyncThumbWorker();
        prefetcher_.Start();
        fullRes_.Start(hwnd_, WM_APP_FULLRES_READY);
        // A folder opened at startup already asked for thumbnails while the worker was still off
        RequestVisibleThumbnails();

        if (!cleanInit.empty() && !isInitDir && parallelOk) {
            RefreshDetailsIfVisible();
            StartAsyncFolderScan(cleanInit);
        }

        KickAnim();
        return true;
    }

    int Run() {
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return (int)msg.wParam;
    }

    ~PachiriApp() {
        if (setupThread_.joinable()) setupThread_.join(); // closed while installing: let it finish
        video_.reset();
        if (folderScanThread_.joinable()) folderScanThread_.join();
        prefetcher_.Stop();
        fullRes_.Stop();
        thumbWorker_.Stop();
        ReleaseDeviceResources();
        dwriteFactory_.Reset();
        d2dFactory_.Reset();
        wicFactory_.Reset();
        if (comInitialized_) CoUninitialize();
    }

private:
    // ---- Welcome screen: the copy you download offers to install itself (see installer.h) ----
    enum class Setup { None, Offer, Update, Incomplete, Working, Failed, Done };

    void PrepareWelcome(bool justInstalled) {
        if (justInstalled) {
            setup_ = Setup::Done;
            offerDefaults_ = !pachiri_setup::IsDefaultApp();
            return;
        }
        const pachiri_setup::State s = pachiri_setup::Check();
        switch (s.status) {
            case pachiri_setup::Status::CanInstall: setup_ = Setup::Offer; break;
            case pachiri_setup::Status::CanUpdate:
                setup_ = Setup::Update;
                setupNote_ = L"Ahora tienes la " + s.installedVersion + L". Se conservan tus ajustes.";
                break;
            case pachiri_setup::Status::Incomplete: setup_ = Setup::Incomplete; break;
            case pachiri_setup::Status::Nothing: setup_ = Setup::None; break;
        }
    }

    void StartSetup() {
        if (setup_ != Setup::Offer && setup_ != Setup::Update && setup_ != Setup::Failed) return;
        if (!pachiri_setup::CloseOpenCopies(hwnd_, false, L"Para instalar esta versión hay que cerrar las ventanas que tenga abiertas.")) return;
        if (setupThread_.joinable()) setupThread_.join();
        setup_ = Setup::Working;
        setupNote_.clear();
        InvalidateRect(hwnd_, nullptr, FALSE);
        setupThread_ = std::thread([this, hwnd = hwnd_]() {
            HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            const bool ok = pachiri_setup::Install(setupError_);
            if (SUCCEEDED(co)) CoUninitialize();
            PostMessageW(hwnd, WM_APP_SETUP_DONE, ok ? 1 : 0, 0);
        });
    }

    void OnSetupDone(bool ok) {
        if (setupThread_.joinable()) setupThread_.join();
        InvalidateRect(hwnd_, nullptr, FALSE);
        if (!ok) {
            setup_ = Setup::Failed;
            setupNote_ = setupError_;
            return;
        }
        if (!image_.frames.empty() || VideoActive()) { // something was opened meanwhile: do not take it away
            setup_ = Setup::None;
            ShowToast(L"Pachiri está instalado");
            return;
        }
        // Carry on in the installed copy, so that the downloaded folder can be deleted right away. It is opened from
        // another thread so that this window does not freeze if Windows takes its time to start it.
        RememberWindow();
        setupThread_ = std::thread([hwnd = hwnd_]() {
            const bool opened = pachiri_setup::LaunchInstalled(L"--recien-instalado " + std::to_wstring(GetTickCount64()));
            PostMessageW(hwnd, WM_APP_SETUP_LAUNCHED, opened ? 1 : 0, 0);
        });
    }

    void OnSetupLaunched(bool opened) {
        if (setupThread_.joinable()) setupThread_.join();
        if (opened && image_.frames.empty() && !VideoActive()) {
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            return;
        }
        setup_ = Setup::Done;
        offerDefaults_ = !pachiri_setup::IsDefaultApp();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void RememberWindow() {
        if (!fullscreen_) {
            WINDOWPLACEMENT wpInfo{ sizeof(wpInfo) };
            if (GetWindowPlacement(hwnd_, &wpInfo)) {
                settings_.maximized = (wpInfo.showCmd == SW_SHOWMAXIMIZED);
                settings_.windowX = wpInfo.rcNormalPosition.left;
                settings_.windowY = wpInfo.rcNormalPosition.top;
                settings_.windowW = wpInfo.rcNormalPosition.right - wpInfo.rcNormalPosition.left;
                settings_.windowH = wpInfo.rcNormalPosition.bottom - wpInfo.rcNormalPosition.top;
            }
        }
        settings_.Save();
    }

    LoadOptions DisplayLoadOptions() const {
        LoadOptions o;
        o.maxW = previewMaxW_;
        o.maxH = previewMaxH_;
        o.colorManage = true;
        return o;
    }

    void UpdateThumbDecodeSize() {
        float s = dpi_ / 96.0f;
        UINT w = (std::max)(140u, (UINT)std::ceil(THUMB_W * s));
        UINT h = (std::max)(100u, (UINT)std::ceil(THUMB_H * s));
        thumbWorker_.SetDecodeSize(w, h);
    }

    // A RAW is developed when the JPEG inside does not have all its pixels, and also when its JPG is in the folder: the
    // two are there to be compared, and that JPEG is the same picture again
    bool ShouldDevelop() const { return image_.raw && (!image_.jpegIsFull || !twins_.Others(image_.path).empty()); }

    // The preview is decoded at screen size: once you zoom past it, load the real resolution in the background
    void MaybeRequestFullRes() {
        if (fullResRequested_ || frameBitmaps_.empty() || image_.path.empty()) return;
        const bool develop = ShouldDevelop();
        if (develop ? image_.developed && !image_.isPreview : !image_.isPreview) return; // there is nothing better
        const float bmpW = frameBitmaps_[0]->GetSize().width;
        if (bmpW <= 0.0f) return;
        const float needed = PhysZoom() * (float)image_.width; // pixels of the screen that the whole width takes
        FullResLoader::Job job;
        job.path = image_.path;
        if (develop && !image_.developed && !jpegRequested_ && bmpW < (float)image_.jpegWidth) {
            job.jpegW = image_.jpegWidth;
            job.jpegH = image_.jpegHeight;
        }
        if (develop ? needed > 1.1f * (std::max)(bmpW, (float)image_.jpegWidth) || (image_.jpegIsFull && PhysZoom() > 0.6f)
                    : needed > 1.02f * bmpW) {
            fullResRequested_ = true;
            job.opt.develop = develop;
            fullRes_.Request(job);
        } else if (job.jpegW > 0 && needed > 1.02f * bmpW) {
            // A RAW that does not have to be developed yet: its JPEG has more than what was needed for the first view
            jpegRequested_ = true;
            job.opt.maxW = job.jpegW;
            job.opt.maxH = job.jpegH;
            fullRes_.Request(job);
        }
    }

    void OnFullResReady() {
        LoadedImage full;
        int r = fullRes_.Take(image_.path, full);
        if (r == -1) {
            ShowToast(full.error.empty() ? L"No se pudo cargar a resolución completa" : full.error);
            return;
        }
        if (r != 1 || full.frames.empty() || (!image_.isPreview && !image_.raw)) return;
        float oldW = 0, oldH = 0;
        GetDisplayedImageSize(oldW, oldH);
        image_.frames = std::move(full.frames);
        image_.isPreview = full.isPreview;
        image_.hasAlpha = image_.hasAlpha || full.hasAlpha;
        if (image_.raw) {
            image_.width = full.width;
            image_.height = full.height;
            image_.developed = full.developed;
            KeepView(oldW);
            const float scroll = infoScrollY_;
            RefreshDetailsIfVisible(); // "Mostrando: el RAW revelado"
            infoScrollY_ = scroll;
        }
        UploadCurrentImageBitmaps();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    // The image has been changed for another version of the same photo: it stays where it was on screen, with its size
    void KeepView(float oldWidth) {
        float w = 0, h = 0;
        GetDisplayedImageSize(w, h);
        const float k = oldWidth > 0.0f && w > 0.0f ? oldWidth / w : 1.0f;
        for (D2D1_RECT_F* c : { &cropRect_, &cropStartRect_ }) *c = D2D1::RectF(c->left / k, c->top / k, c->right / k, c->bottom / k);
        if (fitMode_ && !zoomAnimActive_) { ResetViewFit(); return; }
        zoom_ *= k;
        zoomTarget_ *= k;
        ClampPan();
    }

    void ApplyFramelessDwm() {
        BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        DWORD cornerPref = 2; // DWMWCP_ROUND
        DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));
        COLORREF borderColor = RGB(44, 44, 44); // Neutral #2C2C2C
        DwmSetWindowAttribute(hwnd_, DWMWA_BORDER_COLOR, &borderColor, sizeof(borderColor));
        // Extending 1px top frame keeps native Windows 11 drop shadow & rounded corners without a title bar
        MARGINS margins{ 0, 0, 1, 0 };
        DwmExtendFrameIntoClientArea(hwnd_, &margins);
    }

    bool EnsureWicFactory() {
        if (wicFactory_) return true;
        return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wicFactory_)));
    }

    // Lazy DirectWrite init: avoids loading FontCache IPC before Frame 1 when opening a photo cleanly
    bool EnsureTextFormats() {
        if (tfUi_) return true;
        if (!dwriteFactory_) {
            if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf())))) {
                return false;
            }
        }
        CreateTextFormats();
        return tfUi_ != nullptr;
    }

    void CreateTextFormats() {
        auto makeFmt = [&](const wchar_t* face, DWRITE_FONT_WEIGHT weight, float sz,
                           DWRITE_TEXT_ALIGNMENT hAlign, DWRITE_PARAGRAPH_ALIGNMENT vAlign,
                           ComPtr<IDWriteTextFormat>& out) {
            dwriteFactory_->CreateTextFormat(face, nullptr, weight,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sz, L"", &out);
            if (out) {
                out->SetTextAlignment(hAlign);
                out->SetParagraphAlignment(vAlign);
            }
        };

        makeFmt(UiFontFamily(), DWRITE_FONT_WEIGHT_NORMAL, 12.5f,
            DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, tfUi_);
        makeFmt(UiFontFamily(), DWRITE_FONT_WEIGHT_SEMI_BOLD, 12.5f,
            DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, tfUiBold_);
        makeFmt(UiFontFamily(), DWRITE_FONT_WEIGHT_SEMI_BOLD, 12.5f,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, tfTopTitle_);
        if (tfTopTitle_) {
            tfTopTitle_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            ComPtr<IDWriteInlineObject> ellipsis;
            if (SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(tfTopTitle_.Get(), &ellipsis))) {
                DWRITE_TRIMMING tr{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
                tfTopTitle_->SetTrimming(&tr, ellipsis.Get());
            }
        }
        makeFmt(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 11.5f,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, tfSmallLeft_);
        makeFmt(UiFontFamily(), DWRITE_FONT_WEIGHT_SEMI_BOLD, 10.0f,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, tfSectionHdr_);
        makeFmt(UiFontFamily(), DWRITE_FONT_WEIGHT_SEMI_BOLD, 8.5f,
            DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, tfBadge_);
        if (tfBadge_) tfBadge_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        makeFmt(UiFontFamily(), DWRITE_FONT_WEIGHT_LIGHT, 28.0f,
            DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, tfTitle_);
    }

    // Device-independent icon geometries created ONCE (previously rebuilt on every frame)
    void CreateIconGeometries() {
        auto makeArc = [&](float sx, float sy, float ex, float ey, D2D1_SWEEP_DIRECTION dir, ComPtr<ID2D1PathGeometry>& out) {
            if (FAILED(d2dFactory_->CreatePathGeometry(&out))) return;
            ComPtr<ID2D1GeometrySink> sink;
            if (FAILED(out->Open(&sink))) { out.Reset(); return; }
            sink->BeginFigure(D2D1::Point2F(sx, sy), D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(ex, ey), D2D1::SizeF(5.8f, 5.8f), 0.0f, dir, D2D1_ARC_SIZE_LARGE));
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
        };
        makeArc(-4.8f, -2.5f, -2.5f, 5.2f, D2D1_SWEEP_DIRECTION_CLOCKWISE, rotLeftGeo_);
        makeArc(4.8f, -2.5f, 2.5f, 5.2f, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, rotRightGeo_);
    }

    void DrawCachedGeometry(ID2D1Geometry* g, float cx, float cy, float sw) {
        if (!g) return;
        rt_->SetTransform(D2D1::Matrix3x2F::Translation(cx, cy));
        rt_->DrawGeometry(g, brush_.Get(), sw);
        rt_->SetTransform(D2D1::Matrix3x2F::Identity());
    }

    // Animation timer only runs while something is actually animating (0% CPU when idle)
    void KickAnim() {
        if (!animTimerOn_ && hwnd_) {
            SetTimer(hwnd_, TIMER_HUD_FADE, 15, nullptr);
            animTimerOn_ = true;
        }
    }

    float PhysZoom() const { return zoom_ * dpi_ / 96.0f; }     // real screen-pixel zoom (HiDPI aware)
    float OneToOneZoom() const { return 96.0f / dpi_; }        // zoom_ value for a true 1:1 pixel view

    bool EnsureDeviceResources() {
        if (rt_) return true;
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        D2D1_SIZE_U size = D2D1::SizeU((UINT)(std::max)(1L, rc.right - rc.left), (UINT)(std::max)(1L, rc.bottom - rc.top));
        D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties();
        rtProps.dpiX = dpi_;
        rtProps.dpiY = dpi_;
        D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(hwnd_, size, D2D1_PRESENT_OPTIONS_NONE);
        if (FAILED(d2dFactory_->CreateHwndRenderTarget(rtProps, hwndProps, &rt_))) return false;
        rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        rt_.As(&dc_); // Direct2D 1.1 context for high-quality cubic downscaling
        rt_->CreateSolidColorBrush(Palette::TextPrimary(), &brush_);
        CreateCheckerBrush();
        {
            D2D1_GRADIENT_STOP stops[2] = {
                { 0.0f, D2D1::ColorF(0.063f, 0.063f, 0.063f, 0.80f) },
                { 1.0f, D2D1::ColorF(0.063f, 0.063f, 0.063f, 0.00f) }
            };
            ComPtr<ID2D1GradientStopCollection> stopCol;
            if (SUCCEEDED(rt_->CreateGradientStopCollection(stops, 2, &stopCol))) {
                rt_->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, SCRIM_HEIGHT)),
                    stopCol.Get(), &scrimBrush_);
            }
        }
        UploadCurrentImageBitmaps();
        if (fitMode_) ResetViewFit();
        RequestVisibleThumbnails();
        return true;
    }

    void CreateCheckerBrush() {
        checkerBrush_.Reset();
        if (!rt_) return;
        const UINT sz = 16;
        std::vector<uint8_t> px(sz * sz * 4);
        for (UINT y = 0; y < sz; ++y) {
            for (UINT x = 0; x < sz; ++x) {
                bool dark = ((x / 8) + (y / 8)) % 2 == 0;
                uint8_t v = dark ? 28 : 40; // Pure neutral #1C1C1C / #282828
                size_t i = ((size_t)y * sz + x) * 4;
                px[i + 0] = v; px[i + 1] = v; px[i + 2] = v; px[i + 3] = 255;
            }
        }
        ComPtr<ID2D1Bitmap> bmp;
        D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (SUCCEEDED(rt_->CreateBitmap(D2D1::SizeU(sz, sz), px.data(), sz * 4, bp, &bmp))) {
            D2D1_BITMAP_BRUSH_PROPERTIES bbp = D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_WRAP, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            rt_->CreateBitmapBrush(bmp.Get(), bbp, &checkerBrush_);
        }
    }

    void ReleaseDeviceResources() {
        frameBitmaps_.clear();
        kept_ = {};
        ClearThumbCache();
        checkerBrush_.Reset();
        scrimBrush_.Reset();
        brush_.Reset();
        dc_.Reset();
        rt_.Reset();
    }

    void ClearThumbCache() {
        thumbBitmaps_.clear();
        thumbLru_.clear();
        thumbLoadedSet_.clear();
    }

    void UploadCurrentImageBitmaps() {
        frameBitmaps_.clear();
        if (!rt_ || image_.frames.empty()) return;

        // Self-heal: if device target was recreated (e.g. DPI/monitor/maximize) after CPU pixels were freed, re-decode on demand
        if (image_.frames[0].pixels.empty() && !image_.path.empty()) {
            EnsureWicFactory();
            LoadedImage reloaded;
            if (wicFactory_ && LoadImageFile(wicFactory_.Get(), image_.path, reloaded, DisplayLoadOptions())) {
                image_ = std::move(reloaded);
                jpegRequested_ = fullResRequested_ = false; // zooming in will fetch the full resolution again
            }
        }

        D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        const UINT maxSz = rt_->GetMaximumBitmapSize();
        for (auto& f : image_.frames) {
            if (f.pixels.empty()) continue;
            const uint8_t* data = f.pixels.data();
            UINT w = f.width, h = f.height;
            RawBuffer scaled;
            // Images larger than the GPU texture limit (e.g. panoramas > 16384 px) are downscaled for display only
            if (w > maxSz || h > maxSz) {
                EnsureWicFactory();
                double s = (std::min)((double)maxSz / w, (double)maxSz / h);
                UINT nw = (std::max)(1u, (UINT)(w * s));
                UINT nh = (std::max)(1u, (UINT)(h * s));
                ComPtr<IWICBitmap> srcBmp;
                ComPtr<IWICBitmapScaler> scaler;
                if (SUCCEEDED(wicFactory_->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppPBGRA, w * 4, (UINT)f.pixels.size(), f.pixels.data(), &srcBmp)) &&
                    SUCCEEDED(wicFactory_->CreateBitmapScaler(&scaler)) &&
                    SUCCEEDED(scaler->Initialize(srcBmp.Get(), nw, nh, WICBitmapInterpolationModeFant)) &&
                    scaled.allocate((size_t)nw * nh * 4)) {
                    if (SUCCEEDED(scaler->CopyPixels(nullptr, nw * 4, (UINT)scaled.size(), scaled.data()))) {
                        data = scaled.data();
                        w = nw;
                        h = nh;
                    }
                }
            }
            ComPtr<ID2D1Bitmap> bmp;
            if (SUCCEEDED(rt_->CreateBitmap(D2D1::SizeU(w, h), data, w * 4, bp, &bmp))) {
                frameBitmaps_.push_back(bmp);
            }
            // Free CPU pixels right after GPU upload (also for GIF frames) -> RAM stays minimal.
            // Save / crop / copy re-decode from disk on demand.
            f.pixels.clear();
        }
    }

    float GetViewportBottomMargin() const {
        if (settings_.showThumbnails && !cropMode_ && folderFiles_.size() > 1) {
            return STRIP_HEIGHT;
        }
        return 0.0f;
    }

    D2D1_SIZE_F GetClientDips() const {
        if (rt_) return rt_->GetSize();
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        return D2D1::SizeF((rc.right - rc.left) * 96.0f / dpi_, (rc.bottom - rc.top) * 96.0f / dpi_);
    }

    void GetDisplayedImageSize(float& w, float& h) const {
        if (image_.width == 0 || image_.height == 0) { w = h = 0; return; }
        int rot = ((rotationSteps_ % 4) + 4) % 4;
        if (rot % 2 == 1) {
            w = (float)image_.height;
            h = (float)image_.width;
        } else {
            w = (float)image_.width;
            h = (float)image_.height;
        }
    }

    D2D1_RECT_F GetViewportRect() const {
        D2D1_SIZE_F sz = GetClientDips();
        float top = cropMode_ ? 40.0f : 0.0f; // Full edge-to-edge height from y=0 in normal view!
        float bottom = sz.height - GetViewportBottomMargin();
        if (cropMode_) bottom -= 74.0f;
        return D2D1::RectF(0.0f, top, sz.width, (std::max)(top + 100.0f, bottom));
    }

    float ComputeFitZoom() const {
        float iw = 0, ih = 0;
        GetDisplayedImageSize(iw, ih);
        if (iw <= 0 || ih <= 0) return 1.0f;
        D2D1_RECT_F vp = GetViewportRect();
        float pad = cropMode_ ? 34.0f : 0.0f;
        float availW = (std::max)(64.0f, (vp.right - vp.left) - pad * 2.0f);
        float availH = (std::max)(64.0f, (vp.bottom - vp.top) - pad * 2.0f);
        float z = (std::min)(availW / iw, availH / ih);
        if (!cropMode_ && z > OneToOneZoom()) z = OneToOneZoom(); // never upscale small images beyond real 1:1 pixels
        return std::clamp(z, 0.02f, 32.0f);
    }

    void ResetViewFit() {
        zoomAnimActive_ = false;
        fitMode_ = true;
        zoom_ = ComputeFitZoom();
        panX_ = 0.0f;
        panY_ = 0.0f;
    }

    void GetImageScreenRect(D2D1_RECT_F& outRect) const {
        float iw = 0, ih = 0;
        GetDisplayedImageSize(iw, ih);
        D2D1_RECT_F vp = GetViewportRect();
        float cx = (vp.left + vp.right) * 0.5f + panX_;
        float cy = (vp.top + vp.bottom) * 0.5f + panY_;
        float sw = iw * zoom_;
        float sh = ih * zoom_;
        outRect = D2D1::RectF(cx - sw * 0.5f, cy - sh * 0.5f, cx + sw * 0.5f, cy + sh * 0.5f);
    }

    // Fast non-blocking open: loads target image immediately, scans sibling folder files asynchronously!
    void OpenPathFast(const std::wstring& path, bool deferGpuUpload = false) {
        navDir_ = 0; // no prefetching until the user actually browses
        stripContext_ = StripContext::Opened; // a video opened directly starts without the strip
        std::error_code ec;
        std::wstring cleanPath = path;
        if (cleanPath.size() >= 2 && cleanPath.front() == L'"' && cleanPath.back() == L'"') {
            cleanPath = cleanPath.substr(1, cleanPath.size() - 2);
        }
        std::filesystem::path p(cleanPath);
        if (std::filesystem::is_directory(p, ec)) {
            ++folderScanGen_; // a scan still running for a previously opened file must not overwrite this folder
            auto files = ListMedia(cleanPath);
            if (files.empty()) {
                ShowToast(L"En esta carpeta no hay fotos, vídeos ni audios");
                return;
            }
            TakeFolder(std::move(files), L"");
            SetupThumbnailsForFolder();
            LoadCurrentIndex(deferGpuUpload);
            return;
        }

        // Put only this file first so decode + first render happens with ZERO folder scan latency!
        folderFiles_.clear();
        folderFiles_.push_back(cleanPath);
        currentIndex_ = 0;
        twins_ = {};
        ClearThumbCache();
        LoadCurrentIndex(deferGpuUpload);

        StartAsyncFolderScan(cleanPath);
    }

    // The files of a folder become the list, with `current` as the one being seen (nothing: the first one). Each photo is
    // there once if the user wants RAW and JPG together
    void TakeFolder(std::vector<std::wstring> files, const std::wstring& current) {
        twins_.Find(files, [](const std::wstring& f) { return IsSupportedImageExtension(PathFindExtensionW(f.c_str())); });
        if (settings_.joinPairs) twins_.Join(files, current);
        currentIndex_ = 0;
        if (!current.empty()) {
            bool found = false;
            currentIndex_ = FindPathIndex(files, current, found);
            if (!found) {
                // Opened file not in listing (a hidden one, for example): keep it, in natural order
                auto it = std::lower_bound(files.begin(), files.end(), current, [](const std::wstring& a, const std::wstring& b) {
                    return StrCmpLogicalW(a.c_str(), b.c_str()) < 0;
                });
                currentIndex_ = (size_t)(it - files.begin());
                files.insert(it, current);
            }
        }
        folderFiles_ = std::move(files);
    }

    // The files that are not in the list because the one shown stands for them
    std::vector<std::wstring> HiddenBehind(const std::wstring& path) const {
        return settings_.joinPairs ? twins_.Others(path) : std::vector<std::wstring>();
    }

    void StartAsyncFolderScan(const std::wstring& cleanPath) {
        uint64_t scanGen = ++folderScanGen_;
        HWND targetHwnd = hwnd_;
        if (folderScanThread_.joinable()) folderScanThread_.join();
        folderScanThread_ = std::thread([this, cleanPath, scanGen, targetHwnd]() {
            auto files = ListMedia(cleanPath);
            {
                std::lock_guard<std::mutex> lk(folderScanMtx_);
                if (scanGen != folderScanGen_) return;
                pendingFolderFiles_ = std::move(files);
                pendingFolderTarget_ = cleanPath;
                pendingFolderGen_ = scanGen;
            }
            if (targetHwnd) PostMessageW(targetHwnd, WM_APP_FOLDER_READY, 0, 0);
        });
    }

    void OnFolderScanReady() {
        std::vector<std::wstring> files;
        std::wstring target;
        {
            std::lock_guard<std::mutex> lk(folderScanMtx_);
            if (pendingFolderGen_ != folderScanGen_) return;
            files = std::move(pendingFolderFiles_);
            target = pendingFolderTarget_;
        }
        if (files.empty()) return;

        TakeFolder(std::move(files), target);
        if (fitMode_) ResetViewFit(); // Adjust gently if thumbnail strip appeared
        UpdateWindowTitle();
        SetupThumbnailsForFolder();
        if (VideoActive()) video_->Layout(); // "3 / 12", prev/next buttons and the strip below the video
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void SetupThumbnailsForFolder() {
        ClearThumbCache();
        thumbScrollX_ = 0.0f;
        thumbWorker_.ResetFolder(folderFiles_);
        CenterThumbStripOnCurrent();
        RequestVisibleThumbnails();
    }

    void LoadCurrentIndex(bool deferGpuUpload = false) {
        KillTimer(hwnd_, TIMER_ANIM_GIF);
        const bool turned = rotationSteps_ != 0 || flipH_;
        cropMode_ = false;
        rotationSteps_ = 0;
        flipH_ = false;
        currentFrame_ = 0;
        jpegRequested_ = fullResRequested_ = false;
        fullRes_.Cancel();
        StopWaiting();
        loadFailed_ = false;
        loadErrorText_.clear();
        errorAction_ = ToolAction::None;

        if (folderFiles_.empty() || currentIndex_ >= folderFiles_.size()) {
            image_ = LoadedImage{};
            kept_ = {};
            frameBitmaps_.clear();
            infoSections_.clear();
            SetWindowTextW(hwnd_, L"Pachiri");
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }

        const std::wstring filePath = folderFiles_[currentIndex_];
        // From a RAW to its JPG and back, to compare them: same place and zoom, and at full size at once
        const bool sameShot = !image_.frames.empty() && !frameBitmaps_.empty() && !SamePathI(filePath, image_.path) && twins_.Same(filePath, image_.path);
        float oldW = 0, oldH = 0;
        GetDisplayedImageSize(oldW, oldH);
        KeptImage ready = std::exchange(kept_, {});
        if (sameShot && !image_.isPreview) {
            kept_.image = std::move(image_);
            kept_.bitmaps = std::move(frameBitmaps_);
            image_ = LoadedImage{};
            frameBitmaps_.clear();
        }
        if (IsPlayedFile(filePath)) {
            LoadVideoCurrent(filePath);
            return;
        }
        // Back to photos: the video player is destroyed completely (no memory or CPU left behind)
        CloseVideo();
        stripContext_ = StripContext::Photo;
        SyncThumbWorker();

        const LoadOptions opts = DisplayLoadOptions();
        LoadedImage loaded;
        const bool kept = sameShot && !ready.bitmaps.empty() && SamePathI(ready.image.path, filePath);
        // Use the background-prefetched decode if available (instant navigation)
        bool ok = kept || prefetcher_.TryTake(filePath, opts, loaded);
        if (!ok && pachiri_cloud::IsAway(filePath)) {
            // It is in the cloud, or in the phone: it can take a while, and the window does not wait for it
            image_ = LoadedImage{};
            image_.path = filePath;
            frameBitmaps_.clear();
            infoSections_.clear();
            awayPlace_ = pachiri_cloud::Place(filePath);
            away_.Start(hwnd_, WM_APP_AWAY_READY, filePath, opts);
            SetTimer(hwnd_, TIMER_AWAY, 200, nullptr);
            FinishLoading(deferGpuUpload);
            return;
        }
        if (!ok) {
            EnsureWicFactory();
            ok = wicFactory_ && LoadImageFile(wicFactory_.Get(), filePath, loaded, opts);
        }

        if (kept) {
            image_ = std::move(ready.image);
            frameBitmaps_ = std::move(ready.bitmaps);
        } else if (ok) {
            image_ = std::move(loaded);
            if (!deferGpuUpload) {
                // (Bug fix) previously uploaded twice + re-decoded from disk when the render target was new
                if (rt_) UploadCurrentImageBitmaps();
                else EnsureDeviceResources();
            }
        } else {
            ShowFailure(filePath, loaded);
        }

        PrefetchNextPhoto(opts);
        if (ok && sameShot && !turned) KeepView(oldW);
        else ResetViewFit();
        FinishLoading(deferGpuUpload);
    }

    // Never keep showing the PREVIOUS photo: the index already points to this file, so
    // Supr / Ctrl+S would act on a file you are not seeing. Show an explicit error instead.
    void ShowFailure(const std::wstring& filePath, const LoadedImage& failed) {
        loadFailed_ = true;
        loadErrorText_ = failed.error.empty() ? L"No se pudo abrir la imagen" : failed.error;
        errorProduct_ = failed.storeProduct;
        errorAction_ = !failed.storeProduct.empty() ? ToolAction::GetExtension : failed.unreadable ? ToolAction::Retry : ToolAction::None;
        image_ = LoadedImage{};
        image_.path = filePath;
        frameBitmaps_.clear();
        infoSections_.clear();
    }

    // What comes after loading a photo, or after starting to wait for it
    void FinishLoading(bool deferGpuUpload) {
        UpdateWindowTitle();

        if (image_.isAnimated && !image_.frames.empty() && !minimized_) {
            SetTimer(hwnd_, TIMER_ANIM_GIF, image_.frames[0].delayMs, nullptr);
        }

        CenterThumbStripOnCurrent();
        RequestVisibleThumbnails();
        RefreshDetailsIfVisible();
        KickAnim();
        if (!deferGpuUpload) {
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }

    void StopWaiting() {
        if (!away_.Waiting()) return;
        away_.Cancel();
        KillTimer(hwnd_, TIMER_AWAY);
    }

    // The photo that was in the cloud, or in the phone, is here. Or it is not coming
    void OnAwayReady() {
        LoadedImage loaded;
        bool ok = false;
        if (!away_.Take(loaded, ok)) return; // of a photo that is not the one on screen any more
        KillTimer(hwnd_, TIMER_AWAY);
        const std::wstring path = loaded.path;
        if (ok) {
            image_ = std::move(loaded);
            if (rt_) UploadCurrentImageBitmaps();
            else EnsureDeviceResources();
            InvalidateThumbnailAt(currentIndex_); // now there is a file to make it from
        } else {
            ShowFailure(path, loaded);
        }
        ResetViewFit();
        FinishLoading(false);
    }

    // After installing what was missing in the Store, and coming back to this window
    void RetryIfFixed() {
        if (!loadFailed_ || errorProduct_.empty() || image_.path.empty()) return;
        const auto missing = pachiri_codecs::Missing(image_.path);
        if (missing.empty() || missing.front()->product != errorProduct_) LoadCurrentIndex();
    }

    // Prefetch the next image in the direction the user is browsing (videos are never decoded ahead, and the photos that
    // are not in this PC are not brought until they are wanted)
    void PrefetchNextPhoto(const LoadOptions& opts) {
        if (navDir_ == 0 || folderFiles_.size() <= 1) return;
        size_t n = folderFiles_.size();
        const std::wstring& next = folderFiles_[(currentIndex_ + n + (size_t)(navDir_ > 0 ? 1 : n - 1)) % n];
        if (!IsPlayedFile(next) && !pachiri_cloud::IsAway(next)) prefetcher_.Request(next, opts);
    }

    bool VideoActive() const { return video_ && video_->IsActive(); }

    void CloseVideo() {
        if (video_ && video_->IsActive()) {
            video_->Close();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }

    pachiri_video::VideoMode::Host MakeVideoHost() {
        pachiri_video::VideoMode::Host h;
        // Navigation and closing are posted: they may destroy the very control that was clicked
        h.navigate = [this](int d) { PostMessageW(hwnd_, WM_APP_VIDEO_NAV, (WPARAM)(d > 0 ? 1 : 0), 0); };
        h.fileCount = [this]() { return (int)folderFiles_.size(); };
        h.indexText = [this]() {
            return folderFiles_.size() > 1
                ? std::to_wstring(currentIndex_ + 1) + L" / " + std::to_wstring(folderFiles_.size())
                : std::wstring();
        };
        h.toggleFullscreen = [this]() { ToggleFullscreen(); };
        h.isFullscreen = [this]() { return fullscreen_; };
        h.minimize = [this]() { ShowWindow(hwnd_, SW_MINIMIZE); };
        h.toggleMaximize = [this]() { ExecuteAction(ToolAction::WinMaximize); };
        h.isMaximized = [this]() { return IsZoomed(hwnd_) != FALSE; };
        h.close = [this]() { PostMessageW(hwnd_, WM_CLOSE, 0, 0); };
        h.frameHitTest = [this](POINT pc) { return VideoFrameHitTest(pc); };
        h.volumeChanged = [this](double v, bool muted) {
            settings_.videoVolume = (int)std::lround(std::clamp(v, 0.0, 100.0));
            settings_.videoMuted = muted;
        };
        h.revealInExplorer = [this]() { RevealInExplorer(); };
        h.bottomInset = [this]() { return VideoStripVisible() ? (int)std::lround(STRIP_HEIGHT * dpi_ / 96.0f) : 0; };
        h.thumbnailsOn = [this]() { return videoStrip_; };
        h.toggleThumbnails = [this]() { ToggleThumbnails(); };
        return h;
    }

    // Same frame behaviour as the photo view (WM_NCHITTEST), for clicks that land on the video controls
    int VideoFrameHitTest(POINT pt) const {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        int w = rc.right - rc.left;
        int h = rc.bottom - rc.top;
        if (fullscreen_) return HTCLIENT;
        if (!IsZoomed(hwnd_)) {
            int border = (int)(6.0f * dpi_ / 96.0f);
            bool left = pt.x < border, right = pt.x >= w - border;
            bool top = pt.y < border, bottom = pt.y >= h - border;
            if (top && left)     return HTTOPLEFT;
            if (top && right)    return HTTOPRIGHT;
            if (bottom && left)  return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left)            return HTLEFT;
            if (right)           return HTRIGHT;
            if (top)             return HTTOP;
            if (bottom)          return HTBOTTOM;
        }
        float dx = pt.x * 96.0f / dpi_;
        float dy = pt.y * 96.0f / dpi_;
        float clientW = w * 96.0f / dpi_;
        if (dy < TOPBAR_HEIGHT && dx < clientW - WINBTN_W * 3.0f) return HTCAPTION;
        return HTCLIENT;
    }

    void LoadVideoCurrent(const std::wstring& filePath, double startAt = 0.0) {
        image_ = LoadedImage{};
        image_.path = filePath;
        kept_ = {};
        frameBitmaps_.clear();
        infoSections_.clear();
        if (!video_) video_ = std::make_unique<pachiri_video::VideoMode>(MakeVideoHost());
        // Strip under the video: hidden if the video was opened directly, as in the photos if you come from a
        // photo, unchanged from one video to the next
        if (stripContext_ == StripContext::Photo) videoStrip_ = settings_.showThumbnails;
        else if (stripContext_ == StripContext::Opened) videoStrip_ = false;
        stripContext_ = StripContext::Video;
        std::wstring err;
        if (!video_->Open(hwnd_, filePath, dpi_, settings_.videoVolume, settings_.videoMuted, err, startAt)) {
            video_->Close();
            loadFailed_ = true;
            loadErrorText_ = err.empty() ? L"No se pudo abrir" : err;
        }
        SyncThumbWorker();
        PrefetchNextPhoto(DisplayLoadOptions());
        UpdateWindowTitle();
        CenterThumbStripOnCurrent();
        RequestVisibleThumbnails();
        KickAnim();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void BuildInfoLayouts() {
        infoLayouts_.clear();
        if (!EnsureTextFormats()) return;
        float contentH = 8.0f;
        for (size_t s = 0; s < infoSections_.size(); ++s) {
            InfoSecLayout ms;
            ms.title = infoSections_[s].title;
            if (s > 0) contentH += 10.0f;
            contentH += 22.0f;
            for (const auto& r : infoSections_[s].rows) {
                InfoRowLayout mr;
                mr.label = r.label;
                if (SUCCEEDED(dwriteFactory_->CreateTextLayout(
                    r.value.c_str(), (UINT32)r.value.size(), tfSmallLeft_.Get(), INFO_VAL_W, 200.0f, &mr.valLayout))) {
                    DWRITE_TEXT_METRICS tm{};
                    mr.valLayout->GetMetrics(&tm);
                    mr.height = (std::max)(18.0f, std::ceil(tm.height) + 4.0f);
                }
                contentH += mr.height + 2.0f;
                ms.rows.push_back(std::move(mr));
            }
            infoLayouts_.push_back(std::move(ms));
        }
        infoContentH_ = contentH + 10.0f;
    }

    void RefreshDetailsIfVisible() {
        infoScrollY_ = 0.0f;
        if (!settings_.showInfo || image_.path.empty() || image_.frames.empty()) {
            infoSections_.clear();
            return;
        }
        float iw = 0, ih = 0;
        GetDisplayedImageSize(iw, ih);
        infoSections_ = LoadImageDetails(image_, (UINT)iw, (UINT)ih);
        BuildInfoLayouts();
    }

    void CopyDetailsToClipboard() {
        if (infoSections_.empty()) return;
        std::wstring text = SerializeDetailsToText(infoSections_);
        size_t bytes = (text.size() + 1) * sizeof(wchar_t);
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!hMem) return;
        void* ptr = GlobalLock(hMem);
        memcpy(ptr, text.c_str(), bytes);
        GlobalUnlock(hMem);
        if (OpenClipboard(hwnd_)) {
            EmptyClipboard();
            SetClipboardData(CF_UNICODETEXT, hMem);
            CloseClipboard();
            ShowToast(L"Detalles copiados al portapapeles");
        } else {
            GlobalFree(hMem);
        }
    }

    // "NEF", to be shown
    static std::wstring UpperExt(const std::wstring& path) {
        const std::string e = pachiri_raw::LowerExtension(path);
        std::wstring t;
        for (size_t i = 1; i < e.size(); ++i) t += (wchar_t)towupper((wchar_t)e[i]);
        return t == L"JPEG" ? L"JPG" : t;
    }

    std::wstring BuildTopHeaderText() const {
        if (image_.path.empty()) return L"Pachiri";
        std::wstring name = std::filesystem::path(image_.path).filename().wstring();
        for (const std::wstring& f : HiddenBehind(image_.path)) name += L" + " + UpperExt(f);
        if (image_.frames.empty()) {
            std::wstring t = name;
            if (folderFiles_.size() > 1) t += L"   ·   " + std::to_wstring(currentIndex_ + 1) + L" / " + std::to_wstring(folderFiles_.size());
            return t;
        }
        float iw = 0, ih = 0;
        GetDisplayedImageSize(iw, ih);
        std::wstringstream ss;
        ss << name
           << L"   ·   " << (int)iw << L" × " << (int)ih
           << L"   ·   " << (int)std::lround(PhysZoom() * 100.0f) << L"%";
        if (folderFiles_.size() > 1) {
            ss << L"   ·   " << (currentIndex_ + 1) << L" / " << folderFiles_.size();
        }
        if (rotationSteps_ != 0 || flipH_) {
            ss << L"   *";
        }
        return ss.str();
    }

    void UpdateWindowTitle() {
        if (image_.path.empty()) {
            SetWindowTextW(hwnd_, L"Pachiri");
            return;
        }
        std::filesystem::path p(image_.path);
        SetWindowTextW(hwnd_, (p.filename().wstring() + L" — Pachiri").c_str());
    }

    void Navigate(int delta) {
        if (folderFiles_.size() <= 1) return;
        navDir_ = (delta > 0) ? 1 : -1;
        int n = (int)folderFiles_.size();
        int next = ((int)currentIndex_ + delta) % n;
        if (next < 0) next += n;
        currentIndex_ = (size_t)next;
        LoadCurrentIndex();
    }

    void ApplyZoomAt(float newZoom, float anchorX, float anchorY) {
        D2D1_RECT_F vp = GetViewportRect();
        float cx = (vp.left + vp.right) * 0.5f + panX_;
        float cy = (vp.top + vp.bottom) * 0.5f + panY_;
        float oldZoom = zoom_;
        if (oldZoom <= 0.0f || std::fabs(newZoom - oldZoom) < 1e-6f) return;
        float ratio = newZoom / oldZoom;
        panX_ = (anchorX - cx) * (1.0f - ratio) + panX_;
        panY_ = (anchorY - cy) * (1.0f - ratio) + panY_;
        zoom_ = newZoom;
        ClampPan();
    }

    // Smooth animated zoom (accumulates fast wheel notches; anchor point stays under the cursor)
    void ZoomBy(float factor, float anchorX, float anchorY) {
        if (image_.frames.empty()) return;
        float base = zoomAnimActive_ ? zoomTarget_ : zoom_;
        float target = std::clamp(base * factor, 0.03f, 32.0f);
        if (!zoomAnimActive_ && std::fabs(target - zoom_) < 1e-5f) return;
        zoomTarget_ = target;
        zoomAnchorX_ = anchorX;
        zoomAnchorY_ = anchorY;
        zoomAnimActive_ = true;
        fitMode_ = false;
        KickAnim();
    }

    void SetZoom100() {
        if (image_.frames.empty()) return;
        zoomAnimActive_ = false;
        if (std::fabs(zoom_ - OneToOneZoom()) < 0.01f * OneToOneZoom() && !fitMode_) {
            ResetViewFit();
        } else {
            fitMode_ = false;
            zoom_ = OneToOneZoom();
            panX_ = 0.0f;
            panY_ = 0.0f;
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void ClampPan() {
        if (image_.frames.empty()) return;
        float iw = 0, ih = 0;
        GetDisplayedImageSize(iw, ih);
        D2D1_RECT_F vp = GetViewportRect();
        float vpW = vp.right - vp.left;
        float vpH = vp.bottom - vp.top;
        float sw = iw * zoom_;
        float sh = ih * zoom_;
        float maxPanX = (std::max)(0.0f, (sw - vpW) * 0.5f + 40.0f);
        float maxPanY = (std::max)(0.0f, (sh - vpH) * 0.5f + 40.0f);
        // Half a pixel of margin: a fitted image can come out a hair bigger than the viewport, and it must not move
        if (sw <= vpW + 0.5f) panX_ = 0.0f; else panX_ = std::clamp(panX_, -maxPanX, maxPanX);
        if (sh <= vpH + 0.5f) panY_ = 0.0f; else panY_ = std::clamp(panY_, -maxPanY, maxPanY);
    }

    void RotateBy(int deltaSteps) {
        if (image_.frames.empty()) return;
        if (cropMode_) ExitCropMode();
        rotationSteps_ = ((rotationSteps_ + deltaSteps) % 4 + 4) % 4;
        ResetViewFit();
        RefreshDetailsIfVisible();
        InvalidateRect(hwnd_, nullptr, FALSE);
        ShowToast(deltaSteps > 0 ? L"Rotado +90° (Ctrl+S para guardar)" : L"Rotado -90° (Ctrl+S para guardar)");
    }

    void ToggleFlipH() {
        if (image_.frames.empty()) return;
        if (cropMode_) ExitCropMode();
        flipH_ = !flipH_;
        ShowToast(L"Volteado horizontalmente (Ctrl+S para guardar)");
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    enum class OverwriteChoice { Overwrite, Copy, Cancel };

    // Asks before an overwrite that would lose something (quality, 16 bits, pages, HDR...)
    OverwriteChoice ConfirmOverwrite(const std::wstring& lossText) {
        using PFN_TaskDialogIndirect = HRESULT(WINAPI*)(const TASKDIALOGCONFIG*, int*, int*, BOOL*);
        HMODULE comctl = LoadLibraryW(L"comctl32.dll");
        auto taskDialog = comctl ? reinterpret_cast<PFN_TaskDialogIndirect>(GetProcAddress(comctl, "TaskDialogIndirect")) : nullptr;
        OverwriteChoice choice = OverwriteChoice::Cancel;
        if (taskDialog) {
            TASKDIALOG_BUTTON btns[] = {
                { 100, L"Guardar como copia\nEl original se queda como está" },
                { 101, L"Sobrescribir igualmente" },
            };
            TASKDIALOGCONFIG cfg{};
            cfg.cbSize = sizeof(cfg);
            cfg.hwndParent = hwnd_;
            cfg.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
            cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
            cfg.pszWindowTitle = L"Pachiri";
            cfg.pszMainIcon = TD_WARNING_ICON;
            cfg.pszMainInstruction = L"¿Sobrescribir el archivo original?";
            cfg.pszContent = lossText.c_str();
            cfg.pButtons = btns;
            cfg.cButtons = 2;
            cfg.nDefaultButton = 100;
            int pressed = IDCANCEL;
            if (SUCCEEDED(taskDialog(&cfg, &pressed, nullptr, nullptr))) {
                choice = (pressed == 101) ? OverwriteChoice::Overwrite
                       : (pressed == 100) ? OverwriteChoice::Copy : OverwriteChoice::Cancel;
            }
        } else {
            std::wstring msg = L"¿Sobrescribir el archivo original?\n\n" + lossText +
                               L"\n\nSí = sobrescribir   ·   No = guardar como copia";
            int r = MessageBoxW(hwnd_, msg.c_str(), L"Pachiri", MB_YESNOCANCEL | MB_ICONWARNING | MB_DEFBUTTON2);
            choice = (r == IDYES) ? OverwriteChoice::Overwrite : (r == IDNO) ? OverwriteChoice::Copy : OverwriteChoice::Cancel;
        }
        if (comctl) FreeLibrary(comctl);
        return choice;
    }

    // Single save path for Ctrl+S, Ctrl+Shift+S, the "Guardar" button and the crop bar.
    // Returns true when something was saved.
    bool DoSave(bool overwrite, bool withCrop) {
        if (image_.frames.empty() || image_.path.empty()) return false;
        EnsureWicFactory();

        WICRect rc{ 0, 0, 0, 0 };
        if (withCrop) {
            float iw = 0, ih = 0;
            GetDisplayedImageSize(iw, ih);
            rc.X = (INT)std::lround(cropRect_.left);
            rc.Y = (INT)std::lround(cropRect_.top);
            rc.Width = (std::max)(1, (INT)std::lround(cropRect_.right - cropRect_.left));
            rc.Height = (std::max)(1, (INT)std::lround(cropRect_.bottom - cropRect_.top));
            if (rc.X <= 0 && rc.Y <= 0 && rc.Width >= (INT)iw && rc.Height >= (INT)ih) rc = WICRect{ 0, 0, 0, 0 }; // whole image
        }
        const bool hasCrop = rc.Width > 0 && rc.Height > 0;
        if (!hasCrop && rotationSteps_ == 0 && !flipH_) {
            ShowToast(L"No hay cambios que guardar");
            return false;
        }

        SaveAnalysis an = AnalyzeSave(image_, hasCrop);
        if (overwrite && !an.format.onlyCopy && !an.lossText.empty()) {
            OverwriteChoice c = ConfirmOverwrite(an.lossText);
            if (c == OverwriteChoice::Cancel) return false;
            if (c == OverwriteChoice::Copy) overwrite = false;
        }

        if (image_.raw && (image_.developed || !image_.jpegIsFull)) SayWait(L"Revelando el RAW…");
        SaveResult sr = SaveImageEdit(wicFactory_.Get(), image_, currentFrame_, rotationSteps_, flipH_, rc, overwrite);
        if (!sr.ok) {
            ShowToast(sr.errorMsg);
            return false;
        }

        std::filesystem::path sp(sr.savedPath);
        if (overwrite && !an.format.onlyCopy) {
            rotationSteps_ = 0;
            flipH_ = false;
            InvalidateThumbnailAt(currentIndex_);
            LoadCurrentIndex();
            ShowToast(sr.unchanged ? L"No había cambios que guardar"
                    : sr.lossless ? L"Guardado sin perder calidad"
                    : L"Cambios guardados en el archivo original");
        } else {
            RefreshFolderKeepingCurrent(sr.savedPath, false);
            const wchar_t* what = image_.raw ? L"El RAW no se toca: guardado como "
                                : an.format.onlyCopy ? L"Este formato no se puede reescribir: guardado como " : L"Copia guardada: ";
            ShowToast(what + sp.filename().wstring());
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    }

    void SaveCurrentTransform(bool overwrite) {
        if (cropMode_) return;
        DoSave(overwrite, false);
    }

    void EnterCropMode() {
        if (image_.frames.empty()) return;
        cropMode_ = true;
        cropAspect_ = 0.0f;
        cropDragging_ = CropHandle::None;
        ResetViewFit();

        float iw = 0, ih = 0;
        GetDisplayedImageSize(iw, ih);
        float marginX = iw * 0.08f;
        float marginY = ih * 0.08f;
        cropRect_ = D2D1::RectF(marginX, marginY, iw - marginX, ih - marginY);
        KickAnim();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void ExitCropMode() {
        if (!cropMode_) return;
        cropMode_ = false;
        cropDragging_ = CropHandle::None;
        ResetViewFit();
        KickAnim();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void SetCropAspect(float aspect) {
        cropAspect_ = aspect;
        if (aspect <= 0.0f) {
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        float iw = 0, ih = 0;
        GetDisplayedImageSize(iw, ih);
        float cx = (cropRect_.left + cropRect_.right) * 0.5f;
        float cy = (cropRect_.top + cropRect_.bottom) * 0.5f;
        float w = cropRect_.right - cropRect_.left;
        float h = w / aspect;
        if (h > ih) { h = ih; w = h * aspect; }
        if (w > iw) { w = iw; h = w / aspect; }
        float l = std::clamp(cx - w * 0.5f, 0.0f, iw - w);
        float t = std::clamp(cy - h * 0.5f, 0.0f, ih - h);
        cropRect_ = D2D1::RectF(l, t, l + w, t + h);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void ApplyCrop(bool overwriteOriginal) {
        if (!cropMode_ || image_.frames.empty()) return;
        cropDragging_ = CropHandle::None;
        // Cancelled or failed: stay in crop mode with the same selection
        if (DoSave(overwriteOriginal, true)) {
            cropMode_ = false;
            ResetViewFit();
        }
        KickAnim();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void RefreshFolderKeepingCurrent(const std::wstring& newFile, bool jumpToNew) {
        std::wstring target = jumpToNew ? newFile : (currentIndex_ < folderFiles_.size() ? folderFiles_[currentIndex_] : newFile);
        TakeFolder(ListMedia(target), target);
        SetupThumbnailsForFolder();
        if (jumpToNew) LoadCurrentIndex();
    }

    void InvalidateThumbnailAt(size_t idx) {
        prefetcher_.Clear(); // file changed on disk: drop any stale prefetched decode
        thumbBitmaps_.erase(idx);
        thumbLoadedSet_.erase(idx);
        thumbLru_.remove(idx);
    }

    void ToggleThumbnails() {
        if (AudioActive()) return; // there is nothing to see of them
        if (VideoActive()) {
            // With a video open, B only shows/hides the strip for videos: the photo preference stays as it was
            videoStrip_ = !videoStrip_;
            SyncThumbWorker();
            if (videoStrip_) { CenterThumbStripOnCurrent(); RequestVisibleThumbnails(); }
            video_->Layout(); // the video gives up (or takes back) the strip's space
            ShowToast(videoStrip_ ? L"Miniaturas visibles" : L"Miniaturas ocultas");
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        settings_.showThumbnails = !settings_.showThumbnails;
        settings_.Save();
        thumbWorker_.SetEnabled(settings_.showThumbnails);
        if (!settings_.showThumbnails) {
            ClearThumbCache();
        } else {
            CenterThumbStripOnCurrent();
            RequestVisibleThumbnails();
        }
        if (fitMode_) ResetViewFit();
        ShowToast(settings_.showThumbnails ? L"Miniaturas activadas" : L"Miniaturas ocultas");
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void ToggleJoin() {
        if (!twins_.Any() || folderFiles_.empty()) return;
        settings_.joinPairs = !settings_.joinPairs;
        settings_.Save();
        const std::wstring current = folderFiles_[currentIndex_];
        RefreshFolderKeepingCurrent(current, false);
        ShowToast(settings_.joinPairs ? L"RAW y JPG juntos: cada foto sale una vez" : L"RAW y JPG por separado");
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void ToggleCheckerboard() {
        settings_.showCheckerboard = !settings_.showCheckerboard;
        settings_.Save();
        ShowToast(settings_.showCheckerboard ? L"Fondo de transparencia activado" : L"Fondo de transparencia oculto");
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void ToggleInfo() {
        settings_.showInfo = !settings_.showInfo;
        settings_.Save();
        RefreshDetailsIfVisible();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void ToggleFullscreen() {
        if (!fullscreen_) {
            savedStyle_ = GetWindowLongW(hwnd_, GWL_STYLE);
            GetWindowPlacement(hwnd_, &savedPlacement_);
            MONITORINFO mi{ sizeof(mi) };
            GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi);
            SetWindowLongW(hwnd_, GWL_STYLE, savedStyle_ & ~WS_OVERLAPPEDWINDOW);
            fullscreen_ = true;
            SetWindowPos(hwnd_, HWND_TOP,
                mi.rcMonitor.left, mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left,
                mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        } else {
            fullscreen_ = false;
            SetWindowLongW(hwnd_, GWL_STYLE, savedStyle_);
            SetWindowPlacement(hwnd_, &savedPlacement_);
            SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
        if (fitMode_) ResetViewFit();
        if (VideoActive()) video_->Layout();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void CopyImageToClipboard() {
        if (image_.frames.empty() || image_.path.empty()) return;
        EnsureWicFactory();
        if (!wicFactory_) return;

        // Always from the original file at full resolution (the screen may be showing a smaller preview).
        // Colors converted to sRGB: the clipboard carries no color profile.
        LoadedImage full;
        LoadOptions lo;
        lo.develop = image_.developed;
        if (image_.raw && (image_.developed || !image_.jpegIsFull)) SayWait(L"Revelando el RAW…");
        if (image_.container == GUID_ContainerFormatGif && image_.isAnimated) lo.onlyFrame = (int)currentFrame_;
        if (!LoadImageFile(wicFactory_.Get(), image_.path, full, lo) || full.frames.empty()) {
            ShowToast(full.error.empty() ? L"No se pudo copiar la imagen" : full.error);
            return;
        }
        const DecodedFrame& f = full.frames[0];

        RawBuffer straight;
        if (!straight.allocate(f.pixels.size())) { ShowToast(L"No hay memoria libre suficiente"); return; }
        bool anyAlpha = false;
        size_t n = (size_t)f.width * f.height;
        for (size_t i = 0; i < n; ++i) {
            uint8_t b = f.pixels[i * 4 + 0], g = f.pixels[i * 4 + 1], r = f.pixels[i * 4 + 2], a = f.pixels[i * 4 + 3];
            if (a == 0) { straight[i*4] = straight[i*4+1] = straight[i*4+2] = 0; straight[i*4+3] = 0; anyAlpha = true; }
            else if (a == 255) { straight[i*4] = b; straight[i*4+1] = g; straight[i*4+2] = r; straight[i*4+3] = 255; }
            else {
                straight[i*4+0] = (uint8_t)(std::min)(255, (b*255 + a/2)/a);
                straight[i*4+1] = (uint8_t)(std::min)(255, (g*255 + a/2)/a);
                straight[i*4+2] = (uint8_t)(std::min)(255, (r*255 + a/2)/a);
                straight[i*4+3] = a;
                anyAlpha = true;
            }
        }

        ComPtr<IWICBitmap> bmp;
        if (FAILED(wicFactory_->CreateBitmapFromMemory(f.width, f.height, GUID_WICPixelFormat32bppBGRA, f.width * 4, (UINT)straight.size(), straight.data(), &bmp))) return;
        ComPtr<IWICBitmapSource> src = bmp;
        int rot = ((rotationSteps_ % 4) + 4) % 4;
        if (rot != 0) {
            WICBitmapTransformOptions opt = (rot == 1) ? WICBitmapTransformRotate90 : (rot == 2) ? WICBitmapTransformRotate180 : WICBitmapTransformRotate270;
            ComPtr<IWICBitmapFlipRotator> r;
            if (SUCCEEDED(wicFactory_->CreateBitmapFlipRotator(&r)) && SUCCEEDED(r->Initialize(src.Get(), opt))) src = r;
        }
        if (flipH_) {
            ComPtr<IWICBitmapFlipRotator> fl;
            if (SUCCEEDED(wicFactory_->CreateBitmapFlipRotator(&fl)) && SUCCEEDED(fl->Initialize(src.Get(), WICBitmapTransformFlipHorizontal))) src = fl;
        }
        UINT w = 0, h = 0;
        src->GetSize(&w, &h);
        RawBuffer outPx;
        if (!outPx.allocate((size_t)w * h * 4)) { ShowToast(L"No hay memoria libre suficiente"); return; }
        if (FAILED(src->CopyPixels(nullptr, w * 4, (UINT)outPx.size(), outPx.data()))) return;

        // PNG first: keeps transparency for the apps that understand it (Office, navegadores, editores)
        HGLOBAL hPng = nullptr;
        if (anyAlpha) {
            ComPtr<IStream> ms;
            if (SUCCEEDED(CreateStreamOnHGlobal(nullptr, FALSE, &ms))) {
                ComPtr<IWICBitmap> ob;
                ComPtr<IWICBitmapEncoder> enc;
                ComPtr<IWICBitmapFrameEncode> fe;
                WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
                bool ok = SUCCEEDED(wicFactory_->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppBGRA, w * 4, (UINT)outPx.size(), outPx.data(), &ob)) &&
                          SUCCEEDED(wicFactory_->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
                          SUCCEEDED(enc->Initialize(ms.Get(), WICBitmapEncoderNoCache)) &&
                          SUCCEEDED(enc->CreateNewFrame(&fe, nullptr)) &&
                          SUCCEEDED(fe->Initialize(nullptr)) &&
                          SUCCEEDED(fe->SetSize(w, h)) &&
                          SUCCEEDED(fe->SetPixelFormat(&pf)) &&
                          SUCCEEDED(fe->WriteSource(ob.Get(), nullptr)) &&
                          SUCCEEDED(fe->Commit()) &&
                          SUCCEEDED(enc->Commit());
                HGLOBAL hg = nullptr;
                GetHGlobalFromStream(ms.Get(), &hg);
                if (ok) hPng = hg;
                else if (hg) GlobalFree(hg);
            }
        }

        // Classic bitmap for every other app. Transparent areas are flattened onto white so they
        // don't turn black in programs that ignore the alpha channel.
        size_t dibSize = sizeof(BITMAPINFOHEADER) + outPx.size();
        HGLOBAL hDib = GlobalAlloc(GMEM_MOVEABLE, dibSize);
        uint8_t* ptr = hDib ? (uint8_t*)GlobalLock(hDib) : nullptr;
        if (!ptr) {
            if (hDib) GlobalFree(hDib);
            if (hPng) GlobalFree(hPng);
            ShowToast(L"No hay memoria libre suficiente");
            return;
        }
        BITMAPINFOHEADER bih{};
        bih.biSize = sizeof(BITMAPINFOHEADER);
        bih.biWidth = (LONG)w;
        bih.biHeight = -(LONG)h;
        bih.biPlanes = 1;
        bih.biBitCount = 32;
        bih.biCompression = BI_RGB;
        memcpy(ptr, &bih, sizeof(bih));
        uint8_t* px = ptr + sizeof(bih);
        memcpy(px, outPx.data(), outPx.size());
        if (anyAlpha) {
            size_t np = (size_t)w * h;
            for (size_t i = 0; i < np; ++i) {
                uint32_t a = px[i * 4 + 3];
                if (a == 255) continue;
                for (int c = 0; c < 3; ++c) px[i * 4 + c] = (uint8_t)((px[i * 4 + c] * a + 255u * (255u - a) + 127u) / 255u);
                px[i * 4 + 3] = 255;
            }
        }
        GlobalUnlock(hDib);

        if (!OpenClipboard(hwnd_)) {
            GlobalFree(hDib);
            if (hPng) GlobalFree(hPng);
            ShowToast(L"El portapapeles está ocupado, prueba otra vez");
            return;
        }
        EmptyClipboard();
        if (hPng) {
            UINT cfPng = RegisterClipboardFormatW(L"PNG");
            if (!cfPng || !SetClipboardData(cfPng, hPng)) GlobalFree(hPng);
        }
        bool okDib = SetClipboardData(CF_DIB, hDib) != nullptr;
        if (!okDib) GlobalFree(hDib);
        CloseClipboard();
        ShowToast(okDib ? L"Imagen copiada al portapapeles" : L"No se pudo copiar la imagen");
    }

    void DeleteCurrentToRecycleBin() {
        if (folderFiles_.empty() || currentIndex_ >= folderFiles_.size()) return;
        if (away_.Waiting()) { ShowToast(L"Espera a que se abra antes de borrarla"); return; } // it has not been seen yet
        std::wstring path = folderFiles_[currentIndex_];

        // A playing video keeps its file open: stop the player first (resumed below if nothing is deleted)
        bool wasVideo = VideoActive();
        double resumeAt = wasVideo ? video_->Position() : 0.0;
        if (wasVideo) CloseVideo();
        auto resumeVideo = [&]() { if (wasVideo) LoadVideoCurrent(path, resumeAt); };

        // RAW and JPG together are one photo: they go together
        std::vector<std::wstring> all = HiddenBehind(path);
        all.insert(all.begin(), path);

        ComPtr<IFileOperation> op;
        std::vector<ComPtr<IShellItem>> items(all.size());
        bool ready = SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)));
        for (size_t i = 0; i < all.size(); ++i) ready = ready && SUCCEEDED(SHCreateItemFromParsingName(all[i].c_str(), nullptr, IID_PPV_ARGS(&items[i])));
        if (!ready) {
            resumeVideo();
            ShowToast(L"No se pudo borrar el archivo");
            return;
        }
        // Recycle Bin when the drive has one. Where it doesn't (USB, tarjeta SD, unidad de red) Windows now
        // asks first instead of deleting forever in silence (FOF_WANTNUKEWARNING).
        op->SetOwnerWindow(hwnd_);
        op->SetOperationFlags(FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_SILENT);
        DeleteProgressSink sink;
        DWORD cookie = 0;
        bool advised = SUCCEEDED(op->Advise(&sink, &cookie));
        HRESULT hr = S_OK;
        for (const auto& item : items) if (SUCCEEDED(hr)) hr = op->DeleteItem(item.Get(), nullptr);
        if (SUCCEEDED(hr)) hr = op->PerformOperations();
        BOOL aborted = FALSE;
        op->GetAnyOperationsAborted(&aborted);
        if (advised) op->Unadvise(cookie);

        std::wstring left; // what is still there
        for (size_t i = all.size(); i-- > 0;) {
            if (GetFileAttributesW(all[i].c_str()) != INVALID_FILE_ATTRIBUTES) left = all[i];
            else twins_.Remove(all[i]);
        }
        if (left == path) {
            resumeVideo();
            if (!aborted && hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) ShowToast(L"No se pudo borrar el archivo");
            return;
        }

        prefetcher_.Clear();
        if (!left.empty()) TakeFolder(ListMedia(left), left);
        else folderFiles_.erase(folderFiles_.begin() + currentIndex_);
        if (currentIndex_ >= folderFiles_.size() && !folderFiles_.empty()) {
            currentIndex_ = folderFiles_.size() - 1;
        }
        SetupThumbnailsForFolder();
        LoadCurrentIndex();
        ShowToast(!left.empty() ? L"No se pudo borrar " + std::filesystem::path(left).filename().wstring()
                : !sink.deleted ? std::wstring(L"Archivo eliminado")
                : sink.recycled ? (all.size() > 1 ? L"RAW y JPG enviados a la Papelera de reciclaje" : L"Enviado a la Papelera de reciclaje")
                : L"Eliminado definitivamente (esta unidad no tiene Papelera)");
    }

    void OpenFileDialog() {
        wchar_t buf[MAX_PATH * 4]{};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = hwnd_;
        static const std::wstring filter = [] {
            std::wstring photos = L"*.jpg;*.jpeg;*.jfif;*.png;*.webp;*.gif;*.bmp;*.tif;*.tiff;*.ico;*.heic;*.heif;*.avif", raws;
            for (const char* ext : pachiri_raw::kExtensions) raws += (raws.empty() ? L"*" : L";*") + std::wstring(ext, ext + strlen(ext));
            photos += L";" + raws;
            const std::wstring videos = L"*.mp4;*.m4v;*.mov;*.mkv;*.webm;*.avi;*.wmv;*.asf;*.flv;*.f4v;*.mpg;*.mpeg;*.m2v;*.ts;*.m2ts;*.mts;*.3gp;*.3g2;*.ogv;*.vob;*.divx";
            std::wstring audios, all;
            for (const char* ext : pachiri_audio::kExtensions) audios += (audios.empty() ? L"*" : L";*") + std::wstring(ext, ext + strlen(ext));
            const std::pair<std::wstring, std::wstring> kinds[] = { { L"Imágenes, vídeos y audios", photos + L";" + videos + L";" + audios }, { L"Imágenes", photos },
                                                                    { L"Fotos RAW", raws }, { L"Vídeos", videos }, { L"Audios", audios }, { L"Todos los archivos", L"*.*" } };
            for (const auto& [name, types] : kinds) all += name + L'\0' + types + L'\0';
            return all;
        }();
        ofn.lpstrFilter = filter.c_str(); // it ends in two zeros: its own and the string's
        ofn.lpstrFile = buf;
        ofn.nMaxFile = (DWORD)(sizeof(buf) / sizeof(buf[0]));
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (GetOpenFileNameW(&ofn)) {
            OpenPathFast(buf);
        }
    }

    void PrintCurrent() {
        if (image_.frames.empty() || image_.path.empty() || cropMode_) return;
        EnsureWicFactory();
        std::wstring file = image_.path, error;
        const bool asItIs = pachiri_print::PrintsAsItIs(image_, rotationSteps_, flipH_);
        if (!asItIs) {
            SayWait(image_.raw && (image_.developed || !image_.jpegIsFull) ? L"Revelando el RAW…" : L"Preparando la foto para imprimir…");
            if (!wicFactory_ || !pachiri_print::WriteCopy(wicFactory_.Get(), image_, currentFrame_, rotationSteps_, flipH_, file, error)) {
                ShowToast(error.empty() ? L"No se pudo preparar la foto para imprimirla" : error);
                return;
            }
        }
        if (pachiri_print::OpenDialog(file, !asItIs)) ShowToast(L"Abriendo la ventana de imprimir…");
        else ShowToast(L"No se pudo abrir la ventana de imprimir");
    }

    void RevealInExplorer() {
        if (image_.path.empty()) return;
        std::wstring arg = L"/select,\"" + image_.path + L"\"";
        ShellExecuteW(hwnd_, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
    }

    void ShowToast(const std::wstring& text) {
        if (VideoActive()) { video_->Toast(text); return; }
        toastText_ = text;
        toastAlpha_ = 1.0f;
        toastTicks_ = GetTickCount64();
        KickAnim();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    // For what makes the window wait: it says so before starting
    void SayWait(const std::wstring& text) {
        ShowToast(text);
        UpdateWindow(hwnd_);
        SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    }

    void ArmMouseLeaveTracking(bool nonClient) {
        bool& tracking = nonClient ? trackingNc_ : trackingClient_;
        if (tracking) return; // avoid a syscall on every mouse move
        tracking = true;
        TRACKMOUSEEVENT tme{};
        tme.cbSize = sizeof(tme);
        tme.dwFlags = TME_LEAVE | (nonClient ? TME_NONCLIENT : 0);
        tme.hwndTrack = hwnd_;
        TrackMouseEvent(&tme);
    }

    bool IsNearWindowButtons(D2D1_SIZE_F sz) const {
        if (!mouseInsideWindow_) return false;
        float zoneLeft = sz.width - (WINBTN_W * 3.0f + 36.0f);
        float zoneBottom = WINBTN_H + 28.0f;
        return mouseX_ >= zoneLeft && mouseX_ <= sz.width && mouseY_ >= 0.0f && mouseY_ <= zoneBottom;
    }

    void CheckMouseReallyLeft() {
        POINT pt{};
        GetCursorPos(&pt);
        RECT wr{};
        GetWindowRect(hwnd_, &wr);
        if (!PtInRect(&wr, pt)) {
            mouseInsideWindow_ = false;
            mouseX_ = -1000.0f;
            mouseY_ = -1000.0f;
            hoverKey_ = -1;
            nearWinPrev_ = false;
            KickAnim();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }

    // Identifies the interactive element under the cursor: we only repaint when this changes
    // Side arrows. With the details open, the left one goes next to the panel instead of over its text (always, so that it
    // stays under the mouse from one photo to the next), and if the window is too narrow for that it is not there
    D2D1_RECT_F ChevronRect(bool left) const {
        const D2D1_SIZE_F sz = GetClientDips();
        const D2D1_RECT_F vp = GetViewportRect();
        const float cy = (vp.top + vp.bottom) * 0.5f;
        float x = left ? 12.0f : sz.width - 52.0f;
        if (left && settings_.showInfo && !cropMode_ && !image_.frames.empty() && infoPanelRect_.right > 0.0f) {
            x = infoPanelRect_.right + 12.0f;
            if (x + 40.0f > sz.width - 64.0f) return D2D1::RectF(-100.0f, -100.0f, -100.0f, -100.0f);
        }
        return D2D1::RectF(x, cy - 28.0f, x + 40.0f, cy + 28.0f);
    }
    bool NearChevron(bool left) const {
        const D2D1_RECT_F rc = ChevronRect(left);
        return std::fabs(mouseX_ - (rc.left + rc.right) * 0.5f) < 78.0f;
    }

    int ComputeHoverKey() const {
        float x = mouseX_, y = mouseY_;
        for (size_t i = 0; i < winButtons_.size(); ++i)
            if (PtInRectF(winButtons_[i].rect, x, y)) return 100 + (int)i;
        if (settings_.showInfo && !cropMode_ && PtInRectF(infoPanelRect_, x, y)) {
            if (PtInRectF(infoCopyBtnRect_, x, y)) return 201;
            if (PtInRectF(infoCloseBtnRect_, x, y)) return 202;
            return 200;
        }
        for (size_t i = 0; i < buttons_.size(); ++i)
            if (PtInRectF(buttons_[i].rect, x, y)) return 300 + (int)i;
        size_t t = 0;
        if (HitTestThumbStrip(x, y, t)) return 100000 + (int)t;
        if (!cropMode_ && folderFiles_.size() > 1) {
            if (PtInRectF(ChevronRect(true), x, y)) return 401;
            if (PtInRectF(ChevronRect(false), x, y)) return 402;
            if (NearChevron(true)) return 403;
            if (NearChevron(false)) return 404;
        }
        return 0;
    }

    void CenterThumbStripOnCurrent() {
        if (folderFiles_.empty()) return;
        D2D1_SIZE_F sz = GetClientDips();
        float totalW = folderFiles_.size() * THUMB_STEP + 24.0f;
        if (totalW <= sz.width) {
            thumbScrollX_ = 0.0f;
            return;
        }
        float itemCenter = 12.0f + currentIndex_ * THUMB_STEP + THUMB_W * 0.5f;
        thumbScrollX_ = std::clamp(itemCenter - sz.width * 0.5f, 0.0f, (std::max)(0.0f, totalW - sz.width));
    }

    void RequestVisibleThumbnails() {
        if (!StripOn() || folderFiles_.size() <= 1) return;
        D2D1_SIZE_F sz = GetClientDips();
        size_t firstVis = (size_t)(std::max)(0.0f, std::floor((thumbScrollX_ - 12.0f) / THUMB_STEP));
        size_t visCount = (size_t)std::ceil(sz.width / THUMB_STEP) + 4;
        size_t startIdx = (firstVis > 6) ? (firstVis - 6) : 0;
        size_t endIdx = (std::min)(folderFiles_.size(), firstVis + visCount + 6);
        size_t centerIdx = firstVis + visCount / 2;
        thumbWorker_.RequestRange(startIdx, endIdx, centerIdx, thumbLoadedSet_);
    }

    void DrainReadyThumbnails() {
        if (!StripOn() || !EnsureDeviceResources()) return;
        auto ready = thumbWorker_.DrainReady();
        uint64_t curGen = thumbWorker_.GetGeneration();
        D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

        bool any = false;
        for (const auto& item : ready) {
            if (item.generation != curGen) continue;
            ComPtr<ID2D1Bitmap> bmp;
            if (SUCCEEDED(rt_->CreateBitmap(D2D1::SizeU(item.data.width, item.data.height),
                item.data.pixels.data(), item.data.width * 4, bp, &bmp))) {
                thumbBitmaps_[item.index] = bmp;
                thumbLoadedSet_.insert(item.index);
                thumbLru_.remove(item.index);
                thumbLru_.push_back(item.index);
                while (thumbLru_.size() > MAX_THUMB_CACHE) {
                    size_t evict = thumbLru_.front();
                    thumbLru_.pop_front();
                    thumbBitmaps_.erase(evict);
                    thumbLoadedSet_.erase(evict);
                }
                any = true;
            }
        }
        if (any) InvalidateRect(hwnd_, nullptr, FALSE);
    }

    // ---- Layout UI Buttons ----
    void BuildWindowButtons(D2D1_SIZE_F sz) {
        winButtons_.clear();
        float x = sz.width - WINBTN_W * 3.0f;
        winButtons_.push_back({ ToolAction::WinMinimize, D2D1::RectF(x, 0, x + WINBTN_W, WINBTN_H), L"", L"Minimizar", false, false, false, true, false });
        x += WINBTN_W;
        winButtons_.push_back({ ToolAction::WinMaximize, D2D1::RectF(x, 0, x + WINBTN_W, WINBTN_H), L"", IsZoomed(hwnd_) ? L"Restaurar" : L"Maximizar", false, false, false, true, false });
        x += WINBTN_W;
        winButtons_.push_back({ ToolAction::WinClose,    D2D1::RectF(x, 0, x + WINBTN_W, WINBTN_H), L"", L"Cerrar", false, false, true, true, false });
    }

    void BuildButtons() {
        buttons_.clear();
        D2D1_SIZE_F sz = GetClientDips();
        BuildWindowButtons(sz);

        if (image_.frames.empty() && (loadFailed_ || away_.Waiting())) {
            // Photo that could not be opened, or that is on its way: browse on, or delete the broken file on purpose
            const float barH = 44.0f, btnS = 32.0f, gap = 3.0f, padX = 10.0f;
            float yCenter = sz.height - (GetViewportBottomMargin() + 18.0f) - barH * 0.5f;
            struct It { ToolAction act; float w; const wchar_t* tip; bool danger; };
            std::vector<It> its;
            if (folderFiles_.size() > 1) {
                its.push_back({ ToolAction::Prev, btnS, L"Anterior (←)", false });
                its.push_back({ ToolAction::Next, btnS, L"Siguiente (→)", false });
                its.push_back({ ToolAction::None, 9.0f, L"", false });
            }
            its.push_back({ ToolAction::OpenFile, btnS, L"Abrir otro archivo (Ctrl+O)", false });
            if (loadFailed_) its.push_back({ ToolAction::Delete, btnS, L"Enviar este archivo a la Papelera (Supr)", true });
            float totalW = padX * 2.0f;
            for (size_t i = 0; i < its.size(); ++i) totalW += its[i].w + (i + 1 < its.size() ? gap : 0.0f);
            float x = (sz.width - totalW) * 0.5f;
            toolbarRect_ = D2D1::RectF(x, yCenter - barH * 0.5f, x + totalW, yCenter + barH * 0.5f);
            float cx = x + padX;
            for (const auto& it : its) {
                if (it.act != ToolAction::None) {
                    UiButton b;
                    b.action = it.act;
                    b.rect = D2D1::RectF(cx, yCenter - btnS * 0.5f, cx + it.w, yCenter + btnS * 0.5f);
                    b.tooltip = it.tip;
                    b.danger = it.danger;
                    buttons_.push_back(b);
                }
                cx += it.w + gap;
            }
            if (errorAction_ != ToolAction::None) { // what can be done about it, under the explanation
                const D2D1_RECT_F vp = GetViewportRect();
                const float w = errorAction_ == ToolAction::GetExtension ? 196.0f : 132.0f, y = (vp.top + vp.bottom) * 0.5f + 62.0f;
                UiButton b;
                b.action = errorAction_;
                b.rect = D2D1::RectF((sz.width - w) * 0.5f, y, (sz.width + w) * 0.5f, y + 36.0f);
                b.label = errorAction_ == ToolAction::GetExtension ? L"Verla en Microsoft Store" : L"Reintentar";
                b.primary = true;
                b.isText = true;
                buttons_.push_back(b);
            }
            return;
        }

        if (image_.frames.empty()) {
            struct Def { ToolAction act; const wchar_t* label; float w; bool enabled; };
            std::vector<Def> defs;
            switch (setup_) {
                case Setup::Offer:   defs.push_back({ ToolAction::SetupInstall, L"Instalar Pachiri", 164.0f, true }); break;
                case Setup::Update:  defs.push_back({ ToolAction::SetupInstall, L"Actualizar a la " PACHIRI_WIDE(PACHIRI_VERSION), 176.0f, true }); break;
                case Setup::Working: defs.push_back({ ToolAction::SetupInstall, L"Instalando…", 164.0f, false }); break;
                case Setup::Failed:  defs.push_back({ ToolAction::SetupInstall, L"Reintentar", 164.0f, true }); break;
                case Setup::Done:    if (offerDefaults_) defs.push_back({ ToolAction::SetupDefaults, L"Usarlo por defecto", 164.0f, true }); break;
                case Setup::None: case Setup::Incomplete: break;
            }
            defs.push_back({ ToolAction::OpenFile, L"Abrir archivo", defs.empty() ? 152.0f : 132.0f, true });

            const float bh = 38.0f, gap = 10.0f;
            float total = gap * (float)(defs.size() - 1);
            for (const Def& d : defs) total += d.w;
            float x = (sz.width - total) * 0.5f;
            const float y = sz.height * 0.5f + 34.0f;
            for (size_t i = 0; i < defs.size(); ++i) {
                UiButton b;
                b.action = defs[i].act;
                b.rect = D2D1::RectF(x, y, x + defs[i].w, y + bh);
                b.label = defs[i].label;
                b.primary = (i == 0); // the first one is what most people come for
                b.enabled = defs[i].enabled;
                b.isText = true;
                buttons_.push_back(b);
                x += defs[i].w + gap;
            }
            toolbarRect_ = D2D1::RectF(0, 0, 0, 0);
            return;
        }

        if (cropMode_) {
            const float barH = 46.0f;
            const float padX = 12.0f;
            const float gap = 6.0f;
            const float yCenter = sz.height - 36.0f;

            struct Def { ToolAction act; std::wstring lbl; float w; bool toggled; bool primary; };
            std::vector<Def> defs = {
                { ToolAction::CropAspectFree, L"Libre",         54.0f, cropAspect_ == 0.0f, false },
                { ToolAction::CropAspect1_1,  L"1:1",           40.0f, std::fabs(cropAspect_ - 1.0f) < 0.01f, false },
                { ToolAction::CropAspect16_9, L"16:9",          46.0f, std::fabs(cropAspect_ - 16.0f/9.0f) < 0.01f, false },
                { ToolAction::CropAspect4_3,  L"4:3",           42.0f, std::fabs(cropAspect_ - 4.0f/3.0f) < 0.01f, false },
                { ToolAction::None,           L"|",             10.0f, false, false },
                { ToolAction::CropSaveCopy,   L"Guardar copia", 114.0f, false, true },
                { ToolAction::CropOverwrite,  L"Sobrescribir",  104.0f, false, false },
                { ToolAction::CropCancel,     L"Cancelar",       78.0f, false, false },
            };
            if (image_.raw) defs.erase(defs.end() - 2); // a RAW is never overwritten

            float totalW = padX * 2.0f;
            for (size_t i = 0; i < defs.size(); ++i) {
                totalW += defs[i].w;
                if (i + 1 < defs.size()) totalW += gap;
            }
            float x = (sz.width - totalW) * 0.5f;
            toolbarRect_ = D2D1::RectF(x, yCenter - barH * 0.5f, x + totalW, yCenter + barH * 0.5f);

            float cx = x + padX;
            const float btnH = 30.0f;
            for (const auto& d : defs) {
                if (d.act != ToolAction::None) {
                    UiButton b;
                    b.action = d.act;
                    b.rect = D2D1::RectF(cx, yCenter - btnH * 0.5f, cx + d.w, yCenter + btnH * 0.5f);
                    b.label = d.lbl;
                    b.toggled = d.toggled;
                    b.primary = d.primary;
                    b.isText = true;
                    buttons_.push_back(b);
                }
                cx += d.w + gap;
            }
            return;
        }

        const float barH = 44.0f;
        const float btnS = 32.0f;
        const float gap = 3.0f;
        const float padX = 10.0f;
        float bottomOffset = GetViewportBottomMargin() + 18.0f;
        float yCenter = sz.height - bottomOffset - barH * 0.5f;

        bool multi = folderFiles_.size() > 1;
        bool hasUnsavedTransform = (rotationSteps_ != 0 || flipH_);

        struct Item {
            ToolAction act;
            float w;
            std::wstring label;
            std::wstring tip;
            bool toggled;
            bool enabled;
            bool isText;
            bool primary;
            bool danger;
        };

        std::wstring zoomStr = std::to_wstring((int)std::lround(PhysZoom() * 100.0f)) + L"%";
        std::vector<Item> items;
        if (multi) {
            items.push_back({ ToolAction::Prev, btnS, L"", L"Anterior (←)", false, true, false, false, false });
            items.push_back({ ToolAction::Next, btnS, L"", L"Siguiente (→)", false, true, false, false, false });
            items.push_back({ ToolAction::None, 9.0f, L"|", L"", false, true, false, false, false });
        }
        items.push_back({ ToolAction::ZoomOut,   btnS, L"", L"Alejar (-)", false, true, false, false, false });
        items.push_back({ ToolAction::ZoomReset, 50.0f, zoomStr, L"Ajustar / 100% (0 / 1)", false, true, true, false, false });
        items.push_back({ ToolAction::ZoomIn,    btnS, L"", L"Acercar (+)", false, true, false, false, false });
        items.push_back({ ToolAction::None,      9.0f, L"|", L"", false, true, false, false, false });
        items.push_back({ ToolAction::RotateLeft,  btnS, L"", L"Rotar izquierda 90° (L)", false, true, false, false, false });
        items.push_back({ ToolAction::RotateRight, btnS, L"", L"Rotar derecha 90° (R)", false, true, false, false, false });
        items.push_back({ ToolAction::FlipH,       btnS, L"", L"Voltear horizontal (H)", flipH_, true, false, false, false });
        if (hasUnsavedTransform) {
            items.push_back({ ToolAction::SaveEdit, 68.0f, L"Guardar", image_.raw ? L"Guardar una copia en JPG (Ctrl+S)" : L"Guardar rotación en archivo (Ctrl+S)", false, true, true, true, false });
        }
        items.push_back({ ToolAction::None,        9.0f, L"|", L"", false, true, false, false, false });
        items.push_back({ ToolAction::CropToggle,  btnS, L"", L"Recorte rápido (C)", cropMode_, true, false, false, false });
        if (multi) {
            items.push_back({ ToolAction::ThumbsToggle, btnS, L"", L"Barra de miniaturas (B)", settings_.showThumbnails, true, false, false, false });
        }
        if (twins_.Any()) {
            items.push_back({ ToolAction::JoinToggle, btnS, L"", settings_.joinPairs ? L"Separar los RAW de sus JPG (J)" : L"Juntar cada RAW con su JPG (J)", settings_.joinPairs, true, false, false, false });
        }
        items.push_back({ ToolAction::CheckerToggle, btnS, L"", L"Fondo transparencia (T)", settings_.showCheckerboard, true, false, false, false });
        items.push_back({ ToolAction::InfoToggle,    btnS, L"", L"Información (I)", settings_.showInfo, true, false, false, false });
        items.push_back({ ToolAction::Print,         btnS, L"", L"Imprimir (Ctrl+P)", false, true, false, false, false });
        items.push_back({ ToolAction::Fullscreen,    btnS, L"", L"Pantalla completa (F)", fullscreen_, true, false, false, false });
        items.push_back({ ToolAction::None,          9.0f, L"|", L"", false, true, false, false, false });
        items.push_back({ ToolAction::Delete,        btnS, L"", HiddenBehind(image_.path).empty() ? L"Enviar a la Papelera (Supr)" : L"Enviar el RAW y el JPG a la Papelera (Supr)", false, true, false, false, true });

        auto width = [&] {
            float w = padX * 2.0f;
            for (size_t i = 0; i < items.size(); ++i) w += items[i].w + (i + 1 < items.size() ? gap : 0.0f);
            return w;
        };
        // In a narrow window, without the ones that can best be missed (their keys go on working)
        for (const ToolAction spare : { ToolAction::Print, ToolAction::CheckerToggle, ToolAction::FlipH, ToolAction::InfoToggle, ToolAction::ThumbsToggle, ToolAction::RotateLeft,
                                        ToolAction::JoinToggle, ToolAction::CropToggle, ToolAction::Fullscreen, ToolAction::RotateRight, ToolAction::ZoomOut, ToolAction::ZoomIn }) {
            if (width() <= sz.width - 12.0f) break;
            items.erase(std::remove_if(items.begin(), items.end(), [&](const Item& it) { return it.act == spare; }), items.end());
        }
        for (size_t i = items.size(); i-- > 0;) { // nor lines with nothing to separate
            if (items[i].act == ToolAction::None && (i == 0 || i + 1 == items.size() || items[i - 1].act == ToolAction::None)) items.erase(items.begin() + (ptrdiff_t)i);
        }
        const float totalW = width();
        float x = (sz.width - totalW) * 0.5f;
        toolbarRect_ = D2D1::RectF(x, yCenter - barH * 0.5f, x + totalW, yCenter + barH * 0.5f);

        float cx = x + padX;
        for (const auto& it : items) {
            if (it.act != ToolAction::None) {
                UiButton b;
                b.action = it.act;
                b.rect = D2D1::RectF(cx, yCenter - btnS * 0.5f, cx + it.w, yCenter + btnS * 0.5f);
                b.label = it.label;
                b.tooltip = it.tip;
                b.toggled = it.toggled;
                b.enabled = it.enabled;
                b.isText = it.isText;
                b.primary = it.primary;
                b.danger = it.danger;
                buttons_.push_back(b);
            }
            cx += it.w + gap;
        }
    }

    static bool PtInRectF(const D2D1_RECT_F& r, float x, float y) {
        return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
    }

    // ---- Custom Crisp Vector Icons ----
    void DrawVectorIcon(ToolAction act, const D2D1_RECT_F& r, D2D1_COLOR_F col) {
        float cx = (r.left + r.right) * 0.5f;
        float cy = (r.top + r.bottom) * 0.5f;
        brush_->SetColor(col);
        const float sw = 1.55f;

        switch (act) {
        case ToolAction::WinMinimize: {
            UiIcons::WinMinimize(rt_.Get(), brush_.Get(), cx, cy);
            break;
        }
        case ToolAction::WinMaximize: {
            UiIcons::WinMaximize(rt_.Get(), brush_.Get(), cx, cy, IsZoomed(hwnd_) != FALSE);
            break;
        }
        case ToolAction::WinClose: {
            UiIcons::WinClose(rt_.Get(), brush_.Get(), cx, cy);
            break;
        }
        case ToolAction::Prev: {
            UiIcons::Prev(rt_.Get(), brush_.Get(), cx, cy, sw);
            break;
        }
        case ToolAction::Next: {
            UiIcons::Next(rt_.Get(), brush_.Get(), cx, cy, sw);
            break;
        }
        case ToolAction::ZoomOut: {
            rt_->DrawLine(D2D1::Point2F(cx - 5.0f, cy), D2D1::Point2F(cx + 5.0f, cy), brush_.Get(), sw);
            break;
        }
        case ToolAction::ZoomIn: {
            rt_->DrawLine(D2D1::Point2F(cx - 5.0f, cy), D2D1::Point2F(cx + 5.0f, cy), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx, cy - 5.0f), D2D1::Point2F(cx, cy + 5.0f), brush_.Get(), sw);
            break;
        }
        case ToolAction::RotateLeft: {
            DrawCachedGeometry(rotLeftGeo_.Get(), cx, cy, sw);
            rt_->DrawLine(D2D1::Point2F(cx - 4.8f, cy - 2.5f), D2D1::Point2F(cx - 5.8f, cy - 6.8f), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx - 4.8f, cy - 2.5f), D2D1::Point2F(cx - 0.5f, cy - 3.3f), brush_.Get(), sw);
            break;
        }
        case ToolAction::RotateRight: {
            DrawCachedGeometry(rotRightGeo_.Get(), cx, cy, sw);
            rt_->DrawLine(D2D1::Point2F(cx + 4.8f, cy - 2.5f), D2D1::Point2F(cx + 5.8f, cy - 6.8f), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx + 4.8f, cy - 2.5f), D2D1::Point2F(cx + 0.5f, cy - 3.3f), brush_.Get(), sw);
            break;
        }
        case ToolAction::FlipH: {
            rt_->DrawLine(D2D1::Point2F(cx, cy - 6.5f), D2D1::Point2F(cx, cy + 6.5f), brush_.Get(), 1.2f);
            rt_->DrawLine(D2D1::Point2F(cx - 2.5f, cy - 4.5f), D2D1::Point2F(cx - 7.0f, cy + 4.5f), brush_.Get(), 1.4f);
            rt_->DrawLine(D2D1::Point2F(cx - 7.0f, cy + 4.5f), D2D1::Point2F(cx - 2.5f, cy + 4.5f), brush_.Get(), 1.4f);
            rt_->DrawLine(D2D1::Point2F(cx - 2.5f, cy + 4.5f), D2D1::Point2F(cx - 2.5f, cy - 4.5f), brush_.Get(), 1.4f);
            rt_->DrawLine(D2D1::Point2F(cx + 2.5f, cy - 4.5f), D2D1::Point2F(cx + 7.0f, cy + 4.5f), brush_.Get(), 1.4f);
            rt_->DrawLine(D2D1::Point2F(cx + 7.0f, cy + 4.5f), D2D1::Point2F(cx + 2.5f, cy + 4.5f), brush_.Get(), 1.4f);
            rt_->DrawLine(D2D1::Point2F(cx + 2.5f, cy + 4.5f), D2D1::Point2F(cx + 2.5f, cy - 4.5f), brush_.Get(), 1.4f);
            break;
        }
        case ToolAction::CropToggle: {
            rt_->DrawLine(D2D1::Point2F(cx - 4.0f, cy - 7.0f), D2D1::Point2F(cx - 4.0f, cy + 4.0f), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx - 4.0f, cy + 4.0f), D2D1::Point2F(cx + 7.0f, cy + 4.0f), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx - 7.0f, cy - 4.0f), D2D1::Point2F(cx + 4.0f, cy - 4.0f), brush_.Get(), sw);
            rt_->DrawLine(D2D1::Point2F(cx + 4.0f, cy - 4.0f), D2D1::Point2F(cx + 4.0f, cy + 7.0f), brush_.Get(), sw);
            break;
        }
        case ToolAction::ThumbsToggle: {
            UiIcons::Thumbs(rt_.Get(), brush_.Get(), cx, cy);
            break;
        }
        case ToolAction::JoinToggle: {
            UiIcons::Stack(rt_.Get(), brush_.Get(), cx, cy);
            break;
        }
        case ToolAction::CheckerToggle: {
            rt_->DrawRectangle(D2D1::RectF(cx - 6.0f, cy - 6.0f, cx + 6.0f, cy + 6.0f), brush_.Get(), 1.2f);
            rt_->FillRectangle(D2D1::RectF(cx - 6.0f, cy - 6.0f, cx, cy), brush_.Get());
            rt_->FillRectangle(D2D1::RectF(cx, cy, cx + 6.0f, cy + 6.0f), brush_.Get());
            break;
        }
        case ToolAction::InfoToggle: {
            rt_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 6.5f, 6.5f), brush_.Get(), 1.35f);
            rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy - 2.8f), 1.0f, 1.0f), brush_.Get());
            rt_->DrawLine(D2D1::Point2F(cx, cy - 0.5f), D2D1::Point2F(cx, cy + 3.8f), brush_.Get(), 1.5f);
            break;
        }
        case ToolAction::Fullscreen: {
            UiIcons::Fullscreen(rt_.Get(), brush_.Get(), cx, cy, false, sw);
            break;
        }
        case ToolAction::OpenFile: {
            rt_->DrawLine(D2D1::Point2F(cx - 7.0f, cy - 5.0f), D2D1::Point2F(cx - 2.5f, cy - 5.0f), brush_.Get(), 1.35f);
            rt_->DrawLine(D2D1::Point2F(cx - 2.5f, cy - 5.0f), D2D1::Point2F(cx - 1.0f, cy - 3.2f), brush_.Get(), 1.35f);
            rt_->DrawLine(D2D1::Point2F(cx - 1.0f, cy - 3.2f), D2D1::Point2F(cx + 7.0f, cy - 3.2f), brush_.Get(), 1.35f);
            rt_->DrawRectangle(D2D1::RectF(cx - 7.0f, cy - 3.2f, cx + 7.0f, cy + 5.5f), brush_.Get(), 1.35f);
            break;
        }
        case ToolAction::Delete: {
            UiIcons::Delete(rt_.Get(), brush_.Get(), cx, cy);
            break;
        }
        case ToolAction::Print: {
            UiIcons::Print(rt_.Get(), brush_.Get(), cx, cy);
            break;
        }
        default: break;
        }
    }

    // ---- Render ----
    void Render() {
        if (!EnsureDeviceResources()) return;
        if (VideoActive()) { RenderUnderVideo(); return; }
        BuildButtons();

        D2D1_SIZE_F sz = rt_->GetSize();
        rt_->BeginDraw();
        rt_->SetTransform(D2D1::Matrix3x2F::Identity());
        rt_->Clear(Palette::CanvasBg());

        if (image_.frames.empty() && (loadFailed_ || away_.Waiting())) {
            if (loadFailed_) DrawErrorState(sz);
            else DrawWaitingState(sz);
            if (settings_.showThumbnails && folderFiles_.size() > 1) DrawThumbnailStrip(sz);
            DrawSideChevrons();
            DrawTopOverlay(sz, 1.0f, 1.0f);
            DrawToolbar();
        } else if (image_.frames.empty() || frameBitmaps_.empty()) {
            DrawEmptyState(sz);
            DrawTopOverlay(sz, 1.0f, 1.0f);
        } else {
            DrawImageCanvas();
            if (cropMode_) {
                DrawCropOverlay();
                DrawTopOverlay(sz, 1.0f, 1.0f);
            } else {
                if (settings_.showInfo) DrawInfoOverlay();
                if (settings_.showThumbnails && folderFiles_.size() > 1) DrawThumbnailStrip(sz);
                DrawSideChevrons();
                DrawTopOverlay(sz, hudAlpha_, winBtnsAlpha_);
            }
            DrawToolbar();
        }

        DrawToast(sz);

        HRESULT hr = rt_->EndDraw();
        hoverKey_ = ComputeHoverKey(); // keep hover state in sync with what was just drawn
        if (hr == D2DERR_RECREATE_TARGET) {
            // GPU reset / driver update: rebuild everything and paint again
            ReleaseDeviceResources();
            InvalidateRect(hwnd_, nullptr, FALSE);
        } else {
            MaybeRequestFullRes();
        }
    }

    // While a video is open, the video and its controls are child windows. The only part of this window
    // still visible is the thumbnail strip below them (when it is on).
    void RenderUnderVideo() {
        buttons_.clear();    // the photo toolbar and window buttons do not exist in video mode
        winButtons_.clear();
        D2D1_SIZE_F sz = rt_->GetSize();
        rt_->BeginDraw();
        rt_->SetTransform(D2D1::Matrix3x2F::Identity());
        rt_->Clear(Palette::CanvasBg());
        if (VideoStripVisible()) DrawThumbnailStrip(sz);
        HRESULT hr = rt_->EndDraw();
        hoverKey_ = ComputeHoverKey();
        if (hr == D2DERR_RECREATE_TARGET) {
            ReleaseDeviceResources();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }

    bool AudioActive() const { return VideoActive() && video_->IsAudio(); }
    bool VideoStripVisible() const { return videoStrip_ && folderFiles_.size() > 1 && !(video_ && video_->IsAudio()); }

    // Thumbnail strip on/off for what is shown now: photos follow the saved preference; videos have their own
    // switch (hidden when a video is opened directly, same as the photos when you arrive from a photo)
    bool StripOn() const { return AudioActive() ? false : VideoActive() ? videoStrip_ : settings_.showThumbnails; }

    void SyncThumbWorker() { thumbWorker_.SetEnabled(StripOn()); }

    // What there is instead of the photo: what happens, the name of the file and why
    void DrawNotice(D2D1_SIZE_F sz, const std::wstring& title, const std::wstring& why) {
        D2D1_RECT_F vp = GetViewportRect();
        float cy = (vp.top + vp.bottom) * 0.5f;

        brush_->SetColor(Palette::TextPrimary());
        D2D1_RECT_F titleRc = D2D1::RectF(24.0f, cy - 52.0f, sz.width - 24.0f, cy - 16.0f);
        rt_->DrawTextW(title.c_str(), (UINT32)title.size(), tfUiBold_.Get(), titleRc, brush_.Get());

        brush_->SetColor(Palette::TextMuted());
        std::wstring name = std::filesystem::path(image_.path).filename().wstring();
        D2D1_RECT_F nameRc = D2D1::RectF(24.0f, cy - 14.0f, sz.width - 24.0f, cy + 10.0f);
        rt_->DrawTextW(name.c_str(), (UINT32)name.size(), tfUi_.Get(), nameRc, brush_.Get());

        const float w = (std::min)(sz.width - 48.0f, 560.0f); // it can take two lines
        D2D1_RECT_F whyRc = D2D1::RectF((sz.width - w) * 0.5f, cy + 14.0f, (sz.width + w) * 0.5f, cy + 50.0f);
        rt_->DrawTextW(why.c_str(), (UINT32)why.size(), tfUi_.Get(), whyRc, brush_.Get());
    }

    void DrawErrorState(D2D1_SIZE_F sz) {
        if (!EnsureTextFormats()) return;
        const bool audio = pachiri_audio::IsAudio(image_.path), video = IsVideoFile(image_.path);
        DrawNotice(sz, audio ? L"No se puede reproducir este audio" : video ? L"No se puede reproducir este vídeo" : L"No se puede mostrar esta imagen", loadErrorText_);
    }

    void DrawWaitingState(D2D1_SIZE_F sz) {
        if (!EnsureTextFormats()) return;
        DrawNotice(sz, L"Descargando de " + awayPlace_ + L"…", awayPlace_ == pachiri_cloud::kPhone
            ? L"Esta foto está en el móvil y no en el PC." : L"Esta foto no está guardada en el PC, solo en la nube.");
        const D2D1_RECT_F vp = GetViewportRect();
        const float y = (vp.top + vp.bottom) * 0.5f + 64.0f, w = 220.0f, x = (sz.width - w) * 0.5f;
        brush_->SetColor(Palette::Border());
        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + 4.0f), 2.0f, 2.0f), brush_.Get());
        brush_->SetColor(Palette::PrimaryFill());
        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + (std::max)(4.0f, w * (float)away_.Percent() / 100.0f), y + 4.0f), 2.0f, 2.0f), brush_.Get());
    }

    void DrawTopOverlay(D2D1_SIZE_F sz, float hudA, float winBtnsA) {
        if (hudA >= 0.02f && EnsureTextFormats()) {
            // Neutral gradient scrim: cached device brush, only its opacity changes per frame
            if (scrimBrush_) {
                scrimBrush_->SetOpacity(hudA);
                rt_->FillRectangle(D2D1::RectF(0, 0, sz.width, SCRIM_HEIGHT), scrimBrush_.Get());
            }

            // Left: filename & compact metadata
            std::wstring header = BuildTopHeaderText();
            float rightReserve = WINBTN_W * 3.0f + 16.0f;
            D2D1_RECT_F titleRc = D2D1::RectF(16.0f, 0.0f, (std::max)(16.0f, sz.width - rightReserve), TOPBAR_HEIGHT);
            D2D1_COLOR_F tc = Palette::TextPrimary(); tc.a *= hudA;
            brush_->SetColor(tc);
            rt_->DrawTextW(header.c_str(), (UINT32)header.size(), tfTopTitle_.Get(), titleRc, brush_.Get());
        }

        // Right: Minimize, Maximize/Restore, Close overlaid buttons (visible with HUD OR when cursor approaches top-right!)
        float btnA = (std::max)(hudA, winBtnsA);
        if (btnA < 0.02f) return;

        // When main HUD is hidden and only top-right buttons are peeking out, draw a crisp dark neutral backdrop so they stay legible over bright photos
        float standaloneA = (std::max)(0.0f, winBtnsA - hudA);
        if (standaloneA > 0.02f && !winButtons_.empty()) {
            D2D1_RECT_F groupRc = D2D1::RectF(winButtons_.front().rect.left, 0.0f, sz.width, WINBTN_H);
            D2D1_COLOR_F bg = Palette::Surface(); bg.a *= (0.90f * standaloneA);
            brush_->SetColor(bg);
            rt_->FillRectangle(groupRc, brush_.Get());
            D2D1_COLOR_F bd = Palette::Border(); bd.a *= (0.85f * standaloneA);
            brush_->SetColor(bd);
            rt_->DrawLine(D2D1::Point2F(groupRc.left, 0.0f), D2D1::Point2F(groupRc.left, groupRc.bottom), brush_.Get(), 1.0f);
            rt_->DrawLine(D2D1::Point2F(groupRc.left, groupRc.bottom), D2D1::Point2F(groupRc.right, groupRc.bottom), brush_.Get(), 1.0f);
        }

        for (const auto& b : winButtons_) {
            bool hov = PtInRectF(b.rect, mouseX_, mouseY_);
            if (hov) {
                D2D1_COLOR_F fill = b.danger ? Palette::CloseHover() : Palette::Hover();
                fill.a *= btnA;
                brush_->SetColor(fill);
                rt_->FillRectangle(b.rect, brush_.Get());
            }
            D2D1_COLOR_F ic = hov ? Palette::PrimaryHover() : Palette::IconNormal();
            ic.a *= btnA;
            DrawVectorIcon(b.action, b.rect, ic);
        }
    }

    void DrawEmptyState(D2D1_SIZE_F sz) {
        if (!EnsureTextFormats()) return;
        const bool done = setup_ == Setup::Done;
        const std::wstring title = done ? L"Pachiri " PACHIRI_WIDE(PACHIRI_VERSION) L" está instalado" : L"Pachiri";
        const std::wstring sub = done ? L"Ya puedes borrar la carpeta que descargaste."
                                      : L"Arrastra aquí una foto, un vídeo o un audio, o pulsa Ctrl+O para abrir";
        std::wstring note = setupNote_;
        if (setup_ == Setup::Offer) note = L"Lo añade al menú Inicio y a «Abrir con».\nEs solo para tu usuario y no pide permisos de administrador.";
        if (setup_ == Setup::Incomplete) note = L"Para instalarlo, y para ver vídeos, descomprime antes todo el zip.";
        if (done && offerDefaults_) note = L"Se abrirá Configuración de Windows para que lo confirmes.";

        brush_->SetColor(Palette::TextPrimary());
        D2D1_RECT_F titleRc = D2D1::RectF(0, sz.height * 0.5f - 64.0f, sz.width, sz.height * 0.5f - 14.0f);
        rt_->DrawTextW(title.c_str(), (UINT32)title.size(), tfTitle_.Get(), titleRc, brush_.Get());

        brush_->SetColor(Palette::TextMuted());
        D2D1_RECT_F subRc = D2D1::RectF(0, sz.height * 0.5f - 8.0f, sz.width, sz.height * 0.5f + 22.0f);
        rt_->DrawTextW(sub.c_str(), (UINT32)sub.size(), tfUi_.Get(), subRc, brush_.Get());

        if (!note.empty()) {
            const float w = (std::min)(sz.width - 40.0f, 420.0f);
            D2D1_RECT_F noteRc = D2D1::RectF((sz.width - w) * 0.5f, sz.height * 0.5f + 80.0f, (sz.width + w) * 0.5f, sz.height * 0.5f + 124.0f);
            rt_->DrawTextW(note.c_str(), (UINT32)note.size(), tfUi_.Get(), noteRc, brush_.Get());
        }

        for (const auto& b : buttons_) {
            const bool hov = b.enabled && PtInRectF(b.rect, mouseX_, mouseY_);
            const bool bright = b.primary && b.enabled;
            brush_->SetColor(bright ? (hov ? Palette::PrimaryHover() : Palette::PrimaryFill())
                                    : (hov ? Palette::Active() : Palette::Hover()));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(b.rect, 8.0f, 8.0f), brush_.Get());
            brush_->SetColor(bright ? Palette::PrimaryText() : (b.enabled ? Palette::TextPrimary() : Palette::TextMuted()));
            rt_->DrawTextW(b.label.c_str(), (UINT32)b.label.size(), b.primary ? tfUiBold_.Get() : tfUi_.Get(), b.rect, brush_.Get());
        }
    }

    void DrawImageCanvas() {
        size_t fIdx = (std::min)(currentFrame_, frameBitmaps_.size() - 1);
        ID2D1Bitmap* bmp = frameBitmaps_[fIdx].Get();
        if (!bmp) return;

        D2D1_RECT_F vp = GetViewportRect();
        rt_->PushAxisAlignedClip(vp, D2D1_ANTIALIAS_MODE_ALIASED);

        D2D1_RECT_F screenImgRc{};
        GetImageScreenRect(screenImgRc);

        if (settings_.showCheckerboard && checkerBrush_) {
            rt_->FillRectangle(screenImgRc, checkerBrush_.Get());
        }

        float cx = (screenImgRc.left + screenImgRc.right) * 0.5f;
        float cy = (screenImgRc.top + screenImgRc.bottom) * 0.5f;
        D2D1_SIZE_F bmpSz = bmp->GetSize();
        int rot = ((rotationSteps_ % 4) + 4) % 4;

        // GPU bitmap may be downscaled for gigantic images: compensate so layout stays in original pixels
        float bmpScale = (bmpSz.width > 0.0f) ? (float)image_.width / bmpSz.width : 1.0f;
        float effZoom = zoom_ * bmpScale;

        D2D1::Matrix3x2F m =
            D2D1::Matrix3x2F::Translation(-bmpSz.width * 0.5f, -bmpSz.height * 0.5f) *
            D2D1::Matrix3x2F::Rotation(rot * 90.0f) *
            D2D1::Matrix3x2F::Scale(flipH_ ? -effZoom : effZoom, effZoom) *
            D2D1::Matrix3x2F::Translation(cx, cy);

        rt_->SetTransform(m);
        float physZoom = PhysZoom();
        D2D1_RECT_F dst = D2D1::RectF(0, 0, bmpSz.width, bmpSz.height);
        if (dc_) {
            // Crisp high-quality downscaling at rest; cheap linear while panning/zooming for max fluidity
            bool interacting = panning_ || zoomAnimActive_ || cropDragging_ != CropHandle::None;
            D2D1_INTERPOLATION_MODE im = D2D1_INTERPOLATION_MODE_LINEAR;
            if (physZoom >= 3.5f) im = D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR;
            else if (!interacting && physZoom * bmpScale < 0.999f) im = D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC;
            dc_->DrawBitmap(bmp, &dst, 1.0f, im, nullptr, nullptr);
        } else {
            rt_->DrawBitmap(bmp, dst, 1.0f, physZoom >= 3.5f
                ? D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
        rt_->SetTransform(D2D1::Matrix3x2F::Identity());

        rt_->PopAxisAlignedClip();
    }

    D2D1_RECT_F CropImgToScreen(const D2D1_RECT_F& imgCrop) const {
        D2D1_RECT_F imgScreen{};
        GetImageScreenRect(imgScreen);
        return D2D1::RectF(
            imgScreen.left + imgCrop.left * zoom_,
            imgScreen.top  + imgCrop.top  * zoom_,
            imgScreen.left + imgCrop.right * zoom_,
            imgScreen.top  + imgCrop.bottom * zoom_
        );
    }

    void DrawCropOverlay() {
        D2D1_RECT_F sel = CropImgToScreen(cropRect_);

        brush_->SetColor(Palette::CropMask());
        D2D1_SIZE_F sz = rt_->GetSize();
        rt_->FillRectangle(D2D1::RectF(0, 0, sz.width, sel.top), brush_.Get());
        rt_->FillRectangle(D2D1::RectF(0, sel.bottom, sz.width, sz.height), brush_.Get());
        rt_->FillRectangle(D2D1::RectF(0, sel.top, sel.left, sel.bottom), brush_.Get());
        rt_->FillRectangle(D2D1::RectF(sel.right, sel.top, sz.width, sel.bottom), brush_.Get());

        float sw = sel.right - sel.left;
        float sh = sel.bottom - sel.top;
        if (sw > 36.0f && sh > 36.0f) {
            brush_->SetColor(Palette::CropGrid());
            rt_->DrawLine(D2D1::Point2F(sel.left + sw / 3.0f, sel.top), D2D1::Point2F(sel.left + sw / 3.0f, sel.bottom), brush_.Get(), 1.0f);
            rt_->DrawLine(D2D1::Point2F(sel.left + 2.0f * sw / 3.0f, sel.top), D2D1::Point2F(sel.left + 2.0f * sw / 3.0f, sel.bottom), brush_.Get(), 1.0f);
            rt_->DrawLine(D2D1::Point2F(sel.left, sel.top + sh / 3.0f), D2D1::Point2F(sel.right, sel.top + sh / 3.0f), brush_.Get(), 1.0f);
            rt_->DrawLine(D2D1::Point2F(sel.left, sel.top + 2.0f * sh / 3.0f), D2D1::Point2F(sel.right, sel.top + 2.0f * sh / 3.0f), brush_.Get(), 1.0f);
        }

        brush_->SetColor(Palette::CropStroke());
        rt_->DrawRectangle(sel, brush_.Get(), 1.4f);

        const float L = (std::min)(16.0f, (std::min)(sw, sh) * 0.35f);
        const float th = 3.0f;
        rt_->DrawLine(D2D1::Point2F(sel.left - 1, sel.top), D2D1::Point2F(sel.left + L, sel.top), brush_.Get(), th);
        rt_->DrawLine(D2D1::Point2F(sel.left, sel.top - 1), D2D1::Point2F(sel.left, sel.top + L), brush_.Get(), th);
        rt_->DrawLine(D2D1::Point2F(sel.right + 1, sel.top), D2D1::Point2F(sel.right - L, sel.top), brush_.Get(), th);
        rt_->DrawLine(D2D1::Point2F(sel.right, sel.top - 1), D2D1::Point2F(sel.right, sel.top + L), brush_.Get(), th);
        rt_->DrawLine(D2D1::Point2F(sel.left - 1, sel.bottom), D2D1::Point2F(sel.left + L, sel.bottom), brush_.Get(), th);
        rt_->DrawLine(D2D1::Point2F(sel.left, sel.bottom + 1), D2D1::Point2F(sel.left, sel.bottom - L), brush_.Get(), th);
        rt_->DrawLine(D2D1::Point2F(sel.right + 1, sel.bottom), D2D1::Point2F(sel.right - L, sel.bottom), brush_.Get(), th);
        rt_->DrawLine(D2D1::Point2F(sel.right, sel.bottom + 1), D2D1::Point2F(sel.right, sel.bottom - L), brush_.Get(), th);

        float mx = (sel.left + sel.right) * 0.5f;
        float my = (sel.top + sel.bottom) * 0.5f;
        if (sw > 50.0f) {
            rt_->DrawLine(D2D1::Point2F(mx - 8, sel.top), D2D1::Point2F(mx + 8, sel.top), brush_.Get(), th);
            rt_->DrawLine(D2D1::Point2F(mx - 8, sel.bottom), D2D1::Point2F(mx + 8, sel.bottom), brush_.Get(), th);
        }
        if (sh > 50.0f) {
            rt_->DrawLine(D2D1::Point2F(sel.left, my - 8), D2D1::Point2F(sel.left, my + 8), brush_.Get(), th);
            rt_->DrawLine(D2D1::Point2F(sel.right, my - 8), D2D1::Point2F(sel.right, my + 8), brush_.Get(), th);
        }

        if (EnsureTextFormats()) {
            int cw = (std::max)(1, (int)std::lround(cropRect_.right - cropRect_.left));
            int ch = (std::max)(1, (int)std::lround(cropRect_.bottom - cropRect_.top));
            std::wstring dimTxt = std::to_wstring(cw) + L" × " + std::to_wstring(ch) + L" px";
            float bw = 112.0f, bh = 25.0f;
            float bx = sel.left;
            float by = (sel.top > 70.0f) ? (sel.top - bh - 8.0f) : (sel.top + 8.0f);
            D2D1_RECT_F badge = D2D1::RectF(bx, by, bx + bw, by + bh);
            brush_->SetColor(Palette::Surface());
            rt_->FillRoundedRectangle(D2D1::RoundedRect(badge, 6.0f, 6.0f), brush_.Get());
            brush_->SetColor(Palette::Border());
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(badge, 6.0f, 6.0f), brush_.Get(), 1.0f);
            brush_->SetColor(Palette::TextPrimary());
            rt_->DrawTextW(dimTxt.c_str(), (UINT32)dimTxt.size(), tfUi_.Get(), badge, brush_.Get());
        }
    }

    void DrawSideChevrons() {
        if (folderFiles_.size() <= 1 || hudAlpha_ < 0.02f) return;

        auto drawChevron = [&](bool isLeft) {
            const D2D1_RECT_F rc = ChevronRect(isLeft);
            if (rc.right <= rc.left) return;
            bool hov = PtInRectF(rc, mouseX_, mouseY_);
            float a = hudAlpha_ * (hov ? 1.0f : (NearChevron(isLeft) ? 0.85f : 0.35f));
            if (a < 0.02f) return;

            D2D1_COLOR_F bg = hov ? Palette::Hover() : Palette::Surface();
            bg.a *= a;
            brush_->SetColor(bg);
            rt_->FillRoundedRectangle(D2D1::RoundedRect(rc, 10.0f, 10.0f), brush_.Get());

            D2D1_COLOR_F bd = Palette::Border(); bd.a *= a;
            brush_->SetColor(bd);
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(rc, 10.0f, 10.0f), brush_.Get(), 1.0f);

            D2D1_COLOR_F ic = Palette::IconNormal(); ic.a *= a;
            DrawVectorIcon(isLeft ? ToolAction::Prev : ToolAction::Next, rc, ic);
        };

        drawChevron(true);
        drawChevron(false);
    }

    void DrawToolbar() {
        float a = cropMode_ ? 1.0f : hudAlpha_;
        if (a < 0.02f || !EnsureTextFormats()) return;

        D2D1_COLOR_F sh = Palette::Shadow(); sh.a *= a;
        brush_->SetColor(sh);
        D2D1_RECT_F shRc = toolbarRect_;
        shRc.top += 3.0f; shRc.bottom += 5.0f; shRc.left -= 1.0f; shRc.right += 1.0f;
        rt_->FillRoundedRectangle(D2D1::RoundedRect(shRc, 12.0f, 12.0f), brush_.Get());

        D2D1_COLOR_F bg = Palette::Surface(); bg.a *= a;
        brush_->SetColor(bg);
        rt_->FillRoundedRectangle(D2D1::RoundedRect(toolbarRect_, 11.0f, 11.0f), brush_.Get());

        D2D1_COLOR_F bd = Palette::Border(); bd.a *= a;
        brush_->SetColor(bd);
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(toolbarRect_, 11.0f, 11.0f), brush_.Get(), 1.0f);

        const UiButton* hoveredBtn = nullptr;
        for (const auto& b : buttons_) {
            bool hov = PtInRectF(b.rect, mouseX_, mouseY_);
            if (hov) hoveredBtn = &b;

            if (b.primary) {
                D2D1_COLOR_F fill = hov ? Palette::PrimaryHover() : Palette::PrimaryFill();
                fill.a *= a;
                brush_->SetColor(fill);
                rt_->FillRoundedRectangle(D2D1::RoundedRect(b.rect, 7.0f, 7.0f), brush_.Get());
            } else if (hov || b.toggled) {
                D2D1_COLOR_F fill = b.danger && hov ? Palette::DangerHover()
                                  : (b.toggled ? Palette::Active() : Palette::Hover());
                fill.a *= a;
                brush_->SetColor(fill);
                rt_->FillRoundedRectangle(D2D1::RoundedRect(b.rect, 7.0f, 7.0f), brush_.Get());
            }

            if (b.isText) {
                D2D1_COLOR_F tc = b.primary ? Palette::PrimaryText() : Palette::TextPrimary();
                tc.a *= a;
                brush_->SetColor(tc);
                rt_->DrawTextW(b.label.c_str(), (UINT32)b.label.size(),
                    b.primary ? tfUiBold_.Get() : tfUi_.Get(), b.rect, brush_.Get());
            } else {
                D2D1_COLOR_F ic = b.enabled ? (b.toggled ? Palette::TextPrimary() : Palette::IconNormal()) : Palette::IconDisabled();
                ic.a *= a;
                DrawVectorIcon(b.action, b.rect, ic);
            }
        }

        for (size_t i = 0; i + 1 < buttons_.size(); ++i) {
            float gap = buttons_[i + 1].rect.left - buttons_[i].rect.right;
            if (gap > 8.0f) {
                float sx = (buttons_[i].rect.right + buttons_[i + 1].rect.left) * 0.5f;
                D2D1_COLOR_F sep = Palette::Border(); sep.a *= (a * 0.75f);
                brush_->SetColor(sep);
                rt_->DrawLine(D2D1::Point2F(sx, toolbarRect_.top + 11.0f),
                              D2D1::Point2F(sx, toolbarRect_.bottom - 11.0f), brush_.Get(), 1.0f);
            }
        }

        if (hoveredBtn && !hoveredBtn->tooltip.empty() && a > 0.7f) {
            float tw = (std::max)(80.0f, hoveredBtn->tooltip.size() * 6.8f + 18.0f);
            float th = 25.0f;
            float cx = (hoveredBtn->rect.left + hoveredBtn->rect.right) * 0.5f;
            D2D1_SIZE_F sz = rt_->GetSize();
            float tx = std::clamp(cx - tw * 0.5f, 8.0f, sz.width - tw - 8.0f);
            float ty = toolbarRect_.top - th - 8.0f;
            D2D1_RECT_F tr = D2D1::RectF(tx, ty, tx + tw, ty + th);
            brush_->SetColor(Palette::SurfaceSolid());
            rt_->FillRoundedRectangle(D2D1::RoundedRect(tr, 6.0f, 6.0f), brush_.Get());
            brush_->SetColor(Palette::Border());
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(tr, 6.0f, 6.0f), brush_.Get(), 1.0f);
            brush_->SetColor(Palette::TextPrimary());
            rt_->DrawTextW(hoveredBtn->tooltip.c_str(), (UINT32)hoveredBtn->tooltip.size(), tfUi_.Get(), tr, brush_.Get());
        }
    }

    void DrawThumbnailStrip(D2D1_SIZE_F sz) {
        D2D1_RECT_F stripRc = D2D1::RectF(0.0f, sz.height - STRIP_HEIGHT, sz.width, sz.height);
        brush_->SetColor(Palette::StripBg());
        rt_->FillRectangle(stripRc, brush_.Get());
        brush_->SetColor(Palette::BorderSubtle());
        rt_->DrawLine(D2D1::Point2F(0.0f, stripRc.top), D2D1::Point2F(sz.width, stripRc.top), brush_.Get(), 1.0f);

        rt_->PushAxisAlignedClip(stripRc, D2D1_ANTIALIAS_MODE_ALIASED);

        float totalW = folderFiles_.size() * THUMB_STEP + 24.0f;
        float startOffset = (totalW < sz.width) ? (sz.width - totalW) * 0.5f + 12.0f : (12.0f - thumbScrollX_);
        float ty = stripRc.top + (STRIP_HEIGHT - THUMB_H) * 0.5f;

        size_t firstIdx = (size_t)(std::max)(0.0f, std::floor((0.0f - startOffset) / THUMB_STEP));
        size_t lastIdx = (std::min)(folderFiles_.size(), (size_t)std::ceil((sz.width - startOffset) / THUMB_STEP) + 1);

        for (size_t i = firstIdx; i < lastIdx; ++i) {
            float tx = startOffset + i * THUMB_STEP;
            D2D1_RECT_F slot = D2D1::RectF(tx, ty, tx + THUMB_W, ty + THUMB_H);
            bool isSel = (i == currentIndex_);
            bool isHov = PtInRectF(slot, mouseX_, mouseY_);

            brush_->SetColor(D2D1::ColorF(0.145f, 0.145f, 0.145f, 1.0f));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(slot, 5.0f, 5.0f), brush_.Get());

            auto it = thumbBitmaps_.find(i);
            if (it != thumbBitmaps_.end() && it->second) {
                D2D1_SIZE_F bsz = it->second->GetSize();
                int rot = isSel ? (((rotationSteps_ % 4) + 4) % 4) : 0;
                bool fl = isSel ? flipH_ : false;
                float effW = (rot % 2 == 1) ? bsz.height : bsz.width;
                float effH = (rot % 2 == 1) ? bsz.width  : bsz.height;
                float s = (std::min)((THUMB_W - 4.0f) / effW, (THUMB_H - 4.0f) / effH);
                float opacity = isSel ? 1.0f : (isHov ? 0.92f : 0.72f);

                if (rot == 0 && !fl) {
                    float dw = bsz.width * s;
                    float dh = bsz.height * s;
                    D2D1_RECT_F dst = D2D1::RectF(
                        tx + (THUMB_W - dw) * 0.5f, ty + (THUMB_H - dh) * 0.5f,
                        tx + (THUMB_W + dw) * 0.5f, ty + (THUMB_H + dh) * 0.5f);
                    rt_->DrawBitmap(it->second.Get(), dst, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                } else {
                    float cx = tx + THUMB_W * 0.5f;
                    float cy = ty + THUMB_H * 0.5f;
                    D2D1::Matrix3x2F m =
                        D2D1::Matrix3x2F::Translation(-bsz.width * 0.5f, -bsz.height * 0.5f) *
                        D2D1::Matrix3x2F::Rotation(rot * 90.0f) *
                        D2D1::Matrix3x2F::Scale(fl ? -s : s, s) *
                        D2D1::Matrix3x2F::Translation(cx, cy);
                    rt_->SetTransform(m);
                    rt_->DrawBitmap(it->second.Get(), D2D1::RectF(0, 0, bsz.width, bsz.height),
                                    opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
                }
            }

            const bool raw = pachiri_raw::IsRaw(folderFiles_[i]);
            const std::vector<std::wstring> behind = HiddenBehind(folderFiles_[i]);
            if ((raw || !behind.empty()) && EnsureTextFormats()) {
                const std::wstring tag = behind.empty() ? L"RAW" : L"RAW+" + UpperExt(raw ? behind.front() : folderFiles_[i]);
                const D2D1_RECT_F rc = D2D1::RectF(slot.right - 10.0f - 5.4f * (float)tag.size(), slot.bottom - 16.0f, slot.right - 3.0f, slot.bottom - 3.0f);
                brush_->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.72f));
                rt_->FillRoundedRectangle(D2D1::RoundedRect(rc, 3.0f, 3.0f), brush_.Get());
                brush_->SetColor(Palette::TextPrimary());
                rt_->DrawTextW(tag.c_str(), (UINT32)tag.size(), tfBadge_.Get(), rc, brush_.Get());
            }

            if (isSel) {
                brush_->SetColor(Palette::PrimaryFill());
                rt_->DrawRoundedRectangle(D2D1::RoundedRect(slot, 5.0f, 5.0f), brush_.Get(), 2.0f);
            } else if (isHov) {
                brush_->SetColor(Palette::TextMuted());
                rt_->DrawRoundedRectangle(D2D1::RoundedRect(slot, 5.0f, 5.0f), brush_.Get(), 1.2f);
            } else {
                brush_->SetColor(Palette::BorderSubtle());
                rt_->DrawRoundedRectangle(D2D1::RoundedRect(slot, 5.0f, 5.0f), brush_.Get(), 1.0f);
            }
        }

        rt_->PopAxisAlignedClip();
    }

    void DrawInfoOverlay() {
        if (image_.path.empty() || !EnsureTextFormats()) return;
        if (infoSections_.empty()) RefreshDetailsIfVisible();

        D2D1_SIZE_F sz = rt_->GetSize();
        const float panelW = 368.0f;
        const float padX = 14.0f;
        const float headerH = 38.0f;
        const float labelW = 132.0f;
        const float valW = panelW - padX * 2.0f - labelW - 14.0f; // Extra room for thin scrollbar

        // Layouts are cached per image in BuildInfoLayouts() (no DirectWrite measuring per frame)
        (void)valW;
        const auto& measured = infoLayouts_;
        float contentH = infoContentH_;

        float topY = TOPBAR_HEIGHT + 12.0f;
        float bottomLimit = sz.height - GetViewportBottomMargin() - 78.0f;
        float maxPanelH = (std::max)(160.0f, bottomLimit - topY);
        float panelH = (std::min)(maxPanelH, headerH + contentH);

        infoPanelRect_ = D2D1::RectF(16.0f, topY, 16.0f + panelW, topY + panelH);
        float bodyH = panelH - headerH;
        infoMaxScrollY_ = (std::max)(0.0f, contentH - bodyH);
        infoScrollY_ = std::clamp(infoScrollY_, 0.0f, infoMaxScrollY_);

        // Subtle shadow + neutral dark card
        D2D1_RECT_F shRc = infoPanelRect_;
        shRc.top += 3.0f; shRc.bottom += 5.0f; shRc.left -= 1.0f; shRc.right += 1.0f;
        brush_->SetColor(Palette::Shadow());
        rt_->FillRoundedRectangle(D2D1::RoundedRect(shRc, 12.0f, 12.0f), brush_.Get());

        brush_->SetColor(Palette::Surface());
        rt_->FillRoundedRectangle(D2D1::RoundedRect(infoPanelRect_, 11.0f, 11.0f), brush_.Get());
        brush_->SetColor(Palette::Border());
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(infoPanelRect_, 11.0f, 11.0f), brush_.Get(), 1.0f);

        // Header bar: "Detalles" + "Copiar" button + "×" close button
        D2D1_RECT_F titleRc = D2D1::RectF(infoPanelRect_.left + padX, infoPanelRect_.top, infoPanelRect_.right - 104.0f, infoPanelRect_.top + headerH);
        brush_->SetColor(Palette::TextPrimary());
        rt_->DrawTextW(L"Detalles", 8, tfTopTitle_.Get(), titleRc, brush_.Get());

        infoCloseBtnRect_ = D2D1::RectF(infoPanelRect_.right - 32.0f, infoPanelRect_.top + 6.0f, infoPanelRect_.right - 8.0f, infoPanelRect_.top + headerH - 6.0f);
        infoCopyBtnRect_  = D2D1::RectF(infoCloseBtnRect_.left - 62.0f, infoPanelRect_.top + 6.0f, infoCloseBtnRect_.left - 6.0f, infoPanelRect_.top + headerH - 6.0f);

        bool copyHov = PtInRectF(infoCopyBtnRect_, mouseX_, mouseY_);
        brush_->SetColor(copyHov ? Palette::Active() : Palette::Hover());
        rt_->FillRoundedRectangle(D2D1::RoundedRect(infoCopyBtnRect_, 6.0f, 6.0f), brush_.Get());
        brush_->SetColor(Palette::TextPrimary());
        rt_->DrawTextW(L"Copiar", 6, tfUi_.Get(), infoCopyBtnRect_, brush_.Get());

        bool closeHov = PtInRectF(infoCloseBtnRect_, mouseX_, mouseY_);
        if (closeHov) {
            brush_->SetColor(Palette::Hover());
            rt_->FillRoundedRectangle(D2D1::RoundedRect(infoCloseBtnRect_, 6.0f, 6.0f), brush_.Get());
        }
        DrawVectorIcon(ToolAction::WinClose, infoCloseBtnRect_, closeHov ? Palette::PrimaryHover() : Palette::IconNormal());

        brush_->SetColor(Palette::BorderSubtle());
        rt_->DrawLine(D2D1::Point2F(infoPanelRect_.left + 1.0f, infoPanelRect_.top + headerH),
                      D2D1::Point2F(infoPanelRect_.right - 1.0f, infoPanelRect_.top + headerH), brush_.Get(), 1.0f);

        // Scrollable body
        D2D1_RECT_F bodyRc = D2D1::RectF(infoPanelRect_.left + 1.0f, infoPanelRect_.top + headerH + 1.0f,
                                         infoPanelRect_.right - 1.0f, infoPanelRect_.bottom - 1.0f);
        rt_->PushAxisAlignedClip(bodyRc, D2D1_ANTIALIAS_MODE_ALIASED);

        float y = bodyRc.top + 8.0f - infoScrollY_;
        for (size_t s = 0; s < measured.size(); ++s) {
            if (s > 0) {
                y += 4.0f;
                if (y >= bodyRc.top - 2.0f && y <= bodyRc.bottom + 2.0f) {
                    brush_->SetColor(Palette::BorderSubtle());
                    rt_->DrawLine(D2D1::Point2F(infoPanelRect_.left + padX, y),
                                  D2D1::Point2F(infoPanelRect_.right - padX - 6.0f, y), brush_.Get(), 1.0f);
                }
                y += 6.0f;
            }
            if (y + 22.0f >= bodyRc.top && y <= bodyRc.bottom) {
                brush_->SetColor(Palette::TextMuted());
                D2D1_RECT_F shR = D2D1::RectF(infoPanelRect_.left + padX, y, infoPanelRect_.right - padX, y + 20.0f);
                rt_->DrawTextW(measured[s].title.c_str(), (UINT32)measured[s].title.size(), tfSectionHdr_.Get(), shR, brush_.Get());
            }
            y += 22.0f;

            for (const auto& mr : measured[s].rows) {
                if (y + mr.height >= bodyRc.top && y <= bodyRc.bottom) {
                    brush_->SetColor(Palette::TextMuted());
                    D2D1_RECT_F lr = D2D1::RectF(infoPanelRect_.left + padX, y, infoPanelRect_.left + padX + labelW - 6.0f, y + mr.height);
                    rt_->DrawTextW(mr.label.c_str(), (UINT32)mr.label.size(), tfSmallLeft_.Get(), lr, brush_.Get());

                    if (mr.valLayout) {
                        brush_->SetColor(Palette::TextPrimary());
                        rt_->DrawTextLayout(D2D1::Point2F(infoPanelRect_.left + padX + labelW, y), mr.valLayout.Get(), brush_.Get());
                    }
                }
                y += mr.height + 2.0f;
            }
        }

        // Sleek neutral thin scrollbar indicator when scrollable
        if (infoMaxScrollY_ > 1.0f) {
            float trackTop = bodyRc.top + 6.0f;
            float trackH = bodyH - 12.0f;
            float thumbH = (std::max)(26.0f, trackH * (bodyH / contentH));
            float thumbY = trackTop + (trackH - thumbH) * (infoScrollY_ / infoMaxScrollY_);
            D2D1_RECT_F sb = D2D1::RectF(infoPanelRect_.right - 7.0f, thumbY, infoPanelRect_.right - 3.5f, thumbY + thumbH);
            brush_->SetColor(Palette::Active());
            rt_->FillRoundedRectangle(D2D1::RoundedRect(sb, 2.0f, 2.0f), brush_.Get());
        }

        rt_->PopAxisAlignedClip();
    }

    void DrawToast(D2D1_SIZE_F sz) {
        if (toastAlpha_ <= 0.01f || toastText_.empty() || !EnsureTextFormats()) return;
        float tw = (std::max)(150.0f, (std::min)(sz.width - 40.0f, toastText_.size() * 7.2f + 32.0f));
        float th = 32.0f;
        float topY = TOPBAR_HEIGHT + 10.0f;
        D2D1_RECT_F rc = D2D1::RectF((sz.width - tw) * 0.5f, topY, (sz.width + tw) * 0.5f, topY + th);
        D2D1_COLOR_F bg = Palette::Surface(); bg.a *= toastAlpha_;
        brush_->SetColor(bg);
        rt_->FillRoundedRectangle(D2D1::RoundedRect(rc, 9.0f, 9.0f), brush_.Get());
        D2D1_COLOR_F bd = Palette::Border(); bd.a *= toastAlpha_;
        brush_->SetColor(bd);
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(rc, 9.0f, 9.0f), brush_.Get(), 1.0f);
        D2D1_COLOR_F tc = Palette::TextPrimary(); tc.a *= toastAlpha_;
        brush_->SetColor(tc);
        rt_->DrawTextW(toastText_.c_str(), (UINT32)toastText_.size(), tfUi_.Get(), rc, brush_.Get());
    }

    // ---- Crop Hit-Testing ----
    CropHandle HitTestCrop(float sx, float sy) const {
        D2D1_RECT_F sel = CropImgToScreen(cropRect_);
        const float tol = 10.0f;
        bool nearL = std::fabs(sx - sel.left) <= tol;
        bool nearR = std::fabs(sx - sel.right) <= tol;
        bool nearT = std::fabs(sy - sel.top) <= tol;
        bool nearB = std::fabs(sy - sel.bottom) <= tol;
        bool inX = sx >= sel.left - tol && sx <= sel.right + tol;
        bool inY = sy >= sel.top - tol && sy <= sel.bottom + tol;

        if (nearL && nearT) return CropHandle::NW;
        if (nearR && nearT) return CropHandle::NE;
        if (nearL && nearB) return CropHandle::SW;
        if (nearR && nearB) return CropHandle::SE;
        if (nearT && inX) return CropHandle::N;
        if (nearB && inX) return CropHandle::S;
        if (nearL && inY) return CropHandle::W;
        if (nearR && inY) return CropHandle::E;
        if (PtInRectF(sel, sx, sy)) return CropHandle::Move;
        return CropHandle::NewBox;
    }

    void UpdateCropCursor(float sx, float sy) {
        if (PtInRectF(toolbarRect_, sx, sy) || sy < TOPBAR_HEIGHT) {
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return;
        }
        CropHandle h = (cropDragging_ != CropHandle::None) ? cropDragging_ : HitTestCrop(sx, sy);
        LPCWSTR cid = IDC_CROSS;
        switch (h) {
            case CropHandle::NW: case CropHandle::SE: cid = IDC_SIZENWSE; break;
            case CropHandle::NE: case CropHandle::SW: cid = IDC_SIZENESW; break;
            case CropHandle::N:  case CropHandle::S:  cid = IDC_SIZENS;   break;
            case CropHandle::W:  case CropHandle::E:  cid = IDC_SIZEWE;   break;
            case CropHandle::Move: cid = IDC_SIZEALL; break;
            default: cid = IDC_CROSS; break;
        }
        SetCursor(LoadCursorW(nullptr, cid));
    }

    void ApplyCropDrag(float sx, float sy) {
        D2D1_RECT_F imgSc{};
        GetImageScreenRect(imgSc);
        float iw = 0, ih = 0;
        GetDisplayedImageSize(iw, ih);
        if (iw <= 0 || ih <= 0) return;

        float ix = std::clamp((sx - imgSc.left) / zoom_, 0.0f, iw);
        float iy = std::clamp((sy - imgSc.top) / zoom_, 0.0f, ih);
        const float minSz = (std::min)(16.0f, (std::min)(iw, ih));

        if (cropDragging_ == CropHandle::Move) {
            float dx = (sx - dragStartX_) / zoom_;
            float dy = (sy - dragStartY_) / zoom_;
            float w = cropStartRect_.right - cropStartRect_.left;
            float h = cropStartRect_.bottom - cropStartRect_.top;
            float nl = std::clamp(cropStartRect_.left + dx, 0.0f, iw - w);
            float nt = std::clamp(cropStartRect_.top + dy, 0.0f, ih - h);
            cropRect_ = D2D1::RectF(nl, nt, nl + w, nt + h);
            return;
        }

        if (cropDragging_ == CropHandle::NewBox) {
            float ax = std::clamp((dragStartX_ - imgSc.left) / zoom_, 0.0f, iw);
            float ay = std::clamp((dragStartY_ - imgSc.top) / zoom_, 0.0f, ih);
            float l = (std::min)(ax, ix), r = (std::max)(ax, ix);
            float t = (std::min)(ay, iy), b = (std::max)(ay, iy);
            if (cropAspect_ > 0.0f) {
                float w = r - l;
                float h = w / cropAspect_;
                if (iy < ay) t = (std::max)(0.0f, ay - h); else b = (std::min)(ih, ay + h);
                w = (b - t) * cropAspect_;
                if (ix < ax) l = (std::max)(0.0f, ax - w); else r = (std::min)(iw, ax + w);
            }
            if (r - l >= minSz && b - t >= minSz) {
                cropRect_ = D2D1::RectF(l, t, r, b);
            }
            return;
        }

        D2D1_RECT_F nr = cropStartRect_;
        if (cropDragging_ == CropHandle::NW || cropDragging_ == CropHandle::W || cropDragging_ == CropHandle::SW)
            nr.left = std::clamp(ix, 0.0f, nr.right - minSz);
        if (cropDragging_ == CropHandle::NE || cropDragging_ == CropHandle::E || cropDragging_ == CropHandle::SE)
            nr.right = std::clamp(ix, nr.left + minSz, iw);
        if (cropDragging_ == CropHandle::NW || cropDragging_ == CropHandle::N || cropDragging_ == CropHandle::NE)
            nr.top = std::clamp(iy, 0.0f, nr.bottom - minSz);
        if (cropDragging_ == CropHandle::SW || cropDragging_ == CropHandle::S || cropDragging_ == CropHandle::SE)
            nr.bottom = std::clamp(iy, nr.top + minSz, ih);

        if (cropAspect_ > 0.0f) {
            float w = nr.right - nr.left;
            float h = nr.bottom - nr.top;
            if (cropDragging_ == CropHandle::N || cropDragging_ == CropHandle::S) {
                float targetW = h * cropAspect_;
                float cx = (nr.left + nr.right) * 0.5f;
                nr.left = std::clamp(cx - targetW * 0.5f, 0.0f, iw - targetW);
                nr.right = nr.left + targetW;
            } else {
                float targetH = w / cropAspect_;
                if (cropDragging_ == CropHandle::NW || cropDragging_ == CropHandle::NE) {
                    nr.top = (std::max)(0.0f, nr.bottom - targetH);
                    float actualW = (nr.bottom - nr.top) * cropAspect_;
                    if (cropDragging_ == CropHandle::NW) nr.left = nr.right - actualW;
                    else nr.right = nr.left + actualW;
                } else {
                    nr.bottom = (std::min)(ih, nr.top + targetH);
                    float actualW = (nr.bottom - nr.top) * cropAspect_;
                    if (cropDragging_ == CropHandle::SW || cropDragging_ == CropHandle::W) nr.left = nr.right - actualW;
                    else nr.right = nr.left + actualW;
                }
            }
        }
        cropRect_ = nr;
    }

    // ---- Execute UI Action ----
    void ExecuteAction(ToolAction act) {
        switch (act) {
            case ToolAction::WinMinimize: ShowWindow(hwnd_, SW_MINIMIZE); break;
            case ToolAction::WinMaximize:
                if (fullscreen_) ToggleFullscreen();
                else ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
                break;
            case ToolAction::WinClose: PostMessageW(hwnd_, WM_CLOSE, 0, 0); break;
            case ToolAction::Prev: Navigate(-1); break;
            case ToolAction::Next: Navigate(1); break;
            case ToolAction::ZoomOut: {
                D2D1_RECT_F vp = GetViewportRect();
                ZoomBy(1.0f / 1.25f, (vp.left + vp.right) * 0.5f, (vp.top + vp.bottom) * 0.5f);
                break;
            }
            case ToolAction::ZoomIn: {
                D2D1_RECT_F vp = GetViewportRect();
                ZoomBy(1.25f, (vp.left + vp.right) * 0.5f, (vp.top + vp.bottom) * 0.5f);
                break;
            }
            case ToolAction::ZoomReset: SetZoom100(); break;
            case ToolAction::RotateLeft: RotateBy(-1); break;
            case ToolAction::RotateRight: RotateBy(1); break;
            case ToolAction::FlipH: ToggleFlipH(); break;
            case ToolAction::SaveEdit: SaveCurrentTransform(true); break;
            case ToolAction::CropToggle: if (cropMode_) ExitCropMode(); else EnterCropMode(); break;
            case ToolAction::ThumbsToggle: ToggleThumbnails(); break;
            case ToolAction::JoinToggle:   ToggleJoin(); break;
            case ToolAction::CheckerToggle: ToggleCheckerboard(); break;
            case ToolAction::InfoToggle: ToggleInfo(); break;
            case ToolAction::Fullscreen: ToggleFullscreen(); break;
            case ToolAction::Delete: DeleteCurrentToRecycleBin(); break;
            case ToolAction::Print: PrintCurrent(); break;
            case ToolAction::OpenFile: OpenFileDialog(); break;
            case ToolAction::Retry: LoadCurrentIndex(); break;
            case ToolAction::GetExtension: pachiri_codecs::OpenStore(hwnd_, errorProduct_); break;
            case ToolAction::SetupInstall: StartSetup(); break;
            case ToolAction::SetupDefaults: pachiri_setup::OpenDefaultAppsSettings(hwnd_); break;
            case ToolAction::CropAspectFree: SetCropAspect(0.0f); break;
            case ToolAction::CropAspect1_1:  SetCropAspect(1.0f); break;
            case ToolAction::CropAspect16_9: SetCropAspect(16.0f / 9.0f); break;
            case ToolAction::CropAspect4_3:  SetCropAspect(4.0f / 3.0f); break;
            case ToolAction::CropSaveCopy:   ApplyCrop(false); break;
            case ToolAction::CropOverwrite:  ApplyCrop(true); break;
            case ToolAction::CropCancel:     ExitCropMode(); break;
            default: break;
        }
    }

    bool HitTestThumbStrip(float x, float y, size_t& outIdx) const {
        if (!StripOn() || cropMode_ || folderFiles_.size() <= 1) return false;
        D2D1_SIZE_F sz = GetClientDips();
        if (y < sz.height - STRIP_HEIGHT) return false;
        float totalW = folderFiles_.size() * THUMB_STEP + 24.0f;
        float startOffset = (totalW < sz.width) ? (sz.width - totalW) * 0.5f + 12.0f : (12.0f - thumbScrollX_);
        float relX = x - startOffset;
        if (relX < 0.0f) return false;
        size_t idx = (size_t)(relX / THUMB_STEP);
        float inSlot = relX - idx * THUMB_STEP;
        if (idx < folderFiles_.size() && inSlot <= THUMB_W) {
            outIdx = idx;
            return true;
        }
        return false;
    }

    // ---- Window Procedure ----
    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        PachiriApp* app = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            app = reinterpret_cast<PachiriApp*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
            app->hwnd_ = hwnd;
        } else {
            app = reinterpret_cast<PachiriApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (app) return app->WndProc(msg, wp, lp);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    LRESULT WndProc(UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
        case WM_NCCALCSIZE: {
            if (wp == TRUE && !fullscreen_) {
                auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp);
                if (IsZoomed(hwnd_)) {
                    UINT d = (UINT)dpi_;
                    int fx = GetSystemMetricsForDpi(SM_CXFRAME, d) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, d);
                    int fy = GetSystemMetricsForDpi(SM_CYFRAME, d) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, d);
                    params->rgrc[0].left   += fx;
                    params->rgrc[0].top    += fy;
                    params->rgrc[0].right  -= fx;
                    params->rgrc[0].bottom -= fy;
                }
                return 0;
            }
            break;
        }

        case WM_NCHITTEST: {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(hwnd_, &pt);
            RECT rc{};
            GetClientRect(hwnd_, &rc);
            int w = rc.right - rc.left;
            int h = rc.bottom - rc.top;

            // Native edge resizing when not maximized or fullscreen
            if (!IsZoomed(hwnd_) && !fullscreen_) {
                int border = (int)(6.0f * dpi_ / 96.0f);
                bool left   = pt.x < border;
                bool right  = pt.x >= w - border;
                bool top    = pt.y < border;
                bool bottom = pt.y >= h - border;
                if (top && left)     return HTTOPLEFT;
                if (top && right)    return HTTOPRIGHT;
                if (bottom && left)  return HTBOTTOMLEFT;
                if (bottom && right) return HTBOTTOMRIGHT;
                if (left)            return HTLEFT;
                if (right)           return HTRIGHT;
                if (top)             return HTTOP;
                if (bottom)          return HTBOTTOM;
            }

            float dx = pt.x * 96.0f / dpi_;
            float dy = pt.y * 96.0f / dpi_;
            float clientW = w * 96.0f / dpi_;

            // Top overlay bar: left area is native drag/snap caption; right 3 buttons are client clicks
            if (dy < TOPBAR_HEIGHT) {
                if (dx >= clientW - WINBTN_W * 3.0f) {
                    // Report the maximize button as such: Windows 11 then shows its Snap Layouts menu on hover
                    if (!fullscreen_ && dy < WINBTN_H && dx >= clientW - WINBTN_W * 2.0f && dx < clientW - WINBTN_W) {
                        return HTMAXBUTTON;
                    }
                    return HTCLIENT;
                }
                return HTCAPTION;
            }
            return HTCLIENT;
        }

        // Clicks on the maximize button arrive as non-client messages (because of HTMAXBUTTON):
        // handle them ourselves so Windows doesn't draw its classic caption button.
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK:
            if (wp == HTMAXBUTTON) {
                ncMaxPressed_ = true;
                return 0;
            }
            ncMaxPressed_ = false;
            break;

        case WM_NCLBUTTONUP:
            if (wp == HTMAXBUTTON) {
                if (ncMaxPressed_) ExecuteAction(ToolAction::WinMaximize);
                ncMaxPressed_ = false;
                return 0;
            }
            ncMaxPressed_ = false;
            break;

        case WM_DISPLAYCHANGE:
            GetLargestMonitorSize(previewMaxW_, previewMaxH_);
            break;

        // Tell the shell where our self-drawn caption buttons are (Snap Layouts uses this to place its menu)
        case WM_GETTITLEBARINFOEX: {
            auto* ti = reinterpret_cast<TITLEBARINFOEX*>(lp);
            if (!ti || ti->cbSize < sizeof(TITLEBARINFOEX) || fullscreen_) break;
            RECT cr{};
            GetClientRect(hwnd_, &cr);
            POINT o{ 0, 0 };
            ClientToScreen(hwnd_, &o);
            float s = dpi_ / 96.0f;
            LONG bw = (LONG)std::lround(WINBTN_W * s);
            LONG bh = (LONG)std::lround(WINBTN_H * s);
            LONG right = o.x + cr.right;
            ti->rcTitleBar = { o.x, o.y, right, o.y + (LONG)std::lround(TOPBAR_HEIGHT * s) };
            RECT rClose = { right - bw, o.y, right, o.y + bh };
            RECT rMax = { rClose.left - bw, o.y, rClose.left, o.y + bh };
            RECT rMin = { rMax.left - bw, o.y, rMax.left, o.y + bh };
            for (int i = 0; i < CCHILDREN_TITLEBAR + 1; ++i) { ti->rgstate[i] = STATE_SYSTEM_INVISIBLE; ti->rgrect[i] = RECT{}; }
            ti->rgstate[0] = 0;
            ti->rgrect[2] = rMin;   ti->rgstate[2] = 0;
            ti->rgrect[3] = rMax;   ti->rgstate[3] = 0;
            ti->rgrect[5] = rClose; ti->rgstate[5] = 0;
            return 0;
        }

        case WM_SETCURSOR:
            // Keeps crop cursors stable (default handler reset them to an arrow on every move -> flicker)
            if (cropMode_ && LOWORD(lp) == HTCLIENT) {
                UpdateCropCursor(mouseX_, mouseY_);
                return TRUE;
            }
            break;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd_, &ps);
            Render(); // in video mode only the thumbnail strip, below the video
            EndPaint(hwnd_, &ps);
            return 0;
        }

        case WM_SIZE: {
            if (wp == SIZE_MINIMIZED) {
                minimized_ = true;
                KillTimer(hwnd_, TIMER_ANIM_GIF); // no GIF work while nobody can see it
                return 0;
            }
            if (minimized_) {
                minimized_ = false;
                if (image_.isAnimated && currentFrame_ < image_.frames.size()) {
                    SetTimer(hwnd_, TIMER_ANIM_GIF, image_.frames[currentFrame_].delayMs, nullptr);
                }
            }
            {
                UINT w = LOWORD(lp), h = HIWORD(lp);
                if (w > 0 && h > 0) {
                    if (rt_) rt_->Resize(D2D1::SizeU(w, h));
                    if (fitMode_) ResetViewFit();
                    else ClampPan();
                    CenterThumbStripOnCurrent();
                    RequestVisibleThumbnails();
                    if (VideoActive()) video_->Layout();
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
            }
            return 0;
        }

        case WM_DPICHANGED: {
            dpi_ = (float)HIWORD(wp);
            if (rt_) rt_->SetDpi(dpi_, dpi_);
            auto* prc = reinterpret_cast<RECT*>(lp);
            SetWindowPos(hwnd_, nullptr, prc->left, prc->top, prc->right - prc->left, prc->bottom - prc->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            if (fitMode_) ResetViewFit();
            UpdateThumbDecodeSize();
            SetupThumbnailsForFolder(); // re-decode thumbnails at the new screen density
            if (VideoActive()) video_->SetDpi(dpi_);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }

        case WM_APP_FULLRES_READY:
            OnFullResReady();
            return 0;

        case WM_APP_AWAY_READY:
            OnAwayReady();
            return 0;

        case WM_ACTIVATE:
            if (LOWORD(wp) != WA_INACTIVE) RetryIfFixed();
            break;

        case WM_APP_VIDEO_NAV:
            Navigate(wp ? 1 : -1);
            return 0;

        case WM_APP_SETUP_DONE:
            OnSetupDone(wp != 0);
            return 0;

        case WM_APP_SETUP_LAUNCHED:
            OnSetupLaunched(wp != 0);
            return 0;

        case WM_APP_THUMB_READY:
            DrainReadyThumbnails();
            return 0;

        case WM_APP_FOLDER_READY:
            OnFolderScanReady();
            return 0;

        case WM_TIMER: {
            if (wp == TIMER_ANIM_GIF && image_.isAnimated && !image_.frames.empty()) {
                currentFrame_ = (currentFrame_ + 1) % image_.frames.size();
                SetTimer(hwnd_, TIMER_ANIM_GIF, image_.frames[currentFrame_].delayMs, nullptr);
                InvalidateRect(hwnd_, nullptr, FALSE);
            } else if (wp == TIMER_AWAY) {
                InvalidateRect(hwnd_, nullptr, FALSE); // how much of it is here
            } else if (wp == TIMER_HUD_FADE) {
                bool needRepaint = false;
                ULONGLONG now = GetTickCount64();

                // Main HUD: visible if (crop/empty) OR (saved ShowHud is active AND cursor is inside window)
                float targetHud = (cropMode_ || image_.frames.empty() || (settings_.showHud && mouseInsideWindow_)) ? 1.0f : 0.0f;

                // Top-right Min/Max/Close buttons: visible whenever HUD is visible OR cursor approaches top-right zone
                D2D1_SIZE_F sz = GetClientDips();
                float targetWinBtns = (targetHud > 0.5f || IsNearWindowButtons(sz)) ? 1.0f : 0.0f;

                if (std::fabs(hudAlpha_ - targetHud) > 0.01f) {
                    float step = (targetHud > hudAlpha_) ? 0.25f : -0.25f;
                    hudAlpha_ = std::clamp(hudAlpha_ + step, 0.0f, 1.0f);
                    needRepaint = true;
                }

                if (std::fabs(winBtnsAlpha_ - targetWinBtns) > 0.01f) {
                    float step = (targetWinBtns > winBtnsAlpha_) ? 0.25f : -0.25f;
                    winBtnsAlpha_ = std::clamp(winBtnsAlpha_ + step, 0.0f, 1.0f);
                    needRepaint = true;
                }

                if (zoomAnimActive_) {
                    float nz = zoom_ + (zoomTarget_ - zoom_) * 0.35f;
                    if (std::fabs(nz - zoomTarget_) <= zoomTarget_ * 0.003f) {
                        nz = zoomTarget_;
                        zoomAnimActive_ = false; // final frame renders with high-quality filtering
                    }
                    ApplyZoomAt(nz, zoomAnchorX_, zoomAnchorY_);
                    needRepaint = true;
                }

                if (toastAlpha_ > 0.0f && (now - toastTicks_ > 2000)) {
                    toastAlpha_ = (std::max)(0.0f, toastAlpha_ - 0.08f);
                    needRepaint = true;
                }
                if (needRepaint) InvalidateRect(hwnd_, nullptr, FALSE);

                // Stop the timer as soon as everything has settled -> zero wakeups while idle
                bool settled = std::fabs(hudAlpha_ - targetHud) <= 0.01f &&
                               std::fabs(winBtnsAlpha_ - targetWinBtns) <= 0.01f &&
                               toastAlpha_ <= 0.0f && !zoomAnimActive_;
                if (settled) {
                    KillTimer(hwnd_, TIMER_HUD_FADE);
                    animTimerOn_ = false;
                }
            }
            return 0;
        }

        case WM_NCMOUSEMOVE: {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(hwnd_, &pt);
            mouseX_ = pt.x * 96.0f / dpi_;
            mouseY_ = pt.y * 96.0f / dpi_;
            bool wasOutside = !mouseInsideWindow_;
            mouseInsideWindow_ = true;
            ArmMouseLeaveTracking(true);
            bool nearWin = IsNearWindowButtons(GetClientDips());
            if (wasOutside || nearWin != nearWinPrev_) KickAnim();
            nearWinPrev_ = nearWin;
            int hk = ComputeHoverKey();
            if (hk != hoverKey_ || wasOutside) {
                hoverKey_ = hk;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            // Windows 11 opens the Snap Layouts menu from its own hover tracking of the maximize button
            if (wp == HTMAXBUTTON) return DefWindowProcW(hwnd_, msg, wp, lp);
            return 0;
        }

        case WM_NCMOUSELEAVE:
        case WM_MOUSELEAVE: {
            if (msg == WM_MOUSELEAVE) trackingClient_ = false; else trackingNc_ = false;
            CheckMouseReallyLeft();
            return 0;
        }

        case WM_MOUSEMOVE: {
            mouseX_ = GET_X_LPARAM(lp) * 96.0f / dpi_;
            mouseY_ = GET_Y_LPARAM(lp) * 96.0f / dpi_;
            bool wasOutside = !mouseInsideWindow_;
            mouseInsideWindow_ = true;
            ArmMouseLeaveTracking(false);

            if (cropMode_ && cropDragging_ != CropHandle::None) {
                ApplyCropDrag(mouseX_, mouseY_);
                UpdateCropCursor(mouseX_, mouseY_);
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
            if (panning_) {
                if (std::hypot(mouseX_ - dragStartX_, mouseY_ - dragStartY_) > 4.0f) {
                    panDragged_ = true;
                }
                panX_ = panStartX_ + (mouseX_ - dragStartX_);
                panY_ = panStartY_ + (mouseY_ - dragStartY_);
                ClampPan();
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
            if (cropMode_) {
                UpdateCropCursor(mouseX_, mouseY_);
            }
            // Repaint ONLY when the element under the cursor changes (was: full redraw on every mouse move)
            bool nearWin = IsNearWindowButtons(GetClientDips());
            if (wasOutside || nearWin != nearWinPrev_) KickAnim();
            nearWinPrev_ = nearWin;
            int hk = ComputeHoverKey();
            if (hk != hoverKey_ || wasOutside) {
                hoverKey_ = hk;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        }

        case WM_LBUTTONDOWN: {
            mouseX_ = GET_X_LPARAM(lp) * 96.0f / dpi_;
            mouseY_ = GET_Y_LPARAM(lp) * 96.0f / dpi_;
            mouseInsideWindow_ = true;

            // 1. Top-right window control buttons (Min/Max/Close) when visible (via HUD or proximity)
            if ((std::max)(hudAlpha_, winBtnsAlpha_) > 0.25f || cropMode_ || image_.frames.empty()) {
                for (const auto& b : winButtons_) {
                    if (PtInRectF(b.rect, mouseX_, mouseY_)) {
                        ExecuteAction(b.action);
                        return 0;
                    }
                }
            }

            // 1b. Details info panel buttons / absorb clicks so clicking details doesn't toggle HUD
            if (settings_.showInfo && !cropMode_ && !image_.frames.empty() && PtInRectF(infoPanelRect_, mouseX_, mouseY_)) {
                if (PtInRectF(infoCloseBtnRect_, mouseX_, mouseY_)) {
                    ToggleInfo();
                } else if (PtInRectF(infoCopyBtnRect_, mouseX_, mouseY_)) {
                    CopyDetailsToClipboard();
                }
                return 0;
            }

            // 2. Toolbar / empty-state buttons when visible
            if (hudAlpha_ > 0.25f || cropMode_ || image_.frames.empty()) {
                for (const auto& b : buttons_) {
                    if (b.enabled && PtInRectF(b.rect, mouseX_, mouseY_)) {
                        ExecuteAction(b.action);
                        return 0;
                    }
                }
            }

            // 3. Thumbnail strip click
            size_t tIdx = 0;
            if (HitTestThumbStrip(mouseX_, mouseY_, tIdx)) {
                if (tIdx != currentIndex_) {
                    navDir_ = (tIdx > currentIndex_) ? 1 : -1;
                    currentIndex_ = tIdx;
                    LoadCurrentIndex();
                }
                return 0;
            }

            // 4. Side chevron clicks when HUD is visible
            if (!cropMode_ && hudAlpha_ > 0.25f && folderFiles_.size() > 1) {
                if (PtInRectF(ChevronRect(true), mouseX_, mouseY_)) { Navigate(-1); return 0; }
                if (PtInRectF(ChevronRect(false), mouseX_, mouseY_)) { Navigate(1); return 0; }
            }

            // 5. Crop interaction
            if (cropMode_) {
                cropDragging_ = HitTestCrop(mouseX_, mouseY_);
                dragStartX_ = mouseX_;
                dragStartY_ = mouseY_;
                cropStartRect_ = cropRect_;
                SetCapture(hwnd_);
                UpdateCropCursor(mouseX_, mouseY_);
                return 0;
            }

            // 6. Image panning / single-click persistent HUD toggle
            if (!image_.frames.empty()) {
                hudBeforeClick_ = settings_.showHud;
                panning_ = true;
                panDragged_ = false;
                dragStartX_ = mouseX_;
                dragStartY_ = mouseY_;
                panStartX_ = panX_;
                panStartY_ = panY_;
                SetCapture(hwnd_);
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (panning_) {
                panning_ = false;
                ReleaseCapture();
                // Clean single click toggles ShowHud and persists it across restarts
                if (!panDragged_ && !cropMode_ && !image_.frames.empty()) {
                    settings_.showHud = !settings_.showHud;
                    settings_.Save();
                    KickAnim();
                    InvalidateRect(hwnd_, nullptr, FALSE);
                } else if (panDragged_) {
                    InvalidateRect(hwnd_, nullptr, FALSE); // re-render with high-quality filtering after drag
                }
            }
            if (cropDragging_ != CropHandle::None) {
                cropDragging_ = CropHandle::None;
                ReleaseCapture();
            }
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            const float x = GET_X_LPARAM(lp) * 96.0f / dpi_;
            const float y = GET_Y_LPARAM(lp) * 96.0f / dpi_;
            const bool onUi = y < TOPBAR_HEIGHT || y >= GetViewportRect().bottom || PtInRectF(toolbarRect_, x, y) ||
                              (settings_.showInfo && !image_.frames.empty() && PtInRectF(infoPanelRect_, x, y)) ||
                              (folderFiles_.size() > 1 && hudAlpha_ > 0.25f && (PtInRectF(ChevronRect(true), x, y) || PtInRectF(ChevronRect(false), x, y)));
            const bool onButton = image_.frames.empty() && std::any_of(buttons_.begin(), buttons_.end(), [&](const UiButton& b) { return PtInRectF(b.rect, x, y); });
            if (cropMode_ || onUi || onButton || (image_.frames.empty() && !loadFailed_ && !away_.Waiting())) {
                // Not on the photo: the second click is just another click (twice on "Siguiente" moves twice)
                return WndProc(WM_LBUTTONDOWN, wp, lp);
            }
            if (!image_.frames.empty()) { // undo what the first click of the two did
                settings_.showHud = hudBeforeClick_;
                settings_.Save();
                KickAnim();
            }
            ToggleFullscreen();
            return 0;
        }

        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            POINT screenPt = pt;
            ScreenToClient(hwnd_, &pt);
            float mx = pt.x * 96.0f / dpi_;
            float my = pt.y * 96.0f / dpi_;
            if (VideoActive() && !(VideoStripVisible() && my >= GetClientDips().height - STRIP_HEIGHT)) {
                video_->OnWheel(delta, screenPt); // zoom over the video, volume over its controls
                return 0;
            }

            // Scroll details info panel when cursor is over it
            if (settings_.showInfo && !cropMode_ && !image_.frames.empty() && PtInRectF(infoPanelRect_, mx, my)) {
                if (infoMaxScrollY_ > 0.0f) {
                    infoScrollY_ = std::clamp(infoScrollY_ - (delta / 120.0f) * 44.0f, 0.0f, infoMaxScrollY_);
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
                return 0;
            }

            D2D1_SIZE_F sz = GetClientDips();
            if (StripOn() && !cropMode_ && folderFiles_.size() > 1 && my >= sz.height - STRIP_HEIGHT) {
                float totalW = folderFiles_.size() * THUMB_STEP + 24.0f;
                if (totalW > sz.width) {
                    thumbScrollX_ = std::clamp(thumbScrollX_ - (delta / 120.0f) * THUMB_STEP * 2.2f, 0.0f, totalW - sz.width);
                    RequestVisibleThumbnails();
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
                return 0;
            }

            if (!cropMode_) {
                float factor = (delta > 0) ? 1.18f : (1.0f / 1.18f);
                ZoomBy(factor, mx, my);
            }
            return 0;
        }

        case WM_DROPFILES: {
            HDROP hDrop = reinterpret_cast<HDROP>(wp);
            UINT len = DragQueryFileW(hDrop, 0, nullptr, 0);
            if (len > 0) {
                std::wstring filePath(len + 1, L'\0');
                DragQueryFileW(hDrop, 0, filePath.data(), len + 1);
                filePath.resize(len);
                OpenPathFast(filePath);
            }
            DragFinish(hDrop);
            return 0;
        }

        case WM_KEYDOWN: {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

            if (VideoActive()) {
                if (video_->HandleKey(wp, ctrl, shift)) return 0;
                switch (wp) {
                    case VK_BACK: Navigate(-1); break;
                    case VK_HOME: if (!folderFiles_.empty()) { currentIndex_ = 0; LoadCurrentIndex(); } break;
                    case VK_END: if (!folderFiles_.empty()) { currentIndex_ = folderFiles_.size() - 1; LoadCurrentIndex(); } break;
                    case 'F': case VK_F11: case VK_RETURN: ToggleFullscreen(); break;
                    case 'B': ToggleThumbnails(); break;
                    case 'O': if (ctrl) OpenFileDialog(); break;
                    case 'E': if (ctrl) RevealInExplorer(); break;
                    case VK_DELETE: DeleteCurrentToRecycleBin(); break;
                    case VK_ESCAPE:
                        if (fullscreen_) ToggleFullscreen();
                        else PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                        break;
                }
                return 0;
            }

            if (cropMode_) {
                if (wp == VK_ESCAPE) { ExitCropMode(); return 0; }
                if (wp == VK_RETURN) { ApplyCrop(false); return 0; }
                return 0;
            }

            switch (wp) {
                case VK_LEFT:
                    if (ctrl) RotateBy(-1); else Navigate(-1);
                    break;
                case VK_RIGHT:
                    if (ctrl) RotateBy(1); else Navigate(1);
                    break;
                case VK_SPACE:
                case VK_NEXT:
                    Navigate(1);
                    break;
                case VK_BACK:
                case VK_PRIOR:
                    Navigate(-1);
                    break;
                case VK_HOME:
                    if (!folderFiles_.empty()) { currentIndex_ = 0; LoadCurrentIndex(); }
                    break;
                case VK_END:
                    if (!folderFiles_.empty()) { currentIndex_ = folderFiles_.size() - 1; LoadCurrentIndex(); }
                    break;
                case VK_OEM_PLUS:
                case VK_ADD: {
                    D2D1_RECT_F vp = GetViewportRect();
                    ZoomBy(1.25f, (vp.left + vp.right) * 0.5f, (vp.top + vp.bottom) * 0.5f);
                    break;
                }
                case VK_OEM_MINUS:
                case VK_SUBTRACT: {
                    D2D1_RECT_F vp = GetViewportRect();
                    ZoomBy(1.0f / 1.25f, (vp.left + vp.right) * 0.5f, (vp.top + vp.bottom) * 0.5f);
                    break;
                }
                case '0': case VK_NUMPAD0:
                    ResetViewFit(); InvalidateRect(hwnd_, nullptr, FALSE);
                    break;
                case '1': case VK_NUMPAD1:
                    SetZoom100();
                    break;
                case 'R': RotateBy(1); break;
                case 'L': RotateBy(-1); break;
                case 'H': ToggleFlipH(); break;
                case 'C':
                    if (ctrl) CopyImageToClipboard();
                    else EnterCropMode();
                    break;
                case 'B': ToggleThumbnails(); break;
                case 'J': ToggleJoin(); break;
                case 'T': ToggleCheckerboard(); break;
                case 'I': ToggleInfo(); break;
                case 'F': case VK_F11: ToggleFullscreen(); break;
                case 'O': if (ctrl) OpenFileDialog(); break;
                case 'E': if (ctrl) RevealInExplorer(); break;
                case 'P': if (ctrl) PrintCurrent(); break;
                case 'S':
                    if (ctrl) SaveCurrentTransform(!shift);
                    break;
                case VK_DELETE: DeleteCurrentToRecycleBin(); break;
                case VK_RETURN: // the bright button, in the welcome screen and when a photo does not open
                    for (const UiButton& b : buttons_) {
                        if (!image_.frames.empty() || !b.primary || !b.enabled) continue;
                        ExecuteAction(b.action);
                        break;
                    }
                    break;
                case VK_ESCAPE:
                    if (fullscreen_) ToggleFullscreen();
                    else PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                    break;
            }
            return 0;
        }

        case WM_CLOSE: {
            StopWaiting();
            RememberWindow();
            if (VideoActive()) ShowWindow(hwnd_, SW_HIDE); // with some videos, the graphics driver takes more than a second to let go
            CloseVideo(); // mpv's window lives inside ours: shut it down before destroying the parent
            DestroyWindow(hwnd_);
            return 0;
        }

        case WM_DESTROY:
            KillTimer(hwnd_, TIMER_ANIM_GIF);
            KillTimer(hwnd_, TIMER_HUD_FADE);
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }

    HINSTANCE hInst_ = nullptr;
    HWND hwnd_ = nullptr;
    float dpi_ = 96.0f;

    AppSettings settings_;
    ComPtr<ID2D1Factory> d2dFactory_;
    ComPtr<IDWriteFactory> dwriteFactory_;
    ComPtr<IWICImagingFactory> wicFactory_;
    ComPtr<ID2D1HwndRenderTarget> rt_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1BitmapBrush> checkerBrush_;
    ComPtr<IDWriteTextFormat> tfUi_;
    ComPtr<IDWriteTextFormat> tfUiBold_;
    ComPtr<IDWriteTextFormat> tfTopTitle_;
    ComPtr<IDWriteTextFormat> tfSmallLeft_;
    ComPtr<IDWriteTextFormat> tfSectionHdr_;
    ComPtr<IDWriteTextFormat> tfBadge_;
    ComPtr<IDWriteTextFormat> tfTitle_;

    // Performance helpers
    std::thread folderScanThread_;
    ImagePrefetcher prefetcher_;
    FullResLoader fullRes_;
    std::unique_ptr<pachiri_video::VideoMode> video_; // created the first time a video is opened
    enum class StripContext { Opened, Photo, Video };
    StripContext stripContext_ = StripContext::Opened; // what was on screen before the current file
    bool videoStrip_ = false;                          // thumbnail strip under videos
    bool jpegRequested_ = false, fullResRequested_ = false; // of the image on screen: the whole JPEG of a RAW, and full size
    UINT previewMaxW_ = 3840;
    UINT previewMaxH_ = 2160;
    bool comInitialized_ = false;
    bool minimized_ = false;
    bool ncMaxPressed_ = false;
    bool loadFailed_ = false;
    std::wstring loadErrorText_;
    ToolAction errorAction_ = ToolAction::None; // what can be done about it: trying again, or going to the Store...
    std::wstring errorProduct_;                 // ...for this extension
    AwayLoader away_;                           // the photo on screen, if it is not in this PC
    std::wstring awayPlace_;
    Setup setup_ = Setup::None;     // welcome screen
    std::wstring setupNote_;
    std::wstring setupError_;       // written by setupThread_ before it posts WM_APP_SETUP_DONE
    bool offerDefaults_ = false;
    std::thread setupThread_;
    int navDir_ = 0;
    ComPtr<ID2D1DeviceContext> dc_;
    ComPtr<ID2D1LinearGradientBrush> scrimBrush_;
    ComPtr<ID2D1PathGeometry> rotLeftGeo_;
    ComPtr<ID2D1PathGeometry> rotRightGeo_;
    bool animTimerOn_ = false;
    bool zoomAnimActive_ = false;
    float zoomTarget_ = 1.0f;
    float zoomAnchorX_ = 0.0f;
    float zoomAnchorY_ = 0.0f;
    int hoverKey_ = -1;
    bool nearWinPrev_ = false;
    bool trackingClient_ = false;
    bool trackingNc_ = false;
    std::vector<InfoSecLayout> infoLayouts_;
    float infoContentH_ = 0.0f;

    // Folder scan async state
    std::atomic<uint64_t> folderScanGen_{ 0 };
    std::mutex folderScanMtx_;
    std::vector<std::wstring> pendingFolderFiles_;
    std::wstring pendingFolderTarget_;
    uint64_t pendingFolderGen_ = 0;

    std::vector<std::wstring> folderFiles_;
    pachiri_raw::Twins<wchar_t> twins_; // photos that are twice in the folder: RAW and JPG
    size_t currentIndex_ = 0;
    LoadedImage image_;
    struct KeptImage { LoadedImage image; std::vector<ComPtr<ID2D1Bitmap>> bitmaps; };
    KeptImage kept_;           // the other half of a RAW + JPG, at full size, to go from one to the other
    std::vector<ComPtr<ID2D1Bitmap>> frameBitmaps_;
    size_t currentFrame_ = 0;

    int rotationSteps_ = 0;
    bool flipH_ = false;
    bool fitMode_ = true;
    float zoom_ = 1.0f;
    float panX_ = 0.0f;
    float panY_ = 0.0f;
    bool panning_ = false;
    bool panDragged_ = false;
    float dragStartX_ = 0.0f;
    float dragStartY_ = 0.0f;
    float panStartX_ = 0.0f;
    float panStartY_ = 0.0f;

    bool fullscreen_ = false;
    DWORD savedStyle_ = 0;
    WINDOWPLACEMENT savedPlacement_{ sizeof(WINDOWPLACEMENT) };

    // Crop state
    bool cropMode_ = false;
    float cropAspect_ = 0.0f;
    D2D1_RECT_F cropRect_{};
    D2D1_RECT_F cropStartRect_{};
    CropHandle cropDragging_ = CropHandle::None;

    // UI & HUD
    float mouseX_ = -1000.0f;
    float mouseY_ = -1000.0f;
    bool mouseInsideWindow_ = false;
    bool hudBeforeClick_ = true;
    float hudAlpha_ = 0.0f;
    float winBtnsAlpha_ = 0.0f;
    D2D1_RECT_F toolbarRect_{};
    std::vector<UiButton> buttons_;
    std::vector<UiButton> winButtons_;

    // Toast
    std::wstring toastText_;
    float toastAlpha_ = 0.0f;
    ULONGLONG toastTicks_ = 0;

    // Details info panel
    std::vector<PropSection> infoSections_;
    D2D1_RECT_F infoPanelRect_{};
    D2D1_RECT_F infoCopyBtnRect_{};
    D2D1_RECT_F infoCloseBtnRect_{};
    float infoScrollY_ = 0.0f;
    float infoMaxScrollY_ = 0.0f;

    // Thumbnails
    ThumbnailWorker thumbWorker_;
    float thumbScrollX_ = 0.0f;
    std::unordered_map<size_t, ComPtr<ID2D1Bitmap>> thumbBitmaps_;
    std::unordered_set<size_t> thumbLoadedSet_;
    std::list<size_t> thumbLru_;
};

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    std::wstring initialFile;
    bool justInstalled = false; // only right after installing: this command line must not bring the message back later
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc > 1) {
        // Explorer always passes a full path, so opening a photo never goes past the first comparison
        if (argv[1][0] == L'-' && argv[1][1] == L'-') {
            int exitCode = 0;
            if (pachiri_setup::RunCommand(argc, argv, exitCode)) {
                LocalFree(argv);
                return exitCode;
            }
            const bool printed = wcscmp(argv[1], pachiri_print::kPrintAndDelete) == 0;
            if (argc > 2 && (printed || wcscmp(argv[1], pachiri_print::kPrint) == 0)) {
                const std::wstring file = argv[2];
                LocalFree(argv);
                pachiri_print::Run(file, printed);
                return 0;
            }
            if (_wcsicmp(argv[1], L"--recien-instalado") == 0)
                justInstalled = argc > 2 && GetTickCount64() - _wcstoui64(argv[2], nullptr, 10) < 120000;
            else initialFile = argv[1];
        } else initialFile = argv[1];
    }
    if (argv) LocalFree(argv);

    PachiriApp app;
    if (!app.Init(hInst, initialFile, justInstalled)) return 1;
    return app.Run();
}
