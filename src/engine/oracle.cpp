#include "engine/oracle.h"

namespace basin {

Verdict classify(const FinalState& baseline, const FinalState& shocked) {
  if (!baseline.healthy) return Verdict::Overloaded;
  if (shocked.healthy) return Verdict::Stable;
  if (shocked.recovering) return Verdict::Recovering;
  return Verdict::Metastable;
}

OracleResult judge(const Scenario& scenario) {
  RunResult baseline = run(scenario, /*with_shock=*/false);
  RunResult shocked = run(scenario, /*with_shock=*/true);
  const Verdict verdict = classify(baseline.state, shocked.state);
  return OracleResult{verdict, std::move(baseline), std::move(shocked)};
}

const char* to_string(Verdict verdict) {
  switch (verdict) {
    case Verdict::Stable: return "stable";
    case Verdict::Metastable: return "metastable";
    case Verdict::Recovering: return "recovering";
    case Verdict::Overloaded: return "overloaded";
  }
  return "?";
}

}  // namespace basin
