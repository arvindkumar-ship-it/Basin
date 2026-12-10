#pragma once

#include <cstdint>
#include <list>
#include <unordered_map>

#include "core/sim.h"
#include "core/sync.h"
#include "core/task.h"
#include "core/time.h"

namespace basin {

struct DiskConfig {
  Duration read_latency = 400 * kMicrosecond;   // per device read
  Duration fsync_latency = 2 * kMillisecond;    // fixed cost of a flush
  double bandwidth = 200e6;                     // bytes per second
  int queue_depth = 8;                          // device operations in flight at once
  std::size_t cache_pages = 4096;               // page cache capacity
};

// A block device behind a page cache.
//
// Reads of cached pages are free. Other reads go to the device, which
// serves `queue_depth` operations at a time; the rest wait in line.
// Writes only dirty the page cache; fsync pays for them, taking the fixed
// flush latency plus the time to push the dirty bytes through the device.
class Disk {
 public:
  Disk(Simulator& sim, DiskConfig config);

  Task<> read(std::uint64_t page, std::uint32_t bytes);
  void write(std::uint64_t page, std::uint32_t bytes);
  Task<> fsync();

  // Multiplies every device latency. 1.0 is healthy; a "slow disk" shock
  // sets this higher for a while.
  void set_slowdown(double factor) { slowdown_ = factor; }

  std::size_t waiting() const { return queue_.waiting(); }
  std::uint64_t cache_hits() const { return hits_; }
  std::uint64_t cache_misses() const { return misses_; }

 private:
  Task<> device_op(Duration latency);
  bool cached(std::uint64_t page);
  void cache_insert(std::uint64_t page);

  Simulator& sim_;
  DiskConfig config_;
  double slowdown_ = 1.0;
  int in_flight_ = 0;
  ParkingLot queue_;
  std::uint64_t dirty_bytes_ = 0;

  // LRU page cache: most recently used at the front. The map is only ever
  // looked up by key, never iterated, so its hash order cannot leak into
  // the simulation.
  std::list<std::uint64_t> lru_;
  std::unordered_map<std::uint64_t, std::list<std::uint64_t>::iterator> pages_;
  std::uint64_t hits_ = 0;
  std::uint64_t misses_ = 0;
};

}  // namespace basin
