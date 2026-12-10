#include "core/network.h"

#include <algorithm>

namespace basin {

Network::Network(Simulator& sim, LinkConfig defaults) : sim_(sim), defaults_(defaults), rng_(sim.rng("network")) {}

NodeId Network::add_node(std::string name) {
  names_.push_back(std::move(name));
  isolated_.push_back(false);
  return static_cast<NodeId>(names_.size() - 1);
}

NodeId Network::find(const std::string& name) const {
  auto it = std::find(names_.begin(), names_.end(), name);
  return it == names_.end() ? kNoNode : static_cast<NodeId>(it - names_.begin());
}

Network::Link& Network::link(NodeId from, NodeId to) {
  auto [it, inserted] = links_.try_emplace({from, to});
  if (inserted) it->second.config = defaults_;
  return it->second;
}

bool Network::send(NodeId from, NodeId to, std::uint32_t bytes, std::function<void()> deliver) {
  Link& l = link(from, to);
  const Time now = sim_.now();
  if (l.partitioned || isolated_[from] || isolated_[to]) {
    ++dropped_;
    return false;
  }

  Duration transmit = 0;
  if (l.config.bandwidth > 0) {
    const Duration backlog = std::max<Duration>(0, l.busy_until - now);
    const double backlog_bytes = to_seconds(backlog) * l.config.bandwidth;
    if (l.config.queue_bytes > 0 && backlog_bytes + bytes > static_cast<double>(l.config.queue_bytes)) {
      ++dropped_;
      return false;
    }
    transmit = seconds(bytes / l.config.bandwidth);
  }
  const Time departure = std::max(now, l.busy_until) + transmit;
  l.busy_until = departure;

  const Duration jitter = l.config.jitter > 0 ? seconds(rng_.exponential(to_seconds(l.config.jitter))) : 0;
  // Jitter alone could let a later message overtake an earlier one. A
  // stream never reorders, so arrival times are forced to be monotone.
  const Time arrival = std::max(departure + l.config.latency + l.extra_latency + jitter, l.last_arrival);
  l.last_arrival = arrival;

  ++delivered_;
  sim_.at(arrival, std::move(deliver));
  return true;
}

void Network::set_partitioned(NodeId a, NodeId b, bool partitioned) {
  link(a, b).partitioned = partitioned;
  link(b, a).partitioned = partitioned;
}

void Network::set_isolated(NodeId node, bool isolated) { isolated_[node] = isolated; }

void Network::set_extra_latency(NodeId a, NodeId b, Duration extra) {
  link(a, b).extra_latency = extra;
  link(b, a).extra_latency = extra;
}

}  // namespace basin
