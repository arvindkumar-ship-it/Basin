#include "binary/tracee.h"

#include <elf.h>
#include <linux/perf_event.h>
#include <signal.h>
#include <sys/personality.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <system_error>

#if !defined(__linux__) || !defined(__x86_64__)
#error "binary mode reads system call arguments from x86-64 registers; Linux x86_64 only"
#endif

namespace basin {
namespace {

[[noreturn]] void fail(const char* what) { throw std::system_error(errno, std::generic_category(), what); }

int open_counter(pid_t tid, Tracee::Progress source) {
  perf_event_attr attr{};
  attr.size = sizeof attr;
  if (source == Tracee::Progress::Branches) {
    attr.type = PERF_TYPE_HARDWARE;
    attr.config = PERF_COUNT_HW_BRANCH_INSTRUCTIONS;
    // Kernel-mode branches depend on interrupts and other tenants of the
    // machine. Only what the program itself executed may count.
    attr.exclude_kernel = 1;
    attr.exclude_hv = 1;
  } else {
    attr.type = PERF_TYPE_SOFTWARE;
    attr.config = PERF_COUNT_SW_TASK_CLOCK;
  }
  return static_cast<int>(syscall(SYS_perf_event_open, &attr, tid, -1, -1, 0));
}

bool is_syscall_stop(int status) { return WIFSTOPPED(status) && WSTOPSIG(status) == (SIGTRAP | 0x80); }
int ptrace_event(int status) { return status >> 16; }

}  // namespace

Tracee::Tracee(const std::vector<std::string>& argv, Progress progress) : progress_(progress) {
  std::vector<char*> args;
  for (const std::string& arg : argv) args.push_back(const_cast<char*>(arg.c_str()));
  args.push_back(nullptr);

  pid_ = fork();
  if (pid_ < 0) fail("fork");
  if (pid_ == 0) {
    // Same addresses on every run: pointer values end up in hash tables,
    // allocation patterns and, eventually, in the branch count.
    personality(ADDR_NO_RANDOMIZE);
    ptrace(PTRACE_TRACEME, 0, nullptr, nullptr);
    raise(SIGSTOP);
    execvp(args[0], args.data());
    _exit(127);
  }

  int status = 0;
  if (waitpid(pid_, &status, 0) < 0 || !WIFSTOPPED(status)) {
    throw std::runtime_error("could not start '" + argv[0] + "' under ptrace");
  }
  const long options = PTRACE_O_TRACESYSGOOD | PTRACE_O_TRACECLONE | PTRACE_O_TRACEEXEC | PTRACE_O_TRACEEXIT |
                       PTRACE_O_EXITKILL;
  if (ptrace(PTRACE_SETOPTIONS, pid_, nullptr, options) != 0) fail("ptrace(PTRACE_SETOPTIONS)");

  if (progress_ == Progress::Auto) {
    const int probe = open_counter(pid_, Progress::Branches);
    progress_ = probe >= 0 ? Progress::Branches : Progress::CpuTime;
    if (probe >= 0) close(probe);
  }
  adopt(pid_);
}

Tracee::~Tracee() {
  for (auto& [tid, thread] : threads_) {
    if (thread.counter_fd >= 0) close(thread.counter_fd);
  }
  if (pid_ <= 0) return;
  kill(pid_, SIGKILL);
  for (auto& [tid, thread] : threads_) {
    while (waitpid(tid, nullptr, __WALL) < 0 && errno == EINTR) {
    }
  }
}

void Tracee::adopt(pid_t tid) {
  Thread thread;
  thread.counter_fd = open_counter(tid, progress_);
  if (thread.counter_fd < 0) {
    throw std::runtime_error(progress_ == Progress::Branches
                                 ? "hardware branch counter unavailable; set binary.progress = \"cputime\""
                                 : "perf task clock unavailable; check /proc/sys/kernel/perf_event_paranoid");
  }
  threads_[tid] = thread;
}

int Tracee::resume_and_wait(pid_t tid) {
  Thread& thread = threads_.at(tid);
  if (ptrace(PTRACE_SYSCALL, tid, nullptr, thread.pending_signal) != 0) {
    if (errno == ESRCH) return 0;  // killed by another thread's exit_group: report as a clean exit
    fail("ptrace(PTRACE_SYSCALL)");
  }
  thread.pending_signal = 0;
  int status = 0;
  while (waitpid(tid, &status, __WALL) < 0) {
    if (errno != EINTR) return 0;
  }
  return status;
}

std::uint64_t Tracee::progress_since_last_stop(pid_t tid) {
  Thread& thread = threads_.at(tid);
  std::uint64_t now = 0;
  if (::read(thread.counter_fd, &now, sizeof now) != sizeof now) return 0;
  const std::uint64_t delta = now - thread.counted;
  thread.counted = now;
  return delta;
}

Tracee::Stop Tracee::run(pid_t tid) {
  for (;;) {
    const int status = resume_and_wait(tid);
    Stop stop;
    stop.progress = progress_since_last_stop(tid);
    if (!WIFSTOPPED(status)) {
      stop.exited = true;
      return stop;
    }
    if (is_syscall_stop(status)) {
      if (ptrace(PTRACE_GETREGS, tid, nullptr, &stop.regs) != 0) fail("ptrace(PTRACE_GETREGS)");
      return stop;
    }
    if (ptrace_event(status) != 0) continue;  // exit notification: the next wait reports the exit
    // An ordinary signal on its way to the thread. Hand it over on resume.
    threads_.at(tid).pending_signal = WSTOPSIG(status);
  }
}

Tracee::Outcome Tracee::execute(pid_t tid) {
  Outcome outcome;
  for (;;) {
    const int status = resume_and_wait(tid);
    if (!WIFSTOPPED(status)) {
      outcome.exited = true;
      return outcome;
    }
    if (is_syscall_stop(status)) {
      user_regs_struct regs{};
      if (ptrace(PTRACE_GETREGS, tid, nullptr, &regs) != 0) fail("ptrace(PTRACE_GETREGS)");
      outcome.result = static_cast<long>(regs.rax);
      return outcome;
    }
    switch (ptrace_event(status)) {
      case PTRACE_EVENT_CLONE: {
        unsigned long child = 0;
        ptrace(PTRACE_GETEVENTMSG, tid, nullptr, &child);
        // The new thread is born stopped. Collect that stop now so its
        // first run() starts from a known state.
        int child_status = 0;
        while (waitpid(static_cast<pid_t>(child), &child_status, __WALL) < 0 && errno == EINTR) {
        }
        adopt(static_cast<pid_t>(child));
        outcome.new_threads.push_back(static_cast<pid_t>(child));
        break;
      }
      case PTRACE_EVENT_EXEC:
        hide_vdso(tid);
        break;
      case PTRACE_EVENT_EXIT:
        break;
      default:
        threads_.at(tid).pending_signal = WSTOPSIG(status);
    }
  }
}

void Tracee::emulate(pid_t tid, long result) {
  user_regs_struct regs{};
  if (ptrace(PTRACE_GETREGS, tid, nullptr, &regs) != 0) fail("ptrace(PTRACE_GETREGS)");
  regs.orig_rax = static_cast<unsigned long long>(-1);  // no such call: the kernel skips it
  if (ptrace(PTRACE_SETREGS, tid, nullptr, &regs) != 0) fail("ptrace(PTRACE_SETREGS)");

  const int status = resume_and_wait(tid);
  if (!is_syscall_stop(status)) return;  // the process died underneath us
  if (ptrace(PTRACE_GETREGS, tid, nullptr, &regs) != 0) fail("ptrace(PTRACE_GETREGS)");
  regs.rax = static_cast<unsigned long long>(result);
  if (ptrace(PTRACE_SETREGS, tid, nullptr, &regs) != 0) fail("ptrace(PTRACE_SETREGS)");
}

void Tracee::read(std::uint64_t address, void* out, std::size_t size) const {
  iovec local{out, size};
  iovec remote{reinterpret_cast<void*>(address), size};
  if (process_vm_readv(pid_, &local, 1, &remote, 1, 0) != static_cast<ssize_t>(size)) fail("reading tracee memory");
}

void Tracee::write(std::uint64_t address, const void* data, std::size_t size) {
  iovec local{const_cast<void*>(data), size};
  iovec remote{reinterpret_cast<void*>(address), size};
  if (process_vm_writev(pid_, &local, 1, &remote, 1, 0) != static_cast<ssize_t>(size)) fail("writing tracee memory");
}

// The vDSO lets a program read the clock without entering the kernel,
// which means without us seeing it. The dynamic loader finds the vDSO
// through one entry in the auxiliary vector on the initial stack; blank
// that entry out and libc falls back to real system calls, which are
// intercepted like any other.
void Tracee::hide_vdso(pid_t tid) {
  user_regs_struct regs{};
  if (ptrace(PTRACE_GETREGS, tid, nullptr, &regs) != 0) fail("ptrace(PTRACE_GETREGS)");

  // Initial stack: argc, argv[], NULL, envp[], NULL, then (type, value) pairs.
  std::uint64_t cursor = regs.rsp;
  std::uint64_t argc = 0;
  read(cursor, &argc, sizeof argc);
  cursor += 8 * (argc + 2);
  for (std::uint64_t entry = 1; entry != 0; cursor += 8) read(cursor, &entry, sizeof entry);

  for (;; cursor += 16) {
    std::uint64_t type = 0;
    read(cursor, &type, sizeof type);
    if (type == AT_NULL) return;
    if (type == AT_SYSINFO_EHDR) {
      const std::uint64_t ignore = AT_IGNORE;
      write(cursor, &ignore, sizeof ignore);
      return;
    }
  }
}

}  // namespace basin
