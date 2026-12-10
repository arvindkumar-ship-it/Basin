#pragma once

#include <string>
#include <vector>

#include "engine/run.h"

namespace basin {

struct CounterfactualResult {
  std::string name;       // short id, e.g. "no-retries"
  std::string mechanism;  // the behaviour this counterfactual switches off
  FinalState state;
  double recovery_time = -1;
};

struct Explanation {
  RunResult shocked;                          // the run as configured
  std::vector<CounterfactualResult> results;  // one per counterfactual tried
};

// Finds out what keeps a degraded system degraded.
//
// The world is run to the moment the shock ends and then forked, once per
// candidate mechanism. Each child switches one mechanism off in its copy
// and keeps running. All of them start from the very same instant, with
// the same queues, the same in-flight requests and the same random
// streams, so if a child recovers and the unmodified run does not, the
// one thing that differed is part of the loop holding the system down.
//
// A real system cannot be rewound to the end of an incident and replayed
// with retries turned off. A deterministic one can, and fork() does it
// with a copy-on-write snapshot of the whole process.
Explanation explain(const Scenario& scenario);

}  // namespace basin
