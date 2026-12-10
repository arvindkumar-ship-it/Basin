#include "binary/binary_service.h"

#include <linux/futex.h>
#include <sched.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <utility>

namespace basin {
namespace {

// What the program sees as "now" on the wall clock at virtual time zero:
// 2026-01-01T00:00:00Z. Fixed, so that time-of-day never varies by run.
constexpr std::int64_t kEpochSeconds = 1'767'225'600;

struct WireRequest {
  std::uint64_t id;
  std::uint64_t work;
};

Tracee::Progress progress_source(const std::string& name) {
  if (name == "branches") return Tracee::Progress::Branches;
  if (name == "cputime") return Tracee::Progress::CpuTime;
  if (name == "auto") return Tracee::Progress::Auto;
  throw std::runtime_error("binary.progress = \"" + name + "\": expected auto, branches or cputime");
}

// A bare command name means "the program built alongside basin".
std::string resolve(const std::string& command) {
  if (command.find('/') != std::string::npos) return command;
  std::error_code error;
  const auto self = std::filesystem::read_symlink("/proc/self/exe", error);
  if (error) return command;
  // Tests and the CLI live in different directories of the build tree.
  for (const auto& dir : {self.parent_path(), self.parent_path().parent_path()}) {
    if (std::filesystem::exists(dir / command)) return (dir / command).string();
  }
  return command;
}

timespec to_timespec(Time t) {
  return timespec{static_cast<time_t>(t / kSecond), static_cast<long>(t % kSecond)};
}

}  // namespace

BinaryService::BinaryService(Env& env, std::string name, const ServiceConfig& tier, const BinaryConfig& binary)
    : env_(env),
      name_(std::move(name)),
      tier_(tier),
      binary_(binary),
      node_(env.network.add_node(name_)),
      cpu_(env.sim, tier.cores, seconds(env.cost.quantum)),
      rng_(env.sim.rng("service:" + name_)),
      acceptors_(env.sim) {
  const std::vector<std::string> argv{resolve(binary.command), std::to_string(tier.workers)};
  tracee_ = std::make_unique<Tracee>(argv, progress_source(binary.progress));
}

BinaryService::~BinaryService() = default;

void BinaryService::start() { env_.sim.spawn(thread_main(tracee_->pid())); }

void BinaryService::receive(const Request& request, ReplyFn reply) {
  if (tier_.queue_limit > 0 && backlog_.size() >= static_cast<std::size_t>(tier_.queue_limit)) {
    reply(Reply{Status::Rejected});  // a full listen backlog refuses the connection
    return;
  }
  double units = tier_.work_units;
  if (tier_.exponential_work) units = rng_.exponential(units);
  const WireRequest wire{request.id, static_cast<std::uint64_t>(units * binary_.iterations_per_unit)};

  Connection connection;
  connection.inbox.resize(sizeof wire);
  std::memcpy(connection.inbox.data(), &wire, sizeof wire);
  connection.id = request.id;
  connection.reply = std::move(reply);
  backlog_.push_back(std::move(connection));
  acceptors_.unpark_one();
}

Task<> BinaryService::thread_main(pid_t tid) {
  for (;;) {
    // Real execution. Virtual time stands still while the thread runs; the
    // work it did is paid for afterwards, on the virtual cores.
    const Tracee::Stop stop = tracee_->run(tid);
    co_await cpu_.run(static_cast<Duration>(static_cast<double>(stop.progress) * binary_.ns_per_progress));
    if (stop.exited) break;

    bool emulated = true;
    const long result = co_await system_call(tid, stop.regs, emulated);
    if (emulated) {
      tracee_->emulate(tid, result);
      continue;
    }
    const Tracee::Outcome outcome = tracee_->execute(tid);
    for (pid_t child : outcome.new_threads) {
      // CLONE_CHILD_CLEARTID: the kernel zeroes this address and wakes its
      // futex when the thread dies. That is how pthread_join waits, and
      // since futexes are ours, the wake has to be ours as well.
      if (stop.regs.orig_rax == SYS_clone && (stop.regs.rdi & CLONE_CHILD_CLEARTID)) {
        clear_tid_address_[child] = stop.regs.r10;
      }
      env_.sim.spawn(thread_main(child));
    }
    if (outcome.exited) break;
    if (stop.regs.orig_rax == SYS_set_tid_address) clear_tid_address_[tid] = stop.regs.rdi;
  }
  thread_exited(tid);
}

Task<long> BinaryService::system_call(pid_t tid, user_regs_struct regs, bool& emulated) {
  (void)tid;
  const std::uint64_t a0 = regs.rdi, a1 = regs.rsi, a2 = regs.rdx;

  switch (regs.orig_rax) {
    // ---- time ----
    case SYS_clock_gettime:
      co_return clock_gettime(a0, a1);
    case SYS_gettimeofday: {
      if (a0 != 0) {
        const Time now = env_.sim.now();
        const timeval tv{kEpochSeconds + now / kSecond, (now % kSecond) / 1000};
        tracee_->write(a0, &tv, sizeof tv);
      }
      co_return 0;
    }
    case SYS_time: {
      const std::int64_t now = kEpochSeconds + env_.sim.now() / kSecond;
      if (a0 != 0) tracee_->write(a0, &now, sizeof now);
      co_return now;
    }
    case SYS_nanosleep:
      co_return co_await sleep(a0, false);
    case SYS_clock_nanosleep:
      co_return co_await sleep(a2, (a1 & TIMER_ABSTIME) != 0);

    // ---- threads ----
    case SYS_futex:
      co_return co_await futex(regs);
    case SYS_clone3:
      // glibc falls back to clone(), whose arguments are in registers
      // where they can be read without chasing a struct.
      co_return -ENOSYS;
    case SYS_sched_yield:
      co_return 0;

    // ---- randomness ----
    case SYS_getrandom: {
      std::vector<std::uint8_t> bytes(a1);
      for (std::uint8_t& b : bytes) b = static_cast<std::uint8_t>(rng_.next());
      tracee_->write(a0, bytes.data(), bytes.size());
      co_return static_cast<long>(bytes.size());
    }

    // ---- sockets ----
    case SYS_socket: {
      const int fd = next_fd_++;
      sockets_[fd] = Socket{};
      co_return fd;
    }
    case SYS_poll:
    case SYS_ppoll:
    case SYS_select:
    case SYS_pselect6:
    case SYS_epoll_create1:
    case SYS_epoll_create:
      unsupported("readiness polling (poll/select/epoll)");
      co_return -ENOSYS;
    case SYS_fork:
    case SYS_vfork:
      unsupported("fork");
      co_return -ENOSYS;
    default:
      break;
  }

  // Everything else is the kernel's business unless it names one of our
  // descriptors.
  Socket* sock = socket(a0);
  if (sock == nullptr) {
    emulated = false;
    co_return 0;
  }
  switch (regs.orig_rax) {
    case SYS_bind:
    case SYS_setsockopt:
    case SYS_fcntl:
      co_return 0;
    case SYS_listen:
      sock->kind = SocketKind::Listener;
      co_return 0;
    case SYS_accept:
    case SYS_accept4:
      co_return co_await accept(static_cast<int>(a0));
    case SYS_read:
    case SYS_recvfrom:
      co_await cpu_.run(seconds(env_.cost.sys_recv));
      co_return read_socket(*sock, a1, a2);
    case SYS_write:
    case SYS_sendto:
      co_await cpu_.run(seconds(env_.cost.sys_send));
      co_return write_socket(*sock, a1, a2);
    case SYS_close:
      if (sock->kind == SocketKind::Connected) --open_connections_;
      sockets_.erase(static_cast<int>(a0));
      co_return 0;
    default:
      unsupported("a socket call other than bind/listen/accept/read/write/close");
      co_return -ENOSYS;
  }
}

BinaryService::Socket* BinaryService::socket(std::uint64_t fd) {
  if (fd < static_cast<std::uint64_t>(kFirstVirtualFd)) return nullptr;
  auto it = sockets_.find(static_cast<int>(fd));
  return it == sockets_.end() ? nullptr : &it->second;
}

Task<long> BinaryService::accept(int listener_fd) {
  if (sockets_.at(listener_fd).kind != SocketKind::Listener) co_return -EINVAL;
  while (backlog_.empty()) co_await acceptors_.park();

  const int fd = next_fd_++;
  Socket& accepted = sockets_[fd];
  accepted.kind = SocketKind::Connected;
  accepted.connection = std::move(backlog_.front());
  backlog_.pop_front();
  ++open_connections_;
  co_return fd;
}

long BinaryService::read_socket(Socket& sock, std::uint64_t buffer, std::size_t size) {
  if (sock.kind != SocketKind::Connected) return -ENOTCONN;
  Connection& c = sock.connection;
  // The whole request arrived with the connection, so a read never waits:
  // it returns what is left, and then end-of-stream.
  const std::size_t n = std::min(size, c.inbox.size() - c.consumed);
  if (n > 0) tracee_->write(buffer, c.inbox.data() + c.consumed, n);
  c.consumed += n;
  return static_cast<long>(n);
}

long BinaryService::write_socket(Socket& sock, std::uint64_t, std::size_t size) {
  if (sock.kind != SocketKind::Connected) return -ENOTCONN;
  Connection& c = sock.connection;
  c.written += size;
  // The reply is the request id, eight bytes. Its content is not checked;
  // its arrival is what the client is waiting for.
  if (c.written >= sizeof(std::uint64_t) && c.reply) {
    env_.sim.trace(name_, c.id);
    std::exchange(c.reply, nullptr)(Reply{});
  }
  return static_cast<long>(size);
}

long BinaryService::clock_gettime(std::uint64_t clock, std::uint64_t out) {
  Time now = env_.sim.now();
  if (clock == CLOCK_REALTIME || clock == CLOCK_REALTIME_COARSE) now += kEpochSeconds * kSecond;
  const timespec ts = to_timespec(now);
  tracee_->write(out, &ts, sizeof ts);
  return 0;
}

Task<long> BinaryService::sleep(std::uint64_t request, bool absolute) {
  timespec ts{};
  tracee_->read(request, &ts, sizeof ts);
  Duration length = ts.tv_sec * kSecond + ts.tv_nsec;
  if (absolute) length -= env_.sim.now();
  co_await env_.sim.sleep(length);
  co_return 0;
}

Task<long> BinaryService::futex(const user_regs_struct& regs) {
  const std::uint64_t address = regs.rdi;
  const int command = static_cast<int>(regs.rsi) & FUTEX_CMD_MASK;
  const auto value = static_cast<std::uint32_t>(regs.rdx);

  if (command == FUTEX_WAKE || command == FUTEX_WAKE_BITSET) {
    long woken = 0;
    auto queue = futexes_.find(address);
    while (queue != futexes_.end() && !queue->second.empty() && woken < static_cast<long>(value)) {
      // A waiter that already timed out is still in the queue; set()
      // returns false for it and it does not count as woken.
      woken += queue->second.front()->set(0);
      queue->second.pop_front();
    }
    co_return woken;
  }

  if (command == FUTEX_WAIT || command == FUTEX_WAIT_BITSET) {
    std::uint32_t current = 0;
    tracee_->read(address, &current, sizeof current);
    if (current != value) co_return -EAGAIN;

    auto waiter = std::make_shared<Completion<long>>(env_.sim);
    futexes_[address].push_back(waiter);
    if (regs.r10 != 0) {
      timespec ts{};
      tracee_->read(regs.r10, &ts, sizeof ts);
      Time deadline = ts.tv_sec * kSecond + ts.tv_nsec;
      // FUTEX_WAIT takes a duration; FUTEX_WAIT_BITSET takes a deadline,
      // on the wall clock if FUTEX_CLOCK_REALTIME is set.
      if (command == FUTEX_WAIT) {
        deadline += env_.sim.now();
      } else if (regs.rsi & FUTEX_CLOCK_REALTIME) {
        deadline -= kEpochSeconds * kSecond;
      }
      env_.sim.at(std::max(deadline, env_.sim.now()), [waiter] { waiter->set(-ETIMEDOUT); });
    }
    co_return co_await *waiter;
  }

  unsupported("a futex operation other than wait/wake");
  co_return -ENOSYS;
}

void BinaryService::thread_exited(pid_t tid) {
  auto address = clear_tid_address_.find(tid);
  if (address == clear_tid_address_.end()) return;
  auto queue = futexes_.find(address->second);
  if (queue != futexes_.end()) {
    for (const FutexWaiter& waiter : queue->second) waiter->set(0);
    futexes_.erase(queue);
  }
  clear_tid_address_.erase(address);
}

void BinaryService::unsupported(const char* what) {
  std::fprintf(stderr, "basin: %s uses %s, which binary mode does not virtualise yet\n", binary_.command.c_str(), what);
}

}  // namespace basin
