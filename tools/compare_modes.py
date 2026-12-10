#!/usr/bin/env python3
"""The Phase 3 gate: does a real program draw the same stability map as
the model of it?

One scenario is run two ways. In library mode the tier is Basin's model.
In binary mode it is toy/server.c, an ordinary program, executing for real
under ptrace with virtual time. For several shock durations the load at
which the system starts getting stuck is found by bisection in each mode,
and the two boundaries are compared.

    python3 tools/compare_modes.py
    python3 tools/compare_modes.py --durations 5 15 30 --seeds 3

Agreement within 10% is the evidence that the capacity model is
calibrated: the model predicts where a real binary tips over.
"""

import argparse
import multiprocessing

import basin

SCENARIO = "server_retry_storm"
LOW, HIGH, TOLERANCE = 0.3, 0.9, 0.03


def mostly_stuck(overrides, rho, seeds):
    stuck = sum(basin.oracle(SCENARIO, {**overrides, "load.rho": rho, "run.seed": seed})["verdict"] == "metastable"
                for seed in range(1, seeds + 1))
    return stuck * 2 > seeds


def boundary(job):
    """Load at which most seeds start getting stuck, or None if the system
    is stable (or stuck) across the whole range."""
    overrides, seeds = job
    if mostly_stuck(overrides, LOW, seeds) or not mostly_stuck(overrides, HIGH, seeds):
        return None
    low, high = LOW, HIGH
    while high - low > TOLERANCE:
        middle = (low + high) / 2
        if mostly_stuck(overrides, middle, seeds):
            high = middle
        else:
            low = middle
    return (low + high) / 2


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--durations", type=float, nargs="+", default=[5, 15])
    parser.add_argument("--seeds", type=int, default=1)
    parser.add_argument("--workers", type=int, default=1,
                        help="parallel runs. Keep at 1 unless binary mode is counting branches: the "
                             "CPU-time fallback measures a busy machine differently from an idle one, "
                             "and the fitted cost is only valid under the load it was fitted at")
    args = parser.parse_args()

    cost = basin.fit_binary(SCENARIO)
    print(f"binary.ns_per_progress fitted to {cost:.4g}")
    modes = {"library": {"run.topology": "single"},
             "binary": {"run.topology": "binary", "binary.ns_per_progress": cost}}
    jobs = [({**overrides, "shock.duration": d}, args.seeds) for overrides in modes.values() for d in args.durations]
    with multiprocessing.Pool(args.workers) as pool:
        found = pool.map(boundary, jobs)
    library, binary = found[:len(args.durations)], found[len(args.durations):]

    print(f"\n{'shock duration (s)':<20}{'library':>10}{'binary':>10}{'difference':>12}")
    passed = True
    for duration, a, b in zip(args.durations, library, binary):
        if a is None or b is None:
            passed &= a is None and b is None
            print(f"{duration:<20g}{str(a):>10}{str(b):>10}{'':>12}")
            continue
        difference = b / a - 1
        passed &= abs(difference) <= 0.10
        print(f"{duration:<20g}{a:>10.2f}{b:>10.2f}{difference:>+12.1%}")
    print("\nGATE PASSED: boundaries agree within 10%." if passed
          else "\nGATE FAILED: the model and the binary disagree by more than 10%.")
    raise SystemExit(0 if passed else 1)


if __name__ == "__main__":
    main()
