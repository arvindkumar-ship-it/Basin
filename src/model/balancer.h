#pragma once

#include <vector>

#include "model/service.h"

namespace basin {

// Client-side load balancer with active health checking.
//
// Requests go round-robin to the replicas currently believed healthy. A
// background probe per replica ejects it after `fall` consecutive failed
// checks and readmits it after `rise` consecutive passes. When a probe
// has to wait in the same queue as real work, an overloaded replica looks
// dead, its traffic lands on the others, and they overload in turn. With
// restart_time set, ejection also restarts the replica, the way an
// orchestrator's liveness probe would.
class Balancer {
 public:
  Balancer(Env& env, NodeId home, const BalancerConfig& config, std::vector<Service*> backends);

  void start();

  // Next healthy backend, or nullptr if there is none.
  Endpoint* pick();

  int healthy_count() const;
  std::uint64_t ejections() const { return ejections_; }

 private:
  struct Backend {
    Service* replica;
    bool healthy = true;
    int streak = 0;  // consecutive probe results that disagree with `healthy`
  };

  Task<> probe_loop(std::size_t index);

  Env& env_;
  NodeId home_;
  const BalancerConfig& config_;
  std::vector<Backend> backends_;
  std::size_t next_ = 0;
  std::uint64_t ejections_ = 0;
};

}  // namespace basin
