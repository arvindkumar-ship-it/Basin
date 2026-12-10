#pragma once

#include <sys/types.h>

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "binary/tracee.h"
#include "core/cpu.h"
#include "core/sync.h"
#include "model/service.h"

namespace basin {

// A tier whose behaviour is not modelled but executed: a real Linux
// program, running under ptrace inside the simulated world.
//
// Each of the program's threads is one simulator task that repeats three
// steps. Run the thread until its next system call and measure the work
// it did. Charge that work to this tier's virtual cores, which is where
// the thread waits if every core is busy. Then answer the system call from
// the simulation: the clock is the virtual clock, sleeping is a simulator
// timer, a lock is a parking lot, and a socket leads to the simulated
// clients instead of the kernel's network stack.
//
// The program therefore experiences exactly the load, latency and shocks
// that a modelled Service would, and Basin's oracle, phase maps and
// explainer apply to it unchanged.
//
// What is covered: threads, futex-based locking, blocking sockets, clocks
// and sleeping. Not covered yet: poll/epoll, fork, signals as a means of
// communication, and rdtsc.
class BinaryService : public Tier {
 public:
  BinaryService(Env& env, std::string name, const ServiceConfig& tier, const BinaryConfig& binary);
  ~BinaryService() override;

  void start() override;
  NodeId node() const override { return node_; }
  void receive(const Request& request, ReplyFn reply) override;

  const std::string& name() const override { return name_; }
  Cpu& cpu() override { return cpu_; }
  std::size_t queue_depth() const override { return backlog_.size(); }
  std::size_t backlog() const override { return backlog_.size() + open_connections_; }
  void drop_queue() override { backlog_.clear(); }

  bool deterministic() const { return tracee_->progress_source() == Tracee::Progress::Branches; }

 private:
  // One client request, presented to the program as a TCP connection that
  // already holds the request bytes.
  struct Connection {
    std::vector<std::uint8_t> inbox;
    std::size_t consumed = 0;
    std::size_t written = 0;
    std::uint64_t id = 0;
    ReplyFn reply;
  };

  enum class SocketKind { Fresh, Listener, Connected };
  struct Socket {
    SocketKind kind = SocketKind::Fresh;
    Connection connection;
  };

  using FutexWaiter = std::shared_ptr<Completion<long>>;

  Task<> thread_main(pid_t tid);
  Task<long> system_call(pid_t tid, user_regs_struct regs, bool& emulated);
  Task<long> futex(const user_regs_struct& regs);
  Task<long> accept(int listener_fd);
  long read_socket(Socket& socket, std::uint64_t buffer, std::size_t size);
  long write_socket(Socket& socket, std::uint64_t buffer, std::size_t size);
  long clock_gettime(std::uint64_t clock, std::uint64_t out);
  Task<long> sleep(std::uint64_t request, bool absolute);
  void thread_exited(pid_t tid);
  Socket* socket(std::uint64_t fd);
  void unsupported(const char* what);

  Env& env_;
  std::string name_;
  const ServiceConfig& tier_;
  const BinaryConfig& binary_;
  NodeId node_;
  Cpu cpu_;
  Rng rng_;
  std::unique_ptr<Tracee> tracee_;

  std::map<int, Socket> sockets_;
  int next_fd_ = kFirstVirtualFd;
  std::deque<Connection> backlog_;   // connections nobody has accepted yet
  ParkingLot acceptors_;
  std::size_t open_connections_ = 0;

  std::map<std::uint64_t, std::deque<FutexWaiter>> futexes_;  // by address
  std::map<pid_t, std::uint64_t> clear_tid_address_;          // woken when the thread exits

  // Virtual descriptors start well above anything the program opens
  // itself, so the two ranges never collide.
  static constexpr int kFirstVirtualFd = 1000;
};

}  // namespace basin
