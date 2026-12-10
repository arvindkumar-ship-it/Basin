#include "model/tiers.h"

namespace basin {

// ---- CacheNode --------------------------------------------------------------

CacheNode::CacheNode(Env& env, const CacheConfig& config) : Service(env, "cache", config), config_(config) {}

void CacheNode::prewarm(std::uint64_t keys) {
  Rng rng = env_.sim.rng("cache:prewarm");
  const double ttl = config_.ttl;
  for (std::uint64_t key = 0; key < keys; ++key) {
    if (rng.chance(config_.hit_ratio)) entries_[key] = seconds(rng.uniform() * ttl);
  }
}

Task<Reply> CacheNode::handle(Request request) {
  switch (request.op) {
    case Op::Get: {
      auto it = entries_.find(request.key);
      const bool hit = it != entries_.end() && it->second > env_.sim.now();
      co_return Reply{hit ? Status::Ok : Status::Miss};
    }
    case Op::Put:
      entries_[request.key] = env_.sim.now() + seconds(config_.ttl);
      co_return Reply{};
    case Op::Invalidate:
      entries_.erase(request.key);
      co_return Reply{};
    default:
      co_return Reply{Status::Unavailable};
  }
}

// ---- Database ---------------------------------------------------------------

Database::Database(Env& env, const DatabaseConfig& config, const DiskSettings& disk)
    : Service(env, "database", config),
      config_(config),
      disk_(env.sim, DiskConfig{.read_latency = seconds(disk.read_latency),
                                .fsync_latency = seconds(disk.fsync_latency),
                                .bandwidth = disk.bandwidth,
                                .queue_depth = disk.queue_depth,
                                .cache_pages = disk.cache_pages}),
      commit_lock_(env.sim) {}

Task<Reply> Database::handle(Request request) {
  const std::uint64_t page = request.key % config_.pages;
  const auto bytes = static_cast<std::uint32_t>(config_.page_bytes);

  if (request.op == Op::Query) {
    co_await cpu().run(seconds(env_.cost.sys_read));
    co_await disk_.read(page, bytes);
    co_return Reply{};
  }
  if (request.op == Op::Write) {
    // Holding the lock across fsync serialises commits. Waiters are parked,
    // so a slow disk shows up as lock contention without costing any CPU.
    co_await commit_lock_.lock();
    co_await cpu().run(seconds(env_.cost.sys_write + env_.cost.sys_fsync));
    disk_.write(page, bytes);
    co_await disk_.fsync();
    commit_lock_.unlock();
    co_return Reply{};
  }
  co_return Reply{Status::Unavailable};
}

// ---- Frontend ---------------------------------------------------------------

Frontend::Frontend(Env& env, const FrontendConfig& config, Endpoint& cache, Endpoint& database)
    : Service(env, "frontend", config), config_(config), cache_(cache), database_(database) {}

double Frontend::work_units(const Request& request) const {
  return request.op == Op::Handshake ? config_.handshake_units : Service::work_units(request);
}

Task<Reply> Frontend::handle(Request request) {
  if (request.op == Op::Handshake) co_return Reply{};  // the cost was the CPU already charged
  if (request.op == Op::Write) co_return co_await write(request);
  co_return co_await read(request);
}

Task<Reply> Frontend::read(Request request) {
  co_await round_trip_cost();
  const Reply cached = co_await env_.rpc.call(node(), cache_, Request{request.id, request.key, Op::Get},
                                              seconds(config_.cache_timeout));
  if (cached.status == Status::Ok) co_return cached;

  // Miss, or the cache did not answer. Either way the database has it.
  if (config_.coalesce) co_return co_await join_fetch(request);

  co_await round_trip_cost();
  const Reply fetched = co_await env_.rpc.call(node(), database_, Request{request.id, request.key, Op::Query},
                                               seconds(config_.db_timeout));
  if (fetched.status != Status::Ok) co_return Reply{Status::Unavailable};
  // Only a fetch that came back in time fills the cache. If the database
  // is slower than db_timeout, its answers arrive after this handler has
  // moved on, nothing is cached, and the next request for the key misses
  // again. That is the loop that keeps a flushed cache cold.
  env_.rpc.notify(node(), cache_, Request{request.id, request.key, Op::Put});
  co_return Reply{};
}

Task<Reply> Frontend::write(Request request) {
  co_await round_trip_cost();
  const Reply written = co_await env_.rpc.call(node(), database_, Request{request.id, request.key, Op::Write},
                                               seconds(config_.db_timeout));
  if (written.status != Status::Ok) co_return Reply{Status::Unavailable};
  env_.rpc.notify(node(), cache_, Request{request.id, request.key, Op::Invalidate});
  co_return Reply{};
}

Task<Reply> Frontend::join_fetch(Request request) {
  auto waiter = std::make_shared<Completion<Reply>>(env_.sim);
  auto [fetch, is_first] = fetches_.try_emplace(request.key);
  fetch->second.push_back(waiter);
  if (is_first) env_.sim.spawn(run_fetch(request));

  // This request still gives up after db_timeout, but the shared fetch
  // does not: it keeps going and fills the cache for whoever comes next.
  env_.sim.after(seconds(config_.db_timeout), [waiter] { waiter->set(Reply{Status::Unavailable}); });
  co_return co_await *waiter;
}

Task<> Frontend::run_fetch(Request request) {
  co_await round_trip_cost();
  const Reply fetched = co_await env_.rpc.call(node(), database_, Request{request.id, request.key, Op::Query},
                                               seconds(config_.coalesce_timeout));
  if (fetched.status == Status::Ok) env_.rpc.notify(node(), cache_, Request{request.id, request.key, Op::Put});

  auto entry = fetches_.find(request.key);
  if (entry == fetches_.end()) co_return;  // the frontend crashed meanwhile
  const std::vector<Waiter> waiters = std::move(entry->second);
  fetches_.erase(entry);
  const Reply result{fetched.status == Status::Ok ? Status::Ok : Status::Unavailable};
  for (const Waiter& waiter : waiters) waiter->set(result);
}

void Frontend::on_crash() {
  for (auto& [key, waiters] : fetches_) {
    for (const Waiter& waiter : waiters) waiter->set(Reply{Status::Unavailable});
  }
  fetches_.clear();
}

// ---- Replica ----------------------------------------------------------------

Replica::Replica(Env& env, std::string name, const ReplicaConfig& config)
    : Service(env, std::move(name), config), config_(config) {}

}  // namespace basin
