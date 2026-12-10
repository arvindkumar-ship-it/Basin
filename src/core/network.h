#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "core/rng.h"
#include "core/sim.h"
#include "core/time.h"

namespace basin {

using NodeId = std::uint32_t;

struct LinkConfig {
  Duration latency = 500 * kMicrosecond;      // fixed propagation delay
  Duration jitter = 100 * kMicrosecond;       // mean of the exponential tail added on top
  double bandwidth = 0;                       // bytes per second; 0 means unlimited
  std::uint64_t queue_bytes = 0;              // send backlog limit; 0 means unlimited
};

// Message-level network model.
//
// Each direction of each pair of nodes is a link that behaves like one
// reliable, ordered stream: messages leave in the order they were sent,
// take (size / bandwidth) to serialise, and arrive after the link latency.
// A message is lost only if the link's send backlog is full or the two
// nodes are partitioned. There is no retransmission below this layer;
// callers learn about loss the way real ones do, from a timeout.
class Network {
 public:
  Network(Simulator& sim, LinkConfig defaults);

  NodeId add_node(std::string name);
  const std::string& name(NodeId node) const { return names_[node]; }
  NodeId find(const std::string& name) const;  // kNoNode if absent
  static constexpr NodeId kNoNode = UINT32_MAX;

  // Sends `bytes` from one node to another and runs `deliver` on arrival.
  // Returns false if the message was dropped.
  bool send(NodeId from, NodeId to, std::uint32_t bytes, std::function<void()> deliver);

  // Fault controls, applied to both directions of the pair.
  void set_partitioned(NodeId a, NodeId b, bool partitioned);
  void set_isolated(NodeId node, bool isolated);
  void set_extra_latency(NodeId a, NodeId b, Duration extra);

  std::uint64_t delivered() const { return delivered_; }
  std::uint64_t dropped() const { return dropped_; }

 private:
  struct Link {
    LinkConfig config;
    Time busy_until = 0;     // when the sender finishes serialising its backlog
    Time last_arrival = 0;   // arrival time of the previous message, for ordering
    Duration extra_latency = 0;
    bool partitioned = false;
  };

  Link& link(NodeId from, NodeId to);

  Simulator& sim_;
  LinkConfig defaults_;
  Rng rng_;
  std::vector<std::string> names_;
  std::vector<bool> isolated_;
  // Ordered map: links are created on first use, and nothing here may
  // depend on hash order.
  std::map<std::pair<NodeId, NodeId>, Link> links_;
  std::uint64_t delivered_ = 0;
  std::uint64_t dropped_ = 0;
};

}  // namespace basin
