#pragma once

#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

#include "core/disk.h"
#include "core/sync.h"
#include "model/service.h"

namespace basin {

// Key-value cache with per-entry expiry.
class CacheNode : public Service {
 public:
  CacheNode(Env& env, const CacheConfig& config);

  void flush() { entries_.clear(); }
  std::size_t size() const { return entries_.size(); }

  // Fills the cache the way it would look after running for a long time
  // at its target hit ratio: that fraction of keys present, with remaining
  // lifetimes spread evenly over the TTL. Without this every run would
  // begin with a cold cache, which is itself the shock under test.
  void prewarm(std::uint64_t keys);

 protected:
  Task<Reply> handle(Request request) override;
  void on_crash() override { flush(); }

 private:
  const CacheConfig& config_;
  // Looked up by key only; never iterated.
  std::unordered_map<std::uint64_t, Time> entries_;
};

class Database : public Service {
 public:
  Database(Env& env, const DatabaseConfig& config, const DiskSettings& disk);

  Disk& disk() { return disk_; }

 protected:
  Task<Reply> handle(Request request) override;

 private:
  const DatabaseConfig& config_;
  Disk disk_;
  Mutex commit_lock_;  // one writer in the log at a time
};

// The entry tier of the tiered topology. Reads go to the cache first and
// fall back to the database on a miss (look-aside caching); writes go to
// the database and invalidate the cached copy.
class Frontend : public Service {
 public:
  Frontend(Env& env, const FrontendConfig& config, Endpoint& cache, Endpoint& database);

 protected:
  Task<Reply> handle(Request request) override;
  double work_units(const Request& request) const override;
  void on_crash() override;

 private:
  using Waiter = std::shared_ptr<Completion<Reply>>;

  Task<Reply> read(Request request);
  Task<Reply> write(Request request);
  Task<Reply> join_fetch(Request request);
  Task<> run_fetch(Request request);

  const FrontendConfig& config_;
  Endpoint& cache_;
  Endpoint& database_;
  // Requests waiting on the one in-flight database fetch for their key.
  std::map<std::uint64_t, std::vector<Waiter>> fetches_;
};

// A stateless worker behind the load balancer.
class Replica : public Service {
 public:
  Replica(Env& env, std::string name, const ReplicaConfig& config);

 protected:
  Task<Reply> handle(Request) override { co_return Reply{}; }
  bool bypasses_queue(const Request& request) const override {
    return request.op == Op::Health && config_.isolated_health;
  }
  // A probe that does go through the queue costs next to nothing once it
  // reaches a worker; what it measures is the wait.
  double work_units(const Request& request) const override {
    return request.op == Op::Health ? 0.01 : Service::work_units(request);
  }

 private:
  const ReplicaConfig& config_;
};

}  // namespace basin
