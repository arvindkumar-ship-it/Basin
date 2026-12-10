"""Shared plumbing for the experiment scripts: find the basin binary, run it,
fan runs out over processes, and the registry of known failure patterns."""

import json
import multiprocessing
import os
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCENARIOS = ROOT / "scenarios"


def binary() -> Path:
    path = Path(os.environ.get("BASIN_BIN", ROOT / "build" / "basin"))
    if not path.exists():
        sys.exit(f"basin binary not found at {path}. Build it first:\n"
                 f"  cmake -S {ROOT} -B {ROOT / 'build'} && cmake --build {ROOT / 'build'} -j\n"
                 "or point BASIN_BIN at it.")
    return path


def scenario_path(name: str) -> Path:
    """Accepts a pattern name ("retry_storm") or a path to a .toml file."""
    path = Path(name)
    return path if path.suffix == ".toml" else SCENARIOS / f"{name}.toml"


def _run(command: str, scenario: str, overrides: dict) -> dict:
    args = [str(binary()), command, str(scenario_path(scenario)), "--json", "-"]
    for key, value in overrides.items():
        args += ["--set", f"{key}={_text(value)}"]
    done = subprocess.run(args, capture_output=True, text=True)
    if done.returncode != 0:
        raise RuntimeError(done.stderr.strip().splitlines()[0])
    return json.loads(done.stdout)


def _text(value) -> str:
    if isinstance(value, bool):
        return "true" if value else "false"
    return str(value)


def oracle(scenario: str, overrides: dict | None = None) -> dict:
    return _run("oracle", scenario, overrides or {})


def explain(scenario: str, overrides: dict | None = None) -> dict:
    return _run("explain", scenario, overrides or {})


def capacity(scenario: str, overrides: dict | None = None) -> float:
    return _run("calibrate", scenario, overrides or {})["capacity"]


def fit_binary(scenario: str, overrides: dict | None = None) -> float:
    """binary.ns_per_progress at which the real program costs what the model does."""
    return _run("fit-binary", scenario, {**(overrides or {}), "run.topology": "binary"})["ns_per_progress"]


def oracle_config(scenario: str, overrides: dict | None = None) -> dict:
    """The effective settings of a scenario, as {"section.key": "value"}."""
    args = [str(binary()), "config", str(scenario_path(scenario))]
    for key, value in (overrides or {}).items():
        args += ["--set", f"{key}={_text(value)}"]
    lines = subprocess.run(args, capture_output=True, text=True, check=True).stdout.splitlines()
    return dict(line.split(" = ", 1) for line in lines)


def _oracle_job(job):
    scenario, overrides = job
    return oracle(scenario, overrides)["verdict"]


def verdicts(jobs: list[tuple[str, dict]], workers: int | None = None, label: str = "") -> list[str]:
    """Runs one oracle per (scenario, overrides) job in parallel and returns
    the verdicts in job order. Each run is its own process, so a sweep uses
    every core and one bad run cannot take the others down."""
    results = []
    with multiprocessing.Pool(workers) as pool:
        for verdict in pool.imap(_oracle_job, jobs):
            results.append(verdict)
            if label and sys.stderr.isatty():
                print(f"\r{label}: {len(results)}/{len(jobs)}", end="", file=sys.stderr)
    if label and sys.stderr.isatty():
        print(file=sys.stderr)
    return results


@dataclass
class Pattern:
    """A known metastable failure, the fix that removes it, and the two
    dimensions its phase map is drawn over."""
    scenario: str
    title: str
    mitigation: dict
    mitigation_label: str
    y_key: str
    y_values: list
    y_label: str
    x_values: list = field(default_factory=lambda: [0.3, 0.5, 0.6, 0.7, 0.8, 0.9])


PATTERNS = {
    "retry_storm": Pattern(
        "retry_storm", "Retry storm",
        {"client.retry_budget": 0.1}, "retry budget 10%",
        "shock.duration", [5, 15, 30, 60], "load spike duration (s)"),
    "cache_stampede": Pattern(
        "cache_stampede", "Look-aside cache",
        {"frontend.coalesce": True}, "request coalescing",
        "cache.hit_ratio", [0.8, 0.85, 0.9, 0.95], "cache hit ratio before the flush"),
    "gc_spiral": Pattern(
        "gc_spiral", "Memory-pressure spiral",
        {"frontend.queue_limit": 150}, "bounded queue",
        "shock.duration", [1, 3, 8, 15], "slow-disk duration (s)"),
    "health_flapping": Pattern(
        "health_flapping", "Health-check death loop",
        {"replica.isolated_health": True}, "probes bypass the work queue",
        "shock.duration", [1, 3, 10, 30], "replica pause (s)"),
    "connection_storm": Pattern(
        "connection_storm", "Connection storm",
        {"frontend.queue_limit": 128}, "bounded accept queue",
        "shock.duration", [1, 3, 10, 30], "partition duration (s)"),
}
