#!/usr/bin/env python3
"""Plot what the oracle saw: goodput and backlog over time for run A (no
shock) and run B (shock), from the same seed.

    python3 tools/timeline.py retry_storm
    python3 tools/timeline.py retry_storm --set client.retry_budget=0.1 -o fixed.png
"""

import argparse

import basin
from style import BLUE, GRID, INK_SECONDARY, ORANGE, plt


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("scenario", help="pattern name or path to a scenario .toml")
    parser.add_argument("--set", action="append", default=[], metavar="section.key=value")
    parser.add_argument("-o", "--output", help="image file (default: results/<scenario>_timeline.png)")
    args = parser.parse_args()

    overrides = dict(item.split("=", 1) for item in args.set)
    result = basin.oracle(args.scenario, overrides)
    config = result["config"]
    start = float(config["shock.start"])
    end = start + float(config["shock.duration"])
    rate = float(config["load.capacity"]) * float(config["load.rho"])

    figure, (top, bottom) = plt.subplots(2, 1, figsize=(9, 5.4), sharex=True, height_ratios=[3, 2])
    runs = (("baseline", "A: no shock", BLUE), ("shocked", "B: shock", ORANGE))
    for key, label, color in runs:
        windows = result[key]["windows"]
        top.plot(windows["end"], windows["good"], color=color, label=label)
        bottom.plot(windows["end"], windows["backlog"], color=color, label=label)

    for axis in (top, bottom):
        axis.axvspan(start, end, color=GRID, zorder=0)
        axis.grid(axis="y", linewidth=0.6)
        axis.set_ylim(bottom=0)
    top.axhline(rate, color=INK_SECONDARY, linewidth=0.8, linestyle=(0, (4, 3)))
    top.annotate("offered load", (top.get_xlim()[1], rate), xytext=(-4, 4), textcoords="offset points",
                 ha="right", color=INK_SECONDARY, fontsize=9)
    top.annotate("shock", (start, top.get_ylim()[1]), xytext=(4, -12), textcoords="offset points",
                 color=INK_SECONDARY, fontsize=9)

    name = basin.scenario_path(args.scenario).stem
    top.set_title(f"{name}: same workload, same seed, verdict {result['verdict']}")
    top.set_ylabel("goodput (req/s)")
    bottom.set_ylabel("requests in the system")
    bottom.set_xlabel("virtual time (s)")
    top.legend(loc="upper right", ncols=2)
    figure.tight_layout()

    output = args.output or basin.ROOT / "results" / f"{name}_timeline.png"
    basin.Path(output).parent.mkdir(parents=True, exist_ok=True)
    figure.savefig(output, dpi=160)
    print(f"verdict: {result['verdict']}\nwrote {output}")


if __name__ == "__main__":
    main()
