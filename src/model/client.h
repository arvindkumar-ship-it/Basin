#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "core/sync.h"
#include "engine/metrics.h"
#include "model/rpc.h"

namespace basin {

// The population of clients, which is part of the system under test: the
// timeout, retry and reconnect logic that sustains most metastable
// failures runs here, not on the servers.
//
// Arrivals are open loop. Requests show up as a Poisson process at the
// configured rate whether or not earlier ones were answered. A closed
// loop, where each client waits for its answer before sending again,
// throttles itself the moment the server slows down and would hide
// exactly the overload this tool exists to find.
class ClientFleet {
 public:
  // Chooses where the next attempt goes; nullptr means nowhere is available.
  using Router = std::function<Endpoint*()>;

  ClientFleet(Env& env, const ClientConfig& config, const LoadConfig& load, Metrics& metrics, Router route,
              std::uint64_t keys);

  void start();

  // Adds `extra_rate` req/s of traffic for `length`, on top of the base
  // load. The base arrivals come from their own random stream and are not
  // disturbed, so a run with a surge and a run without one see the same
  // baseline requests at the same instants.
  void surge(double extra_rate, Duration length);

  NodeId node() const { return node_; }
  int connected_sessions() const;

 private:
  // One persistent connection to the entry tier.
  struct Session {
    bool connected = true;
    bool connecting = false;
    int failures = 0;          // consecutive failed connect attempts
    Time retry_at = 0;         // no connect attempts before this (backoff)
    std::vector<std::shared_ptr<Completion<bool>>> waiters;
  };

  struct Arrival {
    std::uint64_t id;
    std::uint64_t key;
    bool is_write;
    std::size_t session;
  };

  Task<> arrivals(Rng rng, double rate, Time until, std::uint64_t first_id);
  Task<> request(Arrival arrival);
  Task<Reply> attempt(Request request, std::size_t session);
  Task<bool> connect(Session& session, Endpoint& target);
  bool take_retry_token();
  Duration backoff(int failures);

  Env& env_;
  const ClientConfig& config_;
  const LoadConfig& load_;
  Metrics& metrics_;
  Router route_;
  std::uint64_t keys_;
  NodeId node_;
  Rng retry_rng_;
  double retry_tokens_ = 0;
  std::vector<Session> sessions_;
  int surges_ = 0;
};

}  // namespace basin
