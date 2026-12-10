#!/usr/bin/env python3
"""Phase 0 prototype: the smallest simulator that shows a metastable retry storm.

One server (a worker pool in front of a FIFO queue), open-loop Poisson clients
that time out and retry, and a virtual clock that only moves when the event
queue says so. The whole point is the A/B comparison at the bottom: the same
workload and the same seed, once without a shock and once with a 30 s load
spike. If run A is healthy and run B is still broken long after the spike is
gone, the system has two steady states at one load -- that is the bug.

    python3 retry_storm.py                    # the storm
    python3 retry_storm.py --backoff exp      # backoff alone: still stuck
    python3 retry_storm.py --retry-budget 0.1 # recovers
    python3 retry_storm.py --shed             # recovers
    python3 retry_storm.py --map              # small rho x shock-duration map

Note what backoff does not do. Clients are open loop, so new requests keep
arriving at the same rate no matter how long the old ones wait between
attempts. Backoff spreads the retries out in time but every request still
makes all of its attempts, and the long-run attempt rate stays at
(1 + retries) x lambda. The storm only ends when something removes work:
a retry budget on the client or deadline-based shedding on the server.

Standard library only. The real engine lives in ../src.
"""

import argparse
import heapq
import random
from collections import deque
from dataclasses import dataclass


@dataclass
class Config:
    rho: float = 0.7             # offered load as a fraction of capacity
    workers: int = 8
    service_time: float = 0.008  # seconds of work per request
    timeout: float = 0.5
    max_retries: int = 3
    backoff: str = "none"        # none | exp
    backoff_base: float = 0.2
    retry_budget: float = 0.0    # retries allowed per request; 0 = unlimited
    shed_expired: bool = False   # server drops requests that cannot make their deadline
    shock_factor: float = 2.0    # arrival rate multiplier during the shock
    shock_start: float = 30.0
    shock_duration: float = 30.0
    horizon: float = 180.0
    seed: int = 1

    @property
    def capacity(self) -> float:
        return self.workers / self.service_time


class Sim:
    """Event loop. Ties at equal time break on insertion order, never on
    object identity, so a seed always replays the same run."""

    def __init__(self):
        self.now = 0.0
        self._heap = []
        self._seq = 0

    def at(self, when, fn, *args):
        self._seq += 1
        heapq.heappush(self._heap, (when, self._seq, fn, args))

    def after(self, delay, fn, *args):
        self.at(self.now + delay, fn, *args)

    def run(self, until):
        while self._heap and self._heap[0][0] <= until:
            self.now, _, fn, args = heapq.heappop(self._heap)
            fn(*args)
        self.now = until


class Run:
    def __init__(self, cfg: Config, shock: bool):
        self.cfg = cfg
        self.shock = shock
        self.sim = Sim()
        # Separate streams: retries must not shift the arrival sequence,
        # otherwise run A and run B would see different workloads.
        self.arrivals = random.Random(cfg.seed)
        self.jitter = random.Random(cfg.seed ^ 0x9E3779B97F4A7C15)
        self.queue = deque()
        self.idle_workers = cfg.workers
        self.deadline = {}       # attempt -> when its client stops waiting
        self.next_attempt = 0
        self.retry_tokens = 0.0
        seconds = int(cfg.horizon)
        self.offered = [0] * seconds
        self.good = [0] * seconds
        self.retries = [0] * seconds
        self.depth = [0] * seconds

    # -- workload ---------------------------------------------------------
    def rate(self):
        cfg = self.cfg
        in_shock = cfg.shock_start <= self.sim.now < cfg.shock_start + cfg.shock_duration
        boost = cfg.shock_factor if self.shock and in_shock else 1.0
        return cfg.rho * cfg.capacity * boost

    def arrive(self):
        self.count(self.offered)
        if self.cfg.retry_budget:
            # Token bucket: each request earns a fraction of a retry. The cap
            # keeps a long quiet period from banking an unbounded burst.
            self.retry_tokens = min(self.retry_tokens + self.cfg.retry_budget, 100.0)
        self.send(retries_left=self.cfg.max_retries, failures=0)
        # Open loop: the next arrival never waits for this one's answer.
        self.sim.after(self.arrivals.expovariate(self.rate()), self.arrive)

    def send(self, retries_left, failures):
        self.next_attempt += 1
        attempt = self.next_attempt
        self.deadline[attempt] = self.sim.now + self.cfg.timeout
        self.queue.append(attempt)
        self.dispatch()
        self.sim.after(self.cfg.timeout, self.on_timeout, attempt, retries_left, failures)

    def on_timeout(self, attempt, retries_left, failures):
        if self.deadline.pop(attempt, None) is None:
            return                      # answered in time
        if retries_left == 0:
            return
        if self.cfg.retry_budget:
            if self.retry_tokens < 1.0:
                return
            self.retry_tokens -= 1.0
        self.count(self.retries)
        delay = 0.0
        if self.cfg.backoff == "exp":
            ceiling = self.cfg.backoff_base * 2 ** failures
            delay = self.jitter.uniform(0, ceiling)   # full jitter
        self.sim.after(delay, self.send, retries_left - 1, failures + 1)

    # -- server -----------------------------------------------------------
    def dispatch(self):
        while self.idle_workers and self.queue:
            attempt = self.queue.popleft()
            if self.cfg.shed_expired and not self.can_finish_in_time(attempt):
                continue
            self.idle_workers -= 1
            self.sim.after(self.cfg.service_time, self.finish, attempt)

    def can_finish_in_time(self, attempt):
        # Checking "has it expired yet" is not enough. A FIFO queue under
        # overload hands out requests that are a hair away from their
        # deadline, and they expire while being served. The check has to
        # leave room for the work itself.
        deadline = self.deadline.get(attempt)
        return deadline is not None and self.sim.now + self.cfg.service_time <= deadline

    def finish(self, attempt):
        # The server cannot tell that a client gave up, so it does the work
        # anyway. Under overload this wasted work is what keeps the storm
        # alive after the trigger is gone.
        self.idle_workers += 1
        if self.deadline.pop(attempt, None) is not None:
            self.count(self.good)
        self.dispatch()

    # -- bookkeeping ------------------------------------------------------
    def count(self, series):
        second = int(self.sim.now)
        if second < len(series):
            series[second] += 1

    def sample_depth(self):
        self.depth[min(int(self.sim.now), len(self.depth) - 1)] = len(self.queue)
        self.sim.after(1.0, self.sample_depth)

    def execute(self):
        self.sim.at(0.0, self.arrive)
        self.sim.at(0.5, self.sample_depth)
        self.sim.run(self.cfg.horizon)
        return self


def steady_state(run: Run, last=30):
    """Mean goodput ratio and retry rate over the final `last` seconds."""
    offered = sum(run.offered[-last:]) or 1
    return sum(run.good[-last:]) / offered, sum(run.retries[-last:]) / offered


def healthy(goodput_ratio, retry_rate):
    return goodput_ratio >= 0.9 and retry_rate <= 0.05


def bistability_check(cfg: Config):
    a = Run(cfg, shock=False).execute()
    b = Run(cfg, shock=True).execute()
    state_a, state_b = steady_state(a), steady_state(b)
    if not healthy(*state_a):
        verdict = "overloaded"      # broken even without a shock: not our bug
    elif healthy(*state_b):
        verdict = "stable"
    else:
        verdict = "METASTABLE"
    return verdict, a, b


def sparkline(values, top):
    bars = " .:-=+*#%@"
    return "".join(bars[min(len(bars) - 1, int(v / top * (len(bars) - 1)))] if top else " "
                   for v in values)


def report(cfg: Config):
    verdict, a, b = bistability_check(cfg)
    lam = cfg.rho * cfg.capacity
    print(f"capacity {cfg.capacity:.0f} req/s, offered {lam:.0f} req/s (rho={cfg.rho}), "
          f"timeout {cfg.timeout}s, retries {cfg.max_retries}, backoff {cfg.backoff}, "
          f"retry budget {cfg.retry_budget or 'off'}, shedding {'on' if cfg.shed_expired else 'off'}")
    print(f"shock: {cfg.shock_factor}x load for {cfg.shock_duration:.0f}s at t={cfg.shock_start:.0f}s\n")
    step = 3
    for name, run in (("A (no shock)", a), ("B (shock)   ", b)):
        good = [sum(run.good[i:i + step]) / step for i in range(0, len(run.good), step)]
        print(f"goodput {name} |{sparkline(good, lam)}|")
    depth = [max(b.depth[i:i + step]) for i in range(0, len(b.depth), step)]
    print(f"queue   B (shock)    |{sparkline(depth, max(depth) or 1)}|  peak {max(depth)}")
    for name, run in (("A", a), ("B", b)):
        ratio, retry = steady_state(run)
        print(f"steady state {name}: goodput/offered = {ratio:.2f}, retries/request = {retry:.2f}")
    print(f"\nverdict: {verdict}")
    return verdict


def phase_map(cfg: Config):
    rhos = [0.3, 0.5, 0.6, 0.7, 0.8, 0.9]
    durations = [5, 15, 30, 60]
    print("rows: rho, columns: shock duration (s).  M = metastable, . = stable, x = overloaded\n")
    print("  rho  " + "".join(f"{d:>5}" for d in durations))
    for rho in rhos:
        cells = []
        for duration in durations:
            point = Config(**{**cfg.__dict__, "rho": rho, "shock_duration": duration})
            verdict, _, _ = bistability_check(point)
            cells.append({"METASTABLE": "M", "stable": ".", "overloaded": "x"}[verdict])
        print(f"  {rho:<4} " + "".join(f"{c:>5}" for c in cells))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--rho", type=float, default=0.7)
    parser.add_argument("--backoff", choices=["none", "exp"], default="none")
    parser.add_argument("--retries", type=int, default=3)
    parser.add_argument("--retry-budget", type=float, default=0.0,
                        help="retries allowed per request, e.g. 0.1")
    parser.add_argument("--shed", action="store_true",
                        help="server drops requests it cannot answer before the client's deadline")
    parser.add_argument("--shock-duration", type=float, default=30.0)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--map", action="store_true", help="print a rho x duration phase map")
    args = parser.parse_args()
    cfg = Config(rho=args.rho, backoff=args.backoff, max_retries=args.retries,
                 retry_budget=args.retry_budget, shed_expired=args.shed,
                 shock_duration=args.shock_duration, seed=args.seed)
    if args.map:
        phase_map(cfg)
    else:
        report(cfg)


if __name__ == "__main__":
    main()
