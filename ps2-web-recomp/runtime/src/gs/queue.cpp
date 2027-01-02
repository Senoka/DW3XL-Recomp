#include "queue.hpp"

#include "ps2/system.hpp"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>
#endif

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <emscripten/threading.h>
#elif defined(__linux__)
#include <ctime>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#pragma comment(lib, "synchronization.lib")
#else
#include <chrono>
#include <thread>
#endif

namespace ps2::gs::queue {

namespace {

constexpr std::uint64_t align16(std::uint64_t n) { return (n + 15) & ~15ull; }

// How long a consumer watches an empty ring before it goes to sleep (wait_for_work).
[[maybe_unused]] constexpr int kSpinMicros = 100;

// settle(): every store another thread of the process made before this call is visible after it.
// A thread about to sleep on a flag calls it between setting the flag and its last look at the
// other side's position, so the other side can publish with plain stores.
#if defined(_WIN32)
constexpr bool kSettles = true;
inline void settle() { FlushProcessWriteBuffers(); }
#else
constexpr bool kSettles = false;
inline void settle() {}
#endif

[[maybe_unused]] inline void cpu_relax() {
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
    _mm_pause();
#endif
}

Ring g_render, g_vu;
thread_local Role g_role = Role::Emulation;
std::atomic<std::uint64_t> g_waited_us[4] = {};

// PS2_WAIT_STATS=1: where each kind of thread waits, by the caller of the wait (an address in the
// program less its base: look it up in the linker map), printed every second.
struct WaitSite {
    std::atomic<std::uintptr_t> site{0};
    std::atomic<std::uint64_t> us{0}, count{0};
};
WaitSite g_wait_sites[4][32];

void note_wait(void *site, std::uint64_t us) {
    static const auto start = std::chrono::steady_clock::now();
    static std::atomic<std::uint64_t> printed{0};
    const auto address = reinterpret_cast<std::uintptr_t>(site);
    for (WaitSite &w : g_wait_sites[static_cast<int>(g_role)]) {
        std::uintptr_t have = w.site.load(std::memory_order_relaxed);
        if (!have && w.site.compare_exchange_strong(have, address)) have = address;
        if (have != address) continue;
        w.us.fetch_add(us, std::memory_order_relaxed);
        w.count.fetch_add(1, std::memory_order_relaxed);
        break;
    }
    const std::uint64_t second = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start).count());
    std::uint64_t seen = printed.load(std::memory_order_relaxed);
    if (second < seen + 1 || !printed.compare_exchange_strong(seen, second)) return;
    static const char *const roles[4] = {"emu", "vu", "gs", "worker"};
    std::uintptr_t base = 0;
#ifdef _WIN32
    base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
#endif
    for (int r = 0; r < 4; ++r)
        for (WaitSite &w : g_wait_sites[r])
            if (const std::uint64_t n = w.count.exchange(0))
                std::fprintf(stderr, "[waits] %s +%llX: %.0f ms in %llu waits\n", roles[r], static_cast<unsigned long long>(w.site.load() - base), static_cast<double>(w.us.exchange(0)) / 1000.0, static_cast<unsigned long long>(n));
}

struct WaitTimer {
    void *site;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    explicit WaitTimer(void *from) : site(from) {}
    ~WaitTimer() {
        static const bool stats = std::getenv("PS2_WAIT_STATS") != nullptr;
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
        g_waited_us[static_cast<int>(g_role)].fetch_add(static_cast<std::uint64_t>(us), std::memory_order_relaxed);
        if (stats) [[unlikely]] note_wait(site, static_cast<std::uint64_t>(us));
    }
};

#if defined(__linux__) && !defined(__EMSCRIPTEN__)
void futex_wait(std::atomic<std::uint32_t> &word, std::uint32_t seen, int timeout_ms) {
    timespec limit{timeout_ms / 1000, static_cast<long>(timeout_ms % 1000) * 1000000L};
    syscall(SYS_futex, reinterpret_cast<std::uint32_t *>(&word), FUTEX_WAIT_PRIVATE, seen, timeout_ms < 0 ? nullptr : &limit, nullptr, 0);
}

void futex_wake(std::atomic<std::uint32_t> &word) { syscall(SYS_futex, reinterpret_cast<std::uint32_t *>(&word), FUTEX_WAKE_PRIVATE, INT_MAX, nullptr, nullptr, 0); }
#endif

}

#ifdef __EMSCRIPTEN__
EM_ASYNC_JS(void, ps2_wait_async, (std::atomic<std::uint32_t> *word, std::uint32_t seen, int timeout_ms), {
    const result = Atomics.waitAsync(HEAP32, word >> 2, seen, timeout_ms);
    if (result.async) await result.value;
});
#endif

double waited_ms(Role role) { return static_cast<double>(g_waited_us[static_cast<int>(role)].load(std::memory_order_relaxed)) / 1000.0; }

void wait(std::atomic<std::uint32_t> &value, std::uint32_t seen) {
    const WaitTimer timer(__builtin_return_address(0));
#ifdef __EMSCRIPTEN__
    emscripten_futex_wait(&value, seen, INFINITY);
#elif defined(__linux__)
    futex_wait(value, seen, -1);
#elif defined(_WIN32)
    // std::atomic::wait lost a wake-up here (crowd freeze: the VU ring drained ~9000 entries while
    // the emulation thread slept on freed_). Wait on the address directly, with a short timeout so a
    // missed wake costs at most 2 ms instead of hanging the game.
    while (value.load() == seen) WaitOnAddress(&value, &seen, sizeof seen, 2);
#else
    value.wait(seen);
#endif
}

void wait_briefly(std::atomic<std::uint32_t> &value, std::uint32_t seen, int timeout_ms) {
    const WaitTimer timer(__builtin_return_address(0));
#ifdef __EMSCRIPTEN__
    emscripten_futex_wait(&value, seen, timeout_ms);
#elif defined(__linux__)
    futex_wait(value, seen, timeout_ms);
#elif defined(_WIN32)
    WaitOnAddress(&value, &seen, sizeof seen, static_cast<DWORD>(timeout_ms));
#else
    if (value.load() == seen) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    (void)timeout_ms;
#endif
}

void notify(std::atomic<std::uint32_t> &value) {
#ifdef __EMSCRIPTEN__
    emscripten_futex_wake(&value, INT_MAX);
#elif defined(__linux__)
    futex_wake(value);
#elif defined(_WIN32)
    WakeByAddressAll(&value);
#else
    value.notify_all();
#endif
}

Ring &render() { return g_render; }
Ring &vu() { return g_vu; }
Role &role() { return g_role; }

Ring &outbox() {
    if (g_role == Role::Emulation && g_vu.active()) return g_vu;
    return g_render;
}

bool active() { return g_render.active(); }
bool vu_active() { return g_vu.active(); }

void post(Type type, std::uint32_t arg0, std::uint32_t arg1, const void *data, std::uint32_t bytes) { outbox().post(type, arg0, arg1, data, bytes); }

void Ring::start(std::size_t capacity) {
    buffer_ = std::make_unique_for_overwrite<std::uint8_t[]>(capacity);   // (not filled: what is not used takes no memory)
    capacity_ = capacity;
    mask_ = (capacity & (capacity - 1)) == 0 ? capacity - 1 : 0;
}

// PS2_RING_HASH=1: a running hash of what reaches the render ring (GIF data whole, everything else
// by type), printed every 100 presents. Everything the VU side does ends up here in order, so two
// runs with the same hashes sent the same drawing.
void ring_hash(Type type, std::uint32_t arg0, std::uint32_t arg1, const void *data, std::uint32_t bytes) {
    static std::uint64_t h = 0xCBF29CE484222325ull, presents = 0;
    const auto fold = [&](std::uint64_t v) { h = (h ^ v) * 0x100000001B3ull; };
    fold(type);
    if (type == kGif) {
        fold(arg0);
        fold(arg1);
        const auto *p = static_cast<const std::uint8_t *>(data);
        for (std::uint32_t i = 0; i + 8 <= bytes; i += 8) {
            std::uint64_t v;
            std::memcpy(&v, p + i, 8);
            fold(v);
        }
    }
    if (type == kVblank && ++presents % 100 == 0) std::fprintf(stderr, "[ring] present %llu hash %016llX\n", static_cast<unsigned long long>(presents), static_cast<unsigned long long>(h));
}

// A ring is as large as the worst there can be, and going round all of it would keep all of it in memory: 512 MB for the
// two, when 1 to 3 MB wait in the largest battle (January 2027). So beyond the first kEnough, as soon as the other side is close
// behind, the next entry goes to the front again. After a standstill it has gone on further than that: then what lies behind
// is given back, a piece each time round.
constexpr std::uint64_t kEnough = 16u << 20, kClose = 4u << 20, kLookEvery = 1u << 20;
bool Ring::start_over(std::uint64_t head, std::uint64_t pos, std::uint64_t need) {
    static const bool never = [] { const char *e = std::getenv("PS2_RING_ROUND"); return e && e[0] != '0'; }();   // (all the way round, as before: to compare)
    used_ = std::max(used_, std::min(pos + kLookEvery + need, capacity_));
    look_ = pos + kLookEvery;
    if (never || pos < kEnough) return false;
    seen_tail_ = tail_.load(std::memory_order_acquire);
    if (head - seen_tail_ > kClose || need > kClose) return false;
#ifdef _WIN32
    constexpr std::uint64_t kPiece = 8u << 20;
    if (used_ > pos + need + 2 * kPiece) {
        const auto page = [](std::uintptr_t a) { return (a + 4095) & ~static_cast<std::uintptr_t>(4095); };
        const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(buffer_.get()), from = page(base + used_ - kPiece), to = page(base + used_) - 4096;
        DiscardVirtualMemory(reinterpret_cast<void *>(from), to - from);
        used_ -= kPiece;
    }
#endif
    look_ = 0;
    return true;
}

void Ring::post(Type type, std::uint32_t arg0, std::uint32_t arg1, const void *data, std::uint32_t bytes) {
    static const bool hash_ring = std::getenv("PS2_RING_HASH") != nullptr;
    if (hash_ring && this == &g_render) [[unlikely]] ring_hash(type, arg0, arg1, data, bytes);
    const std::uint64_t need = sizeof(Header) + align16(bytes);
    std::uint64_t head = head_.load(std::memory_order_relaxed);
    for (;;) {
        const std::uint64_t pos = at(head);
        const std::uint64_t pad = pos + need > capacity_ || (pos >= look_ && start_over(head, pos, need)) ? capacity_ - pos : 0;
        if (head + pad + need - seen_tail_ > capacity_) {
            // No room as far as this side knows: look at where the consumer really is.
            const std::uint32_t seen = freed_.load();
            seen_tail_ = tail_.load();
            if (head + pad + need - seen_tail_ > capacity_) {
                // Full. Hysteresis: sleep until a quarter of the ring is free rather than until the
                // next pop, so a full ring does not turn into one wake-up (and one context switch)
                // per packet. pop() wakes this side at wake_tail_; the short timeout covers a pop
                // that read producer_waiting_ just before it was set.
                const std::uint64_t until = std::min(head, head + pad + need - capacity_ + capacity_ / 4);
                wake_tail_.store(until);
                producer_waiting_.store(1);
                settle();
                while (tail_.load() < until && freed_.load() == seen) wait_briefly(freed_, seen, 2);
                producer_waiting_.store(0);
                seen_tail_ = tail_.load();
                continue;
            }
        }
        if (pad) {
            look_ = 0;
            const Header wrap{kWrap, 0, 0, 0};
            std::memcpy(buffer_.get() + pos, &wrap, sizeof wrap);
            head += pad;
        }
        break;
    }
    std::uint8_t *to = buffer_.get() + at(head);
    const Header h{type, bytes, arg0, arg1};
    std::memcpy(to, &h, sizeof h);
    if (bytes) std::memcpy(to + sizeof h, data, bytes);
    // Publish, then look whether the consumer sleeps. wait_for_work sets consumer_waiting_ and then
    // looks at head_; either it must see this entry or this side must see it going to sleep. With
    // settle() the consumer pays for that (rarely: only when it goes to sleep) and this store stays
    // a plain one; without it the store has to be sequentially consistent.
    head_.store(head + need, kSettles ? std::memory_order_release : std::memory_order_seq_cst);
    if (consumer_waiting_.load()) {
        posted_.fetch_add(1);
        wake_consumer();
    }
}

bool Ring::peek(Header &header, const std::uint8_t *&payload) {
    std::uint64_t tail = tail_.load(std::memory_order_relaxed);
    for (;;) {
        if (tail == seen_head_) {
            seen_head_ = head_.load(std::memory_order_acquire);
            if (tail == seen_head_) return false;
        }
        const std::uint64_t pos = at(tail);
        std::memcpy(&header, buffer_.get() + pos, sizeof header);
        if (header.type != kWrap) {
            payload = buffer_.get() + pos + sizeof header;
            return true;
        }
        tail += capacity_ - pos;
        tail_.store(tail, std::memory_order_release);
    }
}

void Ring::pop(const Header &header) {
    const std::uint64_t tail = tail_.load(std::memory_order_relaxed) + sizeof(Header) + align16(header.bytes);
    tail_.store(tail, std::memory_order_release);
    if (producer_waiting_.load() && tail >= wake_tail_.load() && producer_waiting_.exchange(0)) {
        freed_.fetch_add(1);
        notify(freed_);
    }
}

void Ring::wake() {
    posted_.fetch_add(1);
    wake_consumer();
}

// The consumer sleeps on wake_cv_ on Windows/macOS, so every producer must wake it through the
// condition variable; an atomic notify alone is lost there and the ring deadlocks once it fills.
void Ring::wake_consumer() {
#if !defined(__EMSCRIPTEN__) && !defined(__linux__)
    if (consumer_waiting_.exchange(0)) {
        std::lock_guard<std::mutex> lock(wake_mutex_);
        wake_cv_.notify_all();
    }
#else
    if (consumer_waiting_.exchange(0)) notify(posted_);
#endif
}

void Ring::wait_for_work(int timeout_ms) {
#ifndef __EMSCRIPTEN__
    // While a frame is being produced the next entry usually follows within microseconds. Watch for
    // it briefly before sleeping: a sleeping consumer costs the producer a system call for every
    // entry it posts into an empty ring, and costs this side a scheduler round trip.
    if (head_.load(std::memory_order_relaxed) != tail_.load(std::memory_order_relaxed)) return;
    {
        const WaitTimer timer(reinterpret_cast<void *>(static_cast<std::uintptr_t>(1)));
        static const int spin_us = spins(kSpinMicros);
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(spin_us);
        do {
            for (int i = 0; i < 16; ++i) {
                if (head_.load(std::memory_order_relaxed) != tail_.load(std::memory_order_relaxed)) return;
                cpu_relax();
            }
        } while (std::chrono::steady_clock::now() < until);
    }
#endif
    const std::uint32_t seen = posted_.load();
    consumer_waiting_.store(1);
    settle();
    if (head_.load() != tail_.load()) {
        consumer_waiting_.store(0);
        return;
    }
    const WaitTimer timer(reinterpret_cast<void *>(static_cast<std::uintptr_t>(2)));
#ifdef __EMSCRIPTEN__
    if (emscripten_is_main_browser_thread()) ps2_wait_async(&posted_, seen, timeout_ms);
    else emscripten_futex_wait(&posted_, seen, timeout_ms);
#elif defined(__linux__)
    futex_wait(posted_, seen, timeout_ms);
#else
    std::unique_lock<std::mutex> lock(wake_mutex_);
    const auto woken = [&] { return posted_.load() != seen || head_.load() != tail_.load(); };
    if (timeout_ms < 0) wake_cv_.wait(lock, woken);
    else wake_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), woken);
    consumer_waiting_.store(0);
#endif
}

}
