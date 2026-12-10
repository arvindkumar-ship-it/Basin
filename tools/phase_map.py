#!/usr/bin/env python3
"""Draw the stability map of a failure pattern.

For every point of a grid (load on one axis, a property of the shock or of
the system on the other) the oracle is run over several seeds. A cell shows
how many of those seeds ended up stuck. The map is drawn twice, for the
system as shipped and with its mitigation, and the load at which each row
flips from stable to metastable is then pinned down by bisection.

    python3 tools/phase_map.py retry_storm
    python3 tools/phase_map.py gc_spiral --seeds 3 --workers 8
    python3 tools/phase_map.py retry_storm --set shock.magnitude=3
"""

import argparse
import csv
from collections import Counter

import basin
from style import INK, NEUTRAL, STUCK, SURFACE, plt

BISECTION_TOLERANCE = 0.02
BELOW_GRID = "below grid"


def run_cells(pattern, cells, base, seeds, workers, label):
    """cells: list of (variant overrides, y, rho). Returns one Counter of
    verdicts per cell."""
    jobs = []
    for variant, y, rho in cells:
        for seed in range(1, seeds + 1):
            jobs.append((pattern.scenario, {**base, **variant, pattern.y_key: y, "load.rho": rho, "run.seed": seed}))
    verdicts = basin.verdicts(jobs, workers, label)
    return [Counter(verdicts[i * seeds:(i + 1) * seeds]) for i in range(len(cells))]


def mostly_stuck(counts: Counter) -> bool:
    return counts["metastable"] * 2 > sum(counts.values())


def find_boundaries(pattern, variant, grid, base, seeds, workers):
    """For each row, the load at which most seeds start getting stuck.
    None means the row never flips on this grid; BELOW_GRID means it is
    already stuck at the lowest load tried. All rows are bisected together
    so each round of the search is one parallel batch."""
    brackets = {}
    below = set()
    for y in pattern.y_values:
        row = [mostly_stuck(grid[(y, rho)]) for rho in pattern.x_values]
        if row[0]:
            below.add(y)
            continue
        for i in range(1, len(row)):
            if row[i] and not row[i - 1]:
                brackets[y] = [pattern.x_values[i - 1], pattern.x_values[i]]
                break

    while True:
        open_rows = [y for y, (low, high) in brackets.items() if high - low > BISECTION_TOLERANCE]
        if not open_rows:
            break
        middles = {y: round(sum(brackets[y]) / 2, 4) for y in open_rows}
        counts = run_cells(pattern, [(variant, y, middles[y]) for y in open_rows], base, seeds, workers, "  bisecting")
        for y, count in zip(open_rows, counts):
            brackets[y][1 if mostly_stuck(count) else 0] = middles[y]
    found = {y: sum(brackets[y]) / 2 if y in brackets else None for y in pattern.y_values}
    return {y: BELOW_GRID if y in below else found[y] for y in pattern.y_values}


def column_position(x_values, rho):
    """Where a load value falls on the heatmap's evenly spaced columns."""
    for i in range(1, len(x_values)):
        if rho <= x_values[i]:
            return i - 1 + (rho - x_values[i - 1]) / (x_values[i] - x_values[i - 1]) + 0.5
    return len(x_values) - 0.5


def draw(pattern, variants, grids, boundaries, seeds, output):
    figure, axes = plt.subplots(1, len(variants), figsize=(5.2 * len(variants), 0.62 * len(pattern.y_values) + 2.2),
                                sharey=True, squeeze=False)
    for axis, (label, _), grid, boundary in zip(axes[0], variants, grids, boundaries):
        for row, y in enumerate(pattern.y_values):
            for column, rho in enumerate(pattern.x_values):
                counts = grid[(y, rho)]
                overloaded = counts["overloaded"] * 2 > seeds
                share = counts["metastable"] / seeds
                color = NEUTRAL if overloaded else STUCK(share)
                axis.add_patch(plt.Rectangle((column, row), 1, 1, facecolor=color, edgecolor=SURFACE, linewidth=2))
                text = "over" if overloaded else f"{counts['metastable']}/{seeds}"
                axis.text(column + 0.5, row + 0.5, text, ha="center", va="center", fontsize=9,
                          color=SURFACE if share > 0.5 and not overloaded else INK)
            if isinstance(boundary[y], float):
                x = column_position(pattern.x_values, boundary[y])
                span = [row + 0.07, row + 0.27]  # below the cell's label
                axis.plot([x, x], span, color=SURFACE, linewidth=5, solid_capstyle="round")
                axis.plot([x, x], span, color=INK, linewidth=2, solid_capstyle="round")
        axis.set_xlim(0, len(pattern.x_values))
        axis.set_ylim(0, len(pattern.y_values))
        axis.set_xticks([i + 0.5 for i in range(len(pattern.x_values))], [str(x) for x in pattern.x_values])
        axis.set_yticks([i + 0.5 for i in range(len(pattern.y_values))], [str(y) for y in pattern.y_values])
        axis.tick_params(length=0)
        for spine in axis.spines.values():
            spine.set_visible(False)
        axis.set_title(label)
        axis.set_xlabel("load (rho = offered rate / capacity)")
    axes[0][0].set_ylabel(pattern.y_label)
    figure.suptitle(f"{pattern.title}: seeds stuck after the shock, out of {seeds}", x=0.01, ha="left",
                    fontweight="bold")
    figure.text(0.01, 0.01, "tick: load at which most seeds get stuck (bisection)    "
                            "over: overloaded even without a shock", fontsize=8.5, color="#52514e")
    figure.tight_layout(rect=(0, 0.04, 1, 0.97))
    figure.savefig(output, dpi=160)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("pattern", choices=sorted(basin.PATTERNS))
    parser.add_argument("--seeds", type=int, default=5)
    parser.add_argument("--workers", type=int, default=None, help="parallel runs (default: all cores)")
    parser.add_argument("--set", action="append", default=[], metavar="section.key=value",
                        help="extra setting applied to every run")
    parser.add_argument("--no-bisect", action="store_true", help="grid only, skip the boundary search")
    parser.add_argument("--out", default=str(basin.ROOT / "results"))
    args = parser.parse_args()

    pattern = basin.PATTERNS[args.pattern]
    base = dict(item.split("=", 1) for item in args.set)
    variants = [("as shipped", {}), (f"with {pattern.mitigation_label}", pattern.mitigation)]
    points = [(y, rho) for y in pattern.y_values for rho in pattern.x_values]

    grids, boundaries = [], []
    for label, variant in variants:
        counts = run_cells(pattern, [(variant, y, rho) for y, rho in points], base, args.seeds, args.workers, label)
        grid = dict(zip(points, counts))
        grids.append(grid)
        boundaries.append({y: None for y in pattern.y_values} if args.no_bisect
                          else find_boundaries(pattern, variant, grid, base, args.seeds, args.workers))

    out = basin.Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    with open(out / f"{args.pattern}_phase_map.csv", "w", newline="") as file:
        writer = csv.writer(file)
        writer.writerow(["variant", pattern.y_key, "rho", "seeds", "metastable", "recovering", "stable", "overloaded"])
        for (label, _), grid in zip(variants, grids):
            for (y, rho), c in grid.items():
                writer.writerow([label, y, rho, args.seeds, c["metastable"], c["recovering"], c["stable"],
                                 c["overloaded"]])
    draw(pattern, variants, grids, boundaries, args.seeds, out / f"{args.pattern}_phase_map.png")

    print(f"\n{pattern.title}: load at which the system starts getting stuck")
    print(f"  {pattern.y_label:<34}" + "".join(f"{label:>34}" for label, _ in variants))
    for y in pattern.y_values:
        cells = ["never (on this grid)" if b[y] is None
                 else f"below rho = {pattern.x_values[0]}" if b[y] == BELOW_GRID
                 else f"rho ~ {b[y]:.2f}" for b in boundaries]
        print(f"  {str(y):<34}" + "".join(f"{cell:>34}" for cell in cells))
    print(f"\nwrote {out / (args.pattern + '_phase_map.png')} and .csv")


if __name__ == "__main__":
    main()
