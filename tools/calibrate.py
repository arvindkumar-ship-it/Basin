#!/usr/bin/env python3
"""Fit the simulator's CPU cost to a real machine.

Measure the saturation throughput of the real system with a benchmark, then:

    python3 tools/calibrate.py retry_storm --target 1450
    python3 tools/calibrate.py server_retry_storm --set run.topology=binary \\
        --key binary.ns_per_progress --target 250

The script scales cost.ns_per_unit until the simulated system saturates at
the same rate, and prints the two lines to put in the scenario file. From
then on loads are quoted as rho, a fraction of that capacity, which means
the same thing in the simulator and on the machine.
"""

import argparse

import basin


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("scenario")
    parser.add_argument("--target", type=float, required=True, help="measured saturation throughput, req/s")
    parser.add_argument("--tolerance", type=float, default=0.01)
    parser.add_argument("--key", default="cost.ns_per_unit",
                        help="the cost to fit; binary mode uses binary.ns_per_progress")
    parser.add_argument("--set", action="append", default=[], metavar="section.key=value")
    args = parser.parse_args()

    base = dict(item.split("=", 1) for item in args.set)
    cost, capacity = fit(args.scenario, args.key, args.target, args.tolerance, base, verbose=True)
    section, name = args.key.split(".")
    print(f"\n[{section}]\n{name} = {cost:.6g}\n\n[load]\ncapacity = {capacity:.0f}")


def fit(scenario, key, target, tolerance=0.01, base=None, verbose=False):
    """Scales the cost `key` until the scenario saturates at `target` req/s.
    Returns (cost, measured capacity)."""
    base = base or {}
    cost = float(basin.oracle_config(scenario, base)[key])
    for step in range(1, 9):
        measured = basin.capacity(scenario, {**base, key: cost, "load.capacity": target})
        error = measured / target - 1
        if verbose:
            print(f"  step {step}: {key} = {cost:.6g} -> {measured:.0f} req/s ({error:+.1%})")
        if abs(error) <= tolerance:
            return cost, measured
        # Throughput is inversely proportional to CPU cost as long as the
        # CPU is the bottleneck, so one proportional step nearly lands it.
        cost *= measured / target
    raise SystemExit("did not converge: the bottleneck is probably not CPU (disk or network latency?)")


if __name__ == "__main__":
    main()
