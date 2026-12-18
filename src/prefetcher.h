#pragma once

#include "image_loader.h"

#include <thread>
#include <mutex>
#include <condition_variable>
#include <memory>

// Decodes the NEXT image (in the direction you are browsing) on a background thread,
// so pressing → shows it instantly. Keeps at most ONE extra decoded image in RAM.
class ImagePrefetcher {
public:
    ~ImagePrefetcher() { Stop(); }

    void Start() {
        running_ = true;
        worker_ = std::thread([this]() { ThreadProc(); });
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            running_ = false;
        }
        cv_.notify_all();
        doneCv_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

    void Request(const std::wstring& path, const LoadOptions& opt) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!running_) return;
        if ((path == readyPath_ && opt == readyOpt_) || (path == busyPath_ && opt == busyOpt_) ||
            (path == pendingPath_ && opt == pendingOpt_)) return;
        pendingPath_ = path;
        pendingOpt_ = opt;
        cv_.notify_one();
    }

    void Clear() {
        std::lock_guard<std::mutex> lk(mtx_);
        pendingPath_.clear();
        readyPath_.clear();
        ready_.reset();
    }

    // If `path` is the prefetched (or currently prefetching) image, hand it over instead of decoding twice
    bool TryTake(const std::wstring& path, const LoadOptions& opt, LoadedImage& out) {
        std::unique_lock<std::mutex> lk(mtx_);
        if (pendingPath_ == path) pendingPath_.clear();   // not started yet: the caller decodes it itself
        if (busyPath_ == path && busyOpt_ == opt) {
            doneCv_.wait(lk, [&]() { return busyPath_ != path || !running_; });
        }
        if (ready_ && readyPath_ == path && readyOpt_ == opt) {
            out = std::move(*ready_);
            ready_.reset();
            readyPath_.clear();
            return true;
        }
        return false;
    }

private:
    void ThreadProc() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ComPtr<IWICImagingFactory> wic;
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));

        while (true) {
            std::wstring path;
            LoadOptions opt;
            {
                std::unique_lock<std::mutex> lk(mtx_);
                cv_.wait(lk, [&]() { return !running_ || !pendingPath_.empty(); });
                if (!running_) break;
                path = std::move(pendingPath_);
                opt = pendingOpt_;
                pendingPath_.clear();
                busyPath_ = path;
                busyOpt_ = opt;
                ready_.reset();   // drop the old prefetched image before decoding a new one
                readyPath_.clear();
            }

            auto img = std::make_unique<LoadedImage>();
            bool ok = wic && LoadImageFile(wic.Get(), path, *img, opt);

            {
                std::lock_guard<std::mutex> lk(mtx_);
                busyPath_.clear();
                if (ok && running_) {
                    ready_ = std::move(img);
                    readyPath_ = path;
                    readyOpt_ = opt;
                }
            }
            doneCv_.notify_all();
        }

        wic.Reset();
        if (SUCCEEDED(co)) CoUninitialize();
    }

    std::thread worker_;
    std::mutex mtx_;
    std::condition_variable cv_;
    std::condition_variable doneCv_;
    bool running_ = false;
    std::wstring pendingPath_;
    std::wstring busyPath_;
    std::wstring readyPath_;
    LoadOptions pendingOpt_;
    LoadOptions busyOpt_;
    LoadOptions readyOpt_;
    std::unique_ptr<LoadedImage> ready_;
};

// Loads the FULL resolution of the current photo in the background when you zoom in past what the
// screen-size preview can show. Posts `msg` to the window when it is ready (or failed).
class FullResLoader {
public:
    ~FullResLoader() { Stop(); }

    void Start(HWND hwnd, UINT msg) {
        hwnd_ = hwnd;
        msg_ = msg;
        running_ = true;
        worker_ = std::thread([this]() { ThreadProc(); });
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            running_ = false;
        }
        cv_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

    void Request(const std::wstring& path) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!running_) return;
        wanted_ = path;
        pending_ = path;
        ready_.reset();
        failed_ = false;
        cv_.notify_one();
    }

    void Cancel() {
        std::lock_guard<std::mutex> lk(mtx_);
        wanted_.clear();
        pending_.clear();
        ready_.reset();
        failed_ = false;
    }

    // 1 = full image handed over, -1 = it could not be loaded (too big...), 0 = nothing for this path
    int Take(const std::wstring& path, LoadedImage& out) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (path != wanted_ || !pending_.empty()) return 0;
        if (ready_) {
            out = std::move(*ready_);
            ready_.reset();
            wanted_.clear();
            return 1;
        }
        if (failed_) {
            failed_ = false;
            wanted_.clear();
            out.error = failError_;
            return -1;
        }
        return 0;
    }

private:
    void ThreadProc() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ComPtr<IWICImagingFactory> wic;
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));

        while (true) {
            std::wstring path;
            {
                std::unique_lock<std::mutex> lk(mtx_);
                cv_.wait(lk, [&]() { return !running_ || !pending_.empty(); });
                if (!running_) break;
                path = std::move(pending_);
                pending_.clear();
            }

            auto img = std::make_unique<LoadedImage>();
            bool ok = wic && LoadImageFile(wic.Get(), path, *img, LoadOptions{});

            bool notify = false;
            {
                std::lock_guard<std::mutex> lk(mtx_);
                if (running_ && path == wanted_ && pending_.empty()) {
                    if (ok) ready_ = std::move(img);
                    else { failed_ = true; failError_ = img->error; }
                    notify = true;
                }
            }
            if (notify && hwnd_) PostMessageW(hwnd_, msg_, 0, 0);
        }

        wic.Reset();
        if (SUCCEEDED(co)) CoUninitialize();
    }

    HWND hwnd_ = nullptr;
    UINT msg_ = 0;
    std::thread worker_;
    std::mutex mtx_;
    std::condition_variable cv_;
    bool running_ = false;
    bool failed_ = false;
    std::wstring wanted_;
    std::wstring pending_;
    std::wstring failError_;
    std::unique_ptr<LoadedImage> ready_;
};
