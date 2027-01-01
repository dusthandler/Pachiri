#pragma once

#include "cloud_file.h"
#include "image_loader.h"

#include <shobjidl.h>
#include <shlobj.h>

#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <unordered_map>
#include <unordered_set>
#include <deque>
#include <vector>

constexpr UINT WM_APP_THUMB_READY = WM_APP + 101;

// Uses the Windows Explorer thumbnail cache (already generated for your folders): near-zero cost per thumbnail
inline bool ShellThumbnail(const std::wstring& path, UINT maxW, UINT maxH, ThumbnailBitmapData& out) {
    ComPtr<IShellItemImageFactory> fac;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&fac)))) return false;
    HBITMAP hbmp = nullptr;
    SIZE req{ (LONG)maxW, (LONG)maxH };
    if (FAILED(fac->GetImage(req, SIIGBF_RESIZETOFIT | SIIGBF_THUMBNAILONLY, &hbmp)) || !hbmp) return false;

    // Let GDI copy the pixels as a top-down 32-bit DIB. Reading bmBits directly depends on the stored row
    // order, which GetObject does not always report correctly (video thumbnails came out upside down).
    bool ok = false;
    BITMAP bm{};
    if (GetObjectW(hbmp, sizeof(bm), &bm) == sizeof(bm) && bm.bmWidth > 0 && bm.bmHeight != 0) {
        UINT w = (UINT)bm.bmWidth;
        UINT h = (UINT)std::abs(bm.bmHeight);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = (LONG)w;
        bi.bmiHeader.biHeight = -(LONG)h; // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        try { out.pixels.resize((size_t)w * h * 4); } catch (...) { DeleteObject(hbmp); return false; }
        HDC dc = GetDC(nullptr);
        int lines = dc ? GetDIBits(dc, hbmp, 0, h, out.pixels.data(), &bi, DIB_RGB_COLORS) : 0;
        if (dc) ReleaseDC(nullptr, dc);
        if (lines == (int)h) {
            out.width = w;
            out.height = h;
            bool anyAlpha = false;
            size_t n = (size_t)w * h;
            for (size_t i = 0; i < n && !anyAlpha; ++i) if (out.pixels[i * 4 + 3] != 0) anyAlpha = true;
            for (size_t i = 0; i < n; ++i) {
                uint8_t* px = &out.pixels[i * 4];
                if (!anyAlpha) { px[3] = 255; continue; }
                // Guarantee valid premultiplied data for Direct2D
                px[0] = (std::min)(px[0], px[3]);
                px[1] = (std::min)(px[1], px[3]);
                px[2] = (std::min)(px[2], px[3]);
            }
            ok = true;
        }
    }
    DeleteObject(hbmp);
    return ok;
}

struct ReadyThumb {
    uint64_t generation = 0;
    size_t index = 0;
    ThumbnailBitmapData data;
};

class ThumbnailWorker {
public:
    ThumbnailWorker() = default;
    ~ThumbnailWorker() { Stop(); }

    void Start(HWND notifyHwnd) {
        hwnd_ = notifyHwnd;
        running_ = true;
        worker_ = std::thread([this]() { ThreadProc(); });
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            running_ = false;
            enabled_ = false;
            ++generation_;
            pendingQueue_.clear();
            queuedSet_.clear();
        }
        cv_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

    void SetEnabled(bool enabled) {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            enabled_ = enabled;
            if (!enabled) {
                ++generation_;
                pendingQueue_.clear();
                queuedSet_.clear();
                readyList_.clear();
            }
        }
        cv_.notify_one();
    }

    void ResetFolder(const std::vector<std::wstring>& files) {
        std::lock_guard<std::mutex> lk(mtx_);
        ++generation_;
        files_ = files;
        pendingQueue_.clear();
        queuedSet_.clear();
        readyList_.clear();
    }

    // Thumbnail decode size in pixels (bigger on high-DPI screens so they stay sharp)
    void SetDecodeSize(UINT w, UINT h) {
        std::lock_guard<std::mutex> lk(mtx_);
        decodeW_ = (std::max)(16u, w);
        decodeH_ = (std::max)(16u, h);
    }

    uint64_t GetGeneration() const {
        std::lock_guard<std::mutex> lk(mtx_);
        return generation_;
    }

    // Request a visible range of indices to be decoded asynchronously
    void RequestRange(size_t startIdx, size_t endIdx, size_t centerIdx, const std::unordered_set<size_t>& alreadyLoaded) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!enabled_ || files_.empty()) return;

        // Rebuild priority queue around centerIdx so scrolling is always snappy
        pendingQueue_.clear();
        queuedSet_.clear();

        std::vector<size_t> candidates;
        size_t clampedEnd = (std::min)(endIdx, files_.size());
        for (size_t i = startIdx; i < clampedEnd; ++i) {
            if (alreadyLoaded.find(i) == alreadyLoaded.end()) {
                candidates.push_back(i);
            }
        }
        std::sort(candidates.begin(), candidates.end(), [centerIdx](size_t a, size_t b) {
            size_t da = (a > centerIdx) ? (a - centerIdx) : (centerIdx - a);
            size_t db = (b > centerIdx) ? (b - centerIdx) : (centerIdx - b);
            return da < db;
        });

        for (size_t idx : candidates) {
            pendingQueue_.push_back(idx);
            queuedSet_.insert(idx);
        }
        if (!pendingQueue_.empty()) {
            cv_.notify_one();
        }
    }

    std::vector<ReadyThumb> DrainReady() {
        std::lock_guard<std::mutex> lk(mtx_);
        std::vector<ReadyThumb> out;
        out.swap(readyList_);
        return out;
    }

private:
    void ThreadProc() {
        // Low thread priority so thumbnail decoding NEVER competes with main viewing/zooming
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); // Shell thumbnail API prefers STA

        ComPtr<IWICImagingFactory> wic;
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));

        while (true) {
            size_t idx = 0;
            std::wstring path;
            uint64_t gen = 0;
            UINT dw = 140, dh = 100;

            {
                std::unique_lock<std::mutex> lk(mtx_);
                cv_.wait(lk, [this]() {
                    return !running_ || (enabled_ && !pendingQueue_.empty());
                });
                if (!running_) break;
                if (!enabled_ || pendingQueue_.empty()) continue;

                idx = pendingQueue_.front();
                pendingQueue_.pop_front();
                queuedSet_.erase(idx);
                if (idx >= files_.size()) continue;
                path = files_[idx];
                gen = generation_;
                dw = decodeW_;
                dh = decodeH_;
            }

            ThumbnailBitmapData data;
            // Primary: ultra-fast WIC DCT-scaled decode directly from current file + EXIF (never stale like Explorer thumbcache!)
            // Fallback: Windows Shell thumbnail extractor for exotic codecs
            // Videos: Explorer's own thumbnail (a frame of the video); images: fast WIC decode first
            // Photos that are not in this PC: only the Explorer's, so as not to bring them all just to fill the strip
            bool decoded = (!IsVideoFile(path) && wic && !pachiri_cloud::IsAway(path) && DecodeThumbnail(wic.Get(), path, dw, dh, data)) ||
                           ShellThumbnail(path, dw, dh, data);
            if (decoded) {
                bool shouldNotify = false;
                {
                    std::lock_guard<std::mutex> lk(mtx_);
                    if (running_ && enabled_ && gen == generation_) {
                        readyList_.push_back(ReadyThumb{ gen, idx, std::move(data) });
                        shouldNotify = true;
                    }
                }
                if (shouldNotify && hwnd_) {
                    PostMessageW(hwnd_, WM_APP_THUMB_READY, 0, 0);
                }
            }
        }

        wic.Reset();
        if (SUCCEEDED(coHr)) CoUninitialize();
    }

    HWND hwnd_ = nullptr;
    std::thread worker_;
    mutable std::mutex mtx_;
    std::condition_variable cv_;
    bool running_ = false;
    bool enabled_ = false;
    uint64_t generation_ = 1;
    UINT decodeW_ = 140;
    UINT decodeH_ = 100;
    std::vector<std::wstring> files_;
    std::deque<size_t> pendingQueue_;
    std::unordered_set<size_t> queuedSet_;
    std::vector<ReadyThumb> readyList_;
};
