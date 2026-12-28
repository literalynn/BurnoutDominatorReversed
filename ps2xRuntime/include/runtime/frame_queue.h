#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

namespace ps2x
{
    // When a render thread handed a frame's work to the GPU.
    class HandOver
    {
    public:
        static int64_t now() { return std::chrono::steady_clock::now().time_since_epoch().count(); }
        void reset() { m_at.store(0, std::memory_order_relaxed); }
        void done() // the first time counts: showing the frame may wait for the GPU before the last one
        {
            int64_t none = 0;
            m_at.compare_exchange_strong(none, now(), std::memory_order_release, std::memory_order_relaxed);
        }

        // The GPU has just finished the frame before, waited for since then: how long it had this one's work ready, in
        // seconds. 0 when it has not got it yet, and may stand idle.
        double slack(int64_t since) const
        {
            const int64_t at = m_at.load(std::memory_order_acquire);
            return at ? std::chrono::duration<double>(std::chrono::steady_clock::duration(now() - std::max(at, since))).count() : 0.0;
        }

    private:
        std::atomic<int64_t> m_at{0};
    };

    // Whether a frame waits for the GsSubmit thread while that one works on the frame before. It does
    // while the CPU is the limit, which keeps every thread busy: up to 20% more frames than without.
    // While the GPU is, the frame only shows later, and no more are drawn (15% fewer on an integrated
    // GPU): the queue is short once the GPU has each frame's work well before it needs it.
    class FrameQueue
    {
    public:
        // HandOver::slack, as a share of a frame, averaged over about kFrames frames.
        static constexpr double kShorten = 0.06;
        static constexpr double kLengthen = 0.02;
        static constexpr double kFrames = 32.0;
        static constexpr uint32_t kHold = 300u; // frames before the queue is short, again or for the first time

        bool isShort() const { return m_short; }

        // After each Present: that slack, and the time since the Present before.
        void presented(double slack, double frame)
        {
            // One long frame says nothing: the game was paused, or a shader compiled.
            frame = m_frame > 0.0 ? std::min(frame, 4.0 * m_frame) : frame;
            m_slack += (std::min(slack, frame) - m_slack) / kFrames;
            m_frame += (frame - m_frame) / kFrames;
            if (m_short && m_slack < kLengthen * m_frame)
            {
                m_short = false;
                m_held = kHold;
            }
            else if (m_held)
                --m_held;
            else if (m_slack > kShorten * m_frame)
                m_short = true;
        }

    private:
        bool m_short = false;
        uint32_t m_held = kHold;
        double m_slack = 0.0;
        double m_frame = 0.0;
    };
}
