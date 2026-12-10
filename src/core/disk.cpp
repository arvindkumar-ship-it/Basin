#include "core/disk.h"

namespace basin {

Disk::Disk(Simulator& sim, DiskConfig config) : sim_(sim), config_(config), queue_(sim) {}

Task<> Disk::device_op(Duration latency) {
  while (in_flight_ >= config_.queue_depth) co_await queue_.park();
  ++in_flight_;
  // The slowdown is read when the operation starts. An operation issued
  // during a shock stays slow even if the shock ends while it is running.
  co_await sim_.sleep(static_cast<Duration>(static_cast<double>(latency) * slowdown_));
  --in_flight_;
  queue_.unpark_one();
}

bool Disk::cached(std::uint64_t page) {
  auto it = pages_.find(page);
  if (it == pages_.end()) return false;
  lru_.splice(lru_.begin(), lru_, it->second);
  return true;
}

void Disk::cache_insert(std::uint64_t page) {
  if (cached(page) || config_.cache_pages == 0) return;
  if (pages_.size() >= config_.cache_pages) {
    pages_.erase(lru_.back());
    lru_.pop_back();
  }
  lru_.push_front(page);
  pages_[page] = lru_.begin();
}

Task<> Disk::read(std::uint64_t page, std::uint32_t bytes) {
  if (cached(page)) {
    ++hits_;
    co_return;
  }
  ++misses_;
  co_await device_op(config_.read_latency + seconds(bytes / config_.bandwidth));
  cache_insert(page);
}

void Disk::write(std::uint64_t page, std::uint32_t bytes) {
  cache_insert(page);
  dirty_bytes_ += bytes;
}

Task<> Disk::fsync() {
  const std::uint64_t flushing = dirty_bytes_;
  dirty_bytes_ = 0;
  co_await device_op(config_.fsync_latency + seconds(static_cast<double>(flushing) / config_.bandwidth));
}

}  // namespace basin
