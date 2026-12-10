#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "engine/calibrate.h"
#include "engine/explain.h"
#include "engine/json.h"
#include "engine/oracle.h"
#include "engine/run.h"
#include "model/config.h"

using namespace basin;

namespace {

const char kUsage[] = R"(basin - deterministic metastability testing

usage: basin <command> <scenario.toml> [options]

commands:
  run        run the scenario once and print what happened
  oracle     run it with and without the shock and compare steady states
  explain    replay from the end of the shock with one mechanism switched
             off at a time, to find what keeps the system degraded
  calibrate  measure the system's saturation throughput
  fit-binary binary mode: find the CPU cost that matches the modelled tier
  config     print the effective configuration

options:
  --set section.key=value   override a setting (repeatable)
  --seed N                  shorthand for --set run.seed=N
  --no-shock                run: leave the shock out
  --json FILE               also write results as JSON ("-" for stdout)
  --trace FILE              run: write the event log
)";

struct Options {
  std::string command;
  Scenario scenario;
  bool with_shock = true;
  std::string json_path;
  std::string trace_path;
};

Options parse(int argc, char** argv) {
  if (argc < 3) throw std::runtime_error("missing command or scenario file");
  Options options;
  options.command = argv[1];
  options.scenario = load_scenario(argv[2]);

  for (int i = 3; i < argc; ++i) {
    const std::string arg = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) throw std::runtime_error(arg + " needs a value");
      return argv[++i];
    };
    if (arg == "--set") {
      const std::string assignment = next();
      const auto equals = assignment.find('=');
      if (equals == std::string::npos) throw std::runtime_error("--set expects section.key=value");
      set_field(options.scenario, assignment.substr(0, equals), assignment.substr(equals + 1));
    } else if (arg == "--seed") {
      set_field(options.scenario, "run.seed", next());
    } else if (arg == "--no-shock") {
      options.with_shock = false;
    } else if (arg == "--json") {
      options.json_path = next();
    } else if (arg == "--trace") {
      options.trace_path = next();
    } else {
      throw std::runtime_error("unknown option " + arg);
    }
  }
  validate(options.scenario);
  return options;
}

// ---- JSON ---------------------------------------------------------------

void write_state(JsonWriter& json, const FinalState& s) {
  json.begin_object()
      .field("healthy", s.healthy)
      .field("recovering", s.recovering)
      .field("trend", to_string(s.trend))
      .field("goodput_ratio", s.goodput_ratio)
      .field("retry_rate", s.retry_rate)
      .field("p99", s.p99)
      .field("goodput_drift", s.goodput_drift)
      .field("backlog_drift", s.backlog_drift)
      .end_object();
}

void write_run(JsonWriter& json, const RunResult& r) {
  json.begin_object();
  json.key("state");
  write_state(json, r.state);
  json.field("recovery_time", r.recovery_time).field("events", r.events);
  char hash[17];
  std::snprintf(hash, sizeof hash, "%016llx", static_cast<unsigned long long>(r.trace_hash));
  json.field("trace_hash", hash);

  json.key("tiers").begin_array();
  for (const std::string& tier : r.tiers) json.value(tier);
  json.end_array();

  // Column-oriented, so a plotting script can use each series directly.
  auto series = [&](const char* name, auto get) {
    json.key(name).begin_array();
    for (const Window& w : r.windows) json.value(get(w));
    json.end_array();
  };
  json.key("windows").begin_object();
  series("end", [](const Window& w) { return w.end; });
  series("offered", [](const Window& w) { return w.offered; });
  series("good", [](const Window& w) { return w.good; });
  series("late", [](const Window& w) { return w.late; });
  series("failed", [](const Window& w) { return w.failed; });
  series("retries", [](const Window& w) { return w.retries; });
  series("p50", [](const Window& w) { return w.p50; });
  series("p99", [](const Window& w) { return w.p99; });
  series("backlog", [](const Window& w) { return w.backlog; });
  json.end_object();
  json.end_object();
}

void write_config(JsonWriter& json, Scenario scenario) {
  json.begin_object();
  for (const auto& [key, value] : dump_fields(scenario)) json.field(key, value);
  json.end_object();
}

// Runs `emit` against the file named by --json, if any.
template <class Emit>
void write_json(const Options& options, Emit emit) {
  if (options.json_path.empty()) return;
  std::ofstream file;
  if (options.json_path != "-") {
    file.open(options.json_path);
    if (!file) throw std::runtime_error("cannot write " + options.json_path);
  }
  std::ostream& out = options.json_path == "-" ? std::cout : file;
  JsonWriter json(out);
  json.begin_object();
  json.key("config");
  write_config(json, options.scenario);
  emit(json);
  json.end_object();
  out << '\n';
}

// ---- text ---------------------------------------------------------------

// Human-readable output goes to stderr when JSON is on stdout.
std::FILE* text_stream(const Options& options) { return options.json_path == "-" ? stderr : stdout; }

void print_timeline(std::FILE* out, const RunResult& r, const Scenario& scenario, bool shocked = true) {
  std::fprintf(out, "  %6s %9s %9s %9s %9s %9s\n", "t (s)", "offered", "goodput", "retries", "backlog", "p99 (ms)");
  const std::size_t step = 10;
  for (std::size_t begin = 0; begin < r.windows.size(); begin += step) {
    const std::size_t end = std::min(begin + step, r.windows.size());
    double offered = 0, good = 0, retries = 0, p99 = 0;
    for (std::size_t i = begin; i < end; ++i) {
      offered += static_cast<double>(r.windows[i].offered);
      good += static_cast<double>(r.windows[i].good);
      retries += static_cast<double>(r.windows[i].retries);
      p99 = std::max(p99, r.windows[i].p99);
    }
    const auto n = static_cast<double>(end - begin);
    const double t = r.windows[end - 1].end;
    const double row_start = r.windows[begin].end - 1.0;
    const bool in_shock = shocked && t > scenario.shock.start && row_start < scenario.shock.end();
    std::fprintf(out, "  %6.0f %9.0f %9.0f %9.0f %9llu %9.1f%s\n", t, offered / n, good / n, retries / n,
                 static_cast<unsigned long long>(r.windows[end - 1].backlog), p99 * 1e3, in_shock ? "  <- shock" : "");
  }
}

void print_state(std::FILE* out, const char* label, const FinalState& s) {
  std::fprintf(out, "%-22s %-9s goodput %.2f of offered, %.2f retries/request, p99 %.0f ms, %s\n", label,
               s.healthy ? "healthy" : (s.recovering ? "recovering" : "degraded"), s.goodput_ratio, s.retry_rate,
               s.p99 * 1e3, to_string(s.trend));
}

void describe_load(std::FILE* out, const Scenario& s) {
  std::fprintf(out, "load: rho %.2f of %.0f req/s = %.0f req/s, seed %llu\n", s.load.rho, s.load.capacity,
               s.load.rate(), static_cast<unsigned long long>(s.run.seed));
}

void describe_shock(std::FILE* out, const Scenario& s) {
  const std::string& type = s.shock.type;
  std::fprintf(out, "shock: %s", type.c_str());
  if (type == "load_spike" || type == "disk_slow") std::fprintf(out, " x%.4g", s.shock.magnitude);
  if (type == "link_delay") std::fprintf(out, " +%.4gs", s.shock.magnitude);
  if (!s.shock.target.empty()) std::fprintf(out, " on %s", s.shock.target.c_str());
  std::fprintf(out, " at t=%.0fs", s.shock.start);
  if (type != "cache_flush") std::fprintf(out, " for %.0fs", s.shock.duration);
  std::fprintf(out, "\n");
}

// ---- commands -----------------------------------------------------------

int command_run(const Options& options) {
  std::ofstream trace_file;
  if (!options.trace_path.empty()) {
    trace_file.open(options.trace_path);
    if (!trace_file) throw std::runtime_error("cannot write " + options.trace_path);
  }
  const RunResult result =
      run(options.scenario, options.with_shock, options.trace_path.empty() ? nullptr : &trace_file);

  std::FILE* out = text_stream(options);
  describe_load(out, options.scenario);
  if (options.with_shock) describe_shock(out, options.scenario);
  print_timeline(out, result, options.scenario, options.with_shock);
  print_state(out, "final state:", result.state);
  std::fprintf(out, "%llu events, trace hash %016llx\n", static_cast<unsigned long long>(result.events),
               static_cast<unsigned long long>(result.trace_hash));

  write_json(options, [&](JsonWriter& json) {
    json.key("run");
    write_run(json, result);
  });
  return EXIT_SUCCESS;
}

int command_oracle(const Options& options) {
  const OracleResult result = judge(options.scenario);

  std::FILE* out = text_stream(options);
  describe_load(out, options.scenario);
  describe_shock(out, options.scenario);
  std::fprintf(out, "\nrun B (with shock):\n");
  print_timeline(out, result.shocked, options.scenario);
  std::fprintf(out, "\n");
  print_state(out, "run A (no shock):", result.baseline.state);
  print_state(out, "run B (after shock):", result.shocked.state);
  std::fprintf(out, "\nverdict: %s\n", to_string(result.verdict));

  write_json(options, [&](JsonWriter& json) {
    json.field("verdict", to_string(result.verdict));
    json.key("baseline");
    write_run(json, result.baseline);
    json.key("shocked");
    write_run(json, result.shocked);
  });
  return EXIT_SUCCESS;
}

int command_explain(const Options& options) {
  const Explanation explanation = explain(options.scenario);

  std::FILE* out = text_stream(options);
  describe_load(out, options.scenario);
  describe_shock(out, options.scenario);
  std::fprintf(out, "\n");
  print_state(out, "as configured:", explanation.shocked.state);
  if (explanation.shocked.state.healthy) {
    std::fprintf(out, "\nThe system recovers on its own; there is nothing to explain.\n");
  } else {
    std::fprintf(out, "\nReplaying from the end of the shock with one change each:\n\n");
    for (const CounterfactualResult& r : explanation.results) {
      if (r.state.healthy) {
        std::fprintf(out, "  %-20s recovers in %3.0f s\n", r.name.c_str(), r.recovery_time);
      } else {
        std::fprintf(out, "  %-20s %s\n", r.name.c_str(), r.state.recovering ? "improving, not healthy yet" : "stays degraded");
      }
    }
    std::fprintf(out, "\nWhat sustains the failure (removing any one of these breaks the loop):\n");
    bool any = false;
    for (const CounterfactualResult& r : explanation.results) {
      if (!r.state.healthy) continue;
      any = true;
      std::fprintf(out, "  - %s  [%s]\n", r.mechanism.c_str(), r.name.c_str());
    }
    if (!any) std::fprintf(out, "  (none of the single changes tried was enough on its own)\n");

    bool heading = false;
    for (const CounterfactualResult& r : explanation.results) {
      if (r.state.healthy || !r.state.recovering) continue;
      if (!heading) std::fprintf(out, "\nThese turn it around, but the backlog had not drained by the horizon:\n");
      heading = true;
      std::fprintf(out, "  - %s  [%s]\n", r.mechanism.c_str(), r.name.c_str());
    }
  }

  write_json(options, [&](JsonWriter& json) {
    json.key("shocked");
    write_run(json, explanation.shocked);
    json.key("counterfactuals").begin_array();
    for (const CounterfactualResult& r : explanation.results) {
      json.begin_object().field("name", r.name).field("mechanism", r.mechanism);
      json.field("recovery_time", r.recovery_time);
      json.key("state");
      write_state(json, r.state);
      json.end_object();
    }
    json.end_array();
  });
  return EXIT_SUCCESS;
}

int command_calibrate(const Options& options) {
  const double capacity = saturation_throughput(options.scenario);
  std::fprintf(text_stream(options), "saturation throughput: %.0f req/s (scenario says load.capacity = %.0f)\n",
               capacity, options.scenario.load.capacity);
  write_json(options, [&](JsonWriter& json) { json.field("capacity", capacity); });
  return EXIT_SUCCESS;
}

int command_fit_binary(const Options& options) {
  if (options.scenario.run.topology != "binary") throw std::runtime_error("fit-binary needs run.topology = \"binary\"");
  const double cost = fit_binary_cost(options.scenario);
  std::fprintf(text_stream(options), "binary.ns_per_progress = %.6g\n", cost);
  write_json(options, [&](JsonWriter& json) { json.field("ns_per_progress", cost); });
  return EXIT_SUCCESS;
}

int command_config(const Options& options) {
  Scenario scenario = options.scenario;
  for (const auto& [key, value] : dump_fields(scenario)) std::printf("%s = %s\n", key.c_str(), value.c_str());
  return EXIT_SUCCESS;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const Options options = parse(argc, argv);
    if (options.command == "run") return command_run(options);
    if (options.command == "oracle") return command_oracle(options);
    if (options.command == "explain") return command_explain(options);
    if (options.command == "calibrate") return command_calibrate(options);
    if (options.command == "fit-binary") return command_fit_binary(options);
    if (options.command == "config") return command_config(options);
    throw std::runtime_error("unknown command '" + options.command + "'");
  } catch (const std::exception& error) {
    std::fprintf(stderr, "basin: %s\n\n%s", error.what(), kUsage);
    return EXIT_FAILURE;
  }
}
