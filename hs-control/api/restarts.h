#pragma once

#include "hs-control/restarts.h"
#include "common/hs_control_protocol.h"

#include <memory>

namespace hs::control::api {
struct Services;
enum class NodeRestartReply { NotSent, IncompatibleProtocol, Lost, UnknownOperation, Failed, Running };
NodeRestartReply ClassifyNodeRestartReply(bool request_sent, bool incompatible_protocol, bool answered,
	protocol::Status status, const nlohmann::json& body);
nlohmann::json RestartTargets(const nlohmann::json& nodes, const nlohmann::json& hosts, int64_t world_since);
std::unique_ptr<restarts::Scheduler> OpenRestarts(Services& services, std::function<bool()> owns_lock);
}
