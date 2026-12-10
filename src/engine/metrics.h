#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "core/histogram.h"
#include "core/time.h"
#include "model/service.h"

namespace basin {

// What happened during one second of virtual time.
struct Window {
  double end = 0;               // virtual seconds at the close of the window
  std::uint64_t offered = 0;    // new client requests
  std::uint64_t good = 0;       // succeeded within the SLO
  std::uint64_t late = 0;       // succeeded, but too late to count
  std::uint64_t failed = 0;     // gave up after the last attempt
  std::uint64_t retries = 0;
  double p50 = 0;               // latency of successful requests, seconds
  double p99 = 0;
  std::uint64_t backlog = 0;    // requests inside all tiers at the close
  std::vector<std::uint64_t> queue_depth;  // per tier, same order as Metrics::tiers()
  std::vector<double> utilization;         // per tier, fraction of core time used
};

class Metrics {
 public:
  // `history` is how many windows of latency samples to keep for
  // recent_latency(); the oracle needs K of them.
  Metrics(Duration slo, int history) : slo_(slo), history_(static_cast<std::size_t>(history)) {}

  // Client-side events.
  void offered() { ++open_.offered; }
  void retry() { ++open_.retries; }
  void failure() { ++open_.failed; }
  void success(Duration latency) {
    if (latency <= slo_) {
      ++open_.good;
    } else {
      ++open_.late;
    }
    latency_.record(latency);
  }

  // Registers a tier whose queue and CPU are sampled at each window close.
  void watch(Tier& tier);

  // Ends the current window and starts the next one.
  void close_window(Time now);

  const std::vector<Window>& windows() const { return windows_; }
  std::vector<std::string> tiers() const;

  // Latencies of every successful request in the most recent windows.
  Histogram recent_latency() const;

 private:
  struct Watched {
    Tier* tier;
    Duration busy_at_open;  // cpu.busy_time() when the current window began
  };

  Duration slo_;
  std::size_t history_;
  Time window_start_ = 0;
  Window open_;
  Histogram latency_;
  std::deque<Histogram> recent_;
  std::vector<Watched> watched_;
  std::vector<Window> windows_;
};

}  // namespace basin
