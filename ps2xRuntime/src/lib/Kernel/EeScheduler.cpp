#include "runtime/ee_scheduler.h"
#include "game_overrides.h"

#include "ps2_log.h"
#include "runtime/ps2_wait_stats.h"
#include "runtime/host_settings.h"
#include "ps2_runtime_macros.h"

#include "runtime/ee_idle_loops.h"
#include "runtime/vblank_rate.h"
#include "runtime/host_sleep.h"
#include "runtime/video_skip.h"
#include "ps2x/iop/iop_subsystem.h"
#include "ps2x/state_archive.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cfenv>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

namespace
{
    // cv.wait_until that ends on time. On Windows a timed wait on a condition variable ends on a
    // timer tick after a whole number of milliseconds, up to 2 ms past its deadline: a 3-HSync
    // alarm (0.19 ms) lasted 1 to 2 ms, and at 165 VBlanks a second the VBlank waits ran a third
    // of a frame late. Only a stop request wakes the scheduler before its deadline (every event
    // is scheduled by the game thread itself), so the last 2 ms are slept without the condition
    // variable.
    template <class Predicate>
    bool waitUntil(std::condition_variable &cv, std::unique_lock<std::mutex> &lock,
                   std::chrono::steady_clock::time_point deadline, Predicate predicate)
    {
        constexpr auto kLastStretch = std::chrono::milliseconds(2);
        for (;;)
        {
            if (predicate())
                return true;
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline)
                return false;
            if (deadline - now > kLastStretch)
            {
                cv.wait_until(lock, deadline - kLastStretch, predicate);
                continue;
            }
            lock.unlock();
            ps2x::sleepPrecisely(deadline - now);
            lock.lock();
        }
    }

    // The context of the generated function the scheduler runs, null between them. At a
    // checkpoint its pc is where the code goes next: the target of a backward branch.
    R5900Context *g_runningContext = nullptr;

    // The range that holds every declared polling loop, empty without one: checkpointDue tests it
    // in place, where a call to idleLoopAt cost it a stack frame at each checkpoint.
    uint32_t g_firstIdleLoop = 0u;
    uint32_t g_idleLoopSpan = 0u;

    // A declared polling loop (ee_idle_loops.h) at the context's pc: one pass costs the EE
    // cycles to the next event, at most one device batch.
    uint32_t idleLoopCycles(uint8_t *rdram, const R5900Context *context, uint64_t eeCycle, uint64_t next,
                            uint32_t cycles, uint32_t batch)
    {
        if (!context)
            return cycles;
        const ps2x::IdleCheck idle = ps2x::idleLoopAt(context->pc);
        if (!idle || !idle(rdram, *context))
            return cycles;
        const uint64_t untilEvent = next == 0u ? batch : next > eeCycle ? next - eeCycle : 0u;
        return static_cast<uint32_t>(std::clamp<uint64_t>(untilEvent, cycles, batch));
    }

    // BDR_WATCH_WORD=0xADDR[:0xVALUE]: after every dispatched guest function,
    // compare the guest word at ADDR (with VALUE: report when it becomes
    // VALUE; without: report every change) and print the functions that ran.
    struct WordWatch
    {
        bool enabled = false;
        bool matchValue = false;
        uint32_t address = 0u;
        uint32_t value = 0u;
        uint32_t last = 0u;
        uint32_t reports = 0u;
        uint32_t history[32] = {};
        uint32_t next = 0u;
    };

    // Read at start-up, as BDR_DISPATCH_HISTORY below: a function-local static cost a
    // thread-safe initialization check at every guest dispatch.
    WordWatch g_wordWatch = []
    {
        WordWatch parsed;
        if (const char *text = std::getenv("BDR_WATCH_WORD"))
        {
            char *end = nullptr;
            parsed.address = static_cast<uint32_t>(std::strtoul(text, &end, 0)) & 0x01FFFFFCu;
            parsed.enabled = end != text;
            if (end && *end == ':')
            {
                parsed.value = static_cast<uint32_t>(std::strtoul(end + 1, nullptr, 0));
                parsed.matchValue = true;
            }
        }
        return parsed;
    }();

    // BDR_DETERMINISTIC=1: deadlines (VBlank, alarms, timers) fire on EE cycles
    // alone, without waiting for the host clock. Runs repeat exactly and idle
    // time is skipped; game speed is no longer tied to real time.
    bool deterministicTiming()
    {
        static const bool enabled = []
        {
            const char *text = std::getenv("BDR_DETERMINISTIC");
            return text && *text && *text != '0';
        }();
        return enabled;
    }

    // BDR_DISPATCH_HISTORY=1: the last 256 dispatches (thread, pc, sp, ra),
    // printed when the scheduler reaches a pc with no generated code.
    struct DispatchRecord
    {
        int thread;
        uint32_t pc;
        uint32_t sp;
        uint32_t ra;
    };
    constexpr uint32_t kDispatchHistory = 256u;
    DispatchRecord g_dispatchRecords[kDispatchHistory] = {};
    uint32_t g_dispatchNext = 0u;

    const bool g_dispatchHistoryEnabled = []
    {
        const char *text = std::getenv("BDR_DISPATCH_HISTORY");
        return text && *text && *text != '0';
    }();

    void printDispatchHistory()
    {
        std::cerr << "[dispatch-history] oldest first:" << std::hex;
        for (uint32_t i = 0; i < kDispatchHistory; ++i)
        {
            const DispatchRecord &record = g_dispatchRecords[(g_dispatchNext + i) % kDispatchHistory];
            std::cerr << "\n  T" << std::dec << record.thread << std::hex << " pc=0x" << record.pc << " sp=0x" << record.sp
                      << " ra=0x" << record.ra;
        }
        std::cerr << std::dec << std::endl;
    }

    void checkWordWatch(const uint8_t *rdram, uint32_t dispatchedPc, const R5900Context &context)
    {
        WordWatch &watch = g_wordWatch;
        watch.history[watch.next++ % 32u] = dispatchedPc;
        uint32_t word = 0u;
        std::memcpy(&word, rdram + watch.address, sizeof(word));
        const bool report = watch.matchValue ? (word == watch.value && watch.last != watch.value) : word != watch.last;
        watch.last = word;
        if (!report || (watch.matchValue && watch.reports >= 64u))
        {
            return;
        }
        ++watch.reports;
        if (!watch.matchValue && watch.reports > 64u)
        {
            // Change mode: one short line per change after the first 64 detailed ones.
            std::cerr << "[watch] [0x" << std::hex << watch.address << "]=0x" << word << " after 0x" << dispatchedPc
                      << " sp=0x" << getRegU32(&context, 29) << std::dec << std::endl;
            return;
        }
        std::cerr << "[watch] [0x" << std::hex << watch.address << "]=0x" << word << " after 0x" << dispatchedPc
                  << " pc=0x" << context.pc << " ra=0x" << getRegU32(&context, 31) << " sp=0x" << getRegU32(&context, 29)
                  << " a0=0x" << getRegU32(&context, 4) << " a1=0x" << getRegU32(&context, 5) << " history=";
        for (uint32_t i = 0; i < 32u; ++i)
        {
            std::cerr << " 0x" << watch.history[(watch.next + i) % 32u];
        }
        std::cerr << "\n  gpr:";
        for (int r = 1; r < 32; ++r)
            std::cerr << ' ' << r << "=0x" << getRegU32(&context, r);
        std::cerr << std::dec << std::endl;
        // BDR_WATCH_DUMP=file: EE RAM at the first report.
        static const char *dumpPath = std::getenv("BDR_WATCH_DUMP");
        if (dumpPath && watch.reports == 1u)
            if (FILE *file = std::fopen(dumpPath, "wb"))
            {
                std::fwrite(rdram, 1, PS2_RAM_SIZE, file);
                std::fclose(file);
            }
    }
    constexpr int KE_OK = 0;
    constexpr int KE_ERROR = -1;
    constexpr int KE_ILLEGAL_PRIORITY = -403;
    constexpr int KE_ILLEGAL_THID = -406;
    constexpr int KE_UNKNOWN_THID = -407;
    constexpr int KE_UNKNOWN_SEMID = -408;
    constexpr int KE_UNKNOWN_EVFID = -409;
    constexpr int KE_DORMANT = -413;
    constexpr int KE_NOT_DORMANT = -414;
    constexpr int KE_NOT_SUSPEND = -415;
    constexpr int KE_NOT_WAIT = -416;
    constexpr int KE_RELEASE_WAIT = -418;
    constexpr int KE_SEMA_ZERO = -419;
    constexpr int KE_SEMA_OVF = -420;
    constexpr int KE_EVF_COND = -421;
    constexpr int KE_WAIT_DELETE = -425;

    constexpr uint32_t WEF_OR = 0x01u;
    constexpr uint32_t WEF_CLEAR = 0x10u;
    constexpr uint32_t WEF_CLEAR_ALL = 0x20u;
    constexpr auto kVBlankPeriod = std::chrono::microseconds(16667);
    constexpr auto kPalVBlankPeriod = std::chrono::microseconds(20000);
    constexpr auto kVBlankDuration = std::chrono::microseconds(500);
    constexpr uint64_t kAlarmTickMicroseconds = 64u;
    constexpr uint32_t kDebugPublishDispatchInterval = 4096u;

    constexpr uint64_t microsecondsToEeCycles(uint64_t microseconds)
    {
        return (microseconds * EeScheduler::kEeClockHz + 999999ull) / 1000000ull;
    }

    std::chrono::nanoseconds eeCyclesToHostDuration(uint64_t cycles)
    {
        constexpr uint64_t kNanosecondsPerSecond = 1000000000ull;
        const uint64_t wholeSeconds = cycles / EeScheduler::kEeClockHz;
        const uint64_t remainingCycles = cycles % EeScheduler::kEeClockHz;
        const uint64_t remainingNanoseconds = (remainingCycles * kNanosecondsPerSecond + EeScheduler::kEeClockHz - 1u) / EeScheduler::kEeClockHz;
        return std::chrono::seconds(wholeSeconds) + std::chrono::nanoseconds(remainingNanoseconds);
    }

    constexpr uint64_t kVBlankPeriodCycles = microsecondsToEeCycles(16667u);

    // With keep_speed, COP0 Count runs at the EE clock, plus the host time by which
    // emulated time fell behind real time: a console would have spent that time
    // drawing. A game that times its frames with Count (Burnout's governor at
    // 0x1E6728) then runs more simulation steps per drawn frame and keeps its
    // speed when the host cannot keep up. Only the lag the VBlank schedule drops
    // counts (it may trail real time by one period), at most two periods per
    // VBlank (at a higher rate, up to the same 50 ms with the VBlank's own, or the
    // eight steps Burnout runs in a frame) and none after a pause or a long stall,
    // where the game waits instead of jumping ahead. (Adding the game thread's waits for the GS worker counted
    // time twice when the wait ended before the VBlank: the race ran up to 60%
    // fast.) Replays (BDR_DETERMINISTIC) count EE cycles only. Without keep_speed
    // Count is left alone (FINDINGS.md E019).
    constexpr auto kCountStallLimit = std::chrono::milliseconds(250);

    uint64_t hostDurationToEeCycles(std::chrono::nanoseconds duration)
    {
        return static_cast<uint64_t>(duration.count()) * EeScheduler::kEeClockHz / 1000000000ull;
    }
    constexpr uint64_t kPalVBlankPeriodCycles = microsecondsToEeCycles(20000u);

    // VBlanks a second of a game run faster than the console (vblank_rate.h), 0 for the console's.
    std::atomic<uint32_t> g_vblankRate{0u};

    std::chrono::nanoseconds vblankPeriod(bool pal)
    {
        const uint32_t rate = g_vblankRate.load(std::memory_order_relaxed);
        if (rate != 0u)
            return std::chrono::nanoseconds(1000000000ull / rate);
        return pal ? kPalVBlankPeriod : kVBlankPeriod;
    }

    uint64_t vblankPeriodCycles(bool pal)
    {
        const uint32_t rate = g_vblankRate.load(std::memory_order_relaxed);
        if (rate != 0u)
            return EeScheduler::kEeClockHz / rate;
        return pal ? kPalVBlankPeriodCycles : kVBlankPeriodCycles;
    }

    // The VBlank keeps its share of a field at a higher rate, as the EE's work does (g_eeCycleScalePercent). At
    // 480 a second, 0.5 ms was a quarter of one: a frame's picture was queued (VBlankEnd) before or after the
    // drawing list of the next, as that one was long or short.
    std::chrono::nanoseconds vblankDuration()
    {
        return std::chrono::nanoseconds(kVBlankDuration) * 60 / std::max(60u, g_vblankRate.load(std::memory_order_relaxed));
    }
    constexpr uint64_t kAlarmTickCycles = microsecondsToEeCycles(kAlarmTickMicroseconds);

    template <typename Map>
    int allocatePositiveId(int &nextId, const Map &objects)
    {
        const int first = std::max(1, nextId);
        int candidate = first;
        do
        {
            if (!objects.contains(candidate))
            {
                nextId = (candidate == std::numeric_limits<int>::max()) ? 1 : candidate + 1;
                return candidate;
            }
            candidate = (candidate == std::numeric_limits<int>::max()) ? 1 : candidate + 1;
        } while (candidate != first);
        return 0;
    }
}

EeScheduler::EeScheduler(PS2Runtime &runtime)
    : m_runtime(runtime), m_clock(runtime.eeClock), m_eeCycle(runtime.eeClock.cycle)
{
}

EeScheduler::~EeScheduler()
{
    requestStop();
}

void EeScheduler::reset(uint8_t *rdram, const R5900Context &mainContext)
{
    m_executorThread = std::this_thread::get_id();
    m_rdram = rdram;
    m_readyQueues = {};
    m_threads.clear();
    m_cachedThreadId = 0;
    m_cachedThread = nullptr;
    m_semaphores.clear();
    m_eventFlags.clear();
    m_alarms.clear();
    m_intcHandlers.clear();
    m_dmacHandlers.clear();
    m_nextThreadId = kFirstThreadId;
    m_nextInvocationThreadId = -1;
    m_nextSemaphoreId = 1;
    m_nextEventFlagId = 1;
    m_nextAlarmId = 1;
    m_nextIntcHandlerId = 1;
    m_nextDmacHandlerId = 1;
    m_intcHeadOrder = 0;
    m_intcTailOrder = 1000;
    m_dmacHeadOrder = 0;
    m_dmacTailOrder = 1000;
    m_enabledIntcMask = 0xFFFFFFFFu;
    m_enabledDmacMask = 0xFFFFFFFFu;
    m_currentThreadId = 0;
    m_rescheduleRequested = false;
    m_timeSliceExpired = false;
    m_insideInterrupt = false;
    m_pendingEeTimerInterrupts = 0u;
    m_eeCycle = 0u;
    m_clock.countLag = 0u;
    m_clock.horizon.store(0u);
    m_deviceCycle = 0u;
    m_sliceEndCycle = kDefaultTimeSliceCycles;
    m_stopRequested.store(false, std::memory_order_release);
    m_checkpointPending.store(false, std::memory_order_release);
    m_debugPublishCountdown = 0u;
    {
        std::lock_guard lock(m_eventMutex);
        m_events.clear();
        m_deadlines.clear();
        m_pendingInvocations.clear();
    }
    m_eventSequence = 0;
    m_invocationSequence = 0;
    m_vsyncTick = 0;
    m_vsyncFlagAddress = 0;
    m_vsyncTickAddress = 0;
    m_gsVSyncCallback = 0;
    m_gsVSyncCallbackGp = 0;
    m_gsVSyncCallbackSp = 0;
    m_runtime.memory().gs().vsyncTick.store(0u, std::memory_order_release);
    m_runtime.memory().resetEeTimers();

    GuestThread main{};
    main.id = kMainThreadId;
    main.context = mainContext;
    main.entry = mainContext.pc;
    // $sp is live execution state, not the stable initial stack descriptor
    // returned by ReferThreadStatus. SetupThread records that metadata.
    main.stack = 0u;
    main.gp = getRegU32(&mainContext, 28);
    main.initialPriority = 0;
    main.currentPriority = 0;
    main.status = EeThreadStatus::Ready;
    m_threads.emplace(main.id, std::move(main));
    m_readyQueues[0].push_back(kMainThreadId);
    scheduleEvent(m_eeCycle + vblankPeriodCycles(false),
                  std::chrono::steady_clock::now() + vblankPeriod(false),
                  EeEvent{EeEventType::VBlankStart, 0, 0});
    publishSnapshot();
}

void EeScheduler::run()
{
    assertExecutor();
    ps2_wait_stats::t_gameThread = true;
    // The EE FPU and VU0 in macro mode round toward zero (as PCSX2 does by default); games
    // rely on it, Burnout's VU0 cosine rounds with 1.5 * 2^23 and jumped at a half turn.
    // They have no denormals either: on x86 DAZ reads a denormal operand as a zero of its
    // sign and FTZ makes a denormal result one, as the float helpers already do with theirs
    // (the EE's results are the same bits), and the translated VU0 programs, which need both,
    // find MXCSR set instead of switching it twice each. The VU0 microcode turns FTZ off for
    // its own run: it takes the underflow flag from denormal results.
    // Restored on the way out: the thread may run other host code afterwards (the tests do).
    struct RoundingGuard
    {
        int previous = std::fegetround();
#if defined(_M_X64) || defined(__x86_64__)
        unsigned previousDaz = _MM_GET_DENORMALS_ZERO_MODE();
        unsigned previousFtz = _MM_GET_FLUSH_ZERO_MODE();
        ~RoundingGuard()
        {
            _MM_SET_FLUSH_ZERO_MODE(previousFtz);
            _MM_SET_DENORMALS_ZERO_MODE(previousDaz);
            std::fesetround(previous);
        }
#else
        ~RoundingGuard() { std::fesetround(previous); }
#endif
    } roundingGuard;
    std::fesetround(FE_TOWARDZERO);
#if defined(_M_X64) || defined(__x86_64__)
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
#endif
    m_running.store(true, std::memory_order_release);

    while (!m_stopRequested.load(std::memory_order_acquire))
    {
        // Paused between slices, where a state save also stops; the VBlank schedule
        // restarts from the clock afterwards (at most one period behind).
        while (ps2x::emulationPaused() && !m_stopRequested.load(std::memory_order_acquire))
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (m_runtime.m_stateRequestPending.load(std::memory_order_acquire))
        {
            // The native stack is unwound here: all guest state is in thread contexts and memory.
            m_runtime.serviceStateRequest();
            if (m_stopRequested.load(std::memory_order_acquire))
            {
                break;
            }
        }

        processPendingEvents();
        if (m_stopRequested.load(std::memory_order_acquire))
        {
            break;
        }

        if (m_currentThreadId == 0)
        {
            GuestThread *next = selectReady();
            if (!next && m_pendingInvocations.empty())
            {
                copyMainContextToRuntime();
                publishIdleDebugContext();
                publishSnapshot();
                waitForEvent();
                continue;
            }
            if (next)
            {
                makeRunning(*next);
            }
            else
            {
                GuestThread *owner = &acquireInvocationThread();
                GuestInvocation invocation = std::move(m_pendingInvocations.front());
                m_pendingInvocations.pop_front();
                owner->status = EeThreadStatus::Running;
                m_currentThreadId = owner->id;
                renewTimeSlice();
                if (getRegU32(&invocation.context, 29) == 0u)
                {
                    SET_GPR_U32(&invocation.context, 29, invocationStackTop());
                }
                owner->invocations.push_back(std::move(invocation));
            }
        }

        GuestThread *running = currentThread();
        assert(running != nullptr);
        if (running->resumeCompletion)
        {
            auto completion = std::move(running->resumeCompletion);
            running->resumeCompletion = {};
            try
            {
                completion(running->activeContext());
            }
            catch (const EeDispatcherTransfer &)
            {
            }
            if (m_currentThreadId == 0)
            {
                continue;
            }
        }
        R5900Context &context = running->activeContext();
        if (m_debugPublishCountdown == 0u)
        {
            copyMainContextToRuntime();
            publishSnapshot();
            m_debugPublishCountdown = kDebugPublishDispatchInterval - 1u;
        }
        else
        {
            --m_debugPublishCountdown;
        }

        publishDebugContext(context);

        if (context.pc == 0u)
        {
            if (!running->invocations.empty())
            {
                GuestInvocation completed = std::move(running->invocations.back());
                running->invocations.pop_back();
                if (completed.onComplete)
                {
                    try
                    {
                        completed.onComplete(completed.context, running->activeContext());
                    }
                    catch (const EeDispatcherTransfer &)
                    {
                    }
                }
                continue;
            }
            makeDormant(*running);
            m_currentThreadId = 0;
            copyMainContextToRuntime();
            publishIdleDebugContext();
            publishSnapshot();
            continue;
        }

        // Queued handlers (INTC, DMAC, alarms, VSync and SIF callbacks) run in
        // interrupt context on the EE: they wait while the thread has EIE
        // cleared (di ... ei).
        if (!m_pendingInvocations.empty() && running->invocations.empty() && (context.cop0_status & 0x10000u) != 0u)
        {
            GuestInvocation invocation = std::move(m_pendingInvocations.front());
            m_pendingInvocations.pop_front();
            if (getRegU32(&invocation.context, 29) == 0u)
            {
                SET_GPR_U32(&invocation.context, 29, invocationStackTop());
            }
            running->invocations.push_back(std::move(invocation));
            continue;
        }

        if (!hasGeneratedFunction(context.pc))
        {
            if (!running->invocations.empty())
            {
                context.pc = 0u;
            }
            else
            {
                if (g_dispatchHistoryEnabled)
                {
                    printDispatchHistory();
                }
                m_runtime.reportMissingFunction(m_rdram,
                                                &context,
                                                context.pc,
                                                context.pc,
                                                PS2Runtime::GuestBranchKind::DirectJump,
                                                "EE scheduler");
                makeDormant(*running);
                m_currentThreadId = 0;
            }
            continue;
        }
        PS2Runtime::RecompiledFunction function = m_runtime.lookupFunction(context.pc);

        // A declared polling loop: skip to the next event, within one device batch.
        const uint32_t dispatchCycles = idleLoopCycles(m_rdram, &context, m_eeCycle,
                                                       m_nextDeadlineCycle.load(std::memory_order_acquire),
                                                       kGuestDispatchCycles, kDeviceBatchCycles);
        if (checkpointDue(dispatchCycles))
        {
            continue;
        }

        try
        {
            m_insideInterrupt = !running->invocations.empty() && running->invocations.back().kind == GuestInvocationKind::Interrupt;
            m_guestExecuting.store(true, std::memory_order_release);
            const uint32_t dispatchedPc = context.pc;
            m_clock.returning = false;
            if (g_dispatchHistoryEnabled)
            {
                g_dispatchRecords[g_dispatchNext++ % kDispatchHistory] =
                    DispatchRecord{m_currentThreadId, context.pc, getRegU32(&context, 29), getRegU32(&context, 31)};
            }
            g_runningContext = &context;
            function(m_rdram, &context, &m_runtime);
            g_runningContext = nullptr;
            m_guestExecuting.store(false, std::memory_order_release);
            m_insideInterrupt = false;
            // A runtime handler bound over a library function does the whole call and leaves pc
            // on it: from generated code, dispatchGuestBranch returns to the caller. Run from here
            // (a checkpoint fell on the call, or a jump went to it), it returns to ra, or it would
            // run again forever: Burnout's pad RPC 0x80001302, 550,000 times a second.
            if (context.pc == dispatchedPc && !m_clock.returning &&
                ps2_game_overrides::isBoundHandler(dispatchedPc))
            {
                context.pc = getRegU32(&context, 31);
            }
            if (g_wordWatch.enabled)
            {
                checkWordWatch(m_rdram, dispatchedPc, context);
            }
        }
        catch (const EeDispatcherTransfer &)
        {
            g_runningContext = nullptr;
            m_guestExecuting.store(false, std::memory_order_release);
            m_insideInterrupt = false;
        }
        catch (...)
        {
            g_runningContext = nullptr;
            m_guestExecuting.store(false, std::memory_order_release);
            m_running.store(false, std::memory_order_release);
            publishSnapshot();
            throw;
        }

        processPendingEvents();
        if (m_rescheduleRequested && m_currentThreadId != 0)
        {
            GuestThread *preempted = currentThread();
            assert(preempted != nullptr);
            enqueueReady(*preempted, !m_timeSliceExpired);
            m_currentThreadId = 0;
            m_rescheduleRequested = false;
            m_timeSliceExpired = false;
        }
    }

    m_guestExecuting.store(false, std::memory_order_release);
    m_running.store(false, std::memory_order_release);
    copyMainContextToRuntime();
    publishSnapshot();
}

void EeScheduler::requestStop()
{
    m_stopRequested.store(true, std::memory_order_release);
    raiseCheckpoint();
    m_eventCv.notify_all();
}

void EeScheduler::postEvent(EeEvent event)
{
    if (event.type == EeEventType::Stop)
    {
        requestStop();
        return;
    }

    {
        std::lock_guard lock(m_eventMutex);
        m_events.push_back(event);
        raiseCheckpoint();
    }
    m_eventCv.notify_one();
}

bool EeScheduler::hasGeneratedFunction(uint32_t address) noexcept
{
    // Same test as PS2Runtime::hasFunction, inlined into the dispatch loop.
    if ((address & 3u) != 0u || address < g_ps2RecompiledFunctionTableBase || address >= g_ps2RecompiledFunctionTableEnd)
    {
        return false;
    }
    const uint32_t slot = (address - g_ps2RecompiledFunctionTableBase) >> 2u;
    return slot < g_ps2RecompiledFunctionTableSlotCount && g_ps2RecompiledFunctionTable[slot] != nullptr;
}

namespace
{
    // BDR_EE_CYCLE_SCALE=P charges P% of the cycles the generated code reports
    // at its checkpoints. The recompiler charges a fixed 32 cycles per backward
    // branch whatever the loop length, so this is an experiment knob for EE
    // timing, like an emulator's EE cycle rate. 0 when unset. Read at start-up:
    // a function-local static cost a thread-safe initialization check at every
    // checkpoint.
    const uint32_t g_eeCycleScaleOverride = []
    {
        const char *value = std::getenv("BDR_EE_CYCLE_SCALE");
        return value ? static_cast<uint32_t>(std::clamp<long>(std::strtol(value, nullptr, 10), 1, 1000)) : 0u;
    }();

    // The percentage charged: the override, else 100 at the console's VBlank rate and 60 / rate
    // percent above it (setVBlankRate), so that each VBlank holds as much EE work as a console
    // frame. At R VBlanks a second a frame had 60 / R of it: Burnout's race at 360 drew 221
    // frames for 361 VBlanks a second, its game thread waiting about half the time (E023).
    std::atomic<uint32_t> g_eeCycleScalePercent{g_eeCycleScaleOverride ? g_eeCycleScaleOverride : 100u};

    uint64_t scaledCycles(uint32_t cycles, uint32_t percent) noexcept
    {
        return percent == 100u ? std::max<uint64_t>(1u, cycles)
                               : std::max<uint64_t>(1u, (static_cast<uint64_t>(cycles) * percent) / 100u);
    }
}

void EeScheduler::raiseCheckpoint() noexcept
{
    m_checkpointPending.store(true);
    m_clock.horizon.store(0u);
}

void EeScheduler::updateHorizon() noexcept
{
    const uint32_t percent = g_eeCycleScalePercent.load(std::memory_order_relaxed);
    m_clock.callCycles = static_cast<uint32_t>(scaledCycles(kGuestDispatchCycles, percent));
    m_clock.loopCycles = static_cast<uint32_t>(scaledCycles(kGeneratedCheckpointCycles, percent));
    m_clock.firstIdleLoop = g_firstIdleLoop;
    m_clock.idleLoopSpan = g_idleLoopSpan;

    const uint64_t deadline = m_nextDeadlineCycle.load();
    const uint64_t horizon = std::min(m_sliceEndCycle, m_deviceCycle + kDeviceBatchCycles);
    m_clock.horizon.store(deadline == 0u ? horizon : std::min(horizon, deadline));
    // Another thread may have asked for a checkpoint since: its 0 must not be lost.
    if (m_checkpointPending.load() || m_stopRequested.load() || m_nextDeadlineCycle.load() != deadline)
        m_clock.horizon.store(0u);
}

void EeScheduler::chargeCycles(uint32_t cycles) noexcept
{
    m_eeCycle += std::max<uint64_t>(1u, cycles);
    if (m_eeCycle - m_deviceCycle >= kDeviceBatchCycles)
    {
        flushDeviceCycles();
    }
    if (m_pendingEeTimerInterrupts != 0u)
    {
        raiseCheckpoint();
    }
}

void EeScheduler::flushDeviceCycles() noexcept
{
    const uint64_t debt = m_eeCycle - m_deviceCycle;
    m_deviceCycle = m_eeCycle;
    m_pendingEeTimerInterrupts |= m_runtime.memory().advanceEeTimers(debt);
    if (m_pendingEeTimerInterrupts != 0u)
        m_clock.horizon.store(0u);
    m_runtime.advanceIopEeCycles(debt);
}

bool EeScheduler::checkpointDue(uint32_t cycles) noexcept
{
    // Nearly always nothing is due and the whole path only charges the cycles: that case is
    // done here, as generated code does it (EeClock).
    if ((!g_runningContext || g_runningContext->pc - g_firstIdleLoop >= g_idleLoopSpan) &&
        m_clock.charge(scaledCycles(cycles, g_eeCycleScalePercent.load(std::memory_order_relaxed))))
    {
        return false;
    }
    return checkpointDueSlow(cycles);
}

#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
bool EeScheduler::checkpointDueSlow(uint32_t cycles) noexcept
{
    // A backward branch inside a generated function to a declared polling loop: the pass costs
    // what a dispatch to it costs (run). The scheduler's own dispatch runs with no context set.
    cycles = idleLoopCycles(m_rdram, g_runningContext, m_eeCycle, m_nextDeadlineCycle.load(std::memory_order_acquire),
                            cycles, kDeviceBatchCycles);
    chargeCycles(static_cast<uint32_t>(scaledCycles(cycles, g_eeCycleScalePercent.load(std::memory_order_relaxed))));

    if (m_checkpointPending.load(std::memory_order_acquire) ||
        m_stopRequested.load(std::memory_order_acquire))
    {
        m_clock.returning = true;
        return true;
    }

    const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
    if (nextEventCycle != 0u && m_eeCycle >= nextEventCycle)
    {
        raiseCheckpoint();
        m_clock.returning = true;
        return true;
    }

    if (m_eeCycle < m_sliceEndCycle)
    {
        updateHorizon();
        return false;
    }

    const GuestThread *running = currentThread();
    if (running != nullptr && hasReadyAtOrAbovePriority(running->currentPriority))
    {
        m_rescheduleRequested = true;
        m_timeSliceExpired = true;
        m_clock.returning = true;
        return true;
    }

    renewTimeSlice();
    updateHorizon();
    return false;
}

void EeScheduler::publishCount()
{
    if (GuestThread *main = m_clock.countRuns ? thread(kMainThreadId) : nullptr)
        main->context.cop0_count = m_clock.count();
}

void EeScheduler::continueCount()
{
    // Count goes on from its last value, whatever its offset to the EE clock: after a state
    // load, or when keep_speed is turned on again.
    const GuestThread *main = thread(kMainThreadId);
    if (main && !deterministicTiming())
        m_clock.countLag = static_cast<uint32_t>(main->context.cop0_count - static_cast<uint32_t>(m_eeCycle));
}

namespace ps2x
{
    void setVBlankRate(uint32_t perSecond)
    {
        g_vblankRate.store(perSecond, std::memory_order_relaxed);
        setFrameSteps(1u, 1u);
    }

    void setFrameSteps(uint32_t steps, uint32_t asked)
    {
        if (g_eeCycleScaleOverride == 0u)
            g_eeCycleScalePercent.store(std::max(1u, 6000u * asked / (std::max(60u, vblankRate()) * std::clamp(steps, asked, 8u * asked))), std::memory_order_relaxed);
    }

    uint32_t vblankRate()
    {
        return g_vblankRate.load(std::memory_order_relaxed);
    }
}

void EeScheduler::accountCycles(uint32_t cycles) noexcept
{
    chargeCycles(cycles);
}

bool EeScheduler::isExecutingGuest() const noexcept
{
    return m_guestExecuting.load(std::memory_order_acquire);
}

void EeScheduler::setupCurrentThread(uint32_t stack, uint32_t stackSize, uint32_t gp)
{
    assertExecutor();
    GuestThread *target = currentThread();
    if (!target)
    {
        return;
    }

    target->stack = stack;
    target->stackSize = stackSize;
    target->gp = gp;
    publishSnapshot();
}

int EeScheduler::createThread(const EeThreadCreateParams &params)
{
    assertExecutor();
    if (params.priority < 1 || params.priority >= kPriorityCount)
    {
        return KE_ILLEGAL_PRIORITY;
    }

    const int id = allocateThreadId();
    if (id == 0)
    {
        return KE_ERROR;
    }

    GuestThread thread{};
    thread.id = id;
    thread.entry = params.entry;
    thread.stack = params.stack;
    thread.stackSize = params.stackSize;
    thread.gp = params.gp;
    thread.attr = params.attr;
    thread.option = params.option;
    thread.initialPriority = params.priority;
    thread.currentPriority = params.priority;
    thread.status = EeThreadStatus::Dormant;
    m_threads.emplace(id, std::move(thread));
    publishSnapshot();
    return id;
}

int EeScheduler::deleteThread(int id, uint32_t &ownedStack)
{
    assertExecutor();
    ownedStack = 0;
    if (id <= kMainThreadId)
    {
        return KE_ILLEGAL_THID;
    }
    auto it = m_threads.find(id);
    if (it == m_threads.end())
    {
        return KE_UNKNOWN_THID;
    }
    if (it->second.status != EeThreadStatus::Dormant)
    {
        return KE_NOT_DORMANT;
    }
    if (it->second.ownsStack)
    {
        ownedStack = it->second.stack;
    }
    m_threads.erase(it);
    m_cachedThreadId = 0;
    m_cachedThread = nullptr;
    releaseInvocationStacks(id);
    publishSnapshot();
    return KE_OK;
}

void EeScheduler::releaseInvocationStacks(int threadId)
{
    for (auto it = m_invocationStackTops.begin(); it != m_invocationStackTops.end();)
    {
        if (static_cast<uint32_t>(it->first >> 32u) == static_cast<uint32_t>(threadId))
        {
            m_freeInvocationStackTops.push_back(it->second);
            it = m_invocationStackTops.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

int EeScheduler::startThread(int id, uint32_t arg, const R5900Context &caller, bool interruptSafe)
{
    assertExecutor();
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status != EeThreadStatus::Dormant)
    {
        return KE_NOT_DORMANT;
    }

    target->context = R5900Context{};
    target->context.pc = target->entry;
    target->arg = arg;
    target->suspendCount = 0;
    target->wakeupCount = 0;
    target->wait = {};
    SET_GPR_U32(&target->context, 4, arg);
    SET_GPR_U32(&target->context, 28, target->gp != 0u ? target->gp : getRegU32(&caller, 28));
    const uint32_t stackTop = target->stack != 0u
                                  ? (target->stack + target->stackSize) & ~0xFu
                                  : getRegU32(&caller, 29);
    SET_GPR_U32(&target->context, 29, stackTop);
    SET_GPR_U32(&target->context, 31, 0u);
    enqueueReady(*target);
    requestPreemptionIfHigher(*target, interruptSafe);
    publishSnapshot();
    return KE_OK;
}

[[noreturn]] void EeScheduler::exitCurrent(bool deleteThreadRecord)
{
    assertExecutor();
    GuestThread *exiting = currentThread();
    assert(exiting != nullptr);
    const int id = exiting->id;
    const uint32_t ownedStack = deleteThreadRecord && exiting->ownsStack ? exiting->stack : 0u;
    makeDormant(*exiting);
    m_currentThreadId = 0;
    if (deleteThreadRecord && id != kMainThreadId)
    {
        m_threads.erase(id);
        m_cachedThreadId = 0;
        m_cachedThread = nullptr;
        releaseInvocationStacks(id);
    }
    if (ownedStack != 0u)
    {
        m_runtime.guestFree(ownedStack);
    }
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

int EeScheduler::terminateThread(int id, uint32_t &ownedStack, bool interruptSafe)
{
    assertExecutor();
    ownedStack = 0;
    if (id == 0 || id == m_currentThreadId)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status == EeThreadStatus::Dormant)
    {
        return KE_DORMANT;
    }
    if (target->ownsStack)
    {
        ownedStack = target->stack;
        target->ownsStack = false;
    }
    makeDormant(*target);
    (void)interruptSafe;
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::suspendThread(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0)
    {
        id = m_currentThreadId;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status == EeThreadStatus::Dormant)
    {
        return KE_DORMANT;
    }

    ++target->suspendCount;
    switch (target->status)
    {
    case EeThreadStatus::Running:
        target->status = EeThreadStatus::Suspended;
        m_currentThreadId = 0;
        m_rescheduleRequested = true;
        break;
    case EeThreadStatus::Ready:
        removeReady(*target);
        target->status = EeThreadStatus::Suspended;
        break;
    case EeThreadStatus::Waiting:
        target->status = EeThreadStatus::WaitingSuspended;
        break;
    case EeThreadStatus::WaitingSuspended:
    case EeThreadStatus::Suspended:
        break;
    case EeThreadStatus::Dormant:
        break;
    }
    if (interruptSafe && m_insideInterrupt)
    {
        m_rescheduleRequested = true;
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::resumeThread(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->suspendCount == 0)
    {
        return KE_NOT_SUSPEND;
    }
    --target->suspendCount;
    if (target->suspendCount != 0)
    {
        return KE_OK;
    }
    if (target->status == EeThreadStatus::WaitingSuspended)
    {
        target->status = EeThreadStatus::Waiting;
    }
    else if (target->status == EeThreadStatus::Suspended)
    {
        enqueueReady(*target);
        requestPreemptionIfHigher(*target, interruptSafe);
    }
    publishSnapshot();
    return KE_OK;
}

void EeScheduler::sleepCurrent()
{
    assertExecutor();
    GuestThread *self = currentThread();
    assert(self != nullptr);
    if (self->wakeupCount != 0u)
    {
        --self->wakeupCount;
        setReturnS32(&self->activeContext(), KE_OK);
        return;
    }
    blockCurrent(EeWaitState{EeWaitReason::Sleep, std::monostate{}});
}

int EeScheduler::wakeupThread(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0 || id == m_currentThreadId)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status == EeThreadStatus::Dormant)
    {
        return KE_DORMANT;
    }
    if ((target->status == EeThreadStatus::Waiting || target->status == EeThreadStatus::WaitingSuspended) &&
        target->wait.reason == EeWaitReason::Sleep)
    {
        makeReady(*target, KE_OK, interruptSafe);
    }
    else
    {
        ++target->wakeupCount;
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::cancelWakeup(int id)
{
    assertExecutor();
    if (id == 0)
    {
        id = m_currentThreadId;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    const int old = static_cast<int>(target->wakeupCount);
    target->wakeupCount = 0;
    publishSnapshot();
    return old;
}

int EeScheduler::changePriority(int id, int priority, bool interruptSafe, int &oldPriority)
{
    assertExecutor();
    if (priority < 1 || priority >= kPriorityCount)
    {
        return KE_ILLEGAL_PRIORITY;
    }
    if (id == 0)
    {
        id = m_currentThreadId;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    oldPriority = target->currentPriority;
    if (target->status == EeThreadStatus::Ready)
    {
        removeReady(*target);
        target->currentPriority = priority;
        enqueueReady(*target);
        requestPreemptionIfHigher(*target, interruptSafe);
    }
    else
    {
        target->currentPriority = priority;
        if (target->status == EeThreadStatus::Running)
        {
            for (int p = 0; p < target->currentPriority; ++p)
            {
                if (!m_readyQueues[p].empty())
                {
                    m_rescheduleRequested = true;
                    break;
                }
            }
        }
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::rotateReadyQueue(int priority, bool interruptSafe)
{
    assertExecutor();
    if (priority == 0)
    {
        const GuestThread *self = currentThread();
        priority = self ? self->currentPriority : 0;
    }
    if (priority < 0 || priority >= kPriorityCount)
    {
        return KE_ILLEGAL_PRIORITY;
    }

    GuestThread *self = currentThread();
    if (self && self->currentPriority == priority)
    {
        enqueueReady(*self);
        m_currentThreadId = 0;
        m_rescheduleRequested = true;
    }
    else
    {
        auto &queue = m_readyQueues[priority];
        if (queue.size() > 1u)
        {
            const int head = queue.front();
            queue.pop_front();
            queue.push_back(head);
        }
    }
    (void)interruptSafe;
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::releaseWait(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status != EeThreadStatus::Waiting && target->status != EeThreadStatus::WaitingSuspended)
    {
        return KE_NOT_WAIT;
    }
    removeFromWaitObject(*target);
    makeReady(*target, KE_RELEASE_WAIT, interruptSafe);
    publishSnapshot();
    return KE_OK;
}

void EeScheduler::transferIfRequested(bool interruptSafe)
{
    assertExecutor();
    if (interruptSafe || m_insideInterrupt || !m_rescheduleRequested)
    {
        return;
    }
    if (m_currentThreadId != 0)
    {
        GuestThread *self = currentThread();
        assert(self != nullptr);
        enqueueReady(*self, true);
        m_currentThreadId = 0;
    }
    m_rescheduleRequested = false;
    m_timeSliceExpired = false;
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

int EeScheduler::createSemaphore(int initCount, int maxCount, uint32_t attr, uint32_t option)
{
    assertExecutor();
    if (maxCount <= 0 || initCount < 0 || initCount > maxCount)
    {
        return KE_ERROR;
    }
    const int id = allocatePositiveId(m_nextSemaphoreId, m_semaphores);
    if (id == 0)
    {
        return KE_ERROR;
    }
    EeSemaphore semaphore{};
    semaphore.id = id;
    semaphore.count = initCount;
    semaphore.maxCount = maxCount;
    semaphore.initCount = initCount;
    semaphore.attr = attr;
    semaphore.option = option;
    m_semaphores.emplace(id, std::move(semaphore));
    publishSnapshot();
    return id;
}

int EeScheduler::deleteSemaphore(int id, bool interruptSafe)
{
    assertExecutor();
    auto it = m_semaphores.find(id);
    if (it == m_semaphores.end())
    {
        return KE_UNKNOWN_SEMID;
    }
    std::deque<int> waiters = std::move(it->second.waiters);
    m_semaphores.erase(it);
    for (const int threadId : waiters)
    {
        if (GuestThread *waiter = thread(threadId))
        {
            makeReady(*waiter, KE_WAIT_DELETE, interruptSafe);
        }
    }
    publishSnapshot();
    return id;
}

int EeScheduler::signalSemaphore(int id, bool interruptSafe)
{
    assertExecutor();
    EeSemaphore *object = semaphore(id);
    if (!object)
    {
        return KE_UNKNOWN_SEMID;
    }
    if (!object->waiters.empty())
    {
        const int waiterId = object->waiters.front();
        object->waiters.pop_front();
        GuestThread *waiter = thread(waiterId);
        assert(waiter != nullptr);
        makeReady(*waiter, id, interruptSafe);
        publishSnapshot();
        return id;
    }
    if (object->count == object->maxCount)
    {
        return KE_SEMA_OVF;
    }
    ++object->count;
    publishSnapshot();
    return id;
}

int EeScheduler::pollSemaphore(int id)
{
    assertExecutor();
    EeSemaphore *object = semaphore(id);
    if (!object)
    {
        return KE_UNKNOWN_SEMID;
    }
    if (object->count == 0)
    {
        return KE_SEMA_ZERO;
    }
    --object->count;
    publishSnapshot();
    return id;
}

void EeScheduler::waitSemaphore(int id)
{
    assertExecutor();
    EeSemaphore *object = semaphore(id);
    if (!object)
    {
        GuestThread *self = currentThread();
        assert(self != nullptr);
        setReturnS32(&self->activeContext(), KE_UNKNOWN_SEMID);
        return;
    }
    if (object->count != 0)
    {
        --object->count;
        GuestThread *self = currentThread();
        assert(self != nullptr);
        setReturnS32(&self->activeContext(), id);
        publishSnapshot();
        return;
    }
    GuestThread *self = currentThread();
    assert(self != nullptr);
    object->waiters.push_back(self->id);
    blockCurrent(EeWaitState{EeWaitReason::Semaphore, EeSemaphoreWait{id}});
}

int EeScheduler::createEventFlag(uint32_t initialBits, uint32_t attr, uint32_t option)
{
    assertExecutor();
    const int id = allocatePositiveId(m_nextEventFlagId, m_eventFlags);
    if (id == 0)
    {
        return KE_ERROR;
    }
    EeEventFlag flag{};
    flag.id = id;
    flag.attr = attr;
    flag.option = option;
    flag.initBits = initialBits;
    flag.bits = initialBits;
    m_eventFlags.emplace(id, std::move(flag));
    publishSnapshot();
    return id;
}

int EeScheduler::deleteEventFlag(int id, bool interruptSafe)
{
    assertExecutor();
    auto it = m_eventFlags.find(id);
    if (it == m_eventFlags.end())
    {
        return KE_UNKNOWN_EVFID;
    }
    std::deque<int> waiters = std::move(it->second.waiters);
    m_eventFlags.erase(it);
    for (const int threadId : waiters)
    {
        if (GuestThread *waiter = thread(threadId))
        {
            makeReady(*waiter, KE_WAIT_DELETE, interruptSafe);
        }
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::setEventFlag(int id, uint32_t bits, bool interruptSafe)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    if (!flag)
    {
        return KE_UNKNOWN_EVFID;
    }
    flag->bits |= bits;
    finishEventWaiters(*flag, interruptSafe);
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::clearEventFlag(int id, uint32_t mask)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    if (!flag)
    {
        return KE_UNKNOWN_EVFID;
    }
    flag->bits &= mask;
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::pollEventFlag(int id, uint32_t bits, uint32_t mode, uint32_t &observedBits)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    if (!flag)
    {
        return KE_UNKNOWN_EVFID;
    }
    if (!eventCondition(flag->bits, bits, mode))
    {
        return KE_EVF_COND;
    }
    observedBits = flag->bits;
    if ((mode & WEF_CLEAR_ALL) != 0u)
    {
        flag->bits = 0;
    }
    else if ((mode & WEF_CLEAR) != 0u)
    {
        flag->bits &= ~bits;
    }
    publishSnapshot();
    return KE_OK;
}

void EeScheduler::waitEventFlag(int id, uint32_t bits, uint32_t mode, uint32_t resultAddress)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    GuestThread *self = currentThread();
    assert(self != nullptr);
    if (!flag)
    {
        setReturnS32(&self->activeContext(), KE_UNKNOWN_EVFID);
        return;
    }
    if (eventCondition(flag->bits, bits, mode))
    {
        const uint32_t observed = flag->bits;
        writeGuestU32(resultAddress, observed);
        if ((mode & WEF_CLEAR_ALL) != 0u)
        {
            flag->bits = 0;
        }
        else if ((mode & WEF_CLEAR) != 0u)
        {
            flag->bits &= ~bits;
        }
        setReturnS32(&self->activeContext(), KE_OK);
        publishSnapshot();
        return;
    }
    flag->waiters.push_back(self->id);
    blockCurrent(EeWaitState{EeWaitReason::EventFlag,
                             EeEventFlagWait{id, bits, mode, resultAddress}});
}

namespace
{
    // BDR_TRACE_KERNEL=1: SetAlarm, CancelAlarm and alarm expiry.
    bool traceAlarms()
    {
        static const bool enabled = []
        {
            const char *value = std::getenv("BDR_TRACE_KERNEL");
            return value && value[0] != '\0' && value[0] != '0';
        }();
        return enabled;
    }
}

int EeScheduler::setAlarm(uint16_t ticks,
                          uint32_t handler,
                          uint32_t argument,
                          uint32_t gp,
                          uint32_t sp)
{
    assertExecutor();
    if (handler == 0u || !m_runtime.hasFunction(handler))
    {
        if (traceAlarms())
            std::cout << "[alarm] SetAlarm handler=0x" << std::hex << handler << std::dec << " rejected: no such function" << std::endl;
        return KE_ERROR;
    }
    const int id = allocatePositiveId(m_nextAlarmId, m_alarms);
    if (traceAlarms())
        std::cout << "[alarm] SetAlarm id=" << id << " ticks=" << ticks << " handler=0x" << std::hex << handler
                  << " arg=0x" << argument << std::dec << " cycle=" << m_eeCycle << " live=" << m_alarms.size() << std::endl;
    if (id == 0)
    {
        return KE_ERROR;
    }
    m_alarms.emplace(id, EeAlarm{id, ticks, handler, argument, gp, sp});
    const uint64_t tickCount = ticks == 0u ? 1u : static_cast<uint64_t>(ticks);
    const uint64_t deadlineCycle = m_eeCycle + tickCount * kAlarmTickCycles;
    // Due on the host when the VBlank schedule says its cycle is, and no later than its length
    // from now. From now only, a game behind the schedule slept every alarm out on the host, and
    // a short wait lasts a host timer tick (about 1 ms): Burnout's 3-HSync sleep after each race
    // step (0x1E7328) took 40% of a race at 360 Hz.
    auto hostDeadline = std::chrono::steady_clock::now() + std::chrono::microseconds(tickCount * kAlarmTickMicroseconds);
    {
        std::lock_guard lock(m_eventMutex);
        for (const ScheduledEvent &item : m_deadlines)
        {
            if (item.event.type != EeEventType::VBlankStart)
                continue;
            const auto scheduled = deadlineCycle <= item.deadlineCycle
                                       ? item.hostDeadline - eeCyclesToHostDuration(item.deadlineCycle - deadlineCycle)
                                       : item.hostDeadline + eeCyclesToHostDuration(deadlineCycle - item.deadlineCycle);
            hostDeadline = std::min(hostDeadline, scheduled);
        }
    }
    scheduleEvent(deadlineCycle, hostDeadline, EeEvent{EeEventType::Alarm, static_cast<uint32_t>(id), 0});
    return id;
}

int EeScheduler::cancelAlarm(int id)
{
    assertExecutor();
    if (traceAlarms())
        std::cout << "[alarm] CancelAlarm id=" << id << " live=" << m_alarms.count(id) << std::endl;
    if (m_alarms.erase(id) == 0u)
    {
        return KE_ERROR;
    }
    {
        std::lock_guard lock(m_eventMutex);
        std::erase_if(m_deadlines, [id](const ScheduledEvent &scheduled)
                      { return scheduled.event.type == EeEventType::Alarm &&
                               scheduled.event.id == static_cast<uint32_t>(id); });
        updateNextDeadline();
    }
    return KE_OK;
}

void EeScheduler::queueInvocation(GuestInvocation invocation)
{
    assertExecutor();
    invocation.sequence = ++m_invocationSequence;
    m_pendingInvocations.push_back(std::move(invocation));
    raiseCheckpoint();
}

[[noreturn]] void EeScheduler::invokeCurrent(GuestInvocation invocation)
{
    assertExecutor();
    GuestThread *owner = currentThread();
    assert(owner != nullptr);
    if (getRegU32(&invocation.context, 29) == 0u)
    {
        SET_GPR_U32(&invocation.context, 29, invocationStackTop());
    }
    invocation.sequence = ++m_invocationSequence;
    owner->invocations.push_back(std::move(invocation));
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

[[noreturn]] void EeScheduler::invokeCurrentSequence(std::vector<GuestInvocation> invocations)
{
    assertExecutor();
    GuestThread *owner = currentThread();
    assert(owner != nullptr);
    assert(!invocations.empty());
    for (auto it = invocations.rbegin(); it != invocations.rend(); ++it)
    {
        if (getRegU32(&it->context, 29) == 0u)
        {
            SET_GPR_U32(&it->context, 29, invocationStackTop());
        }
        it->sequence = ++m_invocationSequence;
        owner->invocations.push_back(std::move(*it));
    }
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

bool EeScheduler::hasInvocation(GuestInvocationKind kind, uint64_t tag) const
{
    const GuestThread *owner = currentThread();
    if (!owner)
    {
        return false;
    }
    return std::any_of(owner->invocations.begin(), owner->invocations.end(),
                       [kind, tag](const GuestInvocation &invocation)
                       {
                           return invocation.kind == kind && invocation.tag == tag;
                       });
}

uint32_t EeScheduler::invocationStackTop()
{
    assertExecutor();
    const GuestThread *owner = currentThread();
    if (!owner)
    {
        throw std::logic_error("EE invocation stack requested without a current guest context");
    }
    const size_t depth = owner ? owner->invocations.size() : 0u;
    const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(owner->id)) << 32u) |
                         static_cast<uint32_t>(depth);
    const auto existing = m_invocationStackTops.find(key);
    if (existing != m_invocationStackTops.end())
    {
        return existing->second;
    }
    // Thread ids are never reused, so stacks of deleted threads go back to a
    // free list; reserved stack space is never returned.
    if (!m_freeInvocationStackTops.empty())
    {
        const uint32_t reused = m_freeInvocationStackTops.back();
        m_freeInvocationStackTops.pop_back();
        m_invocationStackTops.emplace(key, reused);
        return reused;
    }
    constexpr uint32_t kInvocationStackSize = 0x4000u;
    const uint32_t top = m_runtime.reserveAsyncCallbackStack(kInvocationStackSize, 16u);
    if (top == 0u)
    {
        throw std::runtime_error("EE invocation stack space exhausted");
    }
    m_invocationStackTops.emplace(key, top);
    return top;
}

int EeScheduler::addIrqHandler(bool dmac,
                               uint32_t cause,
                               uint32_t handler,
                               bool append,
                               uint32_t argument,
                               uint32_t gp,
                               uint32_t sp)
{
    assertExecutor();
    auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    int &nextId = dmac ? m_nextDmacHandlerId : m_nextIntcHandlerId;
    const int id = allocatePositiveId(nextId, handlers);
    if (id == 0)
    {
        return KE_ERROR;
    }
    int &head = dmac ? m_dmacHeadOrder : m_intcHeadOrder;
    int &tail = dmac ? m_dmacTailOrder : m_intcTailOrder;
    handlers.emplace(id,
                     EeIrqHandler{id,
                                  cause,
                                  handler,
                                  argument,
                                  gp,
                                  sp,
                                  true,
                                  append ? ++tail : --head});
    return id;
}

int EeScheduler::removeIrqHandler(bool dmac, uint32_t cause, int id)
{
    assertExecutor();
    auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    auto it = handlers.find(id);
    if (it != handlers.end() && it->second.cause == cause)
    {
        handlers.erase(it);
    }
    return KE_OK;
}

int EeScheduler::setIrqHandlerEnabled(bool dmac, int id, bool enabled)
{
    assertExecutor();
    auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    auto it = handlers.find(id);
    if (it != handlers.end())
    {
        it->second.enabled = enabled;
    }
    return KE_OK;
}

int EeScheduler::setIrqCauseEnabled(bool dmac, uint32_t cause, bool enabled)
{
    assertExecutor();
    if (cause < 32u)
    {
        uint32_t &mask = dmac ? m_enabledDmacMask : m_enabledIntcMask;
        if (enabled)
        {
            mask |= 1u << cause;
        }
        else
        {
            mask &= ~(1u << cause);
        }
    }
    return KE_OK;
}

void EeScheduler::dispatchIrq(bool dmac, uint32_t cause)
{
    assertExecutor();
    const uint32_t mask = dmac ? m_enabledDmacMask : m_enabledIntcMask;
    if (cause < 32u && (mask & (1u << cause)) == 0u)
    {
        return;
    }
    const auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    std::vector<EeIrqHandler> matching;
    for (const auto &[id, handler] : handlers)
    {
        (void)id;
        if (handler.enabled && handler.cause == cause && handler.handler != 0u &&
            m_runtime.hasFunction(handler.handler))
        {
            matching.push_back(handler);
        }
    }
    std::sort(matching.begin(), matching.end(), [](const EeIrqHandler &left, const EeIrqHandler &right)
              { return left.order < right.order; });
    for (const EeIrqHandler &handler : matching)
    {
        GuestInvocation invocation{};
        invocation.kind = GuestInvocationKind::Interrupt;
        invocation.context.pc = handler.handler;
        SET_GPR_U32(&invocation.context, 4, cause);
        SET_GPR_U32(&invocation.context, 5, handler.argument);
        SET_GPR_U32(&invocation.context, 28, handler.gp);
        SET_GPR_U32(&invocation.context, 29, 0u);
        SET_GPR_U32(&invocation.context, 31, 0u);
        queueInvocation(std::move(invocation));
    }
}

void EeScheduler::setVSyncFlag(uint32_t flagAddress, uint32_t tickAddress)
{
    assertExecutor();
    m_vsyncFlagAddress = flagAddress;
    m_vsyncTickAddress = tickAddress;
    writeGuestU32(flagAddress, 0u);
    if (tickAddress != 0u)
    {
        const uint32_t physical = tickAddress & 0x1FFFFFFFu;
        if (m_rdram && physical <= PS2_RAM_SIZE - sizeof(uint64_t))
        {
            const uint64_t zero = 0u;
            std::memcpy(m_rdram + physical, &zero, sizeof(zero));
        }
    }
}

void EeScheduler::setPalVideoTiming(bool pal) noexcept
{
    m_palVideoTiming.store(pal, std::memory_order_relaxed);
}

bool EeScheduler::palVideoTiming() const noexcept
{
    return m_palVideoTiming.load(std::memory_order_relaxed);
}

uint64_t EeScheduler::currentVSyncTick() const noexcept
{
    return m_vsyncTick;
}

uint32_t EeScheduler::setGsVSyncCallback(uint32_t callback, uint32_t gp, uint32_t sp)
{
    assertExecutor();
    (void)sp;
    const uint32_t previous = m_gsVSyncCallback;
    m_gsVSyncCallback = callback;
    m_gsVSyncCallbackGp = gp;
    m_gsVSyncCallbackSp = 0u;
    return previous;
}

[[noreturn]] void EeScheduler::waitVSync(uint64_t afterTick, int fixedResult, std::function<void(R5900Context &)> completion)
{
    blockCurrent(EeWaitState{
        EeWaitReason::VSync,
        EeVSyncWait{afterTick, fixedResult},
        std::move(completion)});
}

void EeScheduler::completeVSync(uint64_t tick)
{
    assertExecutor();
    std::vector<int> completed;
    for (const auto &[id, candidate] : m_threads)
    {
        if ((candidate.status == EeThreadStatus::Waiting || candidate.status == EeThreadStatus::WaitingSuspended) &&
            candidate.wait.reason == EeWaitReason::VSync &&
            std::get<EeVSyncWait>(candidate.wait.payload).afterTick < tick)
        {
            completed.push_back(id);
        }
    }
    std::sort(completed.begin(), completed.end());
    for (const int id : completed)
    {
        GuestThread *waiter = thread(id);
        assert(waiter != nullptr);
        const EeVSyncWait wait = std::get<EeVSyncWait>(waiter->wait.payload);
        const int result = wait.fixedResult >= 0
                               ? wait.fixedResult
                               : static_cast<int>((tick - 1u) & 1u);
        makeReady(*waiter, result, false);
    }
    publishSnapshot();
}

void EeScheduler::completeExternalWait(uint32_t type, uint64_t token, int result)
{
    assertExecutor();
    std::vector<int> completed;
    for (const auto &[id, candidate] : m_threads)
    {
        if ((candidate.status != EeThreadStatus::Waiting && candidate.status != EeThreadStatus::WaitingSuspended) ||
            (candidate.wait.reason != EeWaitReason::External &&
             candidate.wait.reason != EeWaitReason::Mpeg))
        {
            continue;
        }
        const auto &external = std::get<EeExternalWait>(candidate.wait.payload);
        if (external.type == type && external.token == token)
        {
            completed.push_back(id);
        }
    }
    std::sort(completed.begin(), completed.end());
    for (const int id : completed)
    {
        GuestThread *waiter = thread(id);
        assert(waiter != nullptr);
        makeReady(*waiter, result, false);
    }
    publishSnapshot();
}

[[noreturn]] void EeScheduler::waitExternal(EeWaitReason reason,
                                            uint32_t type,
                                            uint64_t token,
                                            std::function<void(R5900Context &)> completion)
{
    EeWaitState wait{reason, EeExternalWait{type, token}, std::move(completion)};
    blockCurrent(std::move(wait));
}

GuestThread *EeScheduler::thread(int id)
{
    auto it = m_threads.find(id);
    return it == m_threads.end() ? nullptr : &it->second;
}

const GuestThread *EeScheduler::thread(int id) const
{
    auto it = m_threads.find(id);
    return it == m_threads.end() ? nullptr : &it->second;
}

EeSemaphore *EeScheduler::semaphore(int id)
{
    auto it = m_semaphores.find(id);
    return it == m_semaphores.end() ? nullptr : &it->second;
}

const EeSemaphore *EeScheduler::semaphore(int id) const
{
    auto it = m_semaphores.find(id);
    return it == m_semaphores.end() ? nullptr : &it->second;
}

EeEventFlag *EeScheduler::eventFlag(int id)
{
    auto it = m_eventFlags.find(id);
    return it == m_eventFlags.end() ? nullptr : &it->second;
}

const EeEventFlag *EeScheduler::eventFlag(int id) const
{
    auto it = m_eventFlags.find(id);
    return it == m_eventFlags.end() ? nullptr : &it->second;
}

GuestThread *EeScheduler::currentThread()
{
    if (m_currentThreadId != 0 && m_currentThreadId == m_cachedThreadId)
    {
        return m_cachedThread;
    }
    GuestThread *found = thread(m_currentThreadId);
    m_cachedThreadId = found ? m_currentThreadId : 0;
    m_cachedThread = found;
    return found;
}

const GuestThread *EeScheduler::currentThread() const
{
    return thread(m_currentThreadId);
}

int EeScheduler::currentThreadId() const noexcept
{
    return m_currentThreadId;
}

R5900Context *EeScheduler::currentContext()
{
    GuestThread *self = currentThread();
    return self ? &self->activeContext() : nullptr;
}

uint8_t *EeScheduler::rdram() const noexcept
{
    return m_rdram;
}

void EeScheduler::bindMainContextForSyscall(R5900Context &ctx, uint8_t *rdram)
{
    if (m_executorThread == std::thread::id{})
    {
        reset(rdram, ctx);
        GuestThread *main = selectReady();
        assert(main != nullptr);
        makeRunning(*main);
        return;
    }
    assertExecutor();
    m_rdram = rdram;
    if (m_currentThreadId == 0)
    {
        GuestThread *main = thread(kMainThreadId);
        assert(main != nullptr);
        assert(main->status == EeThreadStatus::Ready);
        removeReady(*main);
        makeRunning(*main);
    }
}

EeKernelSnapshot EeScheduler::snapshot() const
{
    std::lock_guard lock(m_snapshotMutex);
    return m_snapshot;
}

void EeScheduler::publishSnapshot()
{
    EeKernelSnapshot next{};
    next.sequence = ++m_snapshotSequence;
    next.eeCycle = m_eeCycle;
    next.sliceEndCycle = m_sliceEndCycle;
    next.nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
    next.runningThreadId = m_currentThreadId;
    next.threads.reserve(m_threads.size());
    for (const auto &[id, item] : m_threads)
    {
        if (id < 0)
        {
            continue;
        }
        EeThreadSnapshot snapshot{};
        snapshot.id = id;
        const R5900Context &context = item.activeContext();
        snapshot.pc = context.pc;
        snapshot.ra = getRegU32(&context, 31);
        snapshot.sp = getRegU32(&context, 29);
        snapshot.contextGp = getRegU32(&context, 28);
        snapshot.entry = item.entry;
        snapshot.stack = item.stack;
        snapshot.stackSize = item.stackSize;
        snapshot.gp = item.gp;
        snapshot.initialPriority = item.initialPriority;
        snapshot.currentPriority = item.currentPriority;
        snapshot.status = item.status;
        snapshot.waitReason = item.wait.reason;
        snapshot.waitId = waitObjectId(item.wait);
        snapshot.suspendCount = item.suspendCount;
        snapshot.wakeupCount = item.wakeupCount;
        snapshot.invocationDepth = static_cast<uint32_t>(item.invocations.size());
        next.threads.push_back(snapshot);
    }
    std::sort(next.threads.begin(), next.threads.end(), [](const auto &left, const auto &right)
              { return left.id < right.id; });
    next.semaphores.reserve(m_semaphores.size());
    for (const auto &[id, item] : m_semaphores)
    {
        next.semaphores.push_back(EeSemaphoreSnapshot{id,
                                                      item.count,
                                                      item.maxCount,
                                                      static_cast<uint32_t>(item.waiters.size())});
    }
    std::sort(next.semaphores.begin(), next.semaphores.end(), [](const auto &left, const auto &right)
              { return left.id < right.id; });
    next.eventFlags.reserve(m_eventFlags.size());
    for (const auto &[id, item] : m_eventFlags)
    {
        next.eventFlags.push_back(EeEventFlagSnapshot{id,
                                                      item.bits,
                                                      item.initBits,
                                                      item.attr,
                                                      static_cast<uint32_t>(item.waiters.size())});
    }
    std::sort(next.eventFlags.begin(), next.eventFlags.end(), [](const auto &left, const auto &right)
              { return left.id < right.id; });
    {
        std::lock_guard lock(m_snapshotMutex);
        m_snapshot = std::move(next);
    }
}

void EeScheduler::assertExecutor() const
{
    assert(m_executorThread == std::this_thread::get_id());
}

int EeScheduler::allocateThreadId()
{
    for (int attempts = 0; attempts <= kLastThreadId - kFirstThreadId; ++attempts)
    {
        const int candidate = m_nextThreadId;
        m_nextThreadId = candidate == kLastThreadId ? kFirstThreadId : candidate + 1;
        if (!m_threads.contains(candidate))
        {
            return candidate;
        }
    }
    return 0;
}

GuestThread &EeScheduler::acquireInvocationThread()
{
    for (auto &[id, candidate] : m_threads)
    {
        if (id < 0 && candidate.status == EeThreadStatus::Dormant && candidate.invocations.empty())
        {
            return candidate;
        }
    }

    GuestThread dispatcher{};
    dispatcher.id = m_nextInvocationThreadId--;
    dispatcher.initialPriority = 0;
    dispatcher.currentPriority = 0;
    dispatcher.status = EeThreadStatus::Dormant;
    return m_threads.emplace(dispatcher.id, std::move(dispatcher)).first->second;
}

void EeScheduler::enqueueReady(GuestThread &item, bool front)
{
    assert(item.currentPriority >= 0 && item.currentPriority < kPriorityCount);
    item.status = EeThreadStatus::Ready;
    auto &queue = m_readyQueues[item.currentPriority];
    if (front)
    {
        queue.push_front(item.id);
    }
    else
    {
        queue.push_back(item.id);
    }
}

void EeScheduler::removeReady(GuestThread &item)
{
    if (item.status != EeThreadStatus::Ready)
    {
        return;
    }
    auto &queue = m_readyQueues[item.currentPriority];
    auto it = std::find(queue.begin(), queue.end(), item.id);
    assert(it != queue.end());
    queue.erase(it);
}

GuestThread *EeScheduler::selectReady()
{
    for (auto &queue : m_readyQueues)
    {
        if (queue.empty())
        {
            continue;
        }
        const int id = queue.front();
        queue.pop_front();
        GuestThread *selected = thread(id);
        assert(selected != nullptr);
        assert(selected->status == EeThreadStatus::Ready);
        return selected;
    }
    return nullptr;
}

void EeScheduler::makeRunning(GuestThread &item)
{
    assert(m_currentThreadId == 0);
    assert(item.status == EeThreadStatus::Ready);
    item.status = EeThreadStatus::Running;
    m_currentThreadId = item.id;
    renewTimeSlice();
}

void EeScheduler::makeDormant(GuestThread &item)
{
    removeReady(item);
    removeFromWaitObject(item);
    item.status = EeThreadStatus::Dormant;
    item.wait = {};
    item.resumeCompletion = {};
    item.suspendCount = 0;
    item.wakeupCount = 0;
    item.invocations.clear();
}

void EeScheduler::removeFromWaitObject(GuestThread &item)
{
    const int id = item.id;
    if (item.wait.reason == EeWaitReason::Semaphore)
    {
        const int objectId = std::get<EeSemaphoreWait>(item.wait.payload).id;
        if (EeSemaphore *object = semaphore(objectId))
        {
            auto it = std::find(object->waiters.begin(), object->waiters.end(), id);
            if (it != object->waiters.end())
            {
                object->waiters.erase(it);
            }
        }
    }
    else if (item.wait.reason == EeWaitReason::EventFlag)
    {
        const int objectId = std::get<EeEventFlagWait>(item.wait.payload).id;
        if (EeEventFlag *object = eventFlag(objectId))
        {
            auto it = std::find(object->waiters.begin(), object->waiters.end(), id);
            if (it != object->waiters.end())
            {
                object->waiters.erase(it);
            }
        }
    }
    item.wait = {};
}

void EeScheduler::blockCurrent(EeWaitState wait)
{
    GuestThread *self = currentThread();
    assert(self != nullptr);
    self->wait = std::move(wait);
    self->status = self->suspendCount == 0 ? EeThreadStatus::Waiting : EeThreadStatus::WaitingSuspended;
    m_currentThreadId = 0;
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

void EeScheduler::makeReady(GuestThread &item, int result, bool interruptSafe)
{
    auto completion = std::move(item.wait.completion);
    item.wait = {};
    setReturnS32(&item.activeContext(), result);
    item.resumeCompletion = std::move(completion);
    if (item.suspendCount != 0)
    {
        item.status = EeThreadStatus::Suspended;
        return;
    }
    enqueueReady(item);
    requestPreemptionIfHigher(item, interruptSafe);
}

void EeScheduler::requestPreemptionIfHigher(const GuestThread &readyThread, bool interruptSafe)
{
    const GuestThread *running = currentThread();
    if (!running || readyThread.currentPriority >= running->currentPriority)
    {
        return;
    }
    m_rescheduleRequested = true;
    if (interruptSafe || m_insideInterrupt)
    {
        raiseCheckpoint();
    }
}

void EeScheduler::applyPendingPreemption()
{
    if (!m_rescheduleRequested)
    {
        return;
    }
    if (m_currentThreadId == 0)
    {
        m_rescheduleRequested = false;
        m_timeSliceExpired = false;
        return;
    }
    GuestThread *self = currentThread();
    assert(self != nullptr);
    enqueueReady(*self, !m_timeSliceExpired);
    m_currentThreadId = 0;
    m_rescheduleRequested = false;
    m_timeSliceExpired = false;
}

void EeScheduler::processPendingEvents()
{
    assertExecutor();
    // Called after every guest dispatch. When no event was posted, no deadline is
    // due and no timer interrupt is pending, the work below is a no-op that takes
    // two locks, reads the host clock and allocates.
    if (!m_checkpointPending.load(std::memory_order_acquire) && m_pendingEeTimerInterrupts == 0u)
    {
        const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
        if (nextEventCycle == 0u || m_eeCycle < nextEventCycle)
        {
            applyPendingPreemption();
            return;
        }
    }
    processDueDeadlines();
    const uint32_t timerInterrupts = m_pendingEeTimerInterrupts;
    m_pendingEeTimerInterrupts = 0u;
    for (uint32_t timer = 0u; timer < 4u; ++timer)
    {
        if ((timerInterrupts & (1u << timer)) != 0u)
        {
            dispatchIrq(false, 9u + timer);
        }
    }
    std::deque<EeEvent> pending;
    {
        std::lock_guard lock(m_eventMutex);
        pending.swap(m_events);
    }
    for (const EeEvent &event : pending)
    {
        processEvent(event);
    }

    {
        std::lock_guard lock(m_eventMutex);
        const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
        const bool cycleEventDue = nextEventCycle != 0u && m_eeCycle >= nextEventCycle;
        const bool pendingWork = !m_events.empty() || cycleEventDue || m_stopRequested.load(std::memory_order_acquire);
        m_checkpointPending.store(pendingWork);
        m_clock.horizon.store(0u); // the next checkpoint looks again
    }
    applyPendingPreemption();
}

void EeScheduler::processDueDeadlines()
{
    for (;;)
    {
        std::vector<ScheduledEvent> due;
        std::chrono::steady_clock::time_point pacingDeadline{};
        {
            std::unique_lock lock(m_eventMutex);
            const auto now = std::chrono::steady_clock::now();
            for (const ScheduledEvent &item : m_deadlines)
            {
                if (item.deadlineCycle <= m_eeCycle &&
                    (pacingDeadline == std::chrono::steady_clock::time_point{} ||
                     item.hostDeadline < pacingDeadline))
                {
                    pacingDeadline = item.hostDeadline;
                }
            }

            if (pacingDeadline == std::chrono::steady_clock::time_point{})
            {
                updateNextDeadline();
                return;
            }

            if (!deterministicTiming() && !m_fastForward && now < pacingDeadline)
            {
                ps2_wait_stats::Scope waitScope(ps2_wait_stats::Wait::EePacing);
                waitUntil(m_eventCv, lock, pacingDeadline, [this]()
                          { return !m_events.empty() ||
                                   m_stopRequested.load(std::memory_order_acquire); });
                m_waitedSinceVBlank += std::chrono::steady_clock::now() - now;
                if (!m_events.empty() || m_stopRequested.load(std::memory_order_acquire))
                {
                    updateNextDeadline();
                    return;
                }
            }

            const auto pacedNow = std::chrono::steady_clock::now();
            auto firstFuture = std::partition(m_deadlines.begin(), m_deadlines.end(),
                                              [this, pacedNow](const ScheduledEvent &item)
                                              { return item.deadlineCycle <= m_eeCycle &&
                                                       (deterministicTiming() || m_fastForward || item.hostDeadline <= pacedNow); });
            due.insert(due.end(),
                       std::make_move_iterator(m_deadlines.begin()),
                       std::make_move_iterator(firstFuture));
            m_deadlines.erase(m_deadlines.begin(), firstFuture);
            updateNextDeadline();
        }

        std::sort(due.begin(), due.end(), [](const ScheduledEvent &left, const ScheduledEvent &right)
                  {
                      if (left.deadlineCycle != right.deadlineCycle)
                      {
                          return left.deadlineCycle < right.deadlineCycle;
                      }
                      if (left.event.type != right.event.type)
                      {
                          return left.event.type < right.event.type;
                      }
                      if (left.event.id != right.event.id)
                      {
                          return left.event.id < right.event.id;
                      }
                      return left.sequence < right.sequence; });

        if (due.empty())
        {
            return;
        }

        for (ScheduledEvent &scheduled : due)
        {
            if (scheduled.event.type == EeEventType::VBlankStart)
            {
                updateFastForward();
                // Fast-forwarded VBlanks fire before their host deadline: the schedule restarts
                // from now, or it would run seconds ahead and the game would wait them out.
                const auto hostNow = std::chrono::steady_clock::now();
                scheduleEvent(scheduled.deadlineCycle + hostDurationToEeCycles(vblankDuration()),
                              std::min(scheduled.hostDeadline, hostNow) + vblankDuration(),
                              EeEvent{EeEventType::VBlankEnd, 0, m_vsyncTick + 1u});
                const bool pal = m_palVideoTiming.load(std::memory_order_relaxed);
                const auto period = vblankPeriod(pal);
                // After a host stall the schedule would sit far behind the clock and VBlanks
                // would fire in a burst until it caught up, so the game stepped several
                // frames at once (the car and camera jumped). Let it lag one period at most.
                const auto base = std::clamp(scheduled.hostDeadline, hostNow - period, hostNow);
                const auto dropped = std::chrono::duration_cast<std::chrono::nanoseconds>((hostNow - period) - scheduled.hostDeadline);
                if (m_clock.countRuns && !deterministicTiming() && !m_fastForward &&
                    dropped > std::chrono::nanoseconds::zero() && dropped < kCountStallLimit)
                {
                    const std::chrono::nanoseconds limit = std::max<std::chrono::nanoseconds>(
                        2 * period, std::min<std::chrono::nanoseconds>(7 * period, std::chrono::milliseconds(50) - period));
                    const uint64_t lag = hostDurationToEeCycles(std::min(dropped, limit));
                    m_clock.countLag += lag;
                    // The IOP runs through the lag too: on a console it never waits for the EE's frames.
                    // Otherwise the SPU2 played at the emulated speed while the race kept its own, its
                    // sound time-stretched and, below half speed, broken up (GitHub issue 14).
                    m_runtime.advanceIopEeCycles(lag);
                }
                scheduleEvent(scheduled.deadlineCycle + vblankPeriodCycles(pal),
                              base + period,
                              EeEvent{EeEventType::VBlankStart, 0, 0});
            }
            processEvent(scheduled.event);
        }
    }
}

void EeScheduler::processEvent(const EeEvent &event)
{
    switch (event.type)
    {
    case EeEventType::Stop:
        requestStop();
        break;
    case EeEventType::VBlankStart:
        ++m_vsyncTick;
        publishCount();
        // An unlimited rate is one the host does not hold: without keep_speed every race would slow down.
        if (const ps2x::HostSettings &settings = ps2x::hostSettings(); (settings.keepSpeed || settings.refreshRate == "unlimited") != m_clock.countRuns)
        {
            m_clock.countRuns = !m_clock.countRuns;
            if (m_clock.countRuns)
                continueCount();
        }
        m_runtime.memory().gs().vsyncTick.store(m_vsyncTick, std::memory_order_release);
        // BDR_RDRAM_DUMP=vsync,file: EE RAM at that VSync tick, then the IOP's part of a save
        // state (its RAM, threads and SPU2), for offline inspection.
        if (static const char *dump = std::getenv("BDR_RDRAM_DUMP"); dump && std::strtoull(dump, nullptr, 10) == m_vsyncTick)
        {
            if (const char *path = std::strchr(dump, ','))
                if (FILE *file = std::fopen(path + 1, "wb"))
                {
                    std::fwrite(m_runtime.memory().getRDRAM(), 1, PS2_RAM_SIZE, file);
                    ps2x::StateArchive iop = ps2x::StateArchive::writer();
                    m_runtime.m_iopSubsystem->serialize(iop);
                    std::fwrite(iop.data().data(), 1, iop.data().size(), file);
                    std::fclose(file);
                }
        }
        if ((m_vsyncTick & 1u) != 0u)
        {
            m_runtime.memory().gs().csr.fetch_or(0x2000ull, std::memory_order_acq_rel);
        }
        else
        {
            m_runtime.memory().gs().csr.fetch_and(~0x2000ull, std::memory_order_acq_rel);
        }
        writeGuestU32(m_vsyncFlagAddress, 1u);
        if (m_vsyncTickAddress != 0u)
        {
            const uint32_t physical = m_vsyncTickAddress & 0x1FFFFFFFu;
            if (m_rdram && physical <= PS2_RAM_SIZE - sizeof(uint64_t))
            {
                std::memcpy(m_rdram + physical, &m_vsyncTick, sizeof(m_vsyncTick));
            }
        }
        m_vsyncFlagAddress = 0u;
        m_vsyncTickAddress = 0u;
        completeVSync(m_vsyncTick);
        if (m_gsVSyncCallback != 0u && m_runtime.hasFunction(m_gsVSyncCallback))
        {
            GuestInvocation invocation{};
            invocation.kind = GuestInvocationKind::GsCallback;
            invocation.context.pc = m_gsVSyncCallback;
            SET_GPR_U32(&invocation.context, 4, static_cast<uint32_t>(m_vsyncTick));
            SET_GPR_U32(&invocation.context, 28, m_gsVSyncCallbackGp);
            SET_GPR_U32(&invocation.context, 29, m_gsVSyncCallbackSp);
            SET_GPR_U32(&invocation.context, 31, 0u);
            queueInvocation(std::move(invocation));
        }
        dispatchIrq(false, 2u);
        break;
    case EeEventType::ExternalWake:
        completeExternalWait(event.id, event.value, KE_OK);
        break;
    case EeEventType::VBlankEnd:
        m_runtime.queuePresentation();
        dispatchIrq(false, 3u);
        break;
    case EeEventType::Dmac:
        break;
    case EeEventType::Alarm:
    {
        auto it = m_alarms.find(static_cast<int>(event.id));
        if (it == m_alarms.end())
        {
            break;
        }
        const EeAlarm alarm = it->second;
        m_alarms.erase(it);
        if (traceAlarms())
            std::cout << "[alarm] expired id=" << alarm.id << " handler=0x" << std::hex << alarm.handler << std::dec
                      << " cycle=" << m_eeCycle << std::endl;
        GuestInvocation invocation{};
        invocation.kind = GuestInvocationKind::Alarm;
        invocation.context.pc = alarm.handler;
        SET_GPR_U32(&invocation.context, 4, static_cast<uint32_t>(alarm.id));
        SET_GPR_U32(&invocation.context, 5, static_cast<uint32_t>(alarm.ticks));
        SET_GPR_U32(&invocation.context, 6, alarm.argument);
        SET_GPR_U32(&invocation.context, 28, alarm.gp);
        SET_GPR_U32(&invocation.context, 29, 0u);
        SET_GPR_U32(&invocation.context, 31, 0u);
        queueInvocation(std::move(invocation));
        break;
    }
    }
}

void EeScheduler::finishEventWaiters(EeEventFlag &flag, bool interruptSafe)
{
    for (auto it = flag.waiters.begin(); it != flag.waiters.end();)
    {
        GuestThread *waiter = thread(*it);
        assert(waiter != nullptr);
        const EeEventFlagWait wait = std::get<EeEventFlagWait>(waiter->wait.payload);
        if (!eventCondition(flag.bits, wait.bits, wait.mode))
        {
            ++it;
            continue;
        }
        const uint32_t observed = flag.bits;
        writeGuestU32(wait.resultAddress, observed);
        if ((wait.mode & WEF_CLEAR_ALL) != 0u)
        {
            flag.bits = 0;
        }
        else if ((wait.mode & WEF_CLEAR) != 0u)
        {
            flag.bits &= ~wait.bits;
        }
        it = flag.waiters.erase(it);
        makeReady(*waiter, KE_OK, interruptSafe);
    }
}

bool EeScheduler::eventCondition(uint32_t current, uint32_t requested, uint32_t mode)
{
    return (mode & WEF_OR) != 0u ? (current & requested) != 0u
                                 : (current & requested) == requested;
}

int EeScheduler::waitObjectId(const EeWaitState &wait)
{
    switch (wait.reason)
    {
    case EeWaitReason::Semaphore:
        return std::get<EeSemaphoreWait>(wait.payload).id;
    case EeWaitReason::EventFlag:
        return std::get<EeEventFlagWait>(wait.payload).id;
    default:
        return 0;
    }
}

void EeScheduler::writeGuestU32(uint32_t address, uint32_t value)
{
    if (address == 0u)
    {
        return;
    }
    const uint32_t physical = address & 0x1FFFFFFFu;
    if (!m_rdram || physical > PS2_RAM_SIZE - sizeof(value))
    {
        return;
    }
    std::memcpy(m_rdram + physical, &value, sizeof(value));
}

void EeScheduler::waitForEvent()
{
    std::unique_lock lock(m_eventMutex);
    if (!m_events.empty() || m_stopRequested.load(std::memory_order_acquire))
    {
        return;
    }
    const uint64_t timerCycles = m_runtime.memory().cyclesUntilNextEeTimerInterrupt();
    const bool hasTimerDeadline = timerCycles != std::numeric_limits<uint64_t>::max();
    ps2_wait_stats::Scope waitScope(ps2_wait_stats::Wait::EeIdle);
    if (m_deadlines.empty() && !hasTimerDeadline)
    {
        m_eventCv.wait(lock, [this]()
                       { return !m_events.empty() || m_stopRequested.load(std::memory_order_acquire); });
        return;
    }

    uint64_t deadlineCycle = 0u;
    auto hostDeadline = std::chrono::steady_clock::time_point::max();
    if (!m_deadlines.empty())
    {
        const auto next = std::min_element(m_deadlines.begin(), m_deadlines.end(),
                                           [](const ScheduledEvent &left, const ScheduledEvent &right)
                                           {
                                               if (left.deadlineCycle != right.deadlineCycle)
                                               {
                                                   return left.deadlineCycle < right.deadlineCycle;
                                               }
                                               return left.sequence < right.sequence;
                                           });
        deadlineCycle = next->deadlineCycle;
        hostDeadline = next->hostDeadline;
    }
    if (hasTimerDeadline)
    {
        const auto timerHostDeadline = std::chrono::steady_clock::now() + eeCyclesToHostDuration(timerCycles);
        if (timerHostDeadline < hostDeadline)
        {
            deadlineCycle = m_eeCycle + timerCycles;
            hostDeadline = timerHostDeadline;
        }
    }

    const bool skipHostWait = deterministicTiming() || m_fastForward;
    const auto waitStart = std::chrono::steady_clock::now();
    const bool signaled = skipHostWait
                              ? (!m_events.empty() || m_stopRequested.load(std::memory_order_acquire))
                              : waitUntil(m_eventCv, lock, hostDeadline, [this]()
                                          { return !m_events.empty() ||
                                                   m_stopRequested.load(std::memory_order_acquire); });
    if (!skipHostWait)
        m_waitedSinceVBlank += std::chrono::steady_clock::now() - waitStart;
    if (!signaled)
    {
        const uint64_t elapsed = deadlineCycle > m_eeCycle ? deadlineCycle - m_eeCycle : 0u;
        lock.unlock();
        uint64_t remaining = elapsed;
        while (remaining > 0u)
        {
            const uint32_t step = static_cast<uint32_t>(std::min<uint64_t>(remaining, std::numeric_limits<uint32_t>::max()));
            accountCycles(step);
            remaining -= step;
        }
        raiseCheckpoint();
    }
}

void EeScheduler::scheduleEvent(uint64_t deadlineCycle,
                                std::chrono::steady_clock::time_point hostDeadline,
                                EeEvent event)
{
    {
        std::lock_guard lock(m_eventMutex);
        m_deadlines.push_back(ScheduledEvent{deadlineCycle, hostDeadline, event, ++m_eventSequence});
        updateNextDeadline();
    }
    m_eventCv.notify_one();
}

void EeScheduler::updateNextDeadline()
{
    if (m_deadlines.empty())
    {
        m_nextDeadlineCycle.store(0u);
        m_clock.horizon.store(0u);
        return;
    }
    const auto it = std::min_element(m_deadlines.begin(), m_deadlines.end(),
                                     [](const ScheduledEvent &left, const ScheduledEvent &right)
                                     {
                                         if (left.deadlineCycle != right.deadlineCycle)
                                         {
                                             return left.deadlineCycle < right.deadlineCycle;
                                         }
                                         return left.sequence < right.sequence;
                                     });
    m_nextDeadlineCycle.store(it->deadlineCycle);
    m_clock.horizon.store(0u);
}

bool EeScheduler::hasReadyAtOrAbovePriority(int priority) const
{
    const int last = std::clamp(priority, 0, kPriorityCount - 1);
    for (int p = 0; p <= last; ++p)
    {
        if (!m_readyQueues[static_cast<size_t>(p)].empty())
        {
            return true;
        }
    }
    return false;
}

void EeScheduler::renewTimeSlice()
{
    m_sliceEndCycle = m_eeCycle + kDefaultTimeSliceCycles;
    m_timeSliceExpired = false;
}

void EeScheduler::copyMainContextToRuntime()
{
    const GuestThread *main = thread(kMainThreadId);
    if (main)
    {
        m_runtime.m_cpuContext = main->context;
    }
}

void EeScheduler::publishDebugContext(const R5900Context &context)
{
    m_runtime.m_debugPc.store(context.pc, std::memory_order_relaxed);
    m_runtime.m_debugRa.store(getRegU32(&context, 31), std::memory_order_relaxed);
    m_runtime.m_debugSp.store(getRegU32(&context, 29), std::memory_order_relaxed);
    m_runtime.m_debugGp.store(getRegU32(&context, 28), std::memory_order_relaxed);
}

void EeScheduler::publishIdleDebugContext()
{
    // Temporary IRQ/RPC/alarm invocations deliberately return to PC=0. Once
    // the scheduler is idle, show a real EE thread context instead of leaving
    // the debugger pinned to that completed dispatcher frame.
    const GuestThread *selected = thread(kMainThreadId);
    if (!selected)
    {
        for (const auto &[id, candidate] : m_threads)
        {
            if (id > 0 && candidate.status != EeThreadStatus::Dormant)
            {
                selected = &candidate;
                break;
            }
        }
    }

    if (selected)
    {
        publishDebugContext(selected->activeContext());
    }
}

namespace ps2x
{
    namespace
    {
        // Registered at start-up, before the game thread runs; read by it only.
        std::array<std::pair<uint32_t, IdleCheck>, 8> g_idleLoops{};
        size_t g_idleLoopCount = 0u;
    }

    void registerIdleLoop(uint32_t pc, IdleCheck idle)
    {
        if (g_idleLoopCount == g_idleLoops.size())
            return;
        g_idleLoops[g_idleLoopCount++] = {pc, idle};
        const uint32_t end = std::max(g_firstIdleLoop + g_idleLoopSpan, pc + 1u);
        g_firstIdleLoop = g_idleLoopSpan == 0u ? pc : std::min(g_firstIdleLoop, pc);
        g_idleLoopSpan = end - g_firstIdleLoop;
    }

    IdleCheck idleLoopAt(uint32_t pc)
    {
        for (size_t i = 0; i < g_idleLoopCount; ++i)
            if (g_idleLoops[i].first == pc)
                return g_idleLoops[i].second;
        return nullptr;
    }

    namespace
    {
        std::atomic<FastForwardCheck> g_fastForwardCheck{nullptr};
    }

    void setFastForwardCheck(FastForwardCheck check)
    {
        g_fastForwardCheck.store(check, std::memory_order_release);
    }

    FastForwardCheck fastForwardCheck()
    {
        return g_fastForwardCheck.load(std::memory_order_acquire);
    }

    namespace
    {
        std::atomic<bool> g_paused{false};
    }

    void setEmulationPaused(bool paused)
    {
        g_paused.store(paused, std::memory_order_release);
    }

    bool emulationPaused()
    {
        return g_paused.load(std::memory_order_acquire);
    }
}

void EeScheduler::updateFastForward()
{
    ps2x::updateVideoSkip(m_rdram); // whether a video plays, for the skip hint
    if (deterministicTiming())
        return;
    // Work per frame: the host time between two VBlanks less what was spent waiting for the
    // host clock (pacing) or for an event while every thread slept.
    const auto now = std::chrono::steady_clock::now();
    const auto period = vblankPeriod(m_palVideoTiming.load(std::memory_order_relaxed));
    if (m_lastVBlankHost != std::chrono::steady_clock::time_point{})
    {
        const auto worked = (now - m_lastVBlankHost) - m_waitedSinceVBlank;
        // Four of the console's periods at most, whatever the rate.
        const double load = std::clamp(std::chrono::duration<double>(worked).count(), 0.0, 4.0 / 60.0) /
                            std::chrono::duration<double>(period).count();
        m_frameLoad += (load - m_frameLoad) * 0.125;
    }
    m_lastVBlankHost = now;
    m_waitedSinceVBlank = {};
    const ps2x::FastForwardCheck check = ps2x::fastForwardCheck();
    m_fastForward = check && check() && m_frameLoad < (m_fastForward ? 0.75 : 0.5);
    if (m_fastForward)
        m_fastForwardVBlanks.fetch_add(1u, std::memory_order_relaxed);
}
