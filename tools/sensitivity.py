#!/usr/bin/env python3
"""Check that a finding is a property of the system and not of the model.

The simulator's clock runs on assumed costs: nanoseconds per unit of work,
per system call, per network hop, per disk read. If a metastable verdict
only appears for one particular choice of those numbers, it says more
about the numbers than about the system. This script perturbs each cost
by up to +/-30%, one at a time and then all together at random, and runs
the oracle again each time.

Load is held at the same rho throughout: after every perturbation the
capacity is measured again, so "70% load" still means 70% of what the
perturbed system can do.

    python3 tools/sensitivity.py retry_storm
    python3 tools/sensitivity.py my_scenario.toml --seeds 5 --joint 16

A finding that survives every perturbation is reported as robust. Anything
else is labelled model-sensitive and should not be reported as a bug.
"""

import argparse
import multiprocessing
import random

import basin

COSTS = ["cost.ns_per_unit", "cost.sys_send", "cost.sys_recv", "cost.quantum",
         "network.latency", "network.jitter", "disk.read_latency", "disk.fsync_latency"]
STEPS = [0.7, 0.85, 1.15, 1.3]


def evaluate(job):
    scenario, label, overrides, seeds = job
    overrides = dict(overrides)
    overrides["load.capacity"] = basin.capacity(scenario, overrides)
    verdicts = [basin.oracle(scenario, {**overrides, "run.seed": seed})["verdict"] for seed in range(1, seeds + 1)]
    return label, overrides["load.capacity"], verdicts


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("scenario", help="pattern name or path to a scenario .toml")
    parser.add_argument("--set", action="append", default=[], metavar="section.key=value")
    parser.add_argument("--seeds", type=int, default=3)
    parser.add_argument("--joint", type=int, default=8, help="random all-at-once perturbations")
    parser.add_argument("--workers", type=int, default=None)
    args = parser.parse_args()

    base = dict(item.split("=", 1) for item in args.set)
    config = basin.oracle_config(args.scenario, base)
    nominal = {key: float(config[key]) for key in COSTS}

    variants = [("nominal", {})]
    for key in COSTS:
        for step in STEPS:
            variants.append((f"{key} x{step}", {key: nominal[key] * step}))
    rng = random.Random(0)  # fixed, so the joint draws are the same every time
    for i in range(args.joint):
        variants.append((f"joint #{i + 1}", {key: nominal[key] * rng.uniform(0.7, 1.3) for key in COSTS}))

    jobs = [(args.scenario, label, {**base, **overrides}, args.seeds) for label, overrides in variants]
    with multiprocessing.Pool(args.workers) as pool:
        results = pool.map(evaluate, jobs)

    print(f"{'perturbation':<30}{'capacity':>10}   verdicts over {args.seeds} seeds")
    survived = 0
    for label, capacity, verdicts in results:
        stuck = verdicts.count("metastable")
        survived += stuck == len(verdicts)
        summary = "metastable" if stuck == len(verdicts) else ", ".join(
            f"{verdicts.count(v)} {v}" for v in dict.fromkeys(verdicts))
        print(f"{label:<30}{capacity:>10.0f}   {summary}")

    nominal_verdicts = results[0][2]
    print()
    if nominal_verdicts.count("metastable") != len(nominal_verdicts):
        print("Not metastable at the nominal costs; there is no finding to test.")
    elif survived == len(results):
        print(f"ROBUST: metastable under all {len(results)} cost settings.")
    else:
        print(f"MODEL-SENSITIVE: metastable under {survived} of {len(results)} cost settings. "
              "Do not report this as a bug.")


if __name__ == "__main__":
    main()
