#include "model/world.h"

#include "binary/binary_service.h"

#include <cmath>
#include <set>
#include <stdexcept>

namespace basin {
namespace {

LinkConfig link_defaults(const NetworkConfig& net) {
  return LinkConfig{.latency = seconds(net.latency),
                    .jitter = seconds(net.jitter),
                    .bandwidth = net.bandwidth,
                    .queue_bytes = static_cast<std::uint64_t>(net.queue_bytes)};
}

void require_one_of(const std::string& setting, const std::string& value, const std::set<std::string>& allowed) {
  if (allowed.contains(value)) return;
  std::string choices;
  for (const std::string& a : allowed) choices += (choices.empty() ? "" : ", ") + a;
  throw std::runtime_error(setting + " = \"" + value + "\": expected one of " + choices);
}

// Number of distinct keys that gives the cache its target hit ratio at the
// base request rate. A key is requested at rate r = rate / keys; it misses
// once and then hits for a TTL, so hit ratio h = rT / (1 + rT), which
// rearranges to keys = rate * T * (1 - h) / h.
std::uint64_t key_space(const Scenario& s) {
  const double h = s.cache.hit_ratio;
  if (h <= 0) return 1'000'000'000;  // effectively never the same key twice
  const double keys = s.load.rate() * s.cache.ttl * (1.0 - h) / h;
  return static_cast<std::uint64_t>(std::max(1.0, std::round(keys)));
}

}  // namespace

void validate(const Scenario& s) {
  require_one_of("run.topology", s.run.topology, {"tiered", "replicated", "single", "binary"});
  require_one_of("client.backoff", s.client.backoff, {"none", "fixed", "exponential", "jitter"});
  require_one_of("shock.type", s.shock.type,
                 {"load_spike", "disk_slow", "link_delay", "pause", "cache_flush", "crash", "partition"});
  if (s.load.rate() <= 0) throw std::runtime_error("load.capacity and load.rho must be positive");
  if (s.cache.hit_ratio >= 1) throw std::runtime_error("cache.hit_ratio must be below 1");
  if (s.shock.start < s.run.warmup) throw std::runtime_error("shock.start must not be before run.warmup");
  if (s.shock.end() >= s.run.horizon) throw std::runtime_error("the shock must end before run.horizon");
  if (s.run.topology != "tiered" && s.client.connections > 0) {
    throw std::runtime_error("client.connections is only supported in the tiered topology");
  }
}

World::World(const Scenario& scenario, bool with_shock)
    : scenario_(scenario),
      sim_(scenario.run.seed),
      network_(sim_, link_defaults(scenario.network)),
      rpc_(sim_, network_, scenario_.network),
      env_{sim_, network_, rpc_, scenario_.cost},
      metrics_(seconds(scenario.client.slo), scenario.oracle.windows) {
  validate(scenario_);
  if (scenario_.run.topology == "tiered") {
    build_tiered();
  } else if (scenario_.run.topology == "replicated") {
    build_replicated();
  } else {
    build_single();
  }
  for (Tier* tier : tiers_) {
    metrics_.watch(*tier);
    tier->start();
  }
  clients_->start();
  if (with_shock) schedule_shock(*this);
}

World::~World() {
  // Suspended coroutines hold references into the tiers and clients, so
  // they have to go before any member does.
  sim_.shutdown();
}

void World::build_tiered() {
  const std::uint64_t keys = key_space(scenario_);
  cache_ = std::make_unique<CacheNode>(env_, scenario_.cache);
  cache_->prewarm(keys);
  database_ = std::make_unique<Database>(env_, scenario_.database, scenario_.disk);
  frontend_ = std::make_unique<Frontend>(env_, scenario_.frontend, *cache_, *database_);
  tiers_ = {frontend_.get(), cache_.get(), database_.get()};

  Endpoint* entry = frontend_.get();
  clients_ = std::make_unique<ClientFleet>(env_, scenario_.client, scenario_.load, metrics_,
                                           [entry] { return entry; }, keys);
}

void World::build_replicated() {
  std::vector<Service*> backends;
  for (int i = 0; i < scenario_.balancer.replicas; ++i) {
    replicas_.push_back(std::make_unique<Replica>(env_, "replica" + std::to_string(i), scenario_.replica));
    tiers_.push_back(replicas_.back().get());
    backends.push_back(replicas_.back().get());
  }
  // The fleet is built first because the balancer needs its node id. The
  // router is not called until the first request arrives, and by then
  // balancer_ is set.
  clients_ = std::make_unique<ClientFleet>(env_, scenario_.client, scenario_.load, metrics_,
                                           [this] { return balancer_->pick(); }, 1);
  balancer_ = std::make_unique<Balancer>(env_, clients_->node(), scenario_.balancer, std::move(backends));
  balancer_->start();
}

namespace {

// A tier that only does CPU work: the modelled counterpart of toy/server.c.
class Worker : public Service {
 public:
  using Service::Service;

 protected:
  Task<Reply> handle(Request) override { co_return Reply{}; }
};

}  // namespace

void World::build_single() {
  // Both variants are sized by [frontend] and named "frontend", so a
  // scenario switches between model and real program by changing
  // run.topology and nothing else.
  if (scenario_.run.topology == "binary") {
    entry_ = std::make_unique<BinaryService>(env_, "frontend", scenario_.frontend, scenario_.binary);
  } else {
    entry_ = std::make_unique<Worker>(env_, "frontend", scenario_.frontend);
  }
  tiers_ = {entry_.get()};
  clients_ = std::make_unique<ClientFleet>(env_, scenario_.client, scenario_.load, metrics_,
                                           [entry = entry_.get()] { return entry; }, 1);
}

void World::advance_window() {
  sim_.run_until(sim_.now() + kSecond);
  metrics_.close_window(sim_.now());
}

Tier* World::tier(const std::string& name) {
  for (Tier* t : tiers_) {
    if (t->name() == name) return t;
  }
  return nullptr;
}

}  // namespace basin
