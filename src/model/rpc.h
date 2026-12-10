#pragma once

#include <cstdint>
#include <functional>

#include "core/network.h"
#include "core/sim.h"
#include "core/task.h"
#include "core/time.h"
#include "model/config.h"

namespace basin {

enum class Op : std::uint8_t {
  Serve,       // generic unit of work (replicated topology)
  Get,         // cache lookup
  Put,         // cache fill
  Invalidate,  // cache delete
  Query,       // database read
  Write,       // database write
  Handshake,   // connection setup
  Health,      // load balancer probe
};

enum class Status : std::uint8_t {
  Ok,
  Miss,         // cache only: key absent or expired
  Timeout,      // no reply before the caller's deadline
  Rejected,     // refused at the door: queue full
  Unavailable,  // no healthy backend, or a dependency failed
};

struct Request {
  std::uint64_t id = 0;   // the client request this belongs to, for tracing
  std::uint64_t key = 0;
  Op op = Op::Serve;
  Time deadline = 0;      // when the caller stops waiting; filled in by Rpc::call
};

struct Reply {
  Status status = Status::Ok;
};

using ReplyFn = std::function<void(Reply)>;

// Anything that can be the target of a request.
class Endpoint {
 public:
  virtual ~Endpoint() = default;
  virtual NodeId node() const = 0;
  // Called when a request arrives at this endpoint's node. `reply` may be
  // called at most once, at any later time, or never.
  virtual void receive(const Request& request, ReplyFn reply) = 0;
};

// Request/response over the simulated network.
class Rpc {
 public:
  Rpc(Simulator& sim, Network& network, const NetworkConfig& config)
      : sim_(sim), network_(network), config_(config) {}

  // Sends `request` and waits for the reply or the timeout, whichever comes
  // first. A reply that arrives after the timeout is discarded; the callee
  // is not told that the caller gave up.
  Task<Reply> call(NodeId from, Endpoint& to, Request request, Duration timeout);

  // Sends a request without waiting for or caring about the reply.
  void notify(NodeId from, Endpoint& to, Request request);

 private:
  Simulator& sim_;
  Network& network_;
  const NetworkConfig& config_;
};

// What every model component needs to reach the simulated world.
struct Env {
  Simulator& sim;
  Network& network;
  Rpc& rpc;
  const CostConfig& cost;
};

}  // namespace basin
