#include "engine/metrics.h"

namespace basin {

void Metrics::watch(Tier& tier) { watched_.push_back(Watched{&tier, tier.cpu().busy_time()}); }

std::vector<std::string> Metrics::tiers() const {
  std::vector<std::string> names;
  for (const Watched& w : watched_) names.push_back(w.tier->name());
  return names;
}

void Metrics::close_window(Time now) {
  Window window = open_;
  window.end = to_seconds(now);
  window.p50 = to_seconds(latency_.quantile(0.50));
  window.p99 = to_seconds(latency_.quantile(0.99));

  const Duration length = now - window_start_;
  for (Watched& w : watched_) {
    const Duration busy = w.tier->cpu().busy_time();
    const double core_time = static_cast<double>(length) * w.tier->cpu().cores();
    window.utilization.push_back(static_cast<double>(busy - w.busy_at_open) / core_time);
    w.busy_at_open = busy;
    window.queue_depth.push_back(w.tier->queue_depth());
    window.backlog += w.tier->backlog();
  }
  windows_.push_back(std::move(window));

  recent_.push_back(std::move(latency_));
  if (recent_.size() > history_) recent_.pop_front();
  latency_ = Histogram{};
  open_ = Window{};
  window_start_ = now;
}

Histogram Metrics::recent_latency() const {
  Histogram merged;
  for (const Histogram& h : recent_) merged.merge(h);
  return merged;
}

}  // namespace basin
