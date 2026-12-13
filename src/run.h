#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <fstream>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <system_error>
#include <sys/stat.h>
#include <thread>
#include <vector>

namespace dedup {
struct File {
    std::string path;
    struct stat snapshot;
};
using Group = std::vector<const File*>;
using Groups = std::vector<Group>;

std::string escape(const std::string& path);
std::system_error file_error(int code, const std::string& path, const char* operation);

struct Run {
    std::ofstream log;
    unsigned jobs;
    bool apply;
    std::atomic<uint64_t> bytes{0};
    size_t errors = 0, duplicates = 0, cloned = 0;
    std::mutex output;
    const bool show_progress;
    std::atomic<size_t> completed{0}, scanned_images{0};
    const char* phase = nullptr;
    size_t total = 0;
    std::condition_variable wake;
    bool stopping = false;
    std::thread display;

    Run(unsigned threads, bool write, bool progress, const std::string& log_path)
        : log(log_path, std::ios::app), jobs(threads), apply(write), show_progress(progress) {
        if (!log) throw std::runtime_error("Cannot open log file: " + log_path);
        if (show_progress) display = std::thread([this] {
            std::unique_lock<std::mutex> lock(output);
            while (!wake.wait_for(lock, std::chrono::milliseconds(200), [this] { return stopping; }))
                if (phase) draw();
        });
    }

    ~Run() {
        if (!display.joinable()) return;
        {
            std::lock_guard<std::mutex> lock(output);
            stopping = true;
        }
        wake.notify_one();
        display.join();
    }

    void draw() const { // Called with output locked.
        const size_t n = completed.load(std::memory_order_relaxed);
        std::string bar(20, '-');
        if (total) std::fill_n(bar.begin(), bar.size() * n / total, '#');
        else bar[n % bar.size()] = '>';
        std::cerr << '\r' << phase << " [" << bar << "] " << n;
        if (total) std::cerr << "/" << total;
        else std::cerr << " dirs, " << scanned_images.load(std::memory_order_relaxed) << " images";
        std::cerr << "  " << bytes.load(std::memory_order_relaxed) << " B read" << std::flush;
    }

    void begin(const char* name, size_t count = 0) {
        if (!show_progress) return;
        std::lock_guard<std::mutex> lock(output);
        phase = name;
        total = count;
        completed.store(0, std::memory_order_relaxed);
        draw();
    }

    void tick() {
        if (show_progress) completed.fetch_add(1, std::memory_order_relaxed);
    }

    void finish() {
        if (!show_progress) return;
        std::lock_guard<std::mutex> lock(output);
        if (phase) { draw(); std::cerr << '\n'; phase = nullptr; }
    }

    void report_pair(const File& first, const File& other, bool cloned);

    void error(const std::string& detail) {
        std::lock_guard<std::mutex> lock(output);
        ++errors;
        log << detail << '\n';
    }
};

template<class Work>
void parallel(size_t count, unsigned limit, Work work) {
    if (!count) return;
    const size_t workers = std::min<size_t>(count, limit);
    std::atomic<size_t> next{0};
    auto consume = [&] {
        for (size_t i; (i = next.fetch_add(1, std::memory_order_relaxed)) < count;)
            work(i);
    };
    std::vector<std::future<void>> threads;
    for (size_t i = 1; i < workers; ++i)
        threads.push_back(std::async(std::launch::async, consume));
    consume();
    for (auto& thread : threads) thread.get();
}

std::vector<File> scan(const std::vector<std::string>& roots, Run& run);
void verify(Groups groups, Run& run);
} // namespace dedup
