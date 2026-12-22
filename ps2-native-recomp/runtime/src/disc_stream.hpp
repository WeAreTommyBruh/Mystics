#pragma once

// The disc image read ahead on a thread of its own (ps2/disc.hpp set_streaming). The image is cut into chunks; ready() asks for the chunks of a
// read and for the ones behind it (a game loads its files mostly front to back), read() copies them out. The last chunks stay in memory, so
// going back to a place just left does not touch the drive.

#include "ps2/os.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ps2::disc {

class Stream {
public:
    static constexpr std::uint64_t kChunk = 256u << 10;
    static constexpr std::size_t kKept = 256;      // chunks in memory: 64 MB
    static constexpr std::uint64_t kAhead = 8;     // chunks read ahead: 2 MB

    Stream(std::string path, std::uint64_t size) : path_(std::move(path)), size_(size) {}
    Stream(const Stream &) = delete;
    Stream &operator=(const Stream &) = delete;
    ~Stream() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        work_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

    // True when all of it is in memory (or cannot come from here: the caller then reads the file itself). Else it is on its way.
    bool ready(std::uint64_t offset, std::size_t bytes) {
        if (!bytes || offset >= size_ || bytes > size_ - offset || bytes > kChunk * (kKept / 2)) return true;
        std::lock_guard lock(mutex_);
        if (failed_) return true;
        if (!worker_.joinable()) worker_ = std::thread([this] { run(); });
        const std::uint64_t first = offset / kChunk, last = (offset + bytes - 1) / kChunk;
        bool all = true;
        // The wanted ones go before any chunk read ahead, in order (added back to front).
        for (std::uint64_t c = last + 1; c-- > first;) {
            const auto it = chunks_.find(c);
            if (it != chunks_.end() && it->second.done) {
                order_.splice(order_.begin(), order_, it->second.place);
                continue;
            }
            all = false;
            if (it == chunks_.end()) add(c);
            else if (!it->second.wanted) std::erase(queue_, c);
            else continue;
            if (Chunk &k = chunks_.at(c); !k.reading) {
                k.wanted = true;
                queue_.push_front(c);
            }
        }
        for (std::uint64_t c = last + 1; c <= last + kAhead && c * kChunk < size_; ++c)
            if (!chunks_.contains(c)) {
                add(c);
                queue_.push_back(c);
            }
        if (!queue_.empty()) work_.notify_one();
        return all;
    }

    // Copies out what ready() brought in, waiting for chunks still on their way. False when some of it was never asked for.
    bool read(std::uint64_t offset, void *out, std::size_t bytes) {
        if (!bytes || offset >= size_ || bytes > size_ - offset) return false;
        const std::uint64_t first = offset / kChunk, last = (offset + bytes - 1) / kChunk;
        std::vector<std::shared_ptr<const std::vector<std::uint8_t>>> parts;
        {
            std::unique_lock lock(mutex_);
            for (std::uint64_t c = first; c <= last; ++c) {
                for (;;) {
                    const auto it = chunks_.find(c);
                    if (it == chunks_.end() || failed_) return false;
                    if (it->second.done) {
                        parts.push_back(it->second.data);
                        break;
                    }
                    arrived_.wait(lock);
                }
            }
        }
        auto *to = static_cast<std::uint8_t *>(out);
        std::uint64_t at = offset;
        for (const auto &part : parts) {
            const std::uint64_t in = at % kChunk;
            const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(offset + bytes - at, part->size() - in));
            std::memcpy(to, part->data() + in, n);
            to += n;
            at += n;
        }
        return true;
    }

private:
    struct Chunk {
        std::shared_ptr<const std::vector<std::uint8_t>> data;
        std::list<std::uint64_t>::iterator place;
        bool done = false, reading = false, wanted = false;
    };

    void add(std::uint64_t c) {
        order_.push_front(c);
        chunks_[c].place = order_.begin();
        if (chunks_.size() <= kKept) return;
        for (auto old = order_.end(); old != order_.begin();) {  // the longest unused one that is in memory
            --old;
            if (!chunks_.at(*old).done) continue;
            chunks_.erase(*old);
            order_.erase(old);
            break;
        }
    }

    void run() {
        std::FILE *file = os::open(path_, "rb");
        std::unique_lock lock(mutex_);
        for (;;) {
            work_.wait(lock, [this] { return stop_ || !queue_.empty(); });
            if (stop_) break;
            const std::uint64_t c = queue_.front();
            queue_.pop_front();
            const auto it = chunks_.find(c);
            if (it == chunks_.end() || it->second.done || it->second.reading) continue;
            it->second.reading = true;
            lock.unlock();
            const std::uint64_t at = c * kChunk;
            auto data = std::make_shared<std::vector<std::uint8_t>>(static_cast<std::size_t>(std::min(kChunk, size_ - at)));
            bool good = file != nullptr;
#if defined(_WIN32)
            good = good && _fseeki64(file, static_cast<long long>(at), SEEK_SET) == 0;
#else
            good = good && fseeko(file, static_cast<off_t>(at), SEEK_SET) == 0;
#endif
            good = good && std::fread(data->data(), 1, data->size(), file) == data->size();
            lock.lock();
            if (!good) {  // the caller's own file reads from now on, and says what is wrong
                failed_ = true;
                std::fprintf(stderr, "[disc] reading ahead failed: the image is read directly\n");
                arrived_.notify_all();
                break;
            }
            Chunk &k = chunks_.at(c);  // never dropped before it is done (add)
            k.data = std::move(data);
            k.done = true;
            arrived_.notify_all();
        }
        lock.unlock();
        if (file) std::fclose(file);
    }

    const std::string path_;
    const std::uint64_t size_;
    std::mutex mutex_;
    std::condition_variable work_, arrived_;
    std::thread worker_;
    std::unordered_map<std::uint64_t, Chunk> chunks_;
    std::list<std::uint64_t> order_;  // most recently used first
    std::deque<std::uint64_t> queue_;
    bool stop_ = false, failed_ = false;
};

}
