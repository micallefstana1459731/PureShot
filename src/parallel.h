#pragma once

#include <algorithm>
#include <thread>
#include <vector>

namespace qqss {

// Splits [0, count) into contiguous bands and runs fn(begin, end, band_index) on worker threads.
// Small workloads run inline to avoid thread start-up overhead.
template <typename Fn>
void parallel_bands(int count, int min_per_band, Fn&& fn) {
    if (count <= 0) return;
    unsigned hw = std::thread::hardware_concurrency();
    int max_threads = static_cast<int>(hw == 0 ? 4 : std::min(hw, 32U));
    int bands = std::max(1, std::min(max_threads, count / std::max(1, min_per_band)));
    if (bands == 1) {
        fn(0, count, 0);
        return;
    }
    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(bands - 1));
    int per = count / bands;
    int extra = count % bands;
    int begin = 0;
    for (int b = 0; b < bands; ++b) {
        int end = begin + per + (b < extra ? 1 : 0);
        if (b == bands - 1) {
            fn(begin, end, b);
        } else {
            workers.emplace_back([&fn, begin, end, b]() { fn(begin, end, b); });
        }
        begin = end;
    }
    for (auto& t : workers) t.join();
}

} // namespace qqss
