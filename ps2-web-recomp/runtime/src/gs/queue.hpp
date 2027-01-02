#pragma once

#include <atomic>
#if !defined(__EMSCRIPTEN__) && !defined(__linux__)
#include <condition_variable>
#include <mutex>
#endif
#include <cstddef>
#include <cstdint>
#include <memory>

namespace ps2::gs::queue {

enum Type : std::uint32_t { kWrap, kGif, kGifReset, kReset, kSoftReset, kVblank, kPresent, kDownload, kVif1, kVif1Write, kVuReset, kState, kVuFence, kDownloadAsync, kPath3Idle, kGifJob, kVif1Ref, kPeople, kVif1TagRef, kVifBatch, kGifJobs };

enum class Role { Emulation, Vu, Render, Worker };

struct Header {
    std::uint32_t type, bytes, arg0, arg1;
};

class Ring {
public:
    void start(std::size_t capacity);
    bool active() const { return capacity_ != 0; }
    void post(Type type, std::uint32_t arg0, std::uint32_t arg1, const void *data, std::uint32_t bytes);
    bool peek(Header &header, const std::uint8_t *&payload);
    void pop(const Header &header);
    void wait_for_work(int timeout_ms);
    void wake();
    void wake_consumer();

private:
    bool start_over(std::uint64_t head, std::uint64_t pos, std::uint64_t need);
    std::uint64_t at(std::uint64_t position) const { return mask_ ? position & mask_ : position % capacity_; }

    std::unique_ptr<std::uint8_t[]> buffer_;
    std::uint64_t capacity_ = 0, mask_ = 0;  // mask_: capacity_ - 1 when it is a power of two
    // One producer, one consumer. Each side keeps a copy of the other side's position and looks at
    // the real one only when it runs out (of room, of entries), and the wake-up words are written
    // only when the other side is asleep: in steady flow neither thread writes a cache line the
    // other one reads.
    alignas(64) std::atomic<std::uint64_t> head_{0};
    std::uint64_t seen_tail_ = 0;  // producer's copy of tail_
    std::uint64_t look_ = 0, used_ = 0;  // producer's, for start_over(): where to look next, and how much of the buffer has been written on
    alignas(64) std::atomic<std::uint64_t> tail_{0};
    std::uint64_t seen_head_ = 0;  // consumer's copy of head_
    alignas(64) std::atomic<std::uint32_t> posted_{0};  // bumped to wake a sleeping consumer
    alignas(64) std::atomic<std::uint32_t> freed_{0};   // bumped to wake a sleeping producer
    alignas(64) std::atomic<std::uint32_t> consumer_waiting_{0};
    std::atomic<std::uint32_t> producer_waiting_{0};
    std::atomic<std::uint64_t> wake_tail_{0};  // a waiting producer is woken once tail_ reaches this
#if !defined(__EMSCRIPTEN__) && !defined(__linux__)
    std::mutex wake_mutex_;
    std::condition_variable wake_cv_;
#endif
};

Ring &render();
Ring &vu();
Role &role();
Ring &outbox();

bool active();
bool vu_active();
void post(Type type, std::uint32_t arg0, std::uint32_t arg1, const void *data, std::uint32_t bytes);

void wait(std::atomic<std::uint32_t> &value, std::uint32_t seen);
// As wait, but returns after about timeout_ms even if the value has not changed.
void wait_briefly(std::atomic<std::uint32_t> &value, std::uint32_t seen, int timeout_ms);
double waited_ms(Role role);
void notify(std::atomic<std::uint32_t> &value);

}
