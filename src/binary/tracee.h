#pragma once

#include <sys/types.h>
#include <sys/user.h>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace basin {

// An unmodified Linux program running under ptrace, driven one thread at a
// time.
//
// The contract is small. run(tid) lets one thread execute until it is about
// to make a system call and reports how much work it did on the way. The
// caller then either lets the kernel perform the call (execute) or supplies
// the result itself (emulate). No two threads are ever running at once, so
// the order in which the caller resumes them is the schedule.
//
// "How much work" is the progress counter that binary-mode virtual time is
// built on. Retired conditional branches, read from the CPU's performance
// counters, depend only on the path the program took and so are the same
// on every run. Where the hardware counter is not available (most virtual
// machines, WSL2) the thread's CPU time is used instead. That keeps
// everything working, but two runs of the same seed then differ slightly.
class Tracee {
 public:
  enum class Progress {
    Auto,      // branches if the hardware offers them, otherwise CPU time
    Branches,  // retired branches, user mode only: deterministic
    CpuTime,   // nanoseconds of CPU time: works everywhere, not deterministic
  };

  struct Stop {
    bool exited = false;         // the thread is gone; regs are meaningless
    std::uint64_t progress = 0;  // work done since this thread's previous stop
    user_regs_struct regs{};     // registers at syscall entry
  };

  struct Outcome {
    bool exited = false;
    long result = 0;
    std::vector<pid_t> new_threads;  // threads this call created, stopped
  };

  // Starts `argv` stopped before its first instruction. Throws
  // std::runtime_error if the program cannot be traced.
  Tracee(const std::vector<std::string>& argv, Progress progress);
  ~Tracee();
  Tracee(const Tracee&) = delete;
  Tracee& operator=(const Tracee&) = delete;

  pid_t pid() const { return pid_; }
  Progress progress_source() const { return progress_; }

  // Resumes `tid` until its next system call entry, or its exit.
  Stop run(pid_t tid);

  // Lets the kernel carry out the call `tid` is stopped at.
  Outcome execute(pid_t tid);

  // Cancels the call `tid` is stopped at and makes it return `result`.
  void emulate(pid_t tid, long result);

  // The tracee's memory. Both throw if the range is not accessible.
  void read(std::uint64_t address, void* out, std::size_t size) const;
  void write(std::uint64_t address, const void* data, std::size_t size);

 private:
  struct Thread {
    int counter_fd = -1;
    std::uint64_t counted = 0;  // counter value at the previous stop
    int pending_signal = 0;     // to deliver on the next resume
  };

  void adopt(pid_t tid);
  int resume_and_wait(pid_t tid);  // returns the wait status
  std::uint64_t progress_since_last_stop(pid_t tid);
  void hide_vdso(pid_t tid);

  pid_t pid_ = -1;
  Progress progress_;
  std::map<pid_t, Thread> threads_;
};

}  // namespace basin
