#include "model/rpc.h"

#include <memory>

#include "core/sync.h"

namespace basin {

Task<Reply> Rpc::call(NodeId from, Endpoint& to, Request request, Duration timeout) {
  request.deadline = sim_.now() + timeout;

  // Shared, because the timer and the reply path both outlive this frame's
  // interest in them: whichever loses the race still fires later.
  auto outcome = std::make_shared<Completion<Reply>>(sim_);
  const NodeId callee = to.node();
  const auto response_bytes = static_cast<std::uint32_t>(config_.response_bytes);

  network_.send(from, callee, static_cast<std::uint32_t>(config_.request_bytes),
                [this, &to, request, outcome, from, callee, response_bytes] {
                  to.receive(request, [this, outcome, from, callee, response_bytes](Reply reply) {
                    network_.send(callee, from, response_bytes, [outcome, reply] { outcome->set(reply); });
                  });
                });
  sim_.after(timeout, [outcome] { outcome->set(Reply{Status::Timeout}); });

  co_return co_await *outcome;
}

void Rpc::notify(NodeId from, Endpoint& to, Request request) {
  network_.send(from, to.node(), static_cast<std::uint32_t>(config_.request_bytes),
                [&to, request] { to.receive(request, [](Reply) {}); });
}

}  // namespace basin
