#pragma once

#include "engine/run.h"

namespace basin {

enum class Verdict {
  Stable,      // healthy with and without the shock
  Metastable,  // healthy without the shock, stuck degraded after it: the bug
  Recovering,  // degraded after the shock, but still improving at the horizon
  Overloaded,  // degraded even without a shock; this load is simply too high
};

struct OracleResult {
  Verdict verdict;
  RunResult baseline;  // run A: workload only
  RunResult shocked;   // run B: same workload, same seed, plus the shock
};

// The bistability oracle.
//
// A crash or a wrong answer is visible in a single run. A metastable
// failure is not: a system at zero goodput might just be overloaded. What
// identifies it is that the same system, under the same workload, also
// has a healthy steady state, and that which one it sits in depends only
// on whether a shock happened in the past. So the oracle runs the
// workload twice from the same seed, once undisturbed and once with a
// shock that is completely removed afterwards, and compares where the two
// runs end up.
OracleResult judge(const Scenario& scenario);

Verdict classify(const FinalState& baseline, const FinalState& shocked);
const char* to_string(Verdict verdict);

}  // namespace basin
