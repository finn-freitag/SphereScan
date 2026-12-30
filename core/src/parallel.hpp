#pragma once

#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace spherescan {

// Runs f(k) for k in [0, n) on at most `threads` threads. The calling thread
// reports the progress, so callbacks never come from worker threads (JNI).
template <typename F>
void runParallel(int n, int threads, const std::function<void(double)>& tick, F f) {
    if (n <= 0) return;
    std::atomic<int> next{0}, done{0};
    std::atomic<bool> stop{false};
    std::mutex mu;
    std::exception_ptr err;
    std::vector<std::thread> pool;
    threads = std::max(1, std::min(threads, n));
    for (int t = 0; t < threads; ++t)
        pool.emplace_back([&] {
            for (;;) {
                int k = next++;
                if (k >= n || stop) break;
                try {
                    f(k);
                } catch (...) {
                    std::lock_guard<std::mutex> l(mu);
                    if (!err) err = std::current_exception();
                    stop = true;
                }
                ++done;
            }
        });
    try {
        while (done < n && !stop) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            if (tick) tick(double(done) / n);
        }
    } catch (...) {
        stop = true;
        for (auto& t : pool) t.join();
        throw;
    }
    for (auto& t : pool) t.join();
    if (err) std::rethrow_exception(err);
}

}  // namespace spherescan
