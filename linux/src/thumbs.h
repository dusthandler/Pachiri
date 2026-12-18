#pragma once
// Thumbnails for the strip, made on background threads. Reuses the shared freedesktop cache
// (~/.cache/thumbnails, filled by Dolphin, Nautilus...) when it is up to date; videos use FFmpeg.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct ThumbResult {
    size_t index = 0;
    uint64_t generation = 0;
    int w = 0, h = 0;
    std::vector<uint8_t> rgba; // premultiplied; empty if it could not be made
};

class ThumbWorker {
public:
    // notify() is called from worker threads when a result is ready
    void Start(std::function<void()> notify);
    void Stop();
    // New folder: forget pending work
    void Reset(uint64_t generation);
    // Ask for these (index, path) pairs, most important first; replaces the previous wish list
    void Request(uint64_t generation, const std::vector<std::pair<size_t, std::string>>& items, int pxW, int pxH);
    std::vector<ThumbResult> TakeResults();

    // Single synchronous thumbnail (also used by tests)
    static bool Make(const std::string& path, int pxW, int pxH, ThumbResult& out);

private:
    void Loop();
    struct Job { size_t index; std::string path; };
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;
    std::vector<ThumbResult> results_;
    std::vector<std::thread> threads_;
    std::vector<size_t> inFlight_;
    uint64_t generation_ = 0;
    int pxW_ = 172, pxH_ = 116;
    bool stop_ = false;
    std::function<void()> notify_;
};
