#pragma once

#include "cloud_file.h"
#include "image_loader.h"

#include <atomic>
#include <chrono>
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
    struct Job {
        std::wstring path;
        LoadOptions opt;
        UINT jpegW = 0, jpegH = 0; // RAW: before developing it, the JPEG inside at this size, if it is better than what is shown
    };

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
            cancel_ = true;
        }
        cv_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

    void Request(const Job& job) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!running_) return;
        wanted_ = job.path;
        pending_ = std::make_unique<Job>(job);
        ready_.reset();
        failed_ = false;
        cv_.notify_all();
    }

    void Cancel() {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            wanted_.clear();
            pending_.reset();
            ready_.reset();
            failed_ = false;
            cancel_ = true;
        }
        cv_.notify_all();
    }

    // 1 = full image handed over, -1 = it could not be loaded (too big...), 0 = nothing for this path
    int Take(const std::wstring& path, LoadedImage& out) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (path != wanted_ || pending_) return 0;
        if (ready_) {
            out = std::move(*ready_);
            ready_.reset();
            return 1;
        }
        if (failed_) {
            failed_ = false;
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
            std::unique_ptr<Job> job;
            {
                std::unique_lock<std::mutex> lk(mtx_);
                cv_.wait(lk, [&]() { return !running_ || pending_; });
                if (!running_) break;
                job = std::move(pending_);
                cancel_ = false;
            }
            if (job->opt.develop) {
                // Meanwhile, the camera's JPEG whole. And whoever is only passing by does not put every core to work
                LoadOptions whole;
                whole.maxW = job->jpegW;
                whole.maxH = job->jpegH;
                if (job->jpegW > 0) Load(wic.Get(), job->path, whole, false);
                std::unique_lock<std::mutex> lk(mtx_);
                if (cv_.wait_for(lk, std::chrono::milliseconds(250), [&]() { return cancel_.load(); })) continue;
            }
            job->opt.cancel = &cancel_;
            Load(wic.Get(), job->path, job->opt, true);
        }

        wic.Reset();
        if (SUCCEEDED(co)) CoUninitialize();
    }

    void Load(IWICImagingFactory* wic, const std::wstring& path, const LoadOptions& opt, bool tellIfItFails) {
        auto img = std::make_unique<LoadedImage>();
        const bool ok = LoadImageFile(wic, path, *img, opt);
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if (!running_ || cancel_ || pending_ || path != wanted_ || (!ok && !tellIfItFails)) return;
            if (ok) ready_ = std::move(img);
            else { failed_ = true; failError_ = img->error; }
        }
        if (hwnd_) PostMessageW(hwnd_, msg_, 0, 0);
    }

    HWND hwnd_ = nullptr;
    UINT msg_ = 0;
    std::thread worker_;
    std::mutex mtx_;
    std::condition_variable cv_;
    std::atomic<bool> cancel_{ false };
    bool running_ = false;
    bool failed_ = false;
    std::wstring wanted_;
    std::unique_ptr<Job> pending_;
    std::wstring failError_;
    std::unique_ptr<LoadedImage> ready_;
};

// Opens a photo that is not in this PC (see cloud_file.h) without stopping the window while Windows brings it. Each one
// has a thread of its own, which can be left behind: one that is stuck waiting for a phone does not hold the next photo.
class AwayLoader {
public:
    ~AwayLoader() { Cancel(); }

    // `msg` is posted to the window when it is there, or when it is known that it will not be
    void Start(HWND hwnd, UINT msg, const std::wstring& path, const LoadOptions& opt) {
        Cancel();
        auto job = std::make_shared<Job>();
        job->path = path;
        job->opt = opt;
        job_ = job;
        std::thread([job, hwnd, msg]() {
            HANDLE self = nullptr;
            DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self, 0, FALSE, DUPLICATE_SAME_ACCESS);
            job->thread = self;
            HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            {
                ComPtr<IWICImagingFactory> wic;
                CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
                const std::wstring place = pachiri_cloud::Place(job->path);
                const DWORD error = pachiri_cloud::Bring(job->path, job->cancel, job->percent);
                if (error == ERROR_SUCCESS) {
                    job->ok = LoadImageFile(wic.Get(), job->path, job->image, job->opt);
                } else {
                    job->image.path = job->path;
                    job->image.error = pachiri_cloud::WhyNot(error, place);
                    job->image.unreadable = true;
                }
            }
            if (SUCCEEDED(co)) CoUninitialize();
            {
                std::lock_guard<std::mutex> lk(job->mtx); // Cancel may be using it
                job->thread = nullptr;
            }
            if (self) CloseHandle(self);
            job->done = true;
            if (!job->cancel) PostMessageW(hwnd, msg, 0, 0);
        }).detach();
    }

    // It is no longer wanted: whatever it is waiting for, it stops waiting
    void Cancel() {
        if (!job_) return;
        job_->cancel = true;
        {
            std::lock_guard<std::mutex> lk(job_->mtx);
            if (job_->thread) CancelSynchronousIo(job_->thread);
        }
        job_.reset();
    }

    bool Waiting() const { return job_ != nullptr; }
    int Percent() const { return job_ ? (std::max)(job_->percent.load(), pachiri_cloud::OnDisk(job_->path)) : 0; }

    // True when the photo asked for is ready, or has failed (`ok`)
    bool Take(LoadedImage& out, bool& ok) {
        if (!job_ || !job_->done) return false;
        out = std::move(job_->image);
        ok = job_->ok;
        job_.reset();
        return true;
    }

private:
    struct Job {
        std::wstring path;
        LoadOptions opt;
        std::atomic<bool> cancel{ false }, done{ false };
        std::atomic<int> percent{ 0 };
        std::mutex mtx;
        HANDLE thread = nullptr;
        LoadedImage image; // after `done`
        bool ok = false;
    };
    std::shared_ptr<Job> job_;
};
