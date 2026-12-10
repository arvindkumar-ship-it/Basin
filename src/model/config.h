#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace basin {

// Everything that defines one experiment. Times are in seconds here
// because this is the part people read and edit; the runtime converts to
// integer nanoseconds at the point of use.
//
// Components keep a reference to their section rather than a copy. The
// explainer relies on that: it changes a field in a live, forked world
// and the very next request sees the new value.
//
// Every struct lists its fields once, in visit(). Loading a scenario file,
// applying a --set override and dumping the effective config all go
// through that one list, so a field cannot be loadable but missing from
// the dump or the other way round.

struct RunConfig {
  std::string topology = "tiered";  // tiered: clients -> frontend -> cache -> database
                                    // replicated: clients -> load balancer -> replicas
                                    // single: clients -> one tier, sized by [frontend]
                                    // binary: as single, but the tier is a real program
  double horizon = 240;             // hard stop, virtual seconds
  double warmup = 20;               // nothing before this counts as steady state
  std::uint64_t seed = 1;

  template <class V>
  void visit(V& v) {
    v("topology", topology);
    v("horizon", horizon);
    v("warmup", warmup);
    v("seed", seed);
  }
};

struct LoadConfig {
  double capacity = 1000;  // saturation throughput of this system in req/s (basin calibrate)
  double rho = 0.7;        // offered load as a fraction of capacity
  double write_ratio = 0;  // fraction of requests that are writes (tiered only)

  double rate() const { return capacity * rho; }

  template <class V>
  void visit(V& v) {
    v("capacity", capacity);
    v("rho", rho);
    v("write_ratio", write_ratio);
  }
};

struct ClientConfig {
  double timeout = 0.5;            // per attempt
  int max_retries = 3;
  std::string backoff = "none";    // none | fixed | exponential | jitter
  double backoff_base = 0.1;
  double backoff_cap = 5;
  double retry_budget = 0;         // retries allowed per request; 0 = unlimited
  double slo = 1.0;                // a request is goodput only if it succeeds within this
  int connections = 0;             // persistent connections to the entry tier; 0 = connectionless
  double connect_timeout = 1.0;
  bool reconnect_backoff = false;  // exponential backoff with jitter between connect attempts

  template <class V>
  void visit(V& v) {
    v("timeout", timeout);
    v("max_retries", max_retries);
    v("backoff", backoff);
    v("backoff_base", backoff_base);
    v("backoff_cap", backoff_cap);
    v("retry_budget", retry_budget);
    v("slo", slo);
    v("connections", connections);
    v("connect_timeout", connect_timeout);
    v("reconnect_backoff", reconnect_backoff);
  }
};

// One tier: a worker pool on its own machine, fed from a queue.
struct ServiceConfig {
  int cores = 8;
  int workers = 8;
  double work_units = 1.0;        // mean CPU work per request, in cost.ns_per_unit units
  bool exponential_work = true;   // false: every request costs exactly work_units
  int queue_limit = 0;            // reject when this many are waiting; 0 = unbounded
  bool lifo = false;              // serve the newest waiting request first
  bool shed_expired = false;      // drop requests that can no longer meet their deadline
  // Memory pressure: once more than `pressure_threshold` requests are
  // queued, each one costs (1 + slope * excess / threshold) times as much.
  // This stands in for a garbage collector working harder as the heap
  // fills with queued requests. 0 disables it.
  double pressure_threshold = 0;
  double pressure_slope = 0;

  template <class V>
  void visit(V& v) {
    v("cores", cores);
    v("workers", workers);
    v("work_units", work_units);
    v("exponential_work", exponential_work);
    v("queue_limit", queue_limit);
    v("lifo", lifo);
    v("shed_expired", shed_expired);
    v("pressure_threshold", pressure_threshold);
    v("pressure_slope", pressure_slope);
  }
};

struct FrontendConfig : ServiceConfig {
  double cache_timeout = 0.1;
  double db_timeout = 0.5;
  bool coalesce = false;          // one database fetch per key, shared by concurrent misses
  double coalesce_timeout = 30;   // how long a shared fetch may run
  double handshake_units = 40;    // CPU work to accept one new connection

  FrontendConfig() {
    workers = 64;
    work_units = 8;
  }

  template <class V>
  void visit(V& v) {
    ServiceConfig::visit(v);
    v("cache_timeout", cache_timeout);
    v("db_timeout", db_timeout);
    v("coalesce", coalesce);
    v("coalesce_timeout", coalesce_timeout);
    v("handshake_units", handshake_units);
  }
};

struct CacheConfig : ServiceConfig {
  double ttl = 30;
  // Steady-state hit ratio to size the key space for. With per-key request
  // rate r and time-to-live T the hit ratio is rT / (1 + rT); the world
  // solves that for the number of keys.
  double hit_ratio = 0.9;

  CacheConfig() {
    cores = 4;
    workers = 4;
    work_units = 0.05;
  }

  template <class V>
  void visit(V& v) {
    ServiceConfig::visit(v);
    v("ttl", ttl);
    v("hit_ratio", hit_ratio);
  }
};

struct DatabaseConfig : ServiceConfig {
  std::uint64_t pages = 100000;   // distinct pages keys map onto
  int page_bytes = 8192;

  DatabaseConfig() {
    cores = 8;
    workers = 32;
    work_units = 2;
  }

  template <class V>
  void visit(V& v) {
    ServiceConfig::visit(v);
    v("pages", pages);
    v("page_bytes", page_bytes);
  }
};

struct ReplicaConfig : ServiceConfig {
  // Answer health checks without queueing behind real work.
  bool isolated_health = false;

  ReplicaConfig() {
    cores = 4;
    workers = 4;
    work_units = 4;
  }

  template <class V>
  void visit(V& v) {
    ServiceConfig::visit(v);
    v("isolated_health", isolated_health);
  }
};

struct BalancerConfig {
  int replicas = 3;
  double check_interval = 1.0;
  double check_timeout = 0.3;
  int fall = 2;   // consecutive failed checks before a replica is ejected
  int rise = 2;   // consecutive passed checks before it is readmitted
  // Liveness-probe behaviour: an ejected replica is killed, losing its
  // queue, and takes this long to come back. 0 = eject without restarting.
  double restart_time = 0;

  template <class V>
  void visit(V& v) {
    v("replicas", replicas);
    v("check_interval", check_interval);
    v("check_timeout", check_timeout);
    v("fall", fall);
    v("rise", rise);
    v("restart_time", restart_time);
  }
};

struct NetworkConfig {
  double latency = 0.0005;
  double jitter = 0.0001;
  double bandwidth = 0;        // bytes/s per link; 0 = unlimited
  double queue_bytes = 0;      // per-link send backlog; 0 = unlimited
  int request_bytes = 512;
  int response_bytes = 2048;

  template <class V>
  void visit(V& v) {
    v("latency", latency);
    v("jitter", jitter);
    v("bandwidth", bandwidth);
    v("queue_bytes", queue_bytes);
    v("request_bytes", request_bytes);
    v("response_bytes", response_bytes);
  }
};

struct DiskSettings {
  double read_latency = 0.0004;
  double fsync_latency = 0.002;
  double bandwidth = 200e6;
  int queue_depth = 8;
  std::uint64_t cache_pages = 50000;

  template <class V>
  void visit(V& v) {
    v("read_latency", read_latency);
    v("fsync_latency", fsync_latency);
    v("bandwidth", bandwidth);
    v("queue_depth", queue_depth);
    v("cache_pages", cache_pages);
  }
};

// The virtual clock's exchange rates: how much virtual time one unit of
// work and each kind of system call cost. These are the numbers calibration
// adjusts and sensitivity analysis perturbs.
struct CostConfig {
  double ns_per_unit = 1e6;     // c_cpu: one work unit = 1 ms by default
  double quantum = 0.001;       // scheduler time slice
  bool random_scheduling = false;
  double sys_send = 2e-6;
  double sys_recv = 2e-6;
  double sys_read = 3e-6;
  double sys_write = 3e-6;
  double sys_fsync = 5e-6;

  template <class V>
  void visit(V& v) {
    v("ns_per_unit", ns_per_unit);
    v("quantum", quantum);
    v("random_scheduling", random_scheduling);
    v("sys_send", sys_send);
    v("sys_recv", sys_recv);
    v("sys_read", sys_read);
    v("sys_write", sys_write);
    v("sys_fsync", sys_fsync);
  }
};

// Binary mode: the entry tier is a real program instead of a model.
struct BinaryConfig {
  // Program to run. A bare name is looked up next to the basin executable.
  // It is started as `<command> <frontend.workers>` and must speak the toy
  // protocol described in toy/server.c.
  std::string command = "toy_server";
  // What the virtual clock counts: "branches" (retired branches, the
  // deterministic choice), "cputime" (works without hardware counters, not
  // deterministic) or "auto" (branches if available).
  std::string progress = "auto";
  // Virtual nanoseconds per unit of progress: the binary-mode c_cpu. Fit it
  // with `tools/calibrate.py --key binary.ns_per_progress`.
  double ns_per_progress = 100;
  // Loop iterations the server is asked to do per work unit.
  double iterations_per_unit = 20000;

  template <class V>
  void visit(V& v) {
    v("command", command);
    v("progress", progress);
    v("ns_per_progress", ns_per_progress);
    v("iterations_per_unit", iterations_per_unit);
  }
};

struct ShockConfig {
  // load_spike    arrival rate x magnitude
  // disk_slow     database disk latencies x magnitude
  // link_delay    +magnitude seconds on the link(s) named by target ("a-b")
  // pause         stop-the-world pause of the target node
  // cache_flush   the cache forgets everything at `start` (instantaneous)
  // crash         target node loses its queue, is down for `duration`, then restarts
  // partition     target "a-b" cuts that pair; a single name isolates the node
  std::string type = "load_spike";
  double magnitude = 2;
  double start = 40;
  double duration = 30;
  std::string target;

  double end() const { return start + duration; }

  template <class V>
  void visit(V& v) {
    v("type", type);
    v("magnitude", magnitude);
    v("start", start);
    v("duration", duration);
    v("target", target);
  }
};

struct OracleConfig {
  double goodput_min = 0.9;   // healthy: goodput >= goodput_min x offered
  double retry_max = 0.05;    // healthy: retries per request <= retry_max
  int windows = 20;           // K: the steady state is judged over the last K seconds
  double epsilon = 0.05;      // tolerated drift between the two halves of those K windows
  double settle = 20;         // never stop a run sooner than this after the shock ends

  template <class V>
  void visit(V& v) {
    v("goodput_min", goodput_min);
    v("retry_max", retry_max);
    v("windows", windows);
    v("epsilon", epsilon);
    v("settle", settle);
  }
};

struct Scenario {
  RunConfig run;
  LoadConfig load;
  ClientConfig client;
  FrontendConfig frontend;
  CacheConfig cache;
  DatabaseConfig database;
  ReplicaConfig replica;
  BalancerConfig balancer;
  NetworkConfig network;
  DiskSettings disk;
  CostConfig cost;
  BinaryConfig binary;
  ShockConfig shock;
  OracleConfig oracle;

  template <class V>
  void visit(V& v) {
    v.section("run", run);
    v.section("load", load);
    v.section("client", client);
    v.section("frontend", frontend);
    v.section("cache", cache);
    v.section("database", database);
    v.section("replica", replica);
    v.section("balancer", balancer);
    v.section("network", network);
    v.section("disk", disk);
    v.section("cost", cost);
    v.section("binary", binary);
    v.section("shock", shock);
    v.section("oracle", oracle);
  }
};

// Sets one field from text, e.g. set_field(s, "client.max_retries", "0").
// Throws std::runtime_error naming the problem if the key is unknown or
// the value does not parse as the field's type.
void set_field(Scenario& scenario, std::string_view dotted_key, std::string_view value);

// Reads a scenario file: `[section]` headers and `key = value` lines, with
// `#` comments. This is the subset of TOML that the config needs.
Scenario load_scenario(const std::string& path);

// Every field as (dotted key, value text), in declaration order.
std::vector<std::pair<std::string, std::string>> dump_fields(Scenario& scenario);

}  // namespace basin
