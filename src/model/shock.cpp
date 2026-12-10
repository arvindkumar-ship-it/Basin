#include <stdexcept>

#include "model/world.h"

namespace basin {
namespace {

Tier& tier_or_throw(World& world, const std::string& name) {
  if (Tier* tier = world.tier(name)) return *tier;
  throw std::runtime_error("shock.target = \"" + name + "\": no such tier in this topology");
}

NodeId node_or_throw(World& world, const std::string& name) {
  const NodeId node = world.network().find(name);
  if (node == Network::kNoNode) throw std::runtime_error("shock.target: unknown node \"" + name + "\"");
  return node;
}

}  // namespace

// Every shock is a pair of actions: `begin` at shock.start and `end` at
// shock.end(). `end` must restore exactly what `begin` changed. The oracle
// depends on that: after the shock, run B's environment is identical to
// run A's, so any lasting difference is the system's own doing.
void schedule_shock(World& world) {
  const ShockConfig& shock = world.scenario().shock;
  Simulator& sim = world.sim();
  const std::string& type = shock.type;
  const std::string& target = shock.target;
  const Duration length = seconds(shock.duration);
  const double magnitude = shock.magnitude;

  std::function<void()> begin;
  std::function<void()> end = [] {};

  if (type == "load_spike") {
    const double extra = world.scenario().load.rate() * (magnitude - 1.0);
    begin = [&world, extra, length] { world.clients().surge(extra, length); };
  } else if (type == "disk_slow") {
    if (!world.database()) throw std::runtime_error("shock.type = \"disk_slow\" needs the tiered topology");
    Disk& disk = world.database()->disk();
    begin = [&disk, magnitude] { disk.set_slowdown(magnitude); };
    end = [&disk] { disk.set_slowdown(1.0); };
  } else if (type == "cache_flush") {
    if (!world.cache()) throw std::runtime_error("shock.type = \"cache_flush\" needs the tiered topology");
    begin = [cache = world.cache()] { cache->flush(); };
  } else if (type == "pause") {
    Cpu& cpu = tier_or_throw(world, target).cpu();
    begin = [&cpu, length] { cpu.pause(length); };
  } else if (type == "crash") {
    auto* service = dynamic_cast<Service*>(&tier_or_throw(world, target));
    if (!service) throw std::runtime_error("shock.type = \"crash\" is not supported for a binary tier");
    begin = [service] { service->crash(); };
    end = [service] { service->restart(); };
  } else {  // link_delay and partition both name a node or an "a-b" pair
    Network& network = world.network();
    const auto dash = target.find('-');
    if (dash == std::string::npos) {
      if (type == "link_delay") throw std::runtime_error("shock.type = \"link_delay\" needs shock.target = \"a-b\"");
      const NodeId node = node_or_throw(world, target);
      begin = [&network, node] { network.set_isolated(node, true); };
      end = [&network, node] { network.set_isolated(node, false); };
    } else {
      const NodeId a = node_or_throw(world, target.substr(0, dash));
      const NodeId b = node_or_throw(world, target.substr(dash + 1));
      if (type == "link_delay") {
        begin = [&network, a, b, magnitude] { network.set_extra_latency(a, b, seconds(magnitude)); };
        end = [&network, a, b] { network.set_extra_latency(a, b, 0); };
      } else {
        begin = [&network, a, b] { network.set_partitioned(a, b, true); };
        end = [&network, a, b] { network.set_partitioned(a, b, false); };
      }
    }
  }

  sim.at(seconds(shock.start), [&sim, begin = std::move(begin)] {
    sim.trace("shock-begin");
    begin();
  });
  sim.at(seconds(shock.end()), [&sim, end = std::move(end)] {
    sim.trace("shock-end");
    end();
  });
}

}  // namespace basin
