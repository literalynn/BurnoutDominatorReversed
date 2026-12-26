// Sampling profiler for the guest thread (EE code, IOP, GS and host stubs all run
// on it). Opt-in with BDR_PROFILE=1; Windows only, and it names functions only
// when the executable has a PDB next to it (link with /DEBUG). Observation only.
#pragma once

#include <memory>

namespace bdr_profile {

// CPU seconds (user and kernel) the thread with that name has used so far, or -1
// if there is none. Windows only.
double threadCpuSeconds(const char* name);

// On Windows: an unhandled exception (an access violation...) prints its code,
// address and call stack before the process ends.
void installCrashReport();

// On Windows: full speed behind another window too. Windows takes a program without the focus for a
// background task and crowds its threads onto a few cores, two on one: each then took 27 % longer.
void keepFullSpeed();

class Sampler {
public:
    Sampler();
    ~Sampler();
    Sampler(const Sampler&) = delete;
    Sampler& operator=(const Sampler&) = delete;

    // Prints the report now (also done by the destructor when sampling is on).
    void report();

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace bdr_profile
