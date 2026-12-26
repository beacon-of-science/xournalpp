/*
 * Xournal++
 *
 * Lightweight zero-overhead ring-buffer scroll & frame profiler.
 * Active only when XOURNALPP_SCROLL_PROFILE points to an output CSV path.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>

#include <glib.h>

enum class ScrollProfileEvent : uint8_t {
    InputWheel = 0,
    InputTouchpad = 1,
    AdjChanged = 2,
    FrameTick = 3,
    DrawBegin = 4,
    DrawEnd = 5,
    CacheTryEvict = 6,
};

struct ScrollProfileSample {
    gint64 tUs = 0;
    double valA = 0.0;
    double valB = 0.0;
    int flags = 0;
    ScrollProfileEvent kind = ScrollProfileEvent::FrameTick;
};

class ScrollProfiler {
public:
    static constexpr size_t CAPACITY = 8192;

    static ScrollProfiler& instance() {
        static ScrollProfiler inst;
        return inst;
    }

    inline bool enabled() const noexcept { return this->isEnabled; }

    inline void record(ScrollProfileEvent kind, double valA = 0.0, double valB = 0.0, int flags = 0) noexcept {
        if (!this->isEnabled) {
            return;
        }
        const size_t idx = this->writeIdx.fetch_add(1, std::memory_order_relaxed) % CAPACITY;
        this->samples[idx] = ScrollProfileSample{g_get_monotonic_time(), valA, valB, flags, kind};
        this->totalCount.fetch_add(1, std::memory_order_relaxed);
    }

    void flushToFile() {
        if (!this->isEnabled || this->outPath.empty()) {
            return;
        }
        std::lock_guard<std::mutex> g(this->flushMutex);
        const size_t total = this->totalCount.load(std::memory_order_relaxed);
        if (total == 0 || total == this->lastFlushedTotal) {
            return;
        }
        const size_t count = (total < CAPACITY) ? total : CAPACITY;
        const size_t start = (total < CAPACITY) ? 0 : (total % CAPACITY);

        std::ofstream ofs(this->outPath, std::ios::trunc);
        if (!ofs) {
            return;
        }
        ofs << "type,now_us,val_a,val_b,flags\n";
        for (size_t i = 0; i < count; ++i) {
            const auto& s = this->samples[(start + i) % CAPACITY];
            ofs << eventName(s.kind) << ',' << s.tUs << ',' << s.valA << ',' << s.valB << ',' << s.flags << '\n';
        }
        ofs.flush();
        this->lastFlushedTotal = total;
    }

private:
    ScrollProfiler() {
        const char* env = std::getenv("XOURNALPP_SCROLL_PROFILE");
        if (env && *env) {
            this->outPath = env;
            this->isEnabled = true;
        }
    }

    ~ScrollProfiler() { flushToFile(); }

    static const char* eventName(ScrollProfileEvent k) noexcept {
        switch (k) {
            case ScrollProfileEvent::InputWheel:
                return "wheel";
            case ScrollProfileEvent::InputTouchpad:
                return "touchpad";
            case ScrollProfileEvent::AdjChanged:
                return "adj";
            case ScrollProfileEvent::FrameTick:
                return "tick";
            case ScrollProfileEvent::DrawBegin:
                return "draw_begin";
            case ScrollProfileEvent::DrawEnd:
                return "draw_end";
            case ScrollProfileEvent::CacheTryEvict:
                return "evict";
        }
        return "other";
    }

    bool isEnabled = false;
    std::string outPath;
    std::array<ScrollProfileSample, CAPACITY> samples{};
    std::atomic<size_t> writeIdx{0};
    std::atomic<size_t> totalCount{0};
    size_t lastFlushedTotal = 0;
    std::mutex flushMutex;
};
