# Basin

Deterministic metastability testing.

Basin runs a distributed system inside a deterministic simulation, puts it
under load, hits it with a shock, removes the shock, and checks whether the
system comes back. If it does not, the failure replays exactly from a seed,
and Basin can rewind to the end of the shock and replay it with one mechanism
switched off at a time to show what is holding the system down.

```
$ basin oracle scenarios/retry_storm.toml
load: rho 0.70 of 1000 req/s = 700 req/s, seed 1
shock: load_spike x2 at t=40s for 30s
   t (s)   offered   goodput   retries   backlog  p99 (ms)
      40       695       694         0         8      50.3
      50      1384       161      3241     36384     503.3  <- shock
      60      1418         0      4255     83208       0.0  <- shock
      80       707         0      2333    149159       0.0
     ...
     240       698         0      2096    437525       0.0

run A (no shock):      healthy   goodput 1.00 of offered, 0.00 retries/request, p99 45 ms, steady
run B (after shock):   degraded  goodput 0.00 of offered, 3.01 retries/request, p99 0 ms, diverging

verdict: metastable
```

## What a metastable failure is

A system is in a metastable failure when the thing that broke it is gone and
it is still broken, because it is now keeping itself broken. Load is back to
normal, the slow disk is fast again, nothing has crashed, no assertion has
fired, every answer that does come back is correct, and goodput is zero.

Ordinary tests, fuzzers and deterministic simulators do not catch this, for
the same reason: in their world computation is free. Virtual time advances
on sleeps and timers, a handler that would burn 8 ms of CPU finishes
instantly, and so no amount of load can saturate anything. Without
saturation there is no queue, and without a queue none of these failures
exist.

## How Basin finds one

**CPU work costs virtual time.** Every tier has a fixed number of virtual
cores (`src/core/cpu.h`). A task has to hold a core for as long as its work
takes, and when there are more runnable tasks than cores the rest wait.
Overload is not scripted anywhere; it emerges. The scheduler is checked
against queueing theory: mean time in system for an M/M/c queue matches the
Erlang C formula to within 4% (`cpu_queueing_delay_matches_erlang_c`).

**The oracle compares two runs.** A single run at zero goodput might just be
overloaded. What identifies metastability is that the same system under the
same workload also has a healthy steady state. So the oracle
(`src/engine/oracle.h`) runs the workload twice from one seed: run A
undisturbed, run B with a shock that is completely undone afterwards. Healthy
A and stuck B means the state depends on history alone. The baseline traffic
is drawn from its own random stream, so the two runs see the same requests at
the same instants.

**The explainer forks the world.** At the moment the shock ends,
`basin explain` calls `fork()` once per candidate mechanism. Each child
changes one thing in its copy-on-write snapshot (retries off, queues bounded,
probes isolated, ...) and keeps running. Every child starts from the same
queues, the same in-flight requests and the same random streams, so a child
that recovers has identified part of the loop.

```
$ basin explain scenarios/gc_spiral.toml
  shed-expired         recovers in   4 s
  bounded-queues       improving, not healthy yet
  drop-backlog         recovers in   0 s
  longer-timeouts      stays degraded
  coalesce             stays degraded
  no-memory-pressure   recovers in  32 s

What sustains the failure (removing any one of these breaks the loop):
  - tiers spend CPU on requests whose caller has already given up  [shed-expired]
  - the backlog left behind by the shock (state, not behaviour)  [drop-backlog]
  - each queued request makes every request more expensive  [no-memory-pressure]
```

## Binary mode: a real program inside the simulation

The tier under test does not have to be a model. `toy/server.c` is an
ordinary threaded TCP server in C that knows nothing about Basin. With
`run.topology = "binary"` Basin starts it under ptrace and puts it in the
simulated world in place of the modelled tier:

```
$ basin fit-binary scenarios/server_retry_storm.toml --set run.topology=binary
binary.ns_per_progress = 20.9
$ basin oracle scenarios/server_retry_storm.toml --set run.topology=binary \
      --set binary.ns_per_progress=20.9
run A (no shock):      healthy   goodput 1.00 of offered, 0.00 retries/request, p99 99 ms, steady
run B (after shock):   degraded  goodput 0.00 of offered, 3.00 retries/request, p99 0 ms, diverging

verdict: metastable
```

Each thread of the program is one simulator task (`src/binary/`). It is
run until its next system call while a counter measures the work it did;
that work is charged to the tier's virtual cores; then the system call is
answered from the simulation. `clock_gettime` returns virtual time,
`nanosleep` is a simulator timer, futexes are parking lots, and
`accept`/`read`/`write` lead to the simulated clients. The vDSO is hidden
from the program at exec so that clock reads cannot bypass this. Only one
thread ever runs at a time, and the simulator decides which.

Because the program is just another tier, the oracle, the phase map and
the explainer work on it unchanged. The explainer cannot fork a traced
process, so in binary mode each counterfactual replays from the seed to
the end of the shock instead.

The progress counter is the important caveat. With hardware performance
counters Basin counts retired branches in user mode, which is a property of
the path the program took and therefore the same on every run. Where the
counter is not available (most VMs, WSL2) it falls back to the thread's
CPU time. Everything still works, and the results agree with the model,
but two runs of one seed are then no longer identical. **The branch-counter
path has not been run: the machine this was developed on has no PMU.**
`binary.progress = "branches"` forces it and fails clearly if it cannot.

What a program may use today: threads, mutexes and condition variables,
blocking sockets, clocks and sleeping. Not yet: poll/select/epoll, fork,
rdtsc. The request protocol is the toy one (`toy/server.c`); pointing
Basin at a different server means teaching `BinaryService` its wire
format.

## Build and run

Linux or WSL, a C++20 compiler (GCC 11+ or Clang 14+) and CMake. There are no
other dependencies.

```
cmake -S . -B build && cmake --build build -j
./build/tests/basin_tests            # 59 tests, two to three minutes

./build/basin oracle    scenarios/retry_storm.toml
./build/basin oracle    scenarios/retry_storm.toml --set client.retry_budget=0.1
./build/basin explain   scenarios/cache_stampede.toml
./build/basin calibrate scenarios/retry_storm.toml
./build/basin run       scenarios/gc_spiral.toml --seed 7 --trace events.log
```

Any setting in a scenario file can be overridden with `--set section.key=value`;
`basin config <scenario>` prints all of them. `--json FILE` writes the full
result, including the per-second time series.

The Python scripts need Python 3.10+ and matplotlib:

```
python3 tools/timeline.py    retry_storm     # goodput and backlog, run A vs run B
python3 tools/phase_map.py   retry_storm     # stability map + boundary by bisection
python3 tools/sensitivity.py retry_storm     # does the finding survive +/-30% on every cost?
python3 tools/calibrate.py   retry_storm --target 1450   # fit CPU cost to a real machine
python3 tools/compare_modes.py               # model vs real binary: same boundary?
```

`prototype/retry_storm.py` is the Phase 0 prototype: the whole idea in one file of
standard-library Python.

## The five patterns

Each scenario file describes the system, the shock, and why it gets stuck.
All five are metastable as shipped and stable with the mitigation; both
facts are tests.

| Scenario | Shock | What sustains it | Mitigations that work |
| --- | --- | --- | --- |
| `retry_storm` | 2x load for 30 s | Retries are the load; the frontend works on requests nobody is waiting for | Retry budget, deadline shedding, bounded queue |
| `cache_stampede` | Cache flush | Database answers arrive after the frontend stopped waiting, so nothing is ever cached | Request coalescing, bounded database queue |
| `gc_spiral` | Slow disk for 15 s | A long queue makes every request more expensive, which makes the queue longer | Bounded queue |
| `health_flapping` | One replica pauses for 10 s | Probes queue behind real work; overloaded replicas get restarted one after another | Probes that bypass the work queue |
| `connection_storm` | 10 s partition | Everyone reconnects at once; handshakes time out in the queue and are retried | Bounded accept queue, reconnect backoff |

## Things the simulator showed that the plan did not expect

**Backoff does not end a retry storm.** The blueprint's Phase 0 gate was
"the storm disappears with exponential backoff". It does not, and it should
not: clients are open loop, so new requests arrive at the same rate however
long old ones wait between attempts. Backoff delays the retries without
removing any. What ends the storm is something that removes work: a retry
budget or server-side shedding. This is pinned by a test
(`backoff_alone_does_not_end_a_retry_storm`).

**"Has it expired yet?" is the wrong shedding test.** Under overload a FIFO
queue hands out requests that are a moment from their deadline, and they
expire while being served. Shedding only works if the check leaves room for
the work, and the room has to be measured: with more workers than cores the
service time is several times the request's CPU cost.

**A shedder can starve itself.** If the service-time estimate ever exceeds
the callers' timeout, everything is shed, nothing is served, and the estimate
is never corrected. `basin explain` found this in Basin's own shedding code.
The fix is in `Service::worker`.

**Cheap "it is stuck" detectors lie.** Early versions stopped a run as soon
as the backlog looked divergent. That called health-check flapping
metastable when the replicas would have resynchronised a minute later, and
it called a connection storm with backoff metastable while its backlog was
still peaking before draining. Only a healthy steady state ends a run early
now; degraded runs are watched to the horizon, and one that is still
improving there is reported as `recovering`, not `metastable`.

## Layout

```
src/core/      the deterministic runtime
  sim.h          event loop, virtual clock, event log + hash
  task.h         coroutine task type; sync.h: parking lot, mutex, completion
  cpu.h          N virtual cores, time-sliced: where overload comes from
  network.h      per-link latency, jitter, bandwidth, backlog, partitions
  disk.h         device queue behind an LRU page cache; fsync
src/model/     the simulated system
  config.h       every setting, declared once
  service.h      a tier: queue + worker pool + queue policies
  tiers.h        frontend, cache, database, replica
  client.h       open-loop clients: timeouts, retries, budgets, connections
  balancer.h     health-checking load balancer
  shock.cpp      the shock injector
src/engine/    finding and explaining bugs
  metrics.h      per-second windows
  run.h          steady-state detection, when to stop
  oracle.h       the bistability oracle
  explain.h      counterfactual replay via fork()
  calibrate.h    saturation throughput
src/binary/    binary mode
  tracee.h       one program under ptrace, one thread at a time
  binary_service.h  a tier backed by that program: virtual clock, futexes, sockets
toy/server.c   the unmodified program binary mode is tested with
tools/         phase maps, sensitivity analysis, calibration, mode comparison, plots
scenarios/     the five patterns, plus one that runs as model or binary
tests/         runtime, model and end-to-end tests
prototype/     Phase 0, single-file Python
```

## Determinism rules

The same seed gives a byte-identical event log; the test suite checks that
100 times out of 100. That holds because of a few rules the code follows
everywhere:

- Events run in `(time, sequence number)` order. Time is integer nanoseconds.
- All randomness comes from `std::mt19937_64`, whose output the standard
  fixes, through hand-written distributions. The standard library's
  distributions differ between implementations and are not used.
- Each component draws from its own stream, derived from the seed and the
  component's name.
- No iteration over hash containers. They are used for lookup only.
- No wall-clock time, no threads, no addresses in any decision.

One caveat: exponential samples go through `std::log`, so two different libm
builds could in principle differ in the last bit. Runs are reproducible on
one binary, which is what replay needs.

## What the model is and is not

The system under test is written against Basin's runtime (the blueprint's
"library mode"). Costs are assumptions: CPU work is charged per work unit
(`cost.ns_per_unit`), system calls at a fixed price each, network and disk
by latency and bandwidth. Two things keep those assumptions honest:

- Load is always expressed as rho, a fraction of the system's measured
  saturation throughput. `tools/calibrate.py` scales the CPU cost until the
  simulated system saturates where a real one does.
- `tools/sensitivity.py` re-runs a finding with every cost perturbed by up
  to 30%, re-measuring capacity each time. A finding that does not survive
  is labelled model-sensitive.

Simplifications worth knowing about: a connection handshake is one request
with a large CPU cost rather than several round trips; memory pressure is a
cost multiplier on queue depth rather than a heap model; the load balancer
lives on the client side; a crashed tier's in-flight workers finish their
current request before going quiet.

## Status against the blueprint

| Phase | State |
| --- | --- |
| 0. Prototype | Done. Gate amended: backoff alone does not cure the storm (see above) |
| 1. Library-mode engine | Done. All four gate conditions are tests in `tests/scenario_test.cpp` |
| 2. Explainer + sensitivity | Explainer, sensitivity analysis and calibration are done. Porting ConsensusDB onto the runtime is not started |
| 3. Binary mode | Working for threaded, blocking-socket programs. Gate met with the CPU-time counter: the real server's stability boundary is within 4% of the model's (`tools/compare_modes.py`). The deterministic branch-counter path is written but has never run, for lack of a PMU. No seccomp filter yet (every system call stops the program), no poll/epoll, no fork |
| 4. Hunting real bugs | Not started. etcd, Redis and gRPC servers all need epoll and a protocol driver, which binary mode does not have yet |

One thing to know when using the CPU-time counter: it measures a busy
machine differently from an idle one. Running binary-mode oracles in
parallel moved the measured boundary by 15 to 18%; run in sequence, it
agrees with the model. `compare_modes.py` therefore runs one at a time by
default.

Differences from the blueprint's stack: the build has no third-party
dependencies (the config parser, histogram, JSON writer and test harness are
small and in-tree), and the scripts write CSV rather than DuckDB/Parquet.
The scheduler is round-robin by default; `cost.random_scheduling = true`
makes it draw the next task from the seed.
