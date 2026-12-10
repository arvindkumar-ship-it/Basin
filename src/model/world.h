#pragma once

#include <memory>
#include <string>
#include <vector>

#include "core/network.h"
#include "core/sim.h"
#include "engine/metrics.h"
#include "model/balancer.h"
#include "model/client.h"
#include "model/config.h"
#include "model/rpc.h"
#include "model/tiers.h"

namespace basin {

// Checks the fields whose values come from a fixed set (topology, backoff
// policy, shock type and target). Throws std::runtime_error with a message
// that names the offending setting.
void validate(const Scenario& scenario);

// One simulated system, built from a scenario: the event loop, the
// network, the tiers, the clients and, optionally, a scheduled shock.
class World {
 public:
  World(const Scenario& scenario, bool with_shock);
  ~World();
  World(const World&) = delete;
  World& operator=(const World&) = delete;

  // Advances virtual time by one second and records that second's metrics.
  void advance_window();

  Simulator& sim() { return sim_; }
  // Live configuration. Components read from it on every use, so changes
  // made here take effect immediately.
  Scenario& scenario() { return scenario_; }
  const Metrics& metrics() const { return metrics_; }
  const std::vector<Tier*>& tiers() const { return tiers_; }
  ClientFleet& clients() { return *clients_; }
  Network& network() { return network_; }
  CacheNode* cache() { return cache_.get(); }
  Database* database() { return database_.get(); }

  // Tier by name, or nullptr.
  Tier* tier(const std::string& name);

 private:
  void build_tiered();
  void build_replicated();
  void build_single();

  Scenario scenario_;
  Simulator sim_;
  Network network_;
  Rpc rpc_;
  Env env_;
  Metrics metrics_;

  std::unique_ptr<CacheNode> cache_;
  std::unique_ptr<Database> database_;
  std::unique_ptr<Frontend> frontend_;
  std::unique_ptr<Tier> entry_;  // the one tier of the single and binary topologies
  std::vector<std::unique_ptr<Replica>> replicas_;
  std::unique_ptr<Balancer> balancer_;
  std::unique_ptr<ClientFleet> clients_;
  std::vector<Tier*> tiers_;
};

// Arranges for the scenario's shock to begin at shock.start and to be
// fully undone at shock.end(). Called by World when built with a shock.
void schedule_shock(World& world);

}  // namespace basin
