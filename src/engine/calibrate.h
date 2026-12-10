#pragma once

#include "model/config.h"

namespace basin {

// Measures the saturation throughput of a scenario's system: the highest
// arrival rate, in requests per second, that it can serve indefinitely.
//
// Retries are disabled and no shock is applied, so this is the capacity of
// the system itself, not of its failure handling. The search brackets the
// rate and bisects until the bracket is within `tolerance` (a fraction).
//
// This number is what makes simulated load meaningful. Loads are quoted
// as rho = rate / capacity; to match a real machine, measure its
// saturation throughput with the same benchmark and scale
// cost.ns_per_unit until this function returns the same figure.
double saturation_throughput(const Scenario& scenario, double tolerance = 0.01);

// Binary mode: the value of binary.ns_per_progress at which one request
// costs the program frontend.work_units of virtual CPU, the same as it
// costs the modelled tier. Found by running the program at light load with
// the cost set to 1 and reading how much progress a request takes.
double fit_binary_cost(const Scenario& scenario);

}  // namespace basin
