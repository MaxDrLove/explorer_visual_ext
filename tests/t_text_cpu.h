#pragma once
#include "harness.h"

namespace tests {
// Time measured by the processor cycles the calling thread really ran, so a budget holds on a busy machine.
// Cycles are converted at a nominal 3 GHz.
class CpuClock {
    static ULONG64 cycles() {
        ULONG64 now{};
        QueryThreadCycleTime(GetCurrentThread(), &now);
        return now;
    }
    ULONG64 since_ = cycles();
public:
    double millis() const { return static_cast<double>(cycles() - since_) / 3.0e6; }
};
}
