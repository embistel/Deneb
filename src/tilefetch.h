#pragma once
// The tiles of a picture too large for the memory (Image::tiles), read from its file on threads of their own while it is
// drawn: the renderer says at each frame which it wants (Want), draws what is there (Get) and a coarser level for the rest,
// and is told when more have come. Tiles read lately are kept, up to a budget: a pan back does not read the file again.
#include "image.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace deneb {

class TileFetcher {
public:
    struct Key {
        uint32_t shift = 0, col = 0, row = 0;  // the picture reduced 2^shift times, in tiles of tileSize pixels
        uint64_t Id() const { return uint64_t(shift) << 58 | uint64_t(row & 0x1FFFFFFFu) << 29 | (col & 0x1FFFFFFFu); }
    };
    // ready: called (from any thread) when a tile has come, once until Told.
    TileFetcher(std::shared_ptr<TileReader> reader, uint32_t tileSize, std::function<void()> ready);
    ~TileFetcher();  // stops what is being read, and waits for that
    TileFetcher(const TileFetcher&) = delete;
    TileFetcher& operator=(const TileFetcher&) = delete;

    // The tile's pixels; null: not there (failed: nor will it be, it could not be read).
    ImagePtr Get(const Key& key, bool* failed = nullptr);
    // The tiles wanted from now on, the most wanted first, in place of those asked for before: a tile being read that is
    // no longer among them is given up.
    void Want(const std::vector<Key>& keys);
    // One more, before all of those (the pixel under the pointer); a null key: none.
    void Probe(const Key* key);
    // The frame is about to look: the next tile calls ready again.
    void Told() { told_ = false; }
    // Nothing wanted, nothing kept.
    void Clear();
    uint32_t TileSize() const { return tileSize_; }
    uint64_t Bytes() const { return bytes_; }  // of the tiles kept

private:
    struct Entry {
        ImagePtr image;
        uint64_t use = 0;
        bool failed = false;
    };
    struct Job {
        std::vector<Key> keys;
        std::atomic<bool> cancel{false};
    };
    void Worker();
    bool Pick(Job& job);  // under m_
    void EvictLocked();

    const std::shared_ptr<TileReader> reader_;
    const uint32_t tileSize_;
    const uint64_t budget_;
    const std::function<void()> ready_;
    std::mutex m_;
    std::condition_variable cv_;
    std::vector<Key> want_;
    Key probe_;
    bool hasProbe_ = false, stop_ = false;
    std::unordered_map<uint64_t, Entry> kept_;
    std::vector<Job*> jobs_;  // being read
    std::vector<std::thread> threads_;
    uint64_t clock_ = 0;
    std::atomic<uint64_t> bytes_{0};
    std::atomic<bool> told_{false};
};

} // namespace deneb
