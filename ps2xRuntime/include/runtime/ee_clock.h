#pragma once

#include <atomic>
#include <cstdint>

// The EE's clock. Generated code charges its cycles here, in place, at every guest call and
// backward branch (Ps2BackEdge in ps2_runtime_macros.h), about 80,000 times a
// VBlank; only when something may be due does it call EeScheduler. Game thread only, but for
// horizon.
struct EeClock
{
    static constexpr uint32_t kCallCycles = 8u;
    static constexpr uint32_t kLoopCycles = 32u;

    uint64_t cycle = 0u;

    // The cycle from which a checkpoint may have something to do: the end of the time slice, the
    // next event or the next device batch. At 0 the next checkpoint goes to EeScheduler, which
    // looks at everything and sets it again; any thread may store 0.
    std::atomic<uint64_t> horizon{0u};

    // kCallCycles and kLoopCycles at the VBlank rate (EeScheduler::updateHorizon).
    uint32_t callCycles = 0u;
    uint32_t loopCycles = 0u;

    // The range that holds the declared polling loops (ee_idle_loops.h), empty without one.
    uint32_t firstIdleLoop = 0u;
    uint32_t idleLoopSpan = 0u;

    // Set when a checkpoint asks generated code to return to the scheduler (an event, an
    // interrupt or the end of a time slice is due). Every guest call on the way out must then
    // return as well: after such a return ctx->pc holds the resume point, which can equal the
    // entry of the function that was being called (mutual recursion A -> B -> A -> B), so it
    // cannot tell a finished call apart from an interrupted one. The scheduler clears it before
    // each dispatch.
    bool returning = false;

    // COP0 Count runs with the clock (keep_speed), ahead of it by countLag. The context's copy
    // is brought up to date where it is read (Ps2ReadCount) or saved.
    bool countRuns = false;
    uint64_t countLag = 0u;

    // Charges cycles unless something may be due.
    bool charge(uint64_t cycles) noexcept
    {
        const uint64_t next = cycle + cycles;
        if (next >= horizon.load(std::memory_order_relaxed))
            return false;
        cycle = next;
        return true;
    }

    uint32_t count() const noexcept { return static_cast<uint32_t>(cycle + countLag); }
};
